#pragma once
#include <Arduino.h>
#include <time.h>
#include <esp_task_wdt.h>

#define TINY_GSM_MODEM_SIM7600
#define TINY_GSM_RX_BUFFER 1024
#include <TinyGsmClient.h>
#include "config.h"
#include "secrets.h"

TinyGsm modem(Serial1);
TinyGsmClient gsmClient(modem, 0);
bool modemPoweredUp = false;
unsigned long lastModemHardResetMillis = 0;
int8_t lastKnownCsq = -1;

void wakeModemDTR()
{
  pinMode(MODEM_DTR_PIN, OUTPUT);
  digitalWrite(MODEM_DTR_PIN, LOW);
  delay(150);
}

void sleepModemDTR()
{
  digitalWrite(MODEM_DTR_PIN, HIGH);
}

void flushModemSerialAndPing()
{
  Serial1.print("\r\n");
  delay(50);
  while (Serial1.available())
    Serial1.read();
}

void configureModemBasicAT()
{
  modem.sendAT("E0");
  modem.waitResponse(1000);
  modem.sendAT("+CTZU=0");
  modem.waitResponse(1000);
  modem.sendAT("+CSCLK=1");
  modem.waitResponse(1000);
}

bool waitModemReadyAT(int maxTries = 30)
{
  for (int i = 0; i < maxTries; i++)
  {
    esp_task_wdt_reset();
    if (modem.testAT(500))
    {
      delay(1500);
      configureModemBasicAT();
      modemPoweredUp = true;
      sleepModemDTR();
      LOG_PRINTLN("[4G] Modem pronto.");
      return true;
    }
    delay(500);
  }
  modemPoweredUp = false;
  LOG_PRINTLN("[4G] ERRORE: Modem non risponde.");
  return false;
}

bool wakeModemAndVerifyAT()
{
  wakeModemDTR();
  if (!modemPoweredUp)
    return false;

  flushModemSerialAndPing();

  for (int i = 0; i < 5; i++)
  {
    esp_task_wdt_reset();
    if (modem.testAT(400))
    {
      return true;
    }
    delay(150);
  }
  LOG_PRINTLN("[4G] Modem non risponde dopo wake DTR: forzo riaccensione.");
  modemPoweredUp = false;
  return false;
}

void pulseModemHardwareResetAndPower()
{
  pinMode(MODEM_RESET_PIN, OUTPUT);
  digitalWrite(MODEM_RESET_PIN, LOW);
  delay(100);
  digitalWrite(MODEM_RESET_PIN, HIGH);
  esp_task_wdt_reset();
  delay(2600);
  digitalWrite(MODEM_RESET_PIN, LOW);
  delay(1000);

  pinMode(MODEM_PWRKEY, OUTPUT);
  digitalWrite(MODEM_PWRKEY, LOW);
  delay(100);
  digitalWrite(MODEM_PWRKEY, HIGH);
  delay(500);
  digitalWrite(MODEM_PWRKEY, LOW);

  esp_task_wdt_reset();
  delay(3500);
}

bool powerOnModemHardware(bool forceHardReset = false)
{
  LOG_PRINTLN("[4G] Avvio hardware modem A7670E...");
  Serial1.begin(115200, SERIAL_8N1, MODEM_RX_PIN, MODEM_TX_PIN);
  wakeModemDTR();
  flushModemSerialAndPing();

  if (!forceHardReset && modem.testAT(1000))
  {
    configureModemBasicAT();
    modemPoweredUp = true;
    sleepModemDTR();
    LOG_PRINTLN("[4G] Modem già attivo (riavvio OTA/SW): riutilizzato senza reset.");
    return true;
  }

  if (forceHardReset && modem.testAT(600))
  {
    LOG_PRINTLN("[4G] Hard-reset richiesto: invio AT+CRESET...");
    modem.sendAT("+CRESET");
    modem.waitResponse(3000);
    modemPoweredUp = false;
    esp_task_wdt_reset();
    delay(6000);
    if (waitModemReadyAT(30))
      return true;
  }

  LOG_PRINTLN("[4G] Eseguo reset hardware (2600ms) + PWRKEY...");
  pulseModemHardwareResetAndPower();
  if (waitModemReadyAT(30))
    return true;

  LOG_PRINTLN("[4G] Modem bloccato: eseguo power-cycle fisico su PIN_POWER_ON...");
  acquireSD();
  SD.end();
  sdMounted = false;
  releaseSD();

  digitalWrite(PIN_POWER_ON, LOW);
  esp_task_wdt_reset();
  delay(2500);
  digitalWrite(PIN_POWER_ON, HIGH);
  delay(500);

  wakeModemDTR();
  pulseModemHardwareResetAndPower();
  return waitModemReadyAT(30);
}

bool waitCellularNetworkWithWdt(uint8_t cycles15s = 3)
{
  for (uint8_t i = 0; i < cycles15s; i++)
  {
    esp_task_wdt_reset();
    if (modem.isNetworkConnected() || modem.waitForNetwork(15000L))
    {
      return true;
    }
  }
  return false;
}

bool ensureCellularConnected()
{
  if (!wakeModemAndVerifyAT())
  {
    if (!powerOnModemHardware(false))
      return false;
    wakeModemDTR();
    flushModemSerialAndPing();
  }

  esp_task_wdt_reset();

  if (!modem.isNetworkConnected())
  {
    if (!waitCellularNetworkWithWdt(3))
    {
      LOG_PRINTLN("[4G] Rete Iliad assente (timeout 45s).");
      sleepModemDTR();
      return false;
    }
  }

  esp_task_wdt_reset();
  if (!modem.isGprsConnected())
  {
    if (!modem.gprsConnect(CELL_APN, CELL_USER, CELL_PASS))
    {
      LOG_PRINTLN("[4G] Primo gprsConnect fallito: eseguo gprsDisconnect e riprovo...");
      modem.gprsDisconnect();
      delay(500);
      esp_task_wdt_reset();
      if (!modem.gprsConnect(CELL_APN, CELL_USER, CELL_PASS))
      {
        LOG_PRINTLN("[4G] Errore APN.");
        sleepModemDTR();
        return false;
      }
    }
  }

  int16_t csq = modem.getSignalQuality();
  if (csq >= 0 && csq <= 31)
  {
    lastKnownCsq = (int8_t)csq;
  }

  delay(150);
  while (Serial1.available())
    Serial1.read();
  return true;
}

void recoverModemConnection(uint8_t consecutiveFailures)
{
  esp_task_wdt_reset();

  if (!modemPoweredUp || !wakeModemAndVerifyAT())
  {
    if (lastModemHardResetMillis == 0 || (millis() - lastModemHardResetMillis >= MODEM_HARD_RESET_COOLDOWN_MS))
    {
      lastModemHardResetMillis = millis();
      powerOnModemHardware(true);
    }
    return;
  }

  if (consecutiveFailures >= 6 &&
      (lastModemHardResetMillis == 0 || (millis() - lastModemHardResetMillis >= MODEM_HARD_RESET_COOLDOWN_MS)))
  {
    LOG_PRINTLN("[4G] Hard-reset modem (cooldown 3h rispettato)...");
    lastModemHardResetMillis = millis();
    modem.gprsDisconnect();
    powerOnModemHardware(true);
    return;
  }
  else if ((consecutiveFailures % 3) == 0)
  {
    LOG_PRINTLN("[4G] Riavvio stack radio (CFUN=0/1) per rinnovo PDP...");
    modem.gprsDisconnect();
    modem.sendAT("+CFUN=0");
    modem.waitResponse(5000);
    esp_task_wdt_reset();
    delay(1500);
    modem.sendAT("+CFUN=1");
    modem.waitResponse(5000);
    esp_task_wdt_reset();
    delay(4000);
  }
  sleepModemDTR();
}

uint32_t getEpochFromModem()
{
  if (!ensureCellularConnected())
    return 0;

  int year = 0, month = 0, day = 0, hour = 0, min = 0, sec = 0;
  float tz = 0;

  esp_task_wdt_reset();
  modem.NTPServerSync("pool.ntp.org", 0);
  delay(1500);

  bool ok = modem.getNetworkTime(&year, &month, &day, &hour, &min, &sec, &tz);
  sleepModemDTR();

  if (ok && year >= 2025)
  {
    struct tm t = {0};
    t.tm_year = year - 1900;
    t.tm_mon = month - 1;
    t.tm_mday = day;
    t.tm_hour = hour;
    t.tm_min = min;
    t.tm_sec = sec;
    t.tm_isdst = 0;

    uint32_t utcEpoch = (uint32_t)mktime(&t);
    if (utcEpoch >= MIN_VALID_EPOCH && utcEpoch <= MAX_VALID_EPOCH)
    {
      return utcEpoch;
    }
  }
  return 0;
}

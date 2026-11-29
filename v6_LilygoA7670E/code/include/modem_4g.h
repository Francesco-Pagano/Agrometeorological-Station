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
char lastModemDiag[128] = "step=BOOT";

void wakeModemDTR()
{
  pinMode(MODEM_DTR_PIN, OUTPUT);
  digitalWrite(MODEM_DTR_PIN, LOW);
  delay(50);
}

void sleepModemDTR()
{
  pinMode(MODEM_DTR_PIN, OUTPUT);
  digitalWrite(MODEM_DTR_PIN, LOW);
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
  modem.sendAT("+CSCLK=0");
  modem.waitResponse(1000);
}

void modemPowerCycleRail()
{
  Serial1.end();
  pinMode(SD_CS_PIN, OUTPUT);
  digitalWrite(SD_CS_PIN, HIGH);
  pinMode(CC1101_CS_PIN, OUTPUT);
  digitalWrite(CC1101_CS_PIN, HIGH);

  pinMode(MODEM_TX_PIN, OUTPUT);
  digitalWrite(MODEM_TX_PIN, LOW);
  pinMode(MODEM_PWRKEY, OUTPUT);
  digitalWrite(MODEM_PWRKEY, LOW);
  pinMode(MODEM_RESET_PIN, OUTPUT);
  digitalWrite(MODEM_RESET_PIN, LOW);
  pinMode(MODEM_DTR_PIN, OUTPUT);
  digitalWrite(MODEM_DTR_PIN, LOW);

  pinMode(PIN_POWER_ON, OUTPUT);
  digitalWrite(PIN_POWER_ON, LOW);
  esp_task_wdt_reset();
  delay(3000);

  digitalWrite(PIN_POWER_ON, HIGH);
  esp_task_wdt_reset();
  delay(1500);
}

void pulsePwrKey1000ms()
{
  pinMode(MODEM_PWRKEY, OUTPUT);
  digitalWrite(MODEM_PWRKEY, LOW);
  delay(100);
  digitalWrite(MODEM_PWRKEY, HIGH);
  esp_task_wdt_reset();
  delay(1000);
  digitalWrite(MODEM_PWRKEY, LOW);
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

  pulsePwrKey1000ms();

  esp_task_wdt_reset();
  delay(4000);
}

bool waitModemReadyAT(int maxTries = 25, bool retryPwrKeyAtHalf = true)
{
  for (int i = 0; i < maxTries; i++)
  {
    esp_task_wdt_reset();
    if (retryPwrKeyAtHalf && i == 12)
    {
      LOG_PRINTLN("[4G] Nessuna risposta AT dopo 12s: riprovo impulso PWRKEY 1000ms...");
      pulsePwrKey1000ms();
      esp_task_wdt_reset();
      delay(3000);
    }
    if (modem.testAT(500))
    {
      delay(1000);
      configureModemBasicAT();
      modemPoweredUp = true;
      LOG_PRINTLN("[4G] Modem pronto (no-sleep).");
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

  for (int i = 0; i < 3; i++)
  {
    esp_task_wdt_reset();
    if (modem.testAT(400))
    {
      return true;
    }
    delay(150);
  }
  LOG_PRINTLN("[4G] Modem non risponde ad AT: forzo ripristino.");
  modemPoweredUp = false;
  return false;
}

bool powerOnModemHardware(bool forceColdClean = false)
{
  LOG_PRINTLN("[4G] Avvio hardware modem A7670E...");
  Serial1.begin(115200, SERIAL_8N1, MODEM_RX_PIN, MODEM_TX_PIN);
  wakeModemDTR();
  flushModemSerialAndPing();

  if (!forceColdClean)
  {
    for (int i = 0; i < 3; i++)
    {
      esp_task_wdt_reset();
      if (modem.testAT(500))
      {
        configureModemBasicAT();
        modemPoweredUp = true;
        LOG_PRINTLN("[4G] Modem già attivo: riutilizzato senza reset.");
        return true;
      }
      delay(150);
    }
  }
  else if (modem.testAT(500))
  {
    LOG_PRINTLN("[4G] Pulizia forzata: invio AT+CRESET...");
    modem.sendAT("+CRESET");
    modem.waitResponse(3000);
    modemPoweredUp = false;
    esp_task_wdt_reset();
    delay(6000);
    if (waitModemReadyAT(25, true))
      return true;
  }

  LOG_PRINTLN("[4G] Eseguo reset hardware (2600ms) + PWRKEY (1000ms)...");
  pulseModemHardwareResetAndPower();
  if (waitModemReadyAT(25, true))
    return true;

  snprintf(lastModemDiag, sizeof(lastModemDiag), "step=AT_FAIL,cold=%d", forceColdClean ? 1 : 0);
  return false;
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
  int sim = (int)modem.getSimStatus();

  if (!modem.isNetworkConnected())
  {
    if (!waitCellularNetworkWithWdt(3))
    {
      int reg = (int)modem.getRegistrationStatus();
      int16_t csq = modem.getSignalQuality();
      if (csq >= 0 && csq <= 31)
        lastKnownCsq = (int8_t)csq;
      snprintf(lastModemDiag, sizeof(lastModemDiag), "step=NET_FAIL,sim=%d,reg=%d,csq=%d", sim, reg, (int)csq);
      LOG_PRINTLN("[4G] Rete Iliad assente (timeout 45s).");
      return false;
    }
  }

  delay(2000);
  esp_task_wdt_reset();

  int reg = (int)modem.getRegistrationStatus();
  int16_t csq = modem.getSignalQuality();
  if (csq >= 0 && csq <= 31)
    lastKnownCsq = (int8_t)csq;

  if (!modem.isGprsConnected())
  {
    if (!modem.gprsConnect(CELL_APN, CELL_USER, CELL_PASS))
    {
      LOG_PRINTLN("[4G] Primo gprsConnect fallito: ripulisco e riprovo...");
      modem.gprsDisconnect();
      delay(1000);
      esp_task_wdt_reset();
      if (!modem.gprsConnect(CELL_APN, CELL_USER, CELL_PASS))
      {
        int alive = modem.testAT(500) ? 1 : 0;
        int16_t csq2 = modem.getSignalQuality();
        String op = modem.getOperator();
        op.trim();
        snprintf(lastModemDiag, sizeof(lastModemDiag),
                 "step=APN_FAIL,sim=%d,reg=%d,csq=%d,alive=%d,op=%.10s,apn=%.12s",
                 sim, reg, (int)csq2, alive, op.c_str(), CELL_APN);
        LOG_PRINTLN("[4G] Errore APN.");
        return false;
      }
    }
  }

  csq = modem.getSignalQuality();
  if (csq >= 0 && csq <= 31)
    lastKnownCsq = (int8_t)csq;
  snprintf(lastModemDiag, sizeof(lastModemDiag), "step=4G_OK,sim=%d,reg=%d,csq=%d", sim, reg, (int)csq);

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

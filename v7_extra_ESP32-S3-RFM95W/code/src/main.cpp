#include <Arduino.h>
#include <SPI.h>
#include <RadioLib.h>
#include <WiFi.h>
#include <esp_log.h>
#include <esp_system.h>
#include <sys/time.h>
#include <time.h>

#include "config.h"
#include "bresser.h"
#include "storage_queue.h"
#include "mqtt_link.h"
#include "ota_updater.h"

#ifdef SET_LOOP_TASK_STACK_SIZE
SET_LOOP_TASK_STACK_SIZE(16 * 1024);
#endif

extern "C" bool verifyRollbackLater()
{
  return true;
}

static const uint32_t RTC_CLOCK_MAGIC = 0x54494D45UL;
RTC_DATA_ATTR uint32_t rtcClockMagic = 0;
RTC_DATA_ATTR int64_t rtcSavedEpoch = 0;

// RFM95W (SX1276)
SX1276 radio = new Module(PIN_CS, PIN_DIO0, PIN_RST, PIN_DIO1, SPI);
BresserProcessor bresser;
StorageQueue queue;
MqttLink mqtt;

// STATO RUNTIME
volatile bool packetReceived = false;
volatile bool rxIrqEnabled = true;
bool spiInitialized = false;
bool radioOk = false;
uint8_t radioSilentCycles = 0;
unsigned long lastRadioPacketMs = 0;
unsigned long lastRadioRetryMs = 0;
unsigned long wifiReadyAtMs = 0;
bool mqttPendingStart = false;

uint32_t currentBootId = 0;
int64_t lastAlignedSlot = -1;
unsigned long lastPublishMs = 0;
unsigned long lastOtaCheckMs = 0;
unsigned long lastReconcileMs = 0;
unsigned long lastWifiRetryMs = 0;
unsigned long wifiLostAtMs = 0;
unsigned long wifiHardResetAtMs = 0;
bool initialOtaDone = false;
bool bootStableValidated = false;

void IRAM_ATTR onPacketReceived()
{
  if (!rxIrqEnabled)
    return;
  packetReceived = true;
}

void saveRtcClockForSwReset()
{
  int64_t nowTs = (int64_t)time(nullptr);
  if (isTimeValid(nowTs))
  {
    rtcSavedEpoch = nowTs + 2;
    rtcClockMagic = RTC_CLOCK_MAGIC;
  }
  else
  {
    rtcClockMagic = 0;
  }
}

// GESTIONE RADIO RFM95W
bool initRadio()
{
  rxIrqEnabled = false;
  if (radioOk)
  {
    radio.clearPacketReceivedAction();
    radio.standby();
  }
  if (!spiInitialized)
  {
    SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI, PIN_CS);
    spiInitialized = true;
  }

  // FSK Bresser 7-in-1: 868.3 MHz, 8.21 kbps, dev 57.136417 kHz, rxBw 250.0 kHz (max SX1276), 10 dBm, preambolo 32 bit
  int state = radio.beginFSK(868.3, 8.21, 57.136417, 250.0, 10, 32, false);
  if (state != RADIOLIB_ERR_NONE)
  {
    DBG_PRINTF("[RADIO] Errore init RFM95W (beginFSK): %d (riprovo in background, WiFi/OTA attivi)\n", state);
    radioOk = false;
    return false;
  }

  uint8_t syncWord[] = {0x2D, 0xD4};
  state = radio.setSyncWord(syncWord, 2);
  if (state == RADIOLIB_ERR_NONE)
    state = radio.disableAddressFiltering();
  if (state == RADIOLIB_ERR_NONE)
    state = radio.setCRC(false);
  if (state == RADIOLIB_ERR_NONE)
    state = radio.setDataShaping(RADIOLIB_SHAPING_NONE);
  if (state == RADIOLIB_ERR_NONE)
    state = radio.setEncoding(RADIOLIB_ENCODING_NRZ);
  if (state == RADIOLIB_ERR_NONE)
    state = radio.fixedPacketLengthMode(25);

  if (state != RADIOLIB_ERR_NONE)
  {
    DBG_PRINTF("[RADIO] Errore configurazione registri RFM95W: %d\n", state);
    radioOk = false;
    return false;
  }

  packetReceived = false;
  radio.setPacketReceivedAction(onPacketReceived);
  state = radio.startReceive();
  if (state != RADIOLIB_ERR_NONE)
  {
    DBG_PRINTF("[RADIO] Errore startReceive: %d\n", state);
    radioOk = false;
    return false;
  }

  rxIrqEnabled = true;
  radioOk = true;
  radioSilentCycles = 0;
  lastRadioPacketMs = millis();
  DBG_PRINTLN("[RADIO] RFM95W (SX1276 FSK) pronto in ascolto.");
  return true;
}

void pauseRadioForOta()
{
  if (!radioOk)
    return;
  rxIrqEnabled = false;
  radio.clearPacketReceivedAction();
  radio.standby();
}

void resumeRadioAfterOta()
{
  if (!radioOk)
    return;
  packetReceived = false;
  radio.setPacketReceivedAction(onPacketReceived);
  if (radio.startReceive() != RADIOLIB_ERR_NONE)
  {
    DBG_PRINTLN("[RADIO] Errore ripresa RX dopo OTA: eseguo re-init...");
    initRadio();
    return;
  }
  rxIrqEnabled = true;
  lastRadioPacketMs = millis();
}

#if DEBUG
static float readLiveFskRssiDbm()
{
  SPI.beginTransaction(SPISettings(1000000, MSBFIRST, SPI_MODE0));
  digitalWrite(PIN_CS, LOW);
  SPI.transfer(0x11 & 0x7F);
  uint8_t raw = SPI.transfer(0x00);
  digitalWrite(PIN_CS, HIGH);
  SPI.endTransaction();
  return -(raw / 2.0f);
}
#endif

void handleRadio()
{
  if (!radioOk)
  {
    if (millis() - lastRadioRetryMs >= RADIO_INIT_RETRY_MS)
    {
      lastRadioRetryMs = millis();
      initRadio();
    }
    return;
  }

  if (packetReceived)
  {
    rxIrqEnabled = false;
    packetReceived = false;

#if DEBUG
    float rssi = readLiveFskRssiDbm();
#endif
    uint8_t byteArr[25];
    int state = radio.readData(byteArr, 25);

    if (state == RADIOLIB_ERR_NONE)
    {
      DecodedPacket pkt;
      if (bresser.decode7in1(byteArr, pkt))
      {
        lastRadioPacketMs = millis();
        radioSilentCycles = 0;

        bool hadBaseline = bresser.hasRainBaseline();
        bresser.accumulate(pkt);
        if (!hadBaseline && bresser.hasRainBaseline())
        {
          queue.saveRainBaseline(bresser.lastRainRaw());
        }
#if DEBUG
        DBG_PRINTF(
            "[BRESSER #%lu | %.1f dBm] T:%.1f°C H:%u%% | V:%.1f(R:%.1f)m/s Dir:%u° | Pioggia:+%.1fmm (Tot:%.1fmm) | Luce:%.3fkLx UV:%.1f | BatLow:%u\n",
            (unsigned long)bresser.sampleCount(), rssi,
            pkt.temp_x10 / 10.0f, pkt.hum,
            pkt.windSpeed_x10 / 10.0f, pkt.windGust_x10 / 10.0f, pkt.windDir,
            bresser.pendingRainDelta() / 10.0f, bresser.lastRainRaw() * 0.1f,
            pkt.light_x1000 / 1000.0f, pkt.uv_x10 / 10.0f, pkt.lowBat);
#endif
      }
#if DEBUG
      else
      {
        DBG_PRINTF("[RADIO] RSSI: %.1f dBm | RAW: ", rssi);
        for (int i = 0; i < 25; i++)
          DBG_PRINTF("%02X", byteArr[i]);
        DBG_PRINTLN();
      }
#endif
    }
    else
    {
      DBG_PRINTF("[RADIO] Errore readData: %d\n", state);
    }

    int rxState = radio.startReceive();
    if (rxState != RADIOLIB_ERR_NONE)
    {
      DBG_PRINTF("[RADIO] Errore riavvio startReceive: %d -> re-init RFM95W\n", rxState);
      initRadio();
      return;
    }

    packetReceived = false;
    rxIrqEnabled = true;
  }

  if (millis() - lastRadioPacketMs >= RADIO_SOFT_RESET_MS)
  {
    lastRadioPacketMs = millis();
    radioSilentCycles++;

    if (radioSilentCycles >= RADIO_HARD_RESET_AFTER)
    {
      DBG_PRINTLN("[RADIO] Silenzio prolungato (15 min): eseguo re-init completo RFM95W...");
      initRadio();
    }
    else
    {
      DBG_PRINTF("[RADIO] Nessun pacchetto da 5 min (%u/%u): riavvio ascolto...\n",
                 radioSilentCycles, RADIO_HARD_RESET_AFTER);
      rxIrqEnabled = false;
      radio.standby();
      packetReceived = false;
      if (radio.startReceive() != RADIOLIB_ERR_NONE)
      {
        initRadio();
      }
      else
      {
        rxIrqEnabled = true;
      }
    }
  }
}

// GESTIONE WIFI + NTP
void initWiFi()
{
  WiFi.mode(WIFI_STA);
  WiFi.persistent(false);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  unsigned long now = millis();
  lastWifiRetryMs = now;
  wifiLostAtMs = now;
  wifiHardResetAtMs = now;
  DBG_PRINTF("[WIFI] Avvio connessione a %s...\n", WIFI_SSID);
}

void maintainWiFi()
{
  static bool wasConnected = false;
  bool isConnected = (WiFi.status() == WL_CONNECTED);

  if (isConnected && !wasConnected)
  {
    wasConnected = true;
    wifiReadyAtMs = millis();
    mqttPendingStart = true;
    DBG_PRINTF("[WIFI] Connesso! IP: %s | RSSI: %d dBm\n",
               WiFi.localIP().toString().c_str(), WiFi.RSSI());
    configTime(0, 0, "pool.ntp.org", "time.google.com");
  }
  else if (!isConnected)
  {
    mqttPendingStart = false;
    unsigned long now = millis();
    if (wasConnected)
    {
      wasConnected = false;
      lastWifiRetryMs = now;
      wifiLostAtMs = now;
      wifiHardResetAtMs = now;
      DBG_PRINTLN("[WIFI] Connessione persa, continuo a salvare in locale...");
    }

    if (now - wifiHardResetAtMs >= WIFI_HARD_RESET_MS)
    {
      wifiHardResetAtMs = now;
      lastWifiRetryMs = now;
      DBG_PRINTLN("[WIFI] Offline da 30 min: reset completo interfaccia WiFi...");
      WiFi.disconnect(true);
      delay(100);
      WiFi.mode(WIFI_STA);
      WiFi.begin(WIFI_SSID, WIFI_PASS);
    }
    else if (now - lastWifiRetryMs >= WIFI_RETRY_MS)
    {
      lastWifiRetryMs = now;
      DBG_PRINTLN("[WIFI] Tentativo riconnessione non bloccante...");
      WiFi.disconnect();
      WiFi.begin(WIFI_SSID, WIFI_PASS);
    }
  }

  if (mqttPendingStart && isConnected && (millis() - wifiReadyAtMs >= 3000UL))
  {
    mqttPendingStart = false;
    mqtt.notifyWifiReconnected(millis());
  }
}

void dispatchWindow()
{
  if (!bresser.hasSamples())
  {
    DBG_PRINTLN("[METEO] Nessun pacchetto valido nella finestra, salto.");
    return;
  }

  WeatherRecord rec;
  if (!bresser.buildAggregatedRecord(currentBootId, rec))
  {
    return;
  }

  DBG_PRINTF("[METEO] Aggregati %lu campioni -> T:%.1f°C H:%u%% V:%.1f(R:%.1f)m/s Dir:%u° P:+%.1fmm\n",
             (unsigned long)bresser.sampleCount(),
             rec.temp_x10 / 10.0f, rec.hum,
             rec.windSpeed_x10 / 10.0f, rec.windGust_x10 / 10.0f,
             rec.windDir, rec.rainDelta_x10 / 10.0f);

  if (mqtt.submitRecord(rec))
  {
    queue.saveRainBaseline(bresser.lastRainRaw());
    bresser.resetAccumulator();
  }
  else
  {
    DBG_PRINTLN("[METEO] ERRORE: impossibile accodare il record, mantengo accumulatore.");
  }
}

void checkPublishWindow()
{
  time_t now = time(nullptr);
  if (isTimeValid((int64_t)now))
  {
    int64_t slot = (int64_t)now / (int64_t)PUBLISH_INTERVAL_SEC;
    if (lastAlignedSlot < 0 || slot < lastAlignedSlot - 1)
    {
      lastAlignedSlot = slot;
      return;
    }
    if (slot > lastAlignedSlot)
    {
      lastAlignedSlot = slot;
      lastPublishMs = millis();
      dispatchWindow();
    }
  }
  else if (millis() - lastPublishMs >= PUBLISH_INTERVAL_MS)
  {
    lastPublishMs = millis();
    dispatchWindow();
  }
}

void saveAllAndRestart(const char *reason)
{
  DBG_PRINTF("[SUPERVISOR] Riavvio di ripristino: %s\n", reason);
  mqtt.cancelInFlightAndPreserve();
  if (bresser.hasSamples())
  {
    WeatherRecord rec;
    if (bresser.buildAggregatedRecord(currentBootId, rec))
    {
      StorageQueue::sealRecord(rec);
      if (queue.enqueue(rec))
      {
        queue.saveRainBaseline(bresser.lastRainRaw());
        bresser.resetAccumulator();
      }
    }
  }
  queue.flushRamToFs();
  queue.flushNvsState();

  int64_t nowTs = (int64_t)time(nullptr);
  queue.saveLastKnownTime(nowTs, true);
  saveRtcClockForSwReset();

  delay(200);
  ESP.restart();
}

void checkSupervisor()
{
  if (mqtt.consecutiveHardResets() >= SUPERVISOR_MAX_MQTT_RESETS)
  {
    saveAllAndRestart("Troppi timeout PUBACK consecutivi");
  }

  if (WiFi.status() != WL_CONNECTED &&
      (millis() - wifiLostAtMs >= SUPERVISOR_WIFI_DEAD_REBOOT_MS))
  {
    saveAllAndRestart("WiFi offline da oltre 2 ore");
  }
}

void setup()
{
#if !DEBUG
  esp_log_level_set("*", ESP_LOG_NONE);
#endif
  DBG_BEGIN(115200);
#if DEBUG
  delay(1500);
#endif
  DBG_PRINTF("\n=== Stazione Meteo ESP32-S3 + RFM95W | FW v%s ===\n", FIRMWARE_VERSION);

  if (esp_reset_reason() == ESP_RST_SW && rtcClockMagic == RTC_CLOCK_MAGIC)
  {
    rtcClockMagic = 0;
    if (isTimeValid(rtcSavedEpoch))
    {
      struct timeval tv = {};
      tv.tv_sec = (time_t)rtcSavedEpoch;
      settimeofday(&tv, nullptr);
      DBG_PRINTF("[TIME] Orologio ripristinato da RTC RAM: %lld\n", (long long)rtcSavedEpoch);
    }
  }
  else
  {
    rtcClockMagic = 0;
  }

  initWatchdog();

  currentBootId = esp_random();
  if (currentBootId == 0)
    currentBootId = 1;

  queue.begin();
  bresser.initRainBaseline(queue.hasRainBaseline(), queue.savedRainRaw());
  mqtt.begin(&queue, currentBootId);

  initRadio();
  initWiFi();

  unsigned long now = millis();
  lastPublishMs = now;
  lastOtaCheckMs = now;
  lastReconcileMs = now;
  lastRadioRetryMs = now;
}

void loop()
{
  feedWatchdog();

  handleRadio();
  maintainWiFi();

  bool wifiReadyForOta = (WiFi.status() == WL_CONNECTED && !mqttPendingStart);
  if (!initialOtaDone && wifiReadyForOta && (millis() - wifiReadyAtMs >= 15000UL))
  {
    initialOtaDone = true;
    OtaUpdater::checkAndApply(bresser, queue, mqtt, currentBootId,
                              pauseRadioForOta, resumeRadioAfterOta, saveRtcClockForSwReset);
    lastOtaCheckMs = millis();
  }
  else if (initialOtaDone && wifiReadyForOta && (millis() - lastOtaCheckMs >= OTA_CHECK_INTERVAL_MS))
  {
    lastOtaCheckMs = millis();
    OtaUpdater::checkAndApply(bresser, queue, mqtt, currentBootId,
                              pauseRadioForOta, resumeRadioAfterOta, saveRtcClockForSwReset);
  }

  if (!bootStableValidated && WiFi.status() == WL_CONNECTED &&
      (millis() >= OTA_FALLBACK_VALIDATE_MS))
  {
    bootStableValidated = true;
    mqtt.markOtaValidOnce();
  }

  checkPublishWindow();
  mqtt.process();

  if (millis() - lastReconcileMs >= QUEUE_RECONCILE_INTERVAL_MS)
  {
    lastReconcileMs = millis();
    if (mqtt.isIdle() && queue.pendingCount() == 0)
    {
      queue.reconcileIfIdle();
    }
  }

  checkSupervisor();
  delay(2);
}

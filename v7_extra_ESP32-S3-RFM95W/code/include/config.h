#pragma once

#include <Arduino.h>
#include <stdio.h>
#include <time.h>
#include <esp_idf_version.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include "secrets.h"

// VERSIONE FIRMWARE (formato X.Y.Z, 0..99)
#define FIRMWARE_VERSION "1.0.0"

#ifndef EXPECTED_SENSOR_ID
#error "Definisci EXPECTED_SENSOR_ID in include/secrets.h (es. 0xFBBD, oppure 0x0000 per accettare tutti)"
#endif

// DEBUG (imposta 1 per diagnostica seriale, 0 per produzione)
#ifndef DEBUG
#define DEBUG 0
#endif

#if DEBUG
#define DBG_BEGIN(baud) Serial.begin(baud)
#define DBG_PRINT(...) Serial.print(__VA_ARGS__)
#define DBG_PRINTLN(...) Serial.println(__VA_ARGS__)
#define DBG_PRINTF(...) Serial.printf(__VA_ARGS__)
#else
#define DBG_BEGIN(baud) ((void)0)
#define DBG_PRINT(...) ((void)0)
#define DBG_PRINTLN(...) ((void)0)
#define DBG_PRINTF(...) ((void)0)
#endif

// PIN RFM95W (SX1276)
#define PIN_SCK 12
#define PIN_MISO 13
#define PIN_MOSI 11
#define PIN_CS 10
#define PIN_DIO0 9
#define PIN_DIO1 14
#define PIN_RST 8 

// INTERVALLI, TIMEOUT E SUPERVISORE
static const uint32_t PUBLISH_INTERVAL_SEC = 10UL * 60UL; // Finestre :00,:10,:20...
static const unsigned long PUBLISH_INTERVAL_MS = PUBLISH_INTERVAL_SEC * 1000UL;
static const unsigned long OTA_CHECK_INTERVAL_MS = 6UL * 60UL * 60UL * 1000UL;       // 6 ore
static const unsigned long OTA_FALLBACK_VALIDATE_MS = 5UL * 60UL * 1000UL;           // Conferma OTA dopo 5 min sani con WiFi
static const uint8_t OTA_MAX_MISMATCH_RETRIES = 2;                                   // Stop loop se .bin != version.txt
static const uint32_t FW_REPORT_INTERVAL_SEC = 24UL * 60UL * 60UL;                   // 24 ore
static const uint32_t LAST_TS_SAVE_INTERVAL_SEC = 60UL * 60UL;                       // Salva last_ts ogni 1h
static const unsigned long QUEUE_RECONCILE_INTERVAL_MS = 6UL * 60UL * 60UL * 1000UL; // Riconciliazione ogni 6h

static const unsigned long MQTT_ACK_TIMEOUT_MS = 20000UL;                               // Attesa PUBACK
static const unsigned long DRAIN_PACE_MS = 1000UL;                                      // 1 record/sec in recupero
static const unsigned long DRAIN_RETRY_MS = 3000UL;                                     // Pausa dopo errore/timeout
static const unsigned long NTP_RETRY_WAIT_MS = 10000UL;                                 // Attesa NTP per record pre-sync
static const unsigned long NTP_WAIT_GRACE_MS = 30000UL;                                 // Grazia NTP per fw_version
static const unsigned long WIFI_RETRY_MS = 30000UL;                                     // Retry WiFi non bloccante
static const unsigned long WIFI_HARD_RESET_MS = 30UL * 60UL * 1000UL;                   // Reset stack WiFi dopo 30 min
static const unsigned long SUPERVISOR_WIFI_DEAD_REBOOT_MS = 2UL * 60UL * 60UL * 1000UL; // Reboot se WiFi morto > 2h
static const uint8_t SUPERVISOR_MAX_MQTT_RESETS = 6;                                    // Reboot dopo 6 loop timeout PUBACK
static const unsigned long RADIO_SOFT_RESET_MS = 5UL * 60UL * 1000UL;                   // Soft reset RX dopo 5 min
static const uint8_t RADIO_HARD_RESET_AFTER = 3;                                        // Re-init RFM95W dopo 15 min
static const unsigned long RADIO_INIT_RETRY_MS = 60UL * 1000UL;                         // Retry init RFM95W guasto
static const uint32_t WDT_TIMEOUT_SEC = 60U;                                            // Hardware Watchdog 60s

// SANITY CHECK PIOGGIA & CODA
static const uint32_t MAX_RAIN_STEP_X10 = 500UL;    // Max 50.0 mm in un singolo salto tra pacchetti
static const uint32_t RECORD_MAGIC = 0x57583032UL;  // "WX02"
static const uint32_t SEGMENT_MAX_RECORDS = 500UL;  // ~22.5 KB per segmento
static const uint32_t MAX_SEGMENTS = 60UL;          // 30.000 record (~208 giorni a 10 min)
static const uint32_t MIN_FREE_FS_BYTES = 65536UL;  // 64 KB margine libero su LittleFS
static const uint32_t NVS_SAVE_EVERY_RECORDS = 5UL; // Riduce scritture NVS durante il drain
static const size_t RAM_FALLBACK_CAPACITY = 16;     // Buffer RAM di emergenza se LittleFS fallisce

// RECORD BINARIO (45 BYTE)
struct __attribute__((packed)) WeatherRecord
{
  uint32_t magic;
  int64_t timestamp;      // Unix UTC (0 se NTP non ancora agganciato)
  uint32_t bootId;        // ID sessione boot (ricostruzione timestamp pre-NTP)
  uint32_t uptimeSec;     // Secondi dal boot (esp_timer_get_time, nessun rollover)
  int16_t temp_x10;       // °C * 10
  uint16_t windSpeed_x10; // m/s * 10
  uint16_t windGust_x10;  // m/s * 10
  uint16_t windDir;       // 0..359°
  uint32_t rainDelta_x10; // mm * 10 (delta nell'intervallo)
  uint32_t rainTot_x10;   // mm * 10 (cumulativa sensore)
  uint32_t light_x1000;   // kLux * 1000
  uint16_t uv_x10;        // UV * 10
  uint8_t hum;            // %
  uint8_t lowBat;         // 0 / 1
  uint8_t crc8;
};

static const size_t RECORD_SIZE = sizeof(WeatherRecord);
static_assert(sizeof(WeatherRecord) == 45, "Dimensione WeatherRecord inattesa");

// UTILITY
static const int64_t MIN_VALID_UNIX_TS = 1700000000LL; // Nov 2023

inline bool isTimeValid(int64_t ts)
{
  return ts >= MIN_VALID_UNIX_TS;
}

inline bool isSystemTimeValid()
{
  return isTimeValid((int64_t)time(nullptr));
}

inline uint32_t getUptimeSec()
{
  return (uint32_t)(esp_timer_get_time() / 1000000ULL);
}

inline void initWatchdog()
{
#if ESP_IDF_VERSION_MAJOR >= 5
  esp_task_wdt_config_t wdtCfg = {
      .timeout_ms = WDT_TIMEOUT_SEC * 1000U,
      .idle_core_mask = 0,
      .trigger_panic = true};
  if (esp_task_wdt_reconfigure(&wdtCfg) == ESP_ERR_INVALID_STATE)
  {
    esp_task_wdt_init(&wdtCfg);
  }
  if (esp_task_wdt_status(nullptr) != ESP_OK)
  {
    esp_task_wdt_add(nullptr);
  }
#else
  esp_task_wdt_init(WDT_TIMEOUT_SEC, true);
  esp_task_wdt_add(nullptr);
#endif
}

inline void feedWatchdog()
{
  esp_task_wdt_reset();
}

inline bool parseFwVersionStrict(const char *str, uint32_t &outNum)
{
  if (!str || str[0] == '\0')
    return false;
  unsigned int maj = 0, min = 0, pat = 0;
  char extra = 0;
  if (sscanf(str, "%u.%u.%u%c", &maj, &min, &pat, &extra) != 3)
  {
    return false;
  }
  if (maj > 99U || min > 99U || pat > 99U)
  {
    return false;
  }
  outNum = (uint32_t)(maj * 10000UL + min * 100UL + pat);
  return true;
}

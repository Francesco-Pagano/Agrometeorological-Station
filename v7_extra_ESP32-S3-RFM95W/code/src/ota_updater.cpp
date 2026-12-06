#include "ota_updater.h"
#include <WiFi.h>
#include <HTTPClient.h>
#include <HTTPUpdate.h>
#include <WiFiClientSecure.h>
#include "config.h"

static bool fetchRemoteVersion(const char *url, String &outVersion)
{
  String u(url);
  bool isHttps = u.startsWith("https://");

  WiFiClient plainClient;
  WiFiClientSecure secureClient;
  if (isHttps)
  {
    secureClient.setInsecure();
    secureClient.setHandshakeTimeout(15);
  }
  WiFiClient &client = isHttps ? (WiFiClient &)secureClient : plainClient;

  HTTPClient http;
  http.useHTTP10(true);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setConnectTimeout(5000);
  http.setTimeout(5000);

  if (!http.begin(client, url))
  {
    DBG_PRINTLN("[OTA] Impossibile inizializzare richiesta version.txt.");
    return false;
  }

  feedWatchdog();
  int httpCode = http.GET();
  feedWatchdog();

  if (httpCode != HTTP_CODE_OK)
  {
    DBG_PRINTF("[OTA] Errore lettura version.txt (HTTP %d: %s)\n",
               httpCode, http.errorToString(httpCode).c_str());
    http.end();
    return false;
  }

  int contentLen = http.getSize();
  if (contentLen > 64)
  {
    DBG_PRINTF("[OTA] Risposta version.txt troppo grande (%d byte), ignorata.\n", contentLen);
    http.end();
    return false;
  }

  WiFiClient *stream = http.getStreamPtr();
  if (!stream)
  {
    DBG_PRINTLN("[OTA] Stream HTTP non disponibile.");
    http.end();
    return false;
  }

  char buf[65];
  size_t idx = 0;
  unsigned long readStart = millis();

  while ((http.connected() || stream->available()) && idx < 64 && (millis() - readStart < 3000UL))
  {
    while (stream->available() && idx < 64)
    {
      int c = stream->read();
      if (c >= 0)
        buf[idx++] = (char)c;
    }
    if (contentLen >= 0 && (int)idx >= contentLen)
      break;
    delay(10);
    feedWatchdog();
  }
  buf[idx] = '\0';

  if (idx == 64 && stream->available())
  {
    DBG_PRINTLN("[OTA] Risposta version.txt oltre 64 byte (possibile pagina HTML), ignorata.");
    http.end();
    return false;
  }

  http.end();
  outVersion = String(buf);
  outVersion.trim();
  return true;
}

static t_httpUpdate_return downloadFirmware(const char *url)
{
  String u(url);
  bool isHttps = u.startsWith("https://");

  WiFiClient plainClient;
  WiFiClientSecure secureClient;
  if (isHttps)
  {
    secureClient.setInsecure();
    secureClient.setHandshakeTimeout(15);
  }
  WiFiClient &client = isHttps ? (WiFiClient &)secureClient : plainClient;

  httpUpdate.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.onStart([]()
                     { feedWatchdog(); });
  httpUpdate.onProgress([](int cur, int total)
                        {
    feedWatchdog();
    (void)cur;
    (void)total; });
  httpUpdate.onEnd([]()
                   { feedWatchdog(); });
  httpUpdate.onError([](int err)
                     {
    feedWatchdog();
    (void)err; });

  feedWatchdog();
  return httpUpdate.update(client, url);
}

bool OtaUpdater::checkAndApply(
    BresserProcessor &bresser,
    StorageQueue &queue,
    MqttLink &mqtt,
    uint32_t bootId,
    void (*pauseRadioCb)(),
    void (*resumeRadioCb)(),
    void (*beforeRebootCb)())
{
  if (WiFi.status() != WL_CONNECTED)
    return false;

  DBG_PRINTF("\n[OTA] Controllo aggiornamenti su: %s\n", URL_VERSION);
  feedWatchdog();

  uint32_t localNum = 0;
  if (!parseFwVersionStrict(FIRMWARE_VERSION, localNum))
  {
    DBG_PRINTLN("[OTA] FIRMWARE_VERSION locale non in formato X.Y.Z!");
    return false;
  }

  String remoteStr;
  if (!fetchRemoteVersion(URL_VERSION, remoteStr))
  {
    return false;
  }

  uint32_t remoteNum = 0;
  if (!parseFwVersionStrict(remoteStr.c_str(), remoteNum))
  {
    DBG_PRINTF("[OTA] Risposta version.txt non valida (ignorata): %.32s\n", remoteStr.c_str());
    return false;
  }

  DBG_PRINTF("[OTA] Locale: %s (%lu) | Remota: %s (%lu)\n",
             FIRMWARE_VERSION, (unsigned long)localNum,
             remoteStr.c_str(), (unsigned long)remoteNum);

  if (remoteNum == localNum)
  {
    DBG_PRINTLN("[OTA] Firmware già allineato alla versione sul server.");
    return false;
  }

  if (queue.shouldBlockOta(localNum, remoteNum))
  {
    DBG_PRINTF("[OTA] Aggiornamento a %s bloccato dopo %u tentativi falliti (verifica firmware.bin / rollback).\n",
               remoteStr.c_str(), OTA_MAX_MISMATCH_RETRIES);
    return false;
  }

  DBG_PRINTF("[OTA] Cambio versione rilevato (%s -> %s)! Salvataggio dati e avvio download...\n",
             FIRMWARE_VERSION, remoteStr.c_str());

  mqtt.cancelInFlightAndPreserve();
  if (bresser.hasSamples())
  {
    WeatherRecord rec;
    if (bresser.buildAggregatedRecord(bootId, rec))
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
  queue.saveLastKnownTime((int64_t)time(nullptr), true);
  queue.recordOtaAttempt(localNum, remoteNum);

  if (pauseRadioCb)
    pauseRadioCb();
  mqtt.stop();

  t_httpUpdate_return ret = downloadFirmware(URL_FIRMWARE);
  if (ret == HTTP_UPDATE_OK)
  {
    DBG_PRINTLN("[OTA] Aggiornamento completato! Salvataggio orologio RTC e riavvio...");
    queue.saveLastKnownTime((int64_t)time(nullptr), true);
    if (beforeRebootCb)
      beforeRebootCb();
    delay(200);
    ESP.restart();
    return true;
  }

  if (ret == HTTP_UPDATE_FAILED)
  {
    DBG_PRINTF("[OTA] Download fallito (%d): %s\n",
               httpUpdate.getLastError(),
               httpUpdate.getLastErrorString().c_str());
  }
  else
  {
    DBG_PRINTLN("[OTA] Nessun aggiornamento applicato dal server.");
  }

  queue.revertOtaAttempt();
  mqtt.resume();
  if (resumeRadioCb)
    resumeRadioCb();
  return true;
}

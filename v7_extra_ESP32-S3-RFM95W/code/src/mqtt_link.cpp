#include "mqtt_link.h"
#include <esp_ota_ops.h>

void MqttLink::begin(StorageQueue *queue, uint32_t bootId)
{
  _queue = queue;
  _bootId = bootId;
  _prevBootLastTs = queue->lastKnownTime();
  _topic = "sensori/" + String(STATION_ID) + "/dati";
  _uri = "mqtt://" + String(MQTT_HOST) + ":" + String(MQTT_PORT);
  _clientId = "esp32-" + String(STATION_ID) + "-" + String((uint32_t)ESP.getEfuseMac(), HEX);
  _user = String(MQTT_USER);
  _pass = String(MQTT_PASS);
  _lastFwReportMs = millis();

  if (_queue->lastReportedFw() != FIRMWARE_VERSION)
  {
    _fwReportPending = true;
    DBG_PRINTF("[FW] Nuova versione rilevata (%s -> %s), invio programmato.\n",
               _queue->lastReportedFw().length() ? _queue->lastReportedFw().c_str() : "prima installazione",
               FIRMWARE_VERSION);
  }
}

void MqttLink::eventHandler(void *arg, esp_event_base_t base, int32_t eventId, void *eventData)
{
  (void)base;
  (void)eventId;
  MqttLink *self = static_cast<MqttLink *>(arg);
  if (self)
  {
    self->onEvent(static_cast<esp_mqtt_event_handle_t>(eventData));
  }
}

void MqttLink::onEvent(esp_mqtt_event_handle_t event)
{
  switch (event->event_id)
  {
  case MQTT_EVENT_CONNECTED:
    _connected = true;
    DBG_PRINTLN("[MQTT] Connesso al broker!");
    break;

  case MQTT_EVENT_DISCONNECTED:
    _connected = false;
    DBG_PRINTLN("[MQTT] Disconnesso dal broker.");
    break;

  case MQTT_EVENT_PUBLISHED:
    portENTER_CRITICAL(&_mux);
    _recentAckIds[_ackHead & 3] = event->msg_id;
    _ackHead++;
    portEXIT_CRITICAL(&_mux);
    break;

  default:
    break;
  }
}

bool MqttLink::consumeAck(int msgId)
{
  if (msgId <= 0)
    return false;
  bool found = false;
  portENTER_CRITICAL(&_mux);
  for (int i = 0; i < 4; i++)
  {
    if (_recentAckIds[i] == msgId)
    {
      _recentAckIds[i] = -1;
      found = true;
      break;
    }
  }
  portEXIT_CRITICAL(&_mux);
  return found;
}

void MqttLink::clearAcks()
{
  portENTER_CRITICAL(&_mux);
  for (int i = 0; i < 4; i++)
    _recentAckIds[i] = -1;
  portEXIT_CRITICAL(&_mux);
}

void MqttLink::scheduleDrainDelay(unsigned long delayMs)
{
  _drainDelayStart = millis();
  _drainDelayMs = delayMs;
  _drainWaiting = true;
}

bool MqttLink::isDrainReady()
{
  if (!_drainWaiting)
    return true;
  if (millis() - _drainDelayStart >= _drainDelayMs)
  {
    _drainWaiting = false;
    return true;
  }
  return false;
}

void MqttLink::start()
{
  if (_client != nullptr)
  {
    if (!_running)
      resume();
    return;
  }

  esp_mqtt_client_config_t cfg = {};
#if ESP_IDF_VERSION_MAJOR >= 5
  cfg.broker.address.uri = _uri.c_str();
  cfg.credentials.client_id = _clientId.c_str();
  if (_user.length() > 0)
    cfg.credentials.username = _user.c_str();
  if (_pass.length() > 0)
    cfg.credentials.authentication.password = _pass.c_str();
  cfg.session.keepalive = 30;
  cfg.network.reconnect_timeout_ms = 10000;
  cfg.network.timeout_ms = 15000;
#else
  cfg.uri = _uri.c_str();
  cfg.client_id = _clientId.c_str();
  if (_user.length() > 0)
    cfg.username = _user.c_str();
  if (_pass.length() > 0)
    cfg.password = _pass.c_str();
  cfg.keepalive = 30;
  cfg.reconnect_timeout_ms = 10000;
  cfg.network_timeout_ms = 15000;
#endif

  _client = esp_mqtt_client_init(&cfg);
  if (!_client)
  {
    DBG_PRINTLN("[MQTT] Errore init client!");
    return;
  }

  esp_mqtt_client_register_event(_client, MQTT_EVENT_ANY, MqttLink::eventHandler, this);
  if (esp_mqtt_client_start(_client) == ESP_OK)
  {
    _running = true;
    DBG_PRINTF("[MQTT] Avviato verso %s (clientId: %s)\n", _uri.c_str(), _clientId.c_str());
  }
  else
  {
    DBG_PRINTLN("[MQTT] Errore start client!");
  }
}

void MqttLink::stop()
{
  if (!_client || !_running)
    return;
  feedWatchdog();
  esp_mqtt_client_stop(_client);
  _running = false;
  _connected = false;
  clearAcks();
}

void MqttLink::resume()
{
  if (!_client)
  {
    start();
    return;
  }
  if (_running)
    return;
  feedWatchdog();
  clearAcks();
  if (esp_mqtt_client_start(_client) == ESP_OK)
  {
    _running = true;
  }
}

void MqttLink::hardReset()
{
  DBG_PRINTLN("[MQTT] Reset completo client (stop + destroy + start)...");
  cancelInFlightAndPreserve();
  _queue->flushNvsState();

  if (_client)
  {
    if (_running)
    {
      feedWatchdog();
      esp_mqtt_client_stop(_client);
      _running = false;
    }
    feedWatchdog();
    esp_mqtt_client_destroy(_client);
    _client = nullptr;
  }
  _connected = false;
  clearAcks();

  feedWatchdog();
  start();
}

void MqttLink::notifyWifiReconnected(unsigned long nowMs)
{
  _wifiConnectedMs = nowMs;
  if (!_client)
  {
    start();
  }
  else
  {
    hardReset();
  }
}

void MqttLink::cancelInFlightAndPreserve()
{
  if (_inFlightKind == INFLIGHT_NONE)
    return;
  if (_inFlightKind == INFLIGHT_LIVE)
  {
    if (!_queue->enqueue(_inFlightRecord))
    {
      DBG_PRINTLN("[MQTT] ERRORE CRITICO: impossibile salvare in coda il record live non confermato!");
    }
  }
  _inFlightKind = INFLIGHT_NONE;
  _inFlightFromRam = false;
  _inFlightMsgId = -1;
  _inFlightEstTs = 0;
}

void MqttLink::markOtaValidOnce()
{
  if (_otaValidated)
    return;
  _otaValidated = true;
  esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
  if (err == ESP_OK)
  {
    DBG_PRINTLN("[OTA] Nuova immagine validata (rollback annullato).");
  }
}

void MqttLink::checkFwReportSchedule()
{
  if (_fwReportPending)
    return;

  time_t now = time(nullptr);
  if (isTimeValid((int64_t)now))
  {
    int64_t lastTs = _queue->lastFwReportTs();
    if (lastTs == 0 || ((int64_t)now - lastTs) >= (int64_t)FW_REPORT_INTERVAL_SEC)
    {
      _fwReportPending = true;
      DBG_PRINTLN("[FW] Scadute 24h: programmato reminder versione firmware.");
    }
  }
  else if (millis() - _lastFwReportMs >= (FW_REPORT_INTERVAL_SEC * 1000UL))
  {
    _fwReportPending = true;
  }
}

bool MqttLink::startSendFwVersion()
{
  if (!_connected || !_client)
    return false;

  uint32_t fwNum = 0;
  if (!parseFwVersionStrict(FIRMWARE_VERSION, fwNum))
  {
    DBG_PRINTLN("[FW] FIRMWARE_VERSION non valida, invio saltato.");
    return false;
  }

  char payload[96];
  time_t now = time(nullptr);
  int len = 0;

  if (isTimeValid((int64_t)now))
  {
    len = snprintf(payload, sizeof(payload),
                   "{\"timestamp\":%lld,\"fw_version\":%lu}",
                   (long long)now, (unsigned long)fwNum);
  }
  else
  {
    len = snprintf(payload, sizeof(payload),
                   "{\"fw_version\":%lu}", (unsigned long)fwNum);
  }

  if (len <= 0 || len >= (int)sizeof(payload))
    return false;

  clearAcks();
  int msgId = esp_mqtt_client_publish(_client, _topic.c_str(), payload, len, 1, 0);
  if (msgId <= 0)
    return false;

  _inFlightKind = INFLIGHT_FW;
  _inFlightMsgId = msgId;
  _inFlightStartMs = millis();
  _inFlightEstTs = 0;

  DBG_PRINTF("[MQTT FW id=%d] Invio -> %s\n", msgId, payload);
  return true;
}

int MqttLink::buildWeatherJson(const WeatherRecord &rec, char *buf, size_t bufSize, int64_t &outEstTs) const
{
  outEstTs = 0;
  int64_t ts = rec.timestamp;
  int64_t now = (int64_t)time(nullptr);
  bool ntpNow = isTimeValid(now);

  if (!isTimeValid(ts))
  {
    if (rec.bootId == _bootId && ntpNow)
    {
      uint32_t curUp = getUptimeSec();
      if (curUp >= rec.uptimeSec)
      {
        ts = now - (int64_t)(curUp - rec.uptimeSec);
      }
    }
    else if (rec.bootId != _bootId && isTimeValid(_prevBootLastTs))
    {
      ts = _prevBootLastTs + (int64_t)rec.uptimeSec;
      if (_lastEstSentTs > 0 && ts <= _lastEstSentTs)
      {
        ts = _lastEstSentTs + 1;
      }
      if (ntpNow && ts > now)
      {
        ts = now;
      }
      outEstTs = ts;
    }
  }

  if (isTimeValid(ts))
  {
    return snprintf(
        buf, bufSize,
        "{\"timestamp\":%lld,\"temp\":%.1f,\"hum\":%.1f,"
        "\"wind_speed\":%.1f,\"wind_gust\":%.1f,\"wind_dir\":%u,"
        "\"rain_mm\":%.1f,\"rain_tot_mm\":%.1f,\"light\":%.3f,\"uv\":%.1f,\"low_bat\":%u}",
        (long long)ts,
        rec.temp_x10 / 10.0f,
        (float)rec.hum,
        rec.windSpeed_x10 / 10.0f,
        rec.windGust_x10 / 10.0f,
        rec.windDir,
        rec.rainDelta_x10 / 10.0f,
        rec.rainTot_x10 / 10.0f,
        rec.light_x1000 / 1000.0f,
        rec.uv_x10 / 10.0f,
        rec.lowBat);
  }

  return snprintf(
      buf, bufSize,
      "{\"temp\":%.1f,\"hum\":%.1f,"
      "\"wind_speed\":%.1f,\"wind_gust\":%.1f,\"wind_dir\":%u,"
      "\"rain_mm\":%.1f,\"rain_tot_mm\":%.1f,\"light\":%.3f,\"uv\":%.1f,\"low_bat\":%u}",
      rec.temp_x10 / 10.0f,
      (float)rec.hum,
      rec.windSpeed_x10 / 10.0f,
      rec.windGust_x10 / 10.0f,
      rec.windDir,
      rec.rainDelta_x10 / 10.0f,
      rec.rainTot_x10 / 10.0f,
      rec.light_x1000 / 1000.0f,
      rec.uv_x10 / 10.0f,
      rec.lowBat);
}

bool MqttLink::startSendWeather(const WeatherRecord &rec, bool fromQueue, bool fromRam)
{
  if (!_connected || !_client)
    return false;

  char payload[256];
  int64_t estTs = 0;
  int len = buildWeatherJson(rec, payload, sizeof(payload), estTs);
  if (len <= 0 || len >= (int)sizeof(payload))
  {
    DBG_PRINTLN("[MQTT] Errore costruzione JSON.");
    return false;
  }

  clearAcks();
  int msgId = esp_mqtt_client_publish(_client, _topic.c_str(), payload, len, 1, 0);
  if (msgId <= 0)
    return false;

  _inFlightKind = fromQueue ? INFLIGHT_QUEUE : INFLIGHT_LIVE;
  _inFlightFromRam = fromRam;
  _inFlightMsgId = msgId;
  _inFlightStartMs = millis();
  _inFlightEstTs = estTs;
  _inFlightRecord = rec;

  DBG_PRINTF("[MQTT %s id=%d] Invio -> %s\n", fromQueue ? "CODA" : "LIVE", msgId, payload);
  return true;
}

bool MqttLink::submitRecord(const WeatherRecord &rec)
{
  WeatherRecord sealed = rec;
  StorageQueue::sealRecord(sealed);

  if (_queue->pendingCount() == 0 && _connected && _inFlightKind == INFLIGHT_NONE && isTimeValid(sealed.timestamp))
  {
    if (startSendWeather(sealed, false, false))
    {
      return true;
    }
  }

  return _queue->enqueue(sealed);
}

void MqttLink::process()
{
  checkFwReportSchedule();

  int64_t now = (int64_t)time(nullptr);
  if (isTimeValid(now))
  {
    _queue->saveLastKnownTime(now, false);
  }

  bool conn = _connected;
  if (!conn && _wasConnectedLoop)
  {
    _queue->flushNvsState();
  }
  _wasConnectedLoop = conn;

  if (_inFlightKind != INFLIGHT_NONE)
  {
    if (consumeAck(_inFlightMsgId))
    {
      DBG_PRINTF("[MQTT] PUBACK confermato (id=%d)\n", _inFlightMsgId);
      InFlightKind completed = _inFlightKind;
      bool wasRam = _inFlightFromRam;
      int64_t estTs = _inFlightEstTs;
      WeatherRecord completedRec = _inFlightRecord;

      _inFlightKind = INFLIGHT_NONE;
      _inFlightFromRam = false;
      _inFlightMsgId = -1;
      _inFlightEstTs = 0;
      _consecutiveHardResets = 0;

      if (estTs > _lastEstSentTs)
      {
        _lastEstSentTs = estTs;
      }

      markOtaValidOnce();

      if (completed == INFLIGHT_QUEUE)
      {
        _queue->advanceIfMatches(wasRam, completedRec);
        scheduleDrainDelay(DRAIN_PACE_MS);
      }
      else if (completed == INFLIGHT_FW)
      {
        _fwReportPending = false;
        _lastFwReportMs = millis();
        _queue->saveFwReported(FIRMWARE_VERSION, now);
        DBG_PRINTF("[FW] Versione %s confermata dal server.\n", FIRMWARE_VERSION);
        scheduleDrainDelay(DRAIN_PACE_MS);
      }
      return;
    }

    bool timedOut = (millis() - _inFlightStartMs >= MQTT_ACK_TIMEOUT_MS);
    if (!conn || timedOut)
    {
      DBG_PRINTF("[MQTT] Invio NON confermato (%s), dato preservato.\n",
                 timedOut ? "timeout PUBACK" : "disconnesso");
      cancelInFlightAndPreserve();
      if (timedOut)
      {
        if (_consecutiveHardResets < 255)
          _consecutiveHardResets++;
        hardReset();
      }
      scheduleDrainDelay(DRAIN_RETRY_MS);
    }
    return;
  }

  if (_queue->ramPendingCount() > 0)
  {
    _queue->flushRamToFs();
  }

  if (!conn || !isDrainReady())
    return;

  bool ntpSynced = isTimeValid(now);

  if (_fwReportPending)
  {
    if (!ntpSynced && (millis() - _wifiConnectedMs < NTP_WAIT_GRACE_MS))
    {
      scheduleDrainDelay(1000UL);
      return;
    }
    if (!startSendFwVersion())
    {
      scheduleDrainDelay(DRAIN_RETRY_MS);
    }
    return;
  }

  if (_queue->pendingCount() > 0)
  {
    WeatherRecord rec;
    bool fromRam = false;

    if (!_queue->peek(rec, fromRam))
    {
      _readErrorStreak++;
      DBG_PRINTF("[QUEUE] Errore lettura coda (%u/3).\n", _readErrorStreak);
      if (_readErrorStreak >= 3)
      {
        _readErrorStreak = 0;
        _queue->handleReadFailure();
      }
      scheduleDrainDelay(5000UL);
      return;
    }
    _readErrorStreak = 0;

    if (!StorageQueue::isRecordValid(rec))
    {
      DBG_PRINTLN("[QUEUE] Record corrotto (CRC/magic), saltato.");
      _queue->skipCurrent(fromRam);
      return;
    }

    if (!isTimeValid(rec.timestamp) && rec.bootId == _bootId && !ntpSynced)
    {
      DBG_PRINTLN("[QUEUE] In attesa di NTP per ricostruire timestamp esatto dei record pre-sync...");
      scheduleDrainDelay(NTP_RETRY_WAIT_MS);
      return;
    }

    if (!isTimeValid(rec.timestamp) && rec.bootId != _bootId &&
        !isTimeValid(_prevBootLastTs) && !ntpSynced)
    {
      scheduleDrainDelay(NTP_RETRY_WAIT_MS);
      return;
    }

    if (!startSendWeather(rec, true, fromRam))
    {
      scheduleDrainDelay(DRAIN_RETRY_MS);
    }
  }
}

#pragma once

#include <Arduino.h>
#include <mqtt_client.h>
#include "config.h"
#include "storage_queue.h"

class MqttLink
{
public:
  void begin(StorageQueue *queue, uint32_t bootId);
  void start();
  void stop();
  void resume();
  void hardReset();
  void markOtaValidOnce();

  bool isConnected() const { return _connected; }
  bool isIdle() const { return _inFlightKind == INFLIGHT_NONE; }
  uint8_t consecutiveHardResets() const { return _consecutiveHardResets; }

  void notifyWifiReconnected(unsigned long nowMs);
  void cancelInFlightAndPreserve();

  bool submitRecord(const WeatherRecord &rec);
  void process();

private:
  enum InFlightKind
  {
    INFLIGHT_NONE = 0,
    INFLIGHT_LIVE,
    INFLIGHT_QUEUE,
    INFLIGHT_FW
  };

  static void eventHandler(void *arg, esp_event_base_t base, int32_t eventId, void *eventData);
  void onEvent(esp_mqtt_event_handle_t event);

  bool consumeAck(int msgId);
  void clearAcks();
  void scheduleDrainDelay(unsigned long delayMs);
  bool isDrainReady();

  void checkFwReportSchedule();
  bool startSendFwVersion();
  bool startSendWeather(const WeatherRecord &rec, bool fromQueue, bool fromRam);
  int buildWeatherJson(const WeatherRecord &rec, char *buf, size_t bufSize, int64_t &outEstTs) const;

  StorageQueue *_queue = nullptr;
  esp_mqtt_client_handle_t _client = nullptr;
  uint32_t _bootId = 0;
  int64_t _prevBootLastTs = 0;
  int64_t _lastEstSentTs = 0;

  String _topic;
  String _uri;
  String _clientId;
  String _user;
  String _pass;

  bool _running = false;
  volatile bool _connected = false;
  bool _wasConnectedLoop = false;
  bool _otaValidated = false;
  uint8_t _consecutiveHardResets = 0;

  portMUX_TYPE _mux = portMUX_INITIALIZER_UNLOCKED;
  volatile int _recentAckIds[4] = {-1, -1, -1, -1};
  volatile uint8_t _ackHead = 0;

  InFlightKind _inFlightKind = INFLIGHT_NONE;
  bool _inFlightFromRam = false;
  int _inFlightMsgId = -1;
  unsigned long _inFlightStartMs = 0;
  int64_t _inFlightEstTs = 0;
  WeatherRecord _inFlightRecord = {};

  bool _fwReportPending = false;
  unsigned long _lastFwReportMs = 0;
  unsigned long _wifiConnectedMs = 0;
  unsigned long _drainDelayStart = 0;
  unsigned long _drainDelayMs = 0;
  bool _drainWaiting = false;
  uint8_t _readErrorStreak = 0;
};

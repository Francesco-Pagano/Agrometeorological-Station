#pragma once

#include <Arduino.h>
#include "bresser.h"
#include "storage_queue.h"
#include "mqtt_link.h"

class OtaUpdater
{
public:
  static bool checkAndApply(
      BresserProcessor &bresser,
      StorageQueue &queue,
      MqttLink &mqtt,
      uint32_t bootId,
      void (*pauseRadioCb)(),
      void (*resumeRadioCb)(),
      void (*beforeRebootCb)() = nullptr);
};

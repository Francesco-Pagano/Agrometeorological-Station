#pragma once

#include <Arduino.h>
#include "config.h"

struct DecodedPacket
{
  int16_t temp_x10;
  uint8_t hum;
  uint16_t windSpeed_x10;
  uint16_t windGust_x10;
  uint16_t windDir;
  uint32_t rainRaw;
  uint32_t light_x1000;
  uint16_t uv_x10;
  uint8_t lowBat;
};

class BresserProcessor
{
public:
  void initRainBaseline(bool hasBaseline, uint32_t savedRainRaw);
  bool decode7in1(const uint8_t *raw, DecodedPacket &out) const;
  void accumulate(const DecodedPacket &pkt);

  bool hasSamples() const { return _sampleCount > 0; }
  uint32_t sampleCount() const { return _sampleCount; }
  uint32_t pendingRainDelta() const { return _rainDelta_x10; }
  uint32_t lastRainRaw() const { return _lastProcessedRainRaw; }
  bool hasRainBaseline() const { return _hasRainBaseline; }

  bool buildAggregatedRecord(uint32_t bootId, WeatherRecord &out) const;
  void resetAccumulator();

private:
  uint32_t _sampleCount = 0;
  int64_t _sumTemp_x10 = 0;
  uint32_t _sumHum = 0;
  uint64_t _sumWindSpeed_x10 = 0;
  uint16_t _maxWindGust_x10 = 0;
  double _sumWindSin = 0.0;
  double _sumWindCos = 0.0;
  uint16_t _lastWindDir = 0;
  uint64_t _sumLight_x1000 = 0;
  uint64_t _sumUv_x10 = 0;
  uint32_t _rainDelta_x10 = 0;
  uint8_t _anyLowBat = 0;

  bool _hasRainBaseline = false;
  uint32_t _lastProcessedRainRaw = 0;
  uint8_t _lowerRainStreak = 0;
  uint8_t _highRainStreak = 0;
  uint32_t _pendingHighRainRaw = 0;
};

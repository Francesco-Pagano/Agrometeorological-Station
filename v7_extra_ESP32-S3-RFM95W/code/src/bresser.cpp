#include "bresser.h"
#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static inline bool bcd2(uint8_t byteVal, uint8_t &out)
{
  uint8_t hi = byteVal >> 4;
  uint8_t lo = byteVal & 0x0F;
  if (hi > 9 || lo > 9)
    return false;
  out = (uint8_t)(hi * 10 + lo);
  return true;
}

static inline bool bcd3Hi(uint8_t b0, uint8_t b1, uint16_t &out)
{
  uint8_t d2 = b0 >> 4;
  uint8_t d1 = b0 & 0x0F;
  uint8_t d0 = b1 >> 4;
  if (d2 > 9 || d1 > 9 || d0 > 9)
    return false;
  out = (uint16_t)(d2 * 100U + d1 * 10U + d0);
  return true;
}

static inline bool bcd3Lo(uint8_t b0, uint8_t b1, uint16_t &out)
{
  uint8_t d2 = b0 & 0x0F;
  uint8_t d1 = b1 >> 4;
  uint8_t d0 = b1 & 0x0F;
  if (d2 > 9 || d1 > 9 || d0 > 9)
    return false;
  out = (uint16_t)(d2 * 100U + d1 * 10U + d0);
  return true;
}

static inline bool bcd6(uint8_t b0, uint8_t b1, uint8_t b2, uint32_t &out)
{
  uint8_t p0, p1, p2;
  if (!bcd2(b0, p0) || !bcd2(b1, p1) || !bcd2(b2, p2))
    return false;
  out = (uint32_t)p0 * 10000UL + (uint32_t)p1 * 100UL + (uint32_t)p2;
  return true;
}

static uint16_t lfsr_digest16(const uint8_t *message, unsigned bytes, uint16_t gen, uint16_t key)
{
  uint16_t sum = 0;
  for (unsigned k = 0; k < bytes; ++k)
  {
    uint8_t data = message[k];
    for (int i = 7; i >= 0; --i)
    {
      if ((data >> i) & 1)
        sum ^= key;
      key = (key & 1) ? ((key >> 1) ^ gen) : (key >> 1);
    }
  }
  return sum;
}

void BresserProcessor::initRainBaseline(bool hasBaseline, uint32_t savedRainRaw)
{
  _hasRainBaseline = hasBaseline;
  _lastProcessedRainRaw = savedRainRaw;
  _lowerRainStreak = 0;
  _highRainStreak = 0;
  _pendingHighRainRaw = 0;
}

bool BresserProcessor::decode7in1(const uint8_t *raw, DecodedPacket &out) const
{
  uint8_t msg[25];
  for (int i = 0; i < 25; i++)
  {
    msg[i] = raw[i] ^ 0xAA;
  }

  uint16_t digest = ((uint16_t)msg[0] << 8) | msg[1];
  uint16_t chk = lfsr_digest16(&msg[2], 23, 0x8810, 0xBA95);
  if ((chk ^ digest) != 0x6DF1)
  {
    DBG_PRINTLN("[RADIO] Scartato: checksum LFSR-16 non valido.");
    return false;
  }

  uint8_t sensorType = raw[6] >> 4;
  uint16_t sensorId = ((uint16_t)msg[2] << 8) | msg[3];

  if (sensorType != 1)
  {
    DBG_PRINTF("[RADIO] Ignorato tipo sensore %u (atteso 1) | ID: 0x%04X\n",
               sensorType, sensorId);
    return false;
  }

#if EXPECTED_SENSOR_ID != 0
  if (sensorId != (uint16_t)EXPECTED_SENSOR_ID)
  {
    DBG_PRINTF("[RADIO] Ignorato sensore estraneo ID: 0x%04X\n", sensorId);
    return false;
  }
#else
  (void)sensorId;
#endif

  uint16_t wdir = 0, wgust = 0, wavg = 0, tempRaw = 0, uvRaw = 0;
  uint32_t rainRaw = 0, lightRaw = 0;
  uint8_t humRaw = 0;

  if (!bcd3Hi(msg[4], msg[5], wdir) ||
      !bcd3Hi(msg[7], msg[8], wgust) ||
      !bcd3Lo(msg[8], msg[9], wavg) ||
      !bcd6(msg[10], msg[11], msg[12], rainRaw) ||
      !bcd3Hi(msg[14], msg[15], tempRaw) ||
      !bcd2(msg[16], humRaw) ||
      !bcd6(msg[17], msg[18], msg[19], lightRaw) ||
      !bcd3Hi(msg[20], msg[21], uvRaw))
  {
    DBG_PRINTLN("[RADIO] Scartato: errore codifica BCD.");
    return false;
  }

  int16_t temp_x10 = (tempRaw > 600) ? (int16_t)((int)tempRaw - 1000) : (int16_t)tempRaw;

  if (wdir > 360 || humRaw > 100 ||
      temp_x10 < -400 || temp_x10 > 600 ||
      wgust > 600 || wavg > 600 ||
      uvRaw > 200 || lightRaw > 250000UL)
  {
    DBG_PRINTLN("[RADIO] Scartato: valori fuori range fisico.");
    return false;
  }

  out.windDir = (wdir == 360) ? 0 : wdir;
  out.windGust_x10 = wgust;
  out.windSpeed_x10 = wavg;
  out.rainRaw = rainRaw;
  out.temp_x10 = temp_x10;
  out.hum = humRaw;
  out.light_x1000 = lightRaw;
  out.uv_x10 = uvRaw;
  out.lowBat = (((msg[15] & 0x0F) & 0x06) == 0x06) ? 1 : 0;
  return true;
}

void BresserProcessor::accumulate(const DecodedPacket &pkt)
{
  if (!_hasRainBaseline)
  {
    _hasRainBaseline = true;
    _lastProcessedRainRaw = pkt.rainRaw;
    _lowerRainStreak = 0;
    _highRainStreak = 0;
  }
  else if (pkt.rainRaw >= _lastProcessedRainRaw)
  {
    _lowerRainStreak = 0;
    uint32_t step = pkt.rainRaw - _lastProcessedRainRaw;

    if (step <= MAX_RAIN_STEP_X10)
    {
      _rainDelta_x10 += step;
      _lastProcessedRainRaw = pkt.rainRaw;
      _highRainStreak = 0;
    }
    else
    {
      if (_highRainStreak == 0 ||
          (pkt.rainRaw >= _pendingHighRainRaw && (pkt.rainRaw - _pendingHighRainRaw) <= MAX_RAIN_STEP_X10))
      {
        _highRainStreak++;
        _pendingHighRainRaw = pkt.rainRaw;
      }
      else
      {
        _highRainStreak = 1;
        _pendingHighRainRaw = pkt.rainRaw;
      }
      DBG_PRINTF("[RAIN] Salto anomalo +%.1f mm ignorato (%u/3)\n", step * 0.1f, _highRainStreak);
      if (_highRainStreak >= 3)
      {
        DBG_PRINTF("[RAIN] Baseline riallineata a %.1f mm senza picco falso.\n", pkt.rainRaw * 0.1f);
        _lastProcessedRainRaw = pkt.rainRaw;
        _highRainStreak = 0;
      }
    }
  }
  else
  {
    _highRainStreak = 0;
    _lowerRainStreak++;
    DBG_PRINTF("[RAIN] Contatore inferiore (%.1f < %.1f mm), conferma %u/2\n",
               pkt.rainRaw * 0.1f, _lastProcessedRainRaw * 0.1f, _lowerRainStreak);
    if (_lowerRainStreak >= 2)
    {
      DBG_PRINTLN("[RAIN] Reset contatore sensore confermato, baseline riallineata.");
      _lastProcessedRainRaw = pkt.rainRaw;
      _lowerRainStreak = 0;
    }
  }

  _sampleCount++;
  _sumTemp_x10 += pkt.temp_x10;
  _sumHum += pkt.hum;
  _sumWindSpeed_x10 += pkt.windSpeed_x10;
  if (pkt.windGust_x10 > _maxWindGust_x10)
  {
    _maxWindGust_x10 = pkt.windGust_x10;
  }

  double rad = (double)pkt.windDir * (M_PI / 180.0);
  double w = (pkt.windSpeed_x10 > 0) ? (double)pkt.windSpeed_x10 : 0.1;
  _sumWindSin += sin(rad) * w;
  _sumWindCos += cos(rad) * w;
  _lastWindDir = pkt.windDir;

  _sumLight_x1000 += pkt.light_x1000;
  _sumUv_x10 += pkt.uv_x10;
  _anyLowBat |= pkt.lowBat;
}

bool BresserProcessor::buildAggregatedRecord(uint32_t bootId, WeatherRecord &out) const
{
  if (_sampleCount == 0)
    return false;

  double n = (double)_sampleCount;

  long avgHumLong = lround((double)_sumHum / n);
  uint8_t avgHum = (uint8_t)((avgHumLong < 0) ? 0 : (avgHumLong > 100 ? 100 : avgHumLong));

  uint16_t avgWindDir = _lastWindDir;
  if (fabs(_sumWindSin) > 1e-6 || fabs(_sumWindCos) > 1e-6)
  {
    double deg = atan2(_sumWindSin, _sumWindCos) * (180.0 / M_PI);
    if (deg < 0.0)
      deg += 360.0;
    avgWindDir = (uint16_t)(lround(deg) % 360L);
  }

  out = {};
  time_t now = time(nullptr);
  out.timestamp = isTimeValid((int64_t)now) ? (int64_t)now : 0;
  out.bootId = bootId;
  out.uptimeSec = getUptimeSec();
  out.temp_x10 = (int16_t)llround((double)_sumTemp_x10 / n);
  out.windSpeed_x10 = (uint16_t)llround((double)_sumWindSpeed_x10 / n);
  out.windGust_x10 = _maxWindGust_x10;
  out.windDir = avgWindDir;
  out.rainDelta_x10 = _rainDelta_x10;
  out.rainTot_x10 = _lastProcessedRainRaw;
  out.light_x1000 = (uint32_t)llround((double)_sumLight_x1000 / n);
  out.uv_x10 = (uint16_t)llround((double)_sumUv_x10 / n);
  out.hum = avgHum;
  out.lowBat = _anyLowBat;
  return true;
}

void BresserProcessor::resetAccumulator()
{
  _sampleCount = 0;
  _sumTemp_x10 = 0;
  _sumHum = 0;
  _sumWindSpeed_x10 = 0;
  _maxWindGust_x10 = 0;
  _sumWindSin = 0.0;
  _sumWindCos = 0.0;
  _lastWindDir = 0;
  _sumLight_x1000 = 0;
  _sumUv_x10 = 0;
  _rainDelta_x10 = 0;
  _anyLowBat = 0;
}

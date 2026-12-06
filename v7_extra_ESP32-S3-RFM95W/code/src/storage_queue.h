#pragma once

#include <Arduino.h>
#include <Preferences.h>
#include "config.h"

class StorageQueue
{
public:
  void begin();

  static void sealRecord(WeatherRecord &rec);
  static bool isRecordValid(const WeatherRecord &rec);
  static bool sameRecordIdentity(const WeatherRecord &a, const WeatherRecord &b);

  bool enqueue(const WeatherRecord &rec);
  bool peek(WeatherRecord &out, bool &fromRam);
  bool advanceIfMatches(bool fromRam, const WeatherRecord &expected);
  void skipCurrent(bool fromRam);
  void handleReadFailure();
  void flushRamToFs();
  void flushNvsState();
  void reconcileIfIdle();

  uint32_t pendingCount() const { return _fsQueuedRecords + (uint32_t)_ramCount; }
  uint32_t fsPendingCount() const { return _fsQueuedRecords; }
  size_t ramPendingCount() const { return _ramCount; }

  // Persistenza NVS (pioggia, versione firmware, ultimo orario valido)
  bool hasRainBaseline() const { return _hasRainBaseline; }
  uint32_t savedRainRaw() const { return _lastSavedRainRaw; }
  void saveRainBaseline(uint32_t rainRaw);

  String lastReportedFw() const { return _lastReportedFw; }
  int64_t lastFwReportTs() const { return _lastFwReportTs; }
  void saveFwReported(const char *fwVer, int64_t unixTs);

  int64_t lastKnownTime() const { return _lastKnownTs; }
  void saveLastKnownTime(int64_t unixTs, bool force = false);

  bool shouldBlockOta(uint32_t localNum, uint32_t remoteNum) const;
  void recordOtaAttempt(uint32_t localNum, uint32_t remoteNum);
  void revertOtaAttempt();
  void clearOtaAttempt();

private:
  void advanceInternal(bool fromRam);
  void rebuildFromFs();
  bool enqueueToFs(const WeatherRecord &rec);
  void deleteHeadAndAdvance();
  void dropOldestSegmentForSpace();
  void resetEmptyFsState();
  void saveHeadNvs(uint32_t seg, uint32_t offset);
  uint32_t findLowestSegment() const;
  uint32_t getSegmentValidBytes(uint32_t segId) const;
  static void segmentPath(uint32_t segId, char *out, size_t outSize);
  static bool parseSegmentId(const char *name, uint32_t &outId);
  static uint8_t calcCrc8(const uint8_t *data, size_t len);

  Preferences _prefs;
  bool _fsReady = false;

  uint32_t _headSeg = 0;
  uint32_t _headOffset = 0;
  uint32_t _headValidBytes = 0;
  uint32_t _tailSeg = 0;
  uint32_t _tailRecords = 0;
  bool _tailMisaligned = false;
  uint32_t _segmentCount = 0;
  uint32_t _fsQueuedRecords = 0;
  uint32_t _unsavedNvsAdv = 0;

  // Buffer RAM circolare di emergenza se LittleFS fallisce
  WeatherRecord _ramBuf[RAM_FALLBACK_CAPACITY];
  size_t _ramHead = 0;
  size_t _ramCount = 0;

  // Stato NVS persistito
  bool _hasRainBaseline = false;
  uint32_t _lastSavedRainRaw = 0;
  String _lastReportedFw = "";
  int64_t _lastFwReportTs = 0;
  int64_t _lastKnownTs = 0;

  uint32_t _otaFromVer = 0;
  uint32_t _otaTargetVer = 0;
  uint8_t _otaFailCount = 0;
};

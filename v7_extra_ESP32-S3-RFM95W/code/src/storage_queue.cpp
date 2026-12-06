#include "storage_queue.h"
#include <LittleFS.h>
#include <string.h>

uint8_t StorageQueue::calcCrc8(const uint8_t *data, size_t len)
{
  uint8_t crc = 0x00;
  for (size_t i = 0; i < len; i++)
  {
    crc ^= data[i];
    for (uint8_t b = 0; b < 8; b++)
    {
      crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x07) : (uint8_t)(crc << 1);
    }
  }
  return crc;
}

void StorageQueue::sealRecord(WeatherRecord &rec)
{
  rec.magic = RECORD_MAGIC;
  rec.crc8 = calcCrc8((const uint8_t *)&rec, RECORD_SIZE - 1);
}

bool StorageQueue::isRecordValid(const WeatherRecord &rec)
{
  if (rec.magic != RECORD_MAGIC)
    return false;
  return rec.crc8 == calcCrc8((const uint8_t *)&rec, RECORD_SIZE - 1);
}

bool StorageQueue::sameRecordIdentity(const WeatherRecord &a, const WeatherRecord &b)
{
  return (a.timestamp == b.timestamp) &&
         (a.bootId == b.bootId) &&
         (a.uptimeSec == b.uptimeSec) &&
         (a.crc8 == b.crc8);
}

void StorageQueue::segmentPath(uint32_t segId, char *out, size_t outSize)
{
  snprintf(out, outSize, "/q_%08lu.bin", (unsigned long)segId);
}

bool StorageQueue::parseSegmentId(const char *name, uint32_t &outId)
{
  if (!name)
    return false;
  const char *base = (name[0] == '/') ? (name + 1) : name;
  if (strlen(base) != 14)
    return false;
  if (strncmp(base, "q_", 2) != 0)
    return false;
  if (strcmp(base + 10, ".bin") != 0)
    return false;

  uint32_t val = 0;
  for (int i = 2; i < 10; i++)
  {
    if (base[i] < '0' || base[i] > '9')
      return false;
    val = val * 10UL + (uint32_t)(base[i] - '0');
  }
  if (val == 0)
    return false;
  outId = val;
  return true;
}

uint32_t StorageQueue::getSegmentValidBytes(uint32_t segId) const
{
  char path[24];
  segmentPath(segId, path, sizeof(path));
  File f = LittleFS.open(path, "r");
  if (!f)
    return 0;
  uint32_t sz = (uint32_t)f.size();
  f.close();
  return (sz / RECORD_SIZE) * RECORD_SIZE;
}

uint32_t StorageQueue::findLowestSegment() const
{
  uint32_t minSeg = 0;
  File root = LittleFS.open("/");
  if (!root || !root.isDirectory())
  {
    if (root)
      root.close();
    return 0;
  }

  File entry = root.openNextFile();
  while (entry)
  {
    if (!entry.isDirectory())
    {
      uint32_t id = 0;
      if (parseSegmentId(entry.name(), id))
      {
        if (minSeg == 0 || id < minSeg)
          minSeg = id;
      }
    }
    entry.close();
    entry = root.openNextFile();
  }
  root.close();
  return minSeg;
}

void StorageQueue::saveHeadNvs(uint32_t seg, uint32_t offset)
{
  _prefs.putUInt("q_head", seg);
  _prefs.putUInt("q_off", offset);
  _unsavedNvsAdv = 0;
}

void StorageQueue::flushNvsState()
{
  if (_unsavedNvsAdv > 0)
  {
    saveHeadNvs(_headSeg, _headOffset);
  }
}

void StorageQueue::saveRainBaseline(uint32_t rainRaw)
{
  if (!_hasRainBaseline || _lastSavedRainRaw != rainRaw)
  {
    _lastSavedRainRaw = rainRaw;
    _hasRainBaseline = true;
    _prefs.putBool("has_rain", true);
    _prefs.putUInt("last_rain", rainRaw);
  }
}

void StorageQueue::saveFwReported(const char *fwVer, int64_t unixTs)
{
  if (_lastReportedFw != fwVer)
  {
    _lastReportedFw = fwVer;
    _prefs.putString("last_fw", fwVer);
  }
  if (isTimeValid(unixTs))
  {
    _lastFwReportTs = unixTs;
    _prefs.putLong64("last_fw_ts", unixTs);
  }
}

void StorageQueue::saveLastKnownTime(int64_t unixTs, bool force)
{
  if (!isTimeValid(unixTs))
    return;
  if (force || _lastKnownTs == 0 || (unixTs - _lastKnownTs) >= (int64_t)LAST_TS_SAVE_INTERVAL_SEC)
  {
    _lastKnownTs = unixTs;
    _prefs.putLong64("last_ts", unixTs);
  }
}

bool StorageQueue::shouldBlockOta(uint32_t localNum, uint32_t remoteNum) const
{
  return (_otaTargetVer == remoteNum) &&
         (_otaFromVer == localNum) &&
         (_otaFailCount >= OTA_MAX_MISMATCH_RETRIES);
}

void StorageQueue::recordOtaAttempt(uint32_t localNum, uint32_t remoteNum)
{
  if (_otaTargetVer == remoteNum && _otaFromVer == localNum)
  {
    if (_otaFailCount < 255)
      _otaFailCount++;
  }
  else
  {
    _otaFromVer = localNum;
    _otaTargetVer = remoteNum;
    _otaFailCount = 1;
  }
  _prefs.putUInt("ota_from", _otaFromVer);
  _prefs.putUInt("ota_tgt", _otaTargetVer);
  _prefs.putUChar("ota_cnt", _otaFailCount);
}

void StorageQueue::revertOtaAttempt()
{
  if (_otaFailCount > 0)
  {
    _otaFailCount--;
    _prefs.putUChar("ota_cnt", _otaFailCount);
  }
}

void StorageQueue::clearOtaAttempt()
{
  if (_otaTargetVer == 0 && _otaFailCount == 0)
    return;
  _otaFromVer = 0;
  _otaTargetVer = 0;
  _otaFailCount = 0;
  _prefs.putUInt("ota_from", 0);
  _prefs.putUInt("ota_tgt", 0);
  _prefs.putUChar("ota_cnt", 0);
}

void StorageQueue::resetEmptyFsState()
{
  _headSeg = 0;
  _headOffset = 0;
  _headValidBytes = 0;
  _tailSeg = 0;
  _tailRecords = 0;
  _tailMisaligned = false;
  _segmentCount = 0;
  _fsQueuedRecords = 0;
  saveHeadNvs(0, 0);
}

void StorageQueue::rebuildFromFs()
{
  if (!_fsReady)
    return;

  uint32_t savedHeadSeg = _prefs.getUInt("q_head", 0);
  uint32_t savedHeadOff = _prefs.getUInt("q_off", 0);

  uint32_t badSegs[32];
  size_t badCount = 0;
  uint32_t minSeg = 0;
  uint32_t maxSeg = 0;
  uint32_t headSize = 0;
  uint32_t tailSize = 0;
  uint32_t countSegs = 0;
  uint32_t totalRawRecs = 0;

  File root = LittleFS.open("/");
  if (root && root.isDirectory())
  {
    File entry = root.openNextFile();
    while (entry)
    {
      feedWatchdog();
      if (!entry.isDirectory())
      {
        uint32_t id = 0;
        if (parseSegmentId(entry.name(), id))
        {
          uint32_t sz = (uint32_t)entry.size();
          if (sz < RECORD_SIZE)
          {
            if (badCount < 32)
              badSegs[badCount++] = id;
          }
          else
          {
            countSegs++;
            totalRawRecs += (sz / RECORD_SIZE);
            if (minSeg == 0 || id < minSeg)
            {
              minSeg = id;
              headSize = sz;
            }
            if (id > maxSeg)
            {
              maxSeg = id;
              tailSize = sz;
            }
          }
        }
      }
      entry.close();
      entry = root.openNextFile();
    }
    root.close();
  }

  for (size_t i = 0; i < badCount; i++)
  {
    char p[24];
    segmentPath(badSegs[i], p, sizeof(p));
    LittleFS.remove(p);
  }

  if (countSegs == 0)
  {
    resetEmptyFsState();
    return;
  }

  _headSeg = minSeg;
  _tailSeg = maxSeg;
  _segmentCount = countSegs;
  _headValidBytes = (headSize / RECORD_SIZE) * RECORD_SIZE;
  _tailRecords = tailSize / RECORD_SIZE;
  _tailMisaligned = ((tailSize % RECORD_SIZE) != 0);

  if (savedHeadSeg == _headSeg)
  {
    _headOffset = (savedHeadOff / RECORD_SIZE) * RECORD_SIZE;
  }
  else
  {
    _headOffset = 0;
    saveHeadNvs(_headSeg, 0);
  }

  uint32_t alreadyRead = (_headOffset <= _headValidBytes)
                             ? (_headOffset / RECORD_SIZE)
                             : (_headValidBytes / RECORD_SIZE);
  _fsQueuedRecords = (totalRawRecs > alreadyRead) ? (totalRawRecs - alreadyRead) : 0;

  while (_headSeg != 0 && _headOffset >= _headValidBytes)
  {
    deleteHeadAndAdvance();
  }
}

void StorageQueue::reconcileIfIdle()
{
  if (!_fsReady || _ramCount > 0 || _fsQueuedRecords > 0)
    return;
  if (findLowestSegment() != 0)
  {
    DBG_PRINTLN("[QUEUE] Riconciliazione: trovati segmenti residui, ricostruisco stato.");
    rebuildFromFs();
  }
}

void StorageQueue::begin()
{
  _prefs.begin("meteo", false);
  _hasRainBaseline = _prefs.getBool("has_rain", false);
  _lastSavedRainRaw = _prefs.getUInt("last_rain", 0);
  _lastReportedFw = _prefs.getString("last_fw", "");
  _lastFwReportTs = _prefs.getLong64("last_fw_ts", 0);
  _lastKnownTs = _prefs.getLong64("last_ts", 0);
  _otaFromVer = _prefs.getUInt("ota_from", 0);
  _otaTargetVer = _prefs.getUInt("ota_tgt", 0);
  _otaFailCount = _prefs.getUChar("ota_cnt", 0);

  uint32_t curVer = 0;
  if (parseFwVersionStrict(FIRMWARE_VERSION, curVer) &&
      _otaTargetVer != 0 && curVer == _otaTargetVer)
  {
    clearOtaAttempt();
  }

  if (!LittleFS.begin(true))
  {
    DBG_PRINTLN("[QUEUE] ERRORE CRITICO: impossibile montare LittleFS, attivo solo buffer RAM.");
    _fsReady = false;
    return;
  }
  _fsReady = true;

  if (LittleFS.exists("/queue.bin"))
    LittleFS.remove("/queue.bin");
  if (LittleFS.exists("/queue.tmp"))
    LittleFS.remove("/queue.tmp");

  rebuildFromFs();

  DBG_PRINTF("[QUEUE] Pronta | Segmenti: %lu | Record Flash: %lu | Rain baseline: %s (%.1f mm)\n",
             (unsigned long)_segmentCount,
             (unsigned long)_fsQueuedRecords,
             _hasRainBaseline ? "SI" : "NO",
             _lastSavedRainRaw * 0.1f);
}

void StorageQueue::deleteHeadAndAdvance()
{
  if (_headSeg == 0)
    return;

  uint32_t oldHead = _headSeg;
  char path[24];
  segmentPath(oldHead, path, sizeof(path));
  LittleFS.remove(path);

  if (_segmentCount > 0)
    _segmentCount--;

  uint32_t nextSeg = findLowestSegment();
  if (nextSeg == 0)
  {
    resetEmptyFsState();
    DBG_PRINTLN("[QUEUE] Coda Flash svuotata.");
  }
  else
  {
    _headSeg = nextSeg;
    _headOffset = 0;
    _headValidBytes = getSegmentValidBytes(_headSeg);
    saveHeadNvs(_headSeg, 0);
    DBG_PRINTF("[QUEUE] Segmento %lu rimosso, passo al %lu (residui Flash: %lu)\n",
               (unsigned long)oldHead, (unsigned long)_headSeg, (unsigned long)_fsQueuedRecords);
  }
}

void StorageQueue::dropOldestSegmentForSpace()
{
  if (_headSeg == 0)
    return;

  uint32_t droppedRecs = (_headValidBytes > _headOffset)
                             ? ((_headValidBytes - _headOffset) / RECORD_SIZE)
                             : 0;
  _fsQueuedRecords = (_fsQueuedRecords > droppedRecs) ? (_fsQueuedRecords - droppedRecs) : 0;

  DBG_PRINTF("[QUEUE] Limite spazio: scartato segmento più vecchio %lu (%lu record)\n",
             (unsigned long)_headSeg, (unsigned long)droppedRecs);
  deleteHeadAndAdvance();
}

bool StorageQueue::enqueueToFs(const WeatherRecord &rec)
{
  if (!_fsReady)
    return false;

  bool needNewSegment = (_tailSeg == 0) || (_tailRecords >= SEGMENT_MAX_RECORDS) || _tailMisaligned;

  if (needNewSegment)
  {
    while (_segmentCount >= MAX_SEGMENTS)
    {
      if (_headSeg == 0)
        break;
      dropOldestSegmentForSpace();
    }
    while (_headSeg != 0)
    {
      size_t total = LittleFS.totalBytes();
      size_t used = LittleFS.usedBytes();
      size_t freeB = (total > used) ? (total - used) : 0;
      if (freeB >= MIN_FREE_FS_BYTES)
        break;
      dropOldestSegmentForSpace();
    }

    uint32_t newSeg = (_tailSeg == 0) ? 1UL : (_tailSeg + 1UL);
    char path[24];
    segmentPath(newSeg, path, sizeof(path));

    File f = LittleFS.open(path, "w");
    if (!f)
    {
      DBG_PRINTLN("[QUEUE] Errore creazione segmento Flash.");
      return false;
    }

    size_t written = f.write((const uint8_t *)&rec, RECORD_SIZE);
    f.flush();
    f.close();

    if (written != RECORD_SIZE)
    {
      LittleFS.remove(path);
      DBG_PRINTLN("[QUEUE] Scrittura incompleta nuovo segmento.");
      return false;
    }

    _tailSeg = newSeg;
    _tailRecords = 1;
    _tailMisaligned = false;
    _segmentCount++;
    _fsQueuedRecords++;

    if (_headSeg == 0)
    {
      _headSeg = newSeg;
      _headOffset = 0;
      _headValidBytes = RECORD_SIZE;
      saveHeadNvs(_headSeg, 0);
    }

    DBG_PRINTF("[QUEUE] Nuovo segmento %lu | Totale in coda: %lu\n",
               (unsigned long)newSeg, (unsigned long)pendingCount());
    return true;
  }

  while (_headSeg != 0 && _headSeg != _tailSeg)
  {
    size_t total = LittleFS.totalBytes();
    size_t used = LittleFS.usedBytes();
    size_t freeB = (total > used) ? (total - used) : 0;
    if (freeB >= MIN_FREE_FS_BYTES)
      break;
    dropOldestSegmentForSpace();
  }

  char path[24];
  segmentPath(_tailSeg, path, sizeof(path));
  File f = LittleFS.open(path, "a");
  if (!f)
  {
    DBG_PRINTLN("[QUEUE] Errore apertura segmento in append.");
    _tailMisaligned = true;
    return false;
  }

  size_t written = f.write((const uint8_t *)&rec, RECORD_SIZE);
  f.flush();
  f.close();

  if (written != RECORD_SIZE)
  {
    DBG_PRINTLN("[QUEUE] Scrittura parziale in append.");
    _tailMisaligned = true;
    return false;
  }

  _tailRecords++;
  _fsQueuedRecords++;
  if (_headSeg == _tailSeg)
  {
    _headValidBytes += RECORD_SIZE;
  }

  DBG_PRINTF("[QUEUE] Salvato in seg %lu (totale in coda: %lu)\n",
             (unsigned long)_tailSeg, (unsigned long)pendingCount());
  return true;
}

void StorageQueue::flushRamToFs()
{
  if (!_fsReady || _ramCount == 0)
    return;

  while (_ramCount > 0)
  {
    if (!enqueueToFs(_ramBuf[_ramHead]))
    {
      break;
    }
    _ramHead = (_ramHead + 1) % RAM_FALLBACK_CAPACITY;
    _ramCount--;
  }
}

bool StorageQueue::enqueue(const WeatherRecord &rec)
{
  if (_ramCount == 0 && enqueueToFs(rec))
  {
    return true;
  }

  if (_ramCount < RAM_FALLBACK_CAPACITY)
  {
    size_t idx = (_ramHead + _ramCount) % RAM_FALLBACK_CAPACITY;
    _ramBuf[idx] = rec;
    _ramCount++;
    DBG_PRINTF("[QUEUE] Accodato in buffer RAM (%u/%u)\n",
               (unsigned)_ramCount, (unsigned)RAM_FALLBACK_CAPACITY);
    return true;
  }

  flushRamToFs();
  if (_ramCount < RAM_FALLBACK_CAPACITY)
  {
    size_t idx = (_ramHead + _ramCount) % RAM_FALLBACK_CAPACITY;
    _ramBuf[idx] = rec;
    _ramCount++;
    return true;
  }

  DBG_PRINTLN("[QUEUE] ERRORE: sia LittleFS che buffer RAM pieni!");
  return false;
}

bool StorageQueue::peek(WeatherRecord &out, bool &fromRam)
{
  if (_fsQueuedRecords > 0 && _headSeg == 0)
  {
    DBG_PRINTLN("[QUEUE] Desincronizzazione headSeg=0 rilevata, ricostruzione...");
    rebuildFromFs();
  }

  if (_fsReady && _headSeg != 0)
  {
    while (_headSeg != 0 && _headOffset >= _headValidBytes)
    {
      deleteHeadAndAdvance();
    }
    if (_headSeg != 0)
    {
      char path[24];
      segmentPath(_headSeg, path, sizeof(path));
      File f = LittleFS.open(path, "r");
      if (!f)
        return false;

      if (!f.seek(_headOffset))
      {
        f.close();
        return false;
      }

      size_t nRead = f.read((uint8_t *)&out, RECORD_SIZE);
      f.close();
      if (nRead == RECORD_SIZE)
      {
        fromRam = false;
        return true;
      }
      return false;
    }
  }

  if (_ramCount > 0)
  {
    out = _ramBuf[_ramHead];
    fromRam = true;
    return true;
  }

  return false;
}

void StorageQueue::advanceInternal(bool fromRam)
{
  if (fromRam)
  {
    if (_ramCount > 0)
    {
      _ramHead = (_ramHead + 1) % RAM_FALLBACK_CAPACITY;
      _ramCount--;
    }
    return;
  }

  if (_headSeg == 0)
    return;

  _headOffset += RECORD_SIZE;
  if (_fsQueuedRecords > 0)
    _fsQueuedRecords--;
  _unsavedNvsAdv++;

  if (_headOffset >= _headValidBytes)
  {
    deleteHeadAndAdvance();
  }
  else if (_unsavedNvsAdv >= NVS_SAVE_EVERY_RECORDS)
  {
    saveHeadNvs(_headSeg, _headOffset);
  }
}

bool StorageQueue::advanceIfMatches(bool fromRam, const WeatherRecord &expected)
{
  WeatherRecord currentHead;
  bool headIsRam = false;
  if (!peek(currentHead, headIsRam))
  {
    return false;
  }
  if (headIsRam != fromRam || !sameRecordIdentity(currentHead, expected))
  {
    DBG_PRINTLN("[QUEUE] Testa coda modificata durante in-flight: advance saltato (nessun dato perso).");
    return false;
  }
  advanceInternal(fromRam);
  return true;
}

void StorageQueue::skipCurrent(bool fromRam)
{
  advanceInternal(fromRam);
}

void StorageQueue::handleReadFailure()
{
  if (_headSeg == 0)
  {
    rebuildFromFs();
    return;
  }

  char path[24];
  segmentPath(_headSeg, path, sizeof(path));
  File f = LittleFS.open(path, "r");
  if (f)
  {
    uint32_t validBytes = ((uint32_t)f.size() / RECORD_SIZE) * RECORD_SIZE;
    f.close();
    _headValidBytes = validBytes;

    if (_headOffset + RECORD_SIZE <= validBytes)
    {
      DBG_PRINTF("[QUEUE] Salto singolo record illeggibile in seg %lu (offset %lu)\n",
                 (unsigned long)_headSeg, (unsigned long)_headOffset);
      advanceInternal(false);
      flushNvsState();
      return;
    }

    DBG_PRINTF("[QUEUE] Segmento %lu terminato anticipatamente, avanzo al successivo.\n",
               (unsigned long)_headSeg);
    deleteHeadAndAdvance();
    return;
  }

  DBG_PRINTF("[QUEUE] File segmento %lu non apribile: rimozione e ricostruzione.\n",
             (unsigned long)_headSeg);
  LittleFS.remove(path);
  saveHeadNvs(0, 0);
  rebuildFromFs();
}

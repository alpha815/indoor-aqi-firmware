#include "PointCache.h"

#include <dirent.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

namespace
{
  constexpr uint32_t CURSOR_MAGIC = 0x52554350; // "PCUR"
  constexpr char SEG_EXT[] = ".seg";

  uint8_t crc8(const uint8_t *d, size_t n)
  {
    uint8_t crc = 0xFF;
    while (n--)
    {
      crc ^= *d++;
      for (int b = 0; b < 8; b++)
        crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x31) : (uint8_t)(crc << 1);
    }
    return crc;
  }

  // "<digits>.seg" → seq. 0 = not a segment file.
  uint32_t parseSegName(const char *name)
  {
    char *end = nullptr;
    unsigned long seq = strtoul(name, &end, 10);
    if (end == name || strcmp(end, SEG_EXT) != 0)
      return 0;
    return (uint32_t)seq;
  }

  struct CursorFile
  {
    uint32_t magic;
    uint32_t seq;
    uint32_t off;
    uint32_t crc;
  };
}

// ---------------- helpers ----------------

void PointCache::segPath(uint32_t seq, char *out, size_t cap) const
{
  snprintf(out, cap, "%s/%08lu%s", _dir, (unsigned long)seq, SEG_EXT);
}

uint32_t PointCache::fileSize(uint32_t seq) const
{
  char path[96];
  segPath(seq, path, sizeof(path));
  struct stat st;
  return stat(path, &st) == 0 ? (uint32_t)st.st_size : 0;
}

uint32_t PointCache::walk(Pos from, uint32_t upTo, uint32_t maxRecs, uint8_t *buf, size_t cap, uint16_t *lens,
                          uint32_t *bytes, Pos *end, bool *corrupt) const
{
  Pos p = from;
  uint32_t n = 0;
  size_t used = 0;
  *bytes = 0;
  *corrupt = false;

  while (p.seq <= upTo && n < maxRecs)
  {
    char path[96];
    segPath(p.seq, path, sizeof(path));
    FILE *f = fopen(path, "rb");
    if (!f)
    {
      if (p.seq == upTo)
        break;
      p = {p.seq + 1, 0}; // missing segment: skip
      continue;
    }
    if (p.off)
      fseek(f, (long)p.off, SEEK_SET);

    bool segEnd = false;
    bool full = false;
    while (n < maxRecs)
    {
      uint8_t hdr[2];
      size_t r = fread(hdr, 1, 2, f);
      if (r == 0)
      {
        segEnd = true; // clean end of segment
        break;
      }
      if (r < 2 || hdr[0] == 0)
      {
        *corrupt = true;
        segEnd = true;
        break;
      }
      uint8_t tmp[kMaxRecord];
      uint8_t *dst = tmp;
      if (buf)
      {
        if (used + hdr[0] > cap)
        {
          full = true;
          break;
        }
        dst = buf + used;
      }
      if (fread(dst, 1, hdr[0], f) != hdr[0] || crc8(dst, hdr[0]) != hdr[1])
      {
        *corrupt = true;
        segEnd = true;
        break;
      }
      if (buf)
      {
        lens[n] = hdr[0];
        used += hdr[0];
      }
      n++;
      *bytes += 2u + hdr[0];
      p.off += 2u + hdr[0];
    }
    fclose(f);

    if (full || !segEnd)
      break;
    if (p.seq == upTo)
      break; // tail: stay here, it may grow
    p = {p.seq + 1, 0};
  }

  *end = p;
  return n;
}

void PointCache::deleteSegments(uint32_t fromSeq, uint32_t toSeq)
{
  char path[96];
  for (uint32_t s = fromSeq; s < toSeq; s++)
  {
    segPath(s, path, sizeof(path));
    remove(path);
  }
}

void PointCache::saveCursor()
{
  char path[96];
  snprintf(path, sizeof(path), "%s/cursor", _dir);
  CursorFile c = {CURSOR_MAGIC, _head.seq, _head.off, 0};
  c.crc = crc8((const uint8_t *)&c, offsetof(CursorFile, crc));
  FILE *f = fopen(path, "wb");
  if (!f)
    return;
  fwrite(&c, sizeof(c), 1, f);
  fclose(f);
}

bool PointCache::loadCursor(Pos &p) const
{
  char path[96];
  snprintf(path, sizeof(path), "%s/cursor", _dir);
  FILE *f = fopen(path, "rb");
  if (!f)
    return false;
  CursorFile c;
  bool ok = fread(&c, sizeof(c), 1, f) == 1 && c.magic == CURSOR_MAGIC &&
            c.crc == crc8((const uint8_t *)&c, offsetof(CursorFile, crc));
  fclose(f);
  if (ok)
    p = {c.seq, c.off};
  return ok;
}

uint32_t PointCache::lastSeq() const
{
  return _haveTail ? _tailSeq : _tailSeq - 1;
}

void PointCache::rollTail()
{
  _tailSeq++;
  _haveTail = false;
  _tailSize = 0;
}

// Moves the read position forward to `to`, deleting segments that are now fully consumed.
void PointCache::advanceHead(Pos to, uint32_t records, uint32_t bytes)
{
  deleteSegments(_head.seq, to.seq);
  _head = to;
  _records = records > _records ? 0 : _records - records;
  _bytes = bytes > _bytes ? 0 : _bytes - bytes;

  if (_records == 0)
  {
    // Fully drained: drop the tail too and start the next push in a fresh segment.
    if (_haveTail)
      deleteSegments(_tailSeq, _tailSeq + 1);
    rollTail();
    _head = {_tailSeq, 0};
    _bytes = 0;
  }
  saveCursor();
}

// ---------------- public ----------------

bool PointCache::begin(const char *dir, uint32_t capacityBytes, uint32_t segmentBytes)
{
  snprintf(_dir, sizeof(_dir), "%s", dir);
  _segBytes = segmentBytes < 64 ? 64 : segmentBytes;
  _capacity = capacityBytes < _segBytes ? _segBytes : capacityBytes;
  _peekCount = 0;
  _records = _bytes = 0;

  mkdir(_dir, 0777); // fails harmlessly if it exists
  DIR *d = opendir(_dir);
  if (!d)
    return false;
  uint32_t minSeq = 0, maxSeq = 0;
  struct dirent *e;
  while ((e = readdir(d)) != nullptr)
  {
    uint32_t seq = parseSegName(e->d_name);
    if (seq == 0)
      continue;
    if (minSeq == 0 || seq < minSeq)
      minSeq = seq;
    if (seq > maxSeq)
      maxSeq = seq;
  }
  closedir(d);

  if (maxSeq == 0)
  {
    _tailSeq = 1;
    _haveTail = false;
    _tailSize = 0;
    _head = {1, 0};
    saveCursor();
    return true;
  }

  _tailSeq = maxSeq;
  _haveTail = true;
  _tailSize = fileSize(maxSeq);

  Pos c;
  if (loadCursor(c) && c.seq >= minSeq && c.seq <= maxSeq)
    _head = c;
  else
    _head = {minSeq, 0};
  deleteSegments(minSeq, _head.seq);

  Pos end;
  bool corrupt;
  _records = walk(_head, lastSeq(), UINT32_MAX, nullptr, 0, nullptr, &_bytes, &end, &corrupt);
  if (corrupt)
  {
    _droppedCorrupt++;
    if (end.seq == _tailSeq)
      rollTail(); // torn record at the end of the tail: never append after it
  }
  if (_records == 0)
    advanceHead({lastSeq() + 1, 0}, 0, 0);
  return true;
}

bool PointCache::push(const uint8_t *rec, size_t len)
{
  if (len == 0 || len > kMaxRecord || _dir[0] == '\0')
    return false;
  const uint32_t frame = 2 + (uint32_t)len;

  if (_haveTail && _tailSize + frame > _segBytes)
    rollTail();

  // Make room: segments from head to (the possibly new) tail must fit in the capacity.
  while (_head.seq < _tailSeq && (uint64_t)(_tailSeq - _head.seq + 1) * _segBytes > _capacity)
    dropOldestSegment();

  char path[96];
  segPath(_tailSeq, path, sizeof(path));
  FILE *f = fopen(path, "ab");
  bool ok = false;
  if (f)
  {
    uint8_t hdr[2] = {(uint8_t)len, crc8(rec, len)};
    ok = fwrite(hdr, 1, 2, f) == 2 && fwrite(rec, 1, len, f) == len;
    ok = (fclose(f) == 0) && ok;
  }
  if (!ok)
  {
    rollTail(); // a partial write may be in the old tail: never append after it
    return false;
  }
  _haveTail = true;
  _tailSize += frame;
  _records++;
  _bytes += frame;
  return true;
}

void PointCache::dropOldestSegment()
{
  const uint32_t seq = _head.seq;
  uint32_t bytes;
  Pos end;
  bool corrupt;
  uint32_t n = walk(_head, seq, UINT32_MAX, nullptr, 0, nullptr, &bytes, &end, &corrupt);
  _droppedFull += n;
  _peekCount = 0; // anything peeked from this segment is gone
  deleteSegments(seq, seq + 1);
  _head = {seq + 1, 0};
  _records = n > _records ? 0 : _records - n;
  _bytes = bytes > _bytes ? 0 : _bytes - bytes;
  saveCursor();
}

size_t PointCache::peek(uint8_t *buf, size_t cap, uint16_t *lens, size_t maxRecs)
{
  _peekCount = 0;
  if (_records == 0 || maxRecs == 0)
    return 0;

  uint32_t bytes;
  Pos end;
  bool corrupt;
  uint32_t n = walk(_head, lastSeq(), (uint32_t)maxRecs, buf, cap, lens, &bytes, &end, &corrupt);
  if (corrupt)
  {
    _droppedCorrupt++;
    if (end.seq == _tailSeq && _haveTail)
    {
      rollTail(); // skip the bad rest of the tail
      end = {_tailSeq, 0};
    }
  }

  if (n == 0)
  {
    // Nothing readable up to the newest segment: whatever was counted is unreachable.
    advanceHead({lastSeq() + 1, 0}, _records, _bytes);
    return 0;
  }

  _peekCount = n;
  _peekBytes = bytes;
  _peekEnd = end;
  return n;
}

bool PointCache::ack()
{
  if (_peekCount == 0)
    return false;
  advanceHead(_peekEnd, _peekCount, _peekBytes);
  _peekCount = 0;
  return true;
}

void PointCache::clear()
{
  DIR *d = opendir(_dir);
  if (d)
  {
    struct dirent *e;
    char path[96];
    // Collect first: removing while iterating is not safe on every VFS.
    uint32_t seqs[64];
    size_t n;
    do
    {
      n = 0;
      rewinddir(d);
      while ((e = readdir(d)) != nullptr && n < 64)
      {
        uint32_t seq = parseSegName(e->d_name);
        if (seq)
          seqs[n++] = seq;
      }
      for (size_t i = 0; i < n; i++)
      {
        segPath(seqs[i], path, sizeof(path));
        remove(path);
      }
    } while (n == 64);
    closedir(d);
  }
  _peekCount = 0;
  _records = _bytes = 0;
  rollTail();
  _head = {_tailSeq, 0};
  saveCursor();
}

PointCache::Stats PointCache::stats() const
{
  Stats s;
  s.records = _records;
  s.bytes = _bytes;
  s.segments = lastSeq() + 1 > _head.seq ? lastSeq() + 1 - _head.seq : 0;
  s.capacity = _capacity;
  s.droppedFull = _droppedFull;
  s.droppedCorrupt = _droppedCorrupt;
  return s;
}

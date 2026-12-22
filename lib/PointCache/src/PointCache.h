#pragma once
// Persistent FIFO of small opaque records, stored as append-only segment files in a directory.
//
// - Records are 1..255 bytes, framed on disk as [len][crc8][payload].
// - Segments: <dir>/<seq>.seg, each up to segmentBytes. A cursor file remembers how far the
//   oldest segment has been consumed; fully consumed segments are deleted.
// - When the cache would exceed capacityBytes the oldest segment is dropped (newest data wins).
// - peek() reads from the oldest record without removing; ack() removes what the last peek
//   returned. A crash between peek and ack re-delivers that batch (at-least-once).
// - A torn record at the end of a segment (power loss mid-write) ends that segment's data.
// - Uses C stdio + POSIX dirs, so it works on any mounted VFS (LittleFS on ESP32) and on a PC.
// - Not thread-safe: use from one task.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

class PointCache
{
public:
  static constexpr size_t kMaxRecord = 255;

  struct Stats
  {
    uint32_t records;        // records waiting
    uint32_t bytes;          // on-disk bytes waiting (incl. framing)
    uint32_t segments;       // segment files present
    uint32_t capacity;       // configured capacity in bytes
    uint32_t droppedFull;    // records lost because the cache was full
    uint32_t droppedCorrupt; // segments cut short by a corrupt / torn record
  };

  bool begin(const char *dir, uint32_t capacityBytes, uint32_t segmentBytes);

  bool push(const uint8_t *rec, size_t len);

  // Copies up to maxRecs of the oldest records into buf (back to back) and their lengths into
  // lens[]. Stops early if the next record doesn't fit in cap (cap must be >= kMaxRecord).
  // Returns the number copied.
  size_t peek(uint8_t *buf, size_t cap, uint16_t *lens, size_t maxRecs);
  // Removes the records returned by the last peek(). False if there is nothing to ack or the
  // peeked data was dropped meanwhile.
  bool ack();

  void clear();
  Stats stats() const;
  bool empty() const { return _records == 0; }

private:
  struct Pos
  {
    uint32_t seq;
    uint32_t off;
  };

  void segPath(uint32_t seq, char *out, size_t cap) const;
  uint32_t fileSize(uint32_t seq) const;
  uint32_t lastSeq() const; // newest segment that exists
  // Walks valid records from `from` up to segment upTo (a corrupt segment is skipped; the
  // tail is never left). With buf, copies payloads (stops before one that doesn't fit cap).
  // Returns records walked, their on-disk bytes in *bytes, the position after them in *end.
  uint32_t walk(Pos from, uint32_t upTo, uint32_t maxRecs, uint8_t *buf, size_t cap, uint16_t *lens,
                uint32_t *bytes, Pos *end, bool *corrupt) const;
  void advanceHead(Pos to, uint32_t records, uint32_t bytes);
  void dropOldestSegment();
  void deleteSegments(uint32_t fromSeq, uint32_t toSeq); // [fromSeq, toSeq)
  void rollTail();
  void saveCursor();
  bool loadCursor(Pos &p) const;

  char _dir[64] = {};
  uint32_t _capacity = 0;
  uint32_t _segBytes = 0;

  Pos _head = {1, 0}; // read position (oldest unconsumed record)
  uint32_t _tailSeq = 1;
  uint32_t _tailSize = 0;
  bool _haveTail = false; // tail segment file exists

  uint32_t _records = 0;
  uint32_t _bytes = 0;
  uint32_t _droppedFull = 0;
  uint32_t _droppedCorrupt = 0;

  // last peek
  uint32_t _peekCount = 0;
  uint32_t _peekBytes = 0;
  Pos _peekEnd = {0, 0};
};

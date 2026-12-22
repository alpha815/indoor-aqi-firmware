#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <unity.h>

#include "PointCache.h"

static char s_dir[128];

static void rm_rf(const char *dir)
{
  DIR *d = opendir(dir);
  if (!d)
    return;
  struct dirent *e;
  char path[320];
  while ((e = readdir(d)) != nullptr)
  {
    if (e->d_name[0] == '.')
      continue;
    snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
    remove(path);
  }
  closedir(d);
  rmdir(dir);
}

static int count_segments(void)
{
  DIR *d = opendir(s_dir);
  int n = 0;
  struct dirent *e;
  while ((e = readdir(d)) != nullptr)
    if (strstr(e->d_name, ".seg"))
      n++;
  closedir(d);
  return n;
}

// Record i: 20 bytes, first 4 = i (LE), rest = (i + k).
static void make_rec(uint32_t i, uint8_t *r)
{
  memcpy(r, &i, 4);
  for (int k = 4; k < 20; k++)
    r[k] = (uint8_t)(i + k);
}

static uint32_t rec_id(const uint8_t *r)
{
  uint32_t i;
  memcpy(&i, r, 4);
  return i;
}

void setUp()
{
  strcpy(s_dir, "/tmp/pc_test_XXXXXX");
  TEST_ASSERT_NOT_NULL(mkdtemp(s_dir));
}

void tearDown()
{
  rm_rf(s_dir);
}

void test_push_peek_ack_in_order()
{
  PointCache c;
  TEST_ASSERT_TRUE(c.begin(s_dir, 4096, 256));
  uint8_t r[20];
  for (uint32_t i = 0; i < 30; i++)
  {
    make_rec(i, r);
    TEST_ASSERT_TRUE(c.push(r, sizeof(r)));
  }
  TEST_ASSERT_EQUAL_UINT32(30, c.stats().records);

  uint8_t buf[1024];
  uint16_t lens[64];
  uint32_t next = 0;
  while (!c.empty())
  {
    size_t n = c.peek(buf, sizeof(buf), lens, 7);
    TEST_ASSERT_TRUE(n > 0);
    size_t off = 0;
    for (size_t k = 0; k < n; k++)
    {
      TEST_ASSERT_EQUAL_UINT16(20, lens[k]);
      TEST_ASSERT_EQUAL_UINT32(next++, rec_id(buf + off));
      off += lens[k];
    }
    TEST_ASSERT_TRUE(c.ack());
  }
  TEST_ASSERT_EQUAL_UINT32(30, next);
  TEST_ASSERT_EQUAL(0, count_segments()); // drained: segments deleted
}

void test_peek_without_ack_redelivers()
{
  PointCache c;
  c.begin(s_dir, 4096, 256);
  uint8_t r[20], buf[256];
  uint16_t lens[8];
  make_rec(7, r);
  c.push(r, sizeof(r));
  TEST_ASSERT_EQUAL(1, c.peek(buf, sizeof(buf), lens, 8));
  TEST_ASSERT_EQUAL(1, c.peek(buf, sizeof(buf), lens, 8));
  TEST_ASSERT_EQUAL_UINT32(7, rec_id(buf));
  TEST_ASSERT_TRUE(c.ack());
  TEST_ASSERT_FALSE(c.ack());
  TEST_ASSERT_TRUE(c.empty());
}

void test_survives_restart_with_cursor()
{
  uint8_t r[20], buf[1024];
  uint16_t lens[64];
  {
    PointCache c;
    c.begin(s_dir, 4096, 256);
    for (uint32_t i = 0; i < 25; i++)
    {
      make_rec(i, r);
      c.push(r, sizeof(r));
    }
    TEST_ASSERT_EQUAL(10, c.peek(buf, sizeof(buf), lens, 10));
    c.ack();
  }
  PointCache c2;
  TEST_ASSERT_TRUE(c2.begin(s_dir, 4096, 256));
  TEST_ASSERT_EQUAL_UINT32(15, c2.stats().records);
  TEST_ASSERT_EQUAL(1, c2.peek(buf, sizeof(buf), lens, 1));
  TEST_ASSERT_EQUAL_UINT32(10, rec_id(buf));
}

void test_full_drops_oldest_segment()
{
  PointCache c;
  c.begin(s_dir, 1024, 256); // 4 segments of 256 B, 11 records (22 B framed) each
  uint8_t r[20];
  for (uint32_t i = 0; i < 100; i++)
  {
    make_rec(i, r);
    TEST_ASSERT_TRUE(c.push(r, sizeof(r)));
  }
  PointCache::Stats s = c.stats();
  TEST_ASSERT_TRUE(s.segments <= 4);
  TEST_ASSERT_EQUAL_UINT32(100, s.records + s.droppedFull);

  uint8_t buf[64];
  uint16_t lens[1];
  c.peek(buf, sizeof(buf), lens, 1);
  TEST_ASSERT_EQUAL_UINT32(s.droppedFull, rec_id(buf)); // oldest kept = first not dropped
}

void test_torn_tail_record_is_skipped_and_new_data_kept()
{
  uint8_t r[20], buf[1024];
  uint16_t lens[64];
  {
    PointCache c;
    c.begin(s_dir, 4096, 256);
    for (uint32_t i = 0; i < 3; i++)
    {
      make_rec(i, r);
      c.push(r, sizeof(r));
    }
  }
  // Simulate power loss mid-write: append a header promising 20 bytes, then only 5.
  char path[256];
  snprintf(path, sizeof(path), "%s/%08lu.seg", s_dir, 1UL);
  FILE *f = fopen(path, "ab");
  const uint8_t torn[] = {20, 0x00, 1, 2, 3, 4, 5};
  fwrite(torn, 1, sizeof(torn), f);
  fclose(f);

  PointCache c;
  TEST_ASSERT_TRUE(c.begin(s_dir, 4096, 256));
  TEST_ASSERT_EQUAL_UINT32(3, c.stats().records);
  make_rec(99, r);
  TEST_ASSERT_TRUE(c.push(r, sizeof(r))); // must go to a fresh segment

  uint32_t got[8], n_got = 0;
  while (!c.empty())
  {
    size_t n = c.peek(buf, sizeof(buf), lens, 8);
    for (size_t k = 0, off = 0; k < n; off += lens[k], k++)
      got[n_got++] = rec_id(buf + off);
    c.ack();
    if (n == 0)
      break;
  }
  TEST_ASSERT_EQUAL_UINT32(4, n_got);
  TEST_ASSERT_EQUAL_UINT32(0, got[0]);
  TEST_ASSERT_EQUAL_UINT32(2, got[2]);
  TEST_ASSERT_EQUAL_UINT32(99, got[3]);
}

void test_clear()
{
  PointCache c;
  c.begin(s_dir, 4096, 256);
  uint8_t r[20];
  for (uint32_t i = 0; i < 40; i++)
  {
    make_rec(i, r);
    c.push(r, sizeof(r));
  }
  c.clear();
  TEST_ASSERT_TRUE(c.empty());
  TEST_ASSERT_EQUAL(0, count_segments());
  make_rec(5, r);
  TEST_ASSERT_TRUE(c.push(r, sizeof(r)));
  TEST_ASSERT_EQUAL_UINT32(1, c.stats().records);
}

void test_rejects_bad_lengths()
{
  PointCache c;
  c.begin(s_dir, 4096, 256);
  uint8_t big[300] = {};
  TEST_ASSERT_FALSE(c.push(big, 0));
  TEST_ASSERT_FALSE(c.push(big, 256));
  TEST_ASSERT_TRUE(c.push(big, 255));
}

int main()
{
  UNITY_BEGIN();
  RUN_TEST(test_push_peek_ack_in_order);
  RUN_TEST(test_peek_without_ack_redelivers);
  RUN_TEST(test_survives_restart_with_cursor);
  RUN_TEST(test_full_drops_oldest_segment);
  RUN_TEST(test_torn_tail_record_is_skipped_and_new_data_kept);
  RUN_TEST(test_clear);
  RUN_TEST(test_rejects_bad_lengths);
  return UNITY_END();
}

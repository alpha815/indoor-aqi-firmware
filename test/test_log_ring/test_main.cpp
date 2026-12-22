#include <stdio.h>
#include <string.h>
#include <unity.h>

#include "LogRing.h"

static char s_store[4][16];

void setUp()
{
  memset(s_store, 0, sizeof(s_store));
}
void tearDown() {}

static void add(LogRing &r, const char *s)
{
  r.add(s, strlen(s));
}

void test_empty()
{
  LogRing r(&s_store[0][0], 4, 16);
  char out[16];
  TEST_ASSERT_EQUAL_UINT32(1, r.first());
  TEST_ASSERT_EQUAL_UINT32(1, r.next());
  TEST_ASSERT_FALSE(r.get(0, out, sizeof(out)));
  TEST_ASSERT_FALSE(r.get(1, out, sizeof(out)));
}

void test_add_and_get()
{
  LogRing r(&s_store[0][0], 4, 16);
  char out[16];
  add(r, "one");
  add(r, "two");
  add(r, "three");
  TEST_ASSERT_EQUAL_UINT32(1, r.first());
  TEST_ASSERT_EQUAL_UINT32(4, r.next());
  TEST_ASSERT_TRUE(r.get(1, out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("one", out);
  TEST_ASSERT_TRUE(r.get(3, out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("three", out);
  TEST_ASSERT_FALSE(r.get(4, out, sizeof(out)));
}

void test_wraps_and_drops_oldest()
{
  LogRing r(&s_store[0][0], 4, 16);
  char line[16], out[16];
  for (int i = 1; i <= 10; i++)
  {
    snprintf(line, sizeof(line), "line %d", i);
    add(r, line);
  }
  TEST_ASSERT_EQUAL_UINT32(7, r.first());
  TEST_ASSERT_EQUAL_UINT32(11, r.next());
  TEST_ASSERT_FALSE(r.get(6, out, sizeof(out)));
  for (uint32_t s = 7; s <= 10; s++)
  {
    TEST_ASSERT_TRUE(r.get(s, out, sizeof(out)));
    snprintf(line, sizeof(line), "line %u", (unsigned)s);
    TEST_ASSERT_EQUAL_STRING(line, out);
  }
}

void test_truncation()
{
  LogRing r(&s_store[0][0], 4, 16);
  char out[16], small[6];
  add(r, "0123456789abcdefghij"); // longer than a slot
  TEST_ASSERT_TRUE(r.get(1, out, sizeof(out)));
  TEST_ASSERT_EQUAL_STRING("0123456789abcde", out);
  TEST_ASSERT_TRUE(r.get(1, small, sizeof(small))); // smaller output buffer
  TEST_ASSERT_EQUAL_STRING("01234", small);
}

int main()
{
  UNITY_BEGIN();
  RUN_TEST(test_empty);
  RUN_TEST(test_add_and_get);
  RUN_TEST(test_wraps_and_drops_oldest);
  RUN_TEST(test_truncation);
  return UNITY_END();
}

#include <math.h>
#include <string.h>
#include <unity.h>

#include "LineProtocol.h"

void setUp() {}
void tearDown() {}

void test_basic_line()
{
  char buf[256];
  LineProtocol lp(buf, sizeof(buf));
  lp.measurement("air").tag("dev", "246f28a13c90").tag("loc", "roof");
  lp.fieldInt("pm25", 31).field("t", 18.4249f, 2).fieldBool("rh_hi", false).fieldStr("pm_state", "ok");
  lp.timestamp(1765530000);
  size_t n = lp.end();
  const char *want = "air,dev=246f28a13c90,loc=roof pm25=31i,t=18.42,rh_hi=false,pm_state=\"ok\" 1765530000\n";
  TEST_ASSERT_EQUAL_STRING(want, buf);
  TEST_ASSERT_EQUAL(strlen(want), n);
}

void test_escaping()
{
  char buf[256];
  LineProtocol lp(buf, sizeof(buf));
  lp.measurement("my air").tag("loc", "roof top,a=b").fieldStr("msg", "say \"hi\" \\ ok").timestamp(1);
  TEST_ASSERT_TRUE(lp.end() > 0);
  TEST_ASSERT_EQUAL_STRING("my\\ air,loc=roof\\ top\\,a\\=b msg=\"say \\\"hi\\\" \\\\ ok\" 1\n", buf);
}

void test_empty_tag_and_nan_are_skipped()
{
  char buf[128];
  LineProtocol lp(buf, sizeof(buf));
  lp.measurement("m").tag("loc", "").field("a", NAN, 1).fieldInt("b", -2).timestamp(5);
  TEST_ASSERT_TRUE(lp.end() > 0);
  TEST_ASSERT_EQUAL_STRING("m b=-2i 5\n", buf);
}

void test_no_fields_is_invalid()
{
  char buf[64];
  LineProtocol lp(buf, sizeof(buf));
  lp.measurement("m").tag("a", "b").field("x", NAN, 1);
  TEST_ASSERT_EQUAL(0, lp.end());
}

void test_overflow_is_detected()
{
  char buf[16];
  LineProtocol lp(buf, sizeof(buf));
  lp.measurement("air").fieldInt("value", 1234567).timestamp(1765530000);
  TEST_ASSERT_EQUAL(0, lp.end());
  TEST_ASSERT_FALSE(lp.ok());
}

void test_tag_after_field_is_invalid()
{
  char buf[64];
  LineProtocol lp(buf, sizeof(buf));
  lp.measurement("m").fieldInt("a", 1).tag("t", "x");
  TEST_ASSERT_EQUAL(0, lp.end());
}

int main()
{
  UNITY_BEGIN();
  RUN_TEST(test_basic_line);
  RUN_TEST(test_escaping);
  RUN_TEST(test_empty_tag_and_nan_are_skipped);
  RUN_TEST(test_no_fields_is_invalid);
  RUN_TEST(test_overflow_is_detected);
  RUN_TEST(test_tag_after_field_is_invalid);
  return UNITY_END();
}

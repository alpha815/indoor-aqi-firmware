#include <math.h>
#include <string.h>
#include <unity.h>

#include "JsonWriter.h"

void setUp() {}
void tearDown() {}

void test_nested_document()
{
  char buf[256];
  JsonWriter j(buf, sizeof(buf));
  j.beginObject()
      .str("fw", "0.1.0")
      .integer("boot", 17)
      .boolean("up", true)
      .null("ts")
      .beginObject("pm")
      .integer("pm25", 31)
      .endObject()
      .beginArray("lines")
      .beginArray()
      .integer(nullptr, 5)
      .str(nullptr, "x")
      .endArray()
      .endArray()
      .beginArray("empty")
      .endArray()
      .endObject();
  TEST_ASSERT_TRUE(j.ok());
  TEST_ASSERT_EQUAL_STRING("{\"fw\":\"0.1.0\",\"boot\":17,\"up\":true,\"ts\":null,\"pm\":{\"pm25\":31},"
                           "\"lines\":[[5,\"x\"]],\"empty\":[]}",
                           buf);
  TEST_ASSERT_EQUAL(strlen(buf), j.length());
}

void test_string_escaping()
{
  char buf[128];
  JsonWriter j(buf, sizeof(buf));
  j.beginObject().str("m", "a\"b\\c\nd\te\x01 µ").str("n", nullptr).endObject();
  TEST_ASSERT_TRUE(j.ok());
  TEST_ASSERT_EQUAL_STRING("{\"m\":\"a\\\"b\\\\c\\nd\\te\\u0001 µ\",\"n\":null}", buf);
}

void test_numbers()
{
  char buf[128];
  JsonWriter j(buf, sizeof(buf));
  j.beginArray()
      .num(nullptr, 18.425, 2)
      .num(nullptr, NAN, 1)
      .num(nullptr, INFINITY, 1)
      .num(nullptr, -0.001, 2)
      .num(nullptr, -3.5, 1)
      .integer(nullptr, -2147483648LL)
      .endArray();
  TEST_ASSERT_TRUE(j.ok());
  TEST_ASSERT_EQUAL_STRING("[18.43,null,null,0.00,-3.5,-2147483648]", buf);
}

void test_raw_value()
{
  char buf[64];
  JsonWriter j(buf, sizeof(buf));
  j.beginObject().raw("v", "60").raw("w", "").endObject();
  TEST_ASSERT_TRUE(j.ok());
  TEST_ASSERT_EQUAL_STRING("{\"v\":60,\"w\":null}", buf);
}

void test_overflow_fails_and_stays_terminated()
{
  char buf[16];
  JsonWriter j(buf, sizeof(buf));
  j.beginObject().str("message", "much too long for this").endObject();
  TEST_ASSERT_FALSE(j.ok());
  TEST_ASSERT_TRUE(strlen(buf) < sizeof(buf));
}

void test_structure_errors()
{
  char buf[64];
  {
    JsonWriter j(buf, sizeof(buf));
    j.beginObject().integer(nullptr, 1).endObject(); // value without key in an object
    TEST_ASSERT_FALSE(j.ok());
  }
  {
    JsonWriter j(buf, sizeof(buf));
    j.beginArray().integer("k", 1).endArray(); // key in an array
    TEST_ASSERT_FALSE(j.ok());
  }
  {
    JsonWriter j(buf, sizeof(buf));
    j.beginObject().beginArray("a").endObject(); // mismatched close
    TEST_ASSERT_FALSE(j.ok());
  }
  {
    JsonWriter j(buf, sizeof(buf));
    j.beginObject(); // never closed
    TEST_ASSERT_FALSE(j.ok());
  }
  {
    JsonWriter j(buf, sizeof(buf));
    j.beginObject().endObject().beginObject().endObject(); // two top-level values
    TEST_ASSERT_FALSE(j.ok());
  }
}

int main()
{
  UNITY_BEGIN();
  RUN_TEST(test_nested_document);
  RUN_TEST(test_string_escaping);
  RUN_TEST(test_numbers);
  RUN_TEST(test_raw_value);
  RUN_TEST(test_overflow_fails_and_stays_terminated);
  RUN_TEST(test_structure_errors);
  return UNITY_END();
}

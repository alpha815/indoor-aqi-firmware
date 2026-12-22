#include <unity.h>

#include "app/AppEnvCalc.h"

void setUp() {}
void tearDown() {}

void test_dew_point()
{
  TEST_ASSERT_FLOAT_WITHIN(0.1f, 9.3f, dew_point(20.0f, 50.0f));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 12.0f, dew_point(12.0f, 100.0f)); // saturated: Td = T
  TEST_ASSERT_TRUE(dew_point(5.0f, 0.0f) < -40.0f);                  // no NaN / -inf at 0 %
  TEST_ASSERT_FLOAT_WITHIN(0.005f, 8.58f, dew_point(22.41f, 41.2f)); // spec example
}

void test_average()
{
  env_avg_t a;
  env_avg_reset(&a);
  float out[3] = {-1, -1, -1};
  TEST_ASSERT_FALSE(env_avg_mean(&a, out, 3));
  TEST_ASSERT_EQUAL_FLOAT(-1, out[0]); // untouched

  const float r1[3] = {800, 24.0f, 40.0f};
  const float r2[3] = {824, 25.0f, 42.0f};
  env_avg_add(&a, r1, 3);
  env_avg_add(&a, r2, 3);
  TEST_ASSERT_TRUE(env_avg_mean(&a, out, 3));
  TEST_ASSERT_EQUAL_UINT16(2, a.n);
  TEST_ASSERT_EQUAL_FLOAT(812, out[0]);
  TEST_ASSERT_EQUAL_FLOAT(24.5f, out[1]);
  TEST_ASSERT_EQUAL_FLOAT(41.0f, out[2]);
}

void test_co2_stable_window()
{
  co2_hist_t h;
  co2_hist_reset(&h);
  int32_t spread = 0;
  // low-power mode: a reading every 30 s
  co2_hist_add(&h, 0, 800);
  co2_hist_add(&h, 30000, 810);
  co2_hist_add(&h, 60000, 805);
  TEST_ASSERT_FALSE(co2_hist_stable(&h, 60000, 120000, 4, 20, &spread)); // only 3 readings
  TEST_ASSERT_EQUAL_INT32(-1, spread);
  co2_hist_add(&h, 90000, 815);
  TEST_ASSERT_TRUE(co2_hist_stable(&h, 90000, 120000, 4, 20, &spread));
  TEST_ASSERT_EQUAL_INT32(15, spread);
  co2_hist_add(&h, 120000, 830); // 800..830 in the last 2 min
  TEST_ASSERT_FALSE(co2_hist_stable(&h, 120000, 120000, 4, 20, &spread));
  TEST_ASSERT_EQUAL_INT32(30, spread);
  // 800 drops out of the window: 805..830 over the last 2 min (4 readings)
  TEST_ASSERT_FALSE(co2_hist_stable(&h, 150000, 120000, 4, 20, &spread));
  TEST_ASSERT_EQUAL_INT32(25, spread);
}

void test_co2_hist_ring_wraps()
{
  co2_hist_t h;
  co2_hist_reset(&h);
  for (uint32_t i = 0; i < 3 * CO2_HIST_MAX; i++)
    co2_hist_add(&h, i * 5000, (uint16_t)(i < 2 * CO2_HIST_MAX ? 1500 : 600)); // periodic mode, level drop
  int32_t spread = 0;
  const uint32_t now = (3 * CO2_HIST_MAX - 1) * 5000;
  TEST_ASSERT_TRUE(co2_hist_stable(&h, now, 120000, 4, 20, &spread)); // only the newest readings count
  TEST_ASSERT_EQUAL_INT32(0, spread);
}

void test_sps_clean_due()
{
  const uint32_t day = 86400;
  TEST_ASSERT_FALSE(sps_clean_due(0, 0, 7));                     // clock unknown
  TEST_ASSERT_TRUE(sps_clean_due(1797150540, 0, 7));             // never cleaned
  TEST_ASSERT_FALSE(sps_clean_due(1797150540, 1797150540 - 6 * day, 7));
  TEST_ASSERT_TRUE(sps_clean_due(1797150540, 1797150540 - 7 * day, 7));
  TEST_ASSERT_FALSE(sps_clean_due(1797150540, 0, 0));            // disabled
  TEST_ASSERT_TRUE(sps_clean_due(1797150540, 1797150540 + 100, 7)); // stored time in the future
}

void test_pm_slot_due()
{
  // 60 s points, PM every 2 min: even slots
  TEST_ASSERT_TRUE(pm_slot_due(29952512, 60, 120));
  TEST_ASSERT_FALSE(pm_slot_due(29952513, 60, 120));
  // every 5 min
  int due = 0;
  for (uint32_t i = 0; i < 60; i++)
    due += pm_slot_due(i, 60, 300);
  TEST_ASSERT_EQUAL(12, due);
  // every minute, or PM period not longer than the interval: every slot
  TEST_ASSERT_TRUE(pm_slot_due(7, 60, 60));
  TEST_ASSERT_TRUE(pm_slot_due(7, 120, 60));
}

int main()
{
  UNITY_BEGIN();
  RUN_TEST(test_dew_point);
  RUN_TEST(test_average);
  RUN_TEST(test_co2_stable_window);
  RUN_TEST(test_co2_hist_ring_wraps);
  RUN_TEST(test_sps_clean_due);
  RUN_TEST(test_pm_slot_due);
  return UNITY_END();
}

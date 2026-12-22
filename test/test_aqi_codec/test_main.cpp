#include <math.h>
#include <string.h>
#include <unity.h>

#include "app/AppAqiCodec.h"

static const aqi_tags_t TAGS = {"a1b2c3d4e5f6", "bedroom", "sps-co2-bme", "0.2.0"};

// A full PM slot with every sensor reporting.
static aqi_point_t sample_point(void)
{
  aqi_point_t p;
  memset(&p, 0, sizeof(p));
  p.pm_state = PM_OK;
  p.pm = (pm_values_t){4.04f, 7.0f, 8.0f, 9.0f, 27.3f, 31.9f, 32.4f, 32.5f, 32.5f, 0.54f};
  p.pm_n = 10;
  p.co2_ok = true;
  p.co2 = (co2_values_t){812, 24.95f, 38.1f, 2};
  p.env_ok = true;
  p.iaq_ok = true;
  p.env = (env_values_t){22.41f, 41.2f, 1012.4f, 86.2f, 48.3f, 52.1f, 0.62f, 3};
  p.rh_hi = false;
  p.vbat = 4.112f;
  return p;
}

static size_t to_line(const aqi_point_t *p, uint32_t ts, char *line, size_t cap, size_t *rec_len)
{
  uint8_t rec[AQI_REC_MAX];
  size_t len = aqi_encode_air(p, ts, rec, sizeof(rec));
  if (rec_len)
    *rec_len = len;
  return aqi_record_to_line(rec, len, &TAGS, line, cap);
}

void setUp() {}
void tearDown() {}

void test_air_full_matches_spec_example()
{
  aqi_point_t p = sample_point();
  char line[512];
  size_t rec_len = 0;
  TEST_ASSERT_TRUE(to_line(&p, 1797150540, line, sizeof(line), &rec_len) > 0);
  TEST_ASSERT_EQUAL(50, rec_len);
  TEST_ASSERT_EQUAL_STRING(
      "air,dev=a1b2c3d4e5f6,loc=bedroom,hw=sps-co2-bme pm1=4i,pm25=7i,pm4=8i,pm10=9i,nc05=27.3,nc1=31.9,nc25=32.4,"
      "nc4=32.5,nc10=32.5,tps=0.54,pm_n=10i,co2=812i,t_co2=24.95,rh_co2=38.10,t=22.41,rh=41.20,dp=8.58,p=1012.4,"
      "gas=86.2,iaq=48.3,siaq=52.1,bvoc=0.62,iaq_acc=3i,vbat=4.112,pm_state=\"ok\",rh_hi=false,man=false "
      "1797150540\n",
      line);
}

void test_air_without_pm_matches_spec_example()
{
  aqi_point_t p = sample_point();
  p.pm_state = PM_SKIP_SCHED;
  p.co2 = (co2_values_t){1240, 25.10f, 47.9f, 2};
  p.env = (env_values_t){22.80f, 52.3f, 1011.9f, 41.7f, 118.0f, 124.6f, 1.84f, 3};
  p.vbat = 4.108f;
  char line[512];
  size_t rec_len = 0;
  TEST_ASSERT_TRUE(to_line(&p, 1797150600, line, sizeof(line), &rec_len) > 0);
  TEST_ASSERT_EQUAL(30, rec_len);
  TEST_ASSERT_EQUAL_STRING(
      "air,dev=a1b2c3d4e5f6,loc=bedroom,hw=sps-co2-bme co2=1240i,t_co2=25.10,rh_co2=47.90,t=22.80,rh=52.30,"
      "dp=12.51,p=1011.9,gas=41.7,iaq=118.0,siaq=124.6,bvoc=1.84,iaq_acc=3i,vbat=4.108,pm_state=\"skip_sched\","
      "rh_hi=false,man=false 1797150600\n",
      line);
}

void test_air_groups_left_out()
{
  aqi_point_t p = sample_point();
  p.pm_state = PM_ERR;
  p.co2_ok = false;
  p.env_ok = false;
  p.iaq_ok = false;
  p.manual = true;
  p.vbat = NAN;
  char line[512];
  TEST_ASSERT_TRUE(to_line(&p, 100, line, sizeof(line), NULL) > 0);
  TEST_ASSERT_EQUAL_STRING("air,dev=a1b2c3d4e5f6,loc=bedroom,hw=sps-co2-bme pm_state=\"err\",rh_hi=false,man=true 100\n",
                           line);
}

void test_air_env_without_iaq_and_negative_temp()
{
  aqi_point_t p = sample_point();
  p.pm_state = PM_SKIP_SCHED;
  p.iaq_ok = false;
  p.env.t = -3.5f;
  p.rh_hi = true;
  char line[512];
  TEST_ASSERT_TRUE(to_line(&p, 100, line, sizeof(line), NULL) > 0);
  TEST_ASSERT_NOT_NULL(strstr(line, ",t=-3.50,rh=41.20,"));
  TEST_ASSERT_NULL(strstr(line, "iaq"));
  TEST_ASSERT_NOT_NULL(strstr(line, "rh_hi=true"));
}

void test_air_values_clamped()
{
  aqi_point_t p = sample_point();
  p.env.gas = 9000.0f;  // above 6553.5 kOhm
  p.env.bvoc = 1000.0f; // above 655.35 ppm
  p.pm.mc25 = -1.0f;    // never negative in the record
  char line[512];
  TEST_ASSERT_TRUE(to_line(&p, 100, line, sizeof(line), NULL) > 0);
  TEST_ASSERT_NOT_NULL(strstr(line, "gas=6553.5,"));
  TEST_ASSERT_NOT_NULL(strstr(line, "bvoc=655.35,"));
  TEST_ASSERT_NOT_NULL(strstr(line, "pm25=0i,"));
}

// The uplink formats lines into a 512-byte buffer (Uplink::kMaxLine): the longest possible
// line, with a 31-character location, must fit.
void test_longest_line_fits()
{
  aqi_point_t p = sample_point();
  p.manual = true;
  p.rh_hi = true;
  p.pm = (pm_values_t){1000, 1000, 1000, 1000, 3000, 3000, 3000, 3000, 3000, 10};
  p.co2 = (co2_values_t){40000, -10.5f, 100.0f, 12};
  p.env = (env_values_t){-10.55f, 100.0f, 1100.0f, 6553.5f, 500.0f, 500.0f, 655.35f, 3};
  aqi_tags_t long_tags = {"a1b2c3d4e5f6", "0123456789012345678901234567890", "sps-co2-bme", "0.2.0"};
  uint8_t rec[AQI_REC_MAX];
  size_t len = aqi_encode_air(&p, 4000000000u, rec, sizeof(rec));
  char line[512];
  size_t n = aqi_record_to_line(rec, len, &long_tags, line, sizeof(line));
  TEST_ASSERT_TRUE(n > 0);
  TEST_ASSERT_TRUE(n < 400); // leaves margin
}

void test_health_matches_spec_example()
{
  aqi_health_t h = {1797150540, -58, 151208, 122880, 86400, 0, 3, 0, 0, 1797064140, false};
  uint8_t rec[AQI_REC_MAX];
  size_t len = aqi_encode_health(&h, rec, sizeof(rec));
  TEST_ASSERT_EQUAL(37, len);
  char line[512];
  TEST_ASSERT_TRUE(aqi_record_to_line(rec, len, &TAGS, line, sizeof(line)) > 0);
  TEST_ASSERT_EQUAL_STRING("health,dev=a1b2c3d4e5f6,loc=bedroom,hw=sps-co2-bme rssi=-58i,heap=151208i,heap_min=122880i,"
                           "up=86400i,cache=0i,boot=3i,fw=\"0.2.0\",sps_st=0i,sens_rst=0i,co2_cal=1797064140i,"
                           "co2_asc=false 1797150540\n",
                           line);
}

void test_health_optional_fields_left_out()
{
  aqi_health_t h = {100, -70, 1, 1, 1, 1, 1, AQI_SPS_ST_NONE, 2, 0, true};
  uint8_t rec[AQI_REC_MAX];
  size_t len = aqi_encode_health(&h, rec, sizeof(rec));
  char line[512];
  TEST_ASSERT_TRUE(aqi_record_to_line(rec, len, &TAGS, line, sizeof(line)) > 0);
  TEST_ASSERT_NULL(strstr(line, "sps_st"));
  TEST_ASSERT_NULL(strstr(line, "co2_cal"));
  TEST_ASSERT_NOT_NULL(strstr(line, "sens_rst=2i,co2_asc=true 100\n"));
}

void test_invalid_records_rejected()
{
  uint8_t rec[AQI_REC_MAX] = {};
  char line[512];
  TEST_ASSERT_EQUAL(0, aqi_record_to_line(rec, 0, &TAGS, line, sizeof(line)));
  rec[0] = 1; // outdoor air layout
  TEST_ASSERT_EQUAL(0, aqi_record_to_line(rec, 13, &TAGS, line, sizeof(line)));
  rec[0] = 99;
  TEST_ASSERT_EQUAL(0, aqi_record_to_line(rec, 30, &TAGS, line, sizeof(line)));
  rec[0] = AQI_REC_AIR;
  TEST_ASSERT_EQUAL(0, aqi_record_to_line(rec, 40, &TAGS, line, sizeof(line))); // wrong length
  rec[6] = PM_OK; // pm_state ok but no PM block
  TEST_ASSERT_EQUAL(0, aqi_record_to_line(rec, 30, &TAGS, line, sizeof(line)));
  rec[6] = 3; // unknown pm_state
  TEST_ASSERT_EQUAL(0, aqi_record_to_line(rec, 30, &TAGS, line, sizeof(line)));
  rec[0] = AQI_REC_HEALTH;
  TEST_ASSERT_EQUAL(0, aqi_record_to_line(rec, 26, &TAGS, line, sizeof(line))); // outdoor health length
}

void test_small_buffers()
{
  aqi_point_t p = sample_point();
  uint8_t rec[AQI_REC_MAX];
  TEST_ASSERT_EQUAL(0, aqi_encode_air(&p, 1, rec, 49));
  size_t len = aqi_encode_air(&p, 1, rec, sizeof(rec));
  char line[64];
  TEST_ASSERT_EQUAL(0, aqi_record_to_line(rec, len, &TAGS, line, sizeof(line)));
}

int main()
{
  UNITY_BEGIN();
  RUN_TEST(test_air_full_matches_spec_example);
  RUN_TEST(test_air_without_pm_matches_spec_example);
  RUN_TEST(test_air_groups_left_out);
  RUN_TEST(test_air_env_without_iaq_and_negative_temp);
  RUN_TEST(test_air_values_clamped);
  RUN_TEST(test_longest_line_fits);
  RUN_TEST(test_health_matches_spec_example);
  RUN_TEST(test_health_optional_fields_left_out);
  RUN_TEST(test_invalid_records_rejected);
  RUN_TEST(test_small_buffers);
  return UNITY_END();
}

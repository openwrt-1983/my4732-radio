/**
 * @file test_main.cpp
 * @brief 天气解析器单元测试（native + Unity；docs/日历天气方案.md §2.2 互审 P1-8）
 *
 * 样本：test/samples/（itboy 真实响应 4028B / HTML 门户劫持页 / 截断 JSON）。
 * 运行：pio test -e native -f test_weather_parse
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "WeatherParse.h"
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

/* ---- 样本文件定位（native 工作目录不确定，多候选探测） ---- */
static char *load_sample(const char *name)
{
    static const char *cand[] = {
        "test/samples/%s",
        "../../test/samples/%s",
        "../../../test/samples/%s",
        "../../../samples/%s",
    };
    char path[512];
    for (int i = 0; i < 4; i++)
    {
        snprintf(path, sizeof(path), cand[i], name);
        FILE *f = fopen(path, "rb");
        if (f)
        {
            fseek(f, 0, SEEK_END);
            long n = ftell(f);
            fseek(f, 0, SEEK_SET);
            char *buf = (char *)malloc(n + 1);
            size_t rd = fread(buf, 1, n, f);
            fclose(f);
            buf[rd] = 0;
            return buf;
        }
    }
    return NULL;
}

void test_itboy_real_sample(void)
{
    char *s = load_sample("itboy_101090601.json");
    TEST_ASSERT_NOT_NULL(s);
    WeatherStatus st = {};
    int rc = weather_parse_itboy(s, strlen(s), &st);
    free(s);
    TEST_ASSERT_EQUAL_INT(WPARSE_OK, rc);
    TEST_ASSERT_EQUAL_STRING("廊坊市", st.city);
    TEST_ASSERT_EQUAL_INT16(271, st.tempNow); /* 27.1℃ */
    TEST_ASSERT_EQUAL_UINT8(43, st.humidity);
    TEST_ASSERT_EQUAL_INT16(6, st.pm25);
    TEST_ASSERT_EQUAL_STRING("优", st.quality);
    TEST_ASSERT_EQUAL_STRING("西北风", st.windFx);
    TEST_ASSERT_EQUAL_UINT8(1, st.windFl);
    TEST_ASSERT_EQUAL_STRING("多云", st.textNow);
    TEST_ASSERT_EQUAL_INT(WICON_PARTLY_CLOUDY_DAY, st.iconNow);
    /* 3 日预报 */
    for (int i = 0; i < 3; i++)
        TEST_ASSERT_EQUAL_INT16(2026, st.days[i].dateY);
    TEST_ASSERT_EQUAL_UINT8(9, st.days[0].dateM);
    TEST_ASSERT_EQUAL_UINT8(27, st.days[0].dateD);
    TEST_ASSERT_EQUAL_UINT8(0, st.days[0].week); /* 星期日 */
    TEST_ASSERT_EQUAL_UINT8(1, st.days[1].week);
    TEST_ASSERT_EQUAL_INT16(270, st.days[0].tMax); /* 高温 27℃ */
    TEST_ASSERT_EQUAL_INT16(180, st.days[0].tMin);
    TEST_ASSERT_EQUAL_INT16(250, st.days[1].tMax);
    /* 对时兜底 epoch：2026-09-27 14:40 CST = 06:40 UTC = 1790491200（2026-01-01=1767225600 推得） */
    TEST_ASSERT_TRUE(st.dataEpoch > 1790400000UL && st.dataEpoch < 1790550000UL);
    TEST_ASSERT_TRUE(st.timeFromItboy);
}

void test_itboy_bad_json_portal(void)
{
    char *s = load_sample("portal_page.html");
    TEST_ASSERT_NOT_NULL(s);
    WeatherStatus st = {};
    int rc = weather_parse_itboy(s, strlen(s), &st);
    free(s);
    TEST_ASSERT_EQUAL_INT(WPARSE_BAD_JSON, rc);
}

void test_itboy_truncated(void)
{
    char *s = load_sample("truncated.json");
    TEST_ASSERT_NOT_NULL(s);
    WeatherStatus st = {};
    int rc = weather_parse_itboy(s, strlen(s), &st);
    free(s);
    TEST_ASSERT_TRUE(rc == WPARSE_BAD_JSON || rc == WPARSE_NO_FIELDS);
}

void test_itboy_empty_fields(void)
{
    WeatherStatus st = {};
    const char *s1 = "{}";
    const char *s2 = "{\"status\":500}";
    const char *s3 = "{\"status\":200,\"cityInfo\":{\"city\":\"x\"},\"data\":{}}";
    TEST_ASSERT_EQUAL_INT(WPARSE_NO_FIELDS, weather_parse_itboy(s1, strlen(s1), &st));
    TEST_ASSERT_EQUAL_INT(WPARSE_NO_FIELDS, weather_parse_itboy(s2, strlen(s2), &st));
    /* 有城市但无 forecast */
    TEST_ASSERT_EQUAL_INT(WPARSE_NO_FIELDS, weather_parse_itboy(s3, strlen(s3), &st));
    /* 首字符预检：数组/字符串开头直接判非 JSON */
    const char *s4 = "[1,2,3]";
    TEST_ASSERT_EQUAL_INT(WPARSE_BAD_JSON, weather_parse_itboy(s4, strlen(s4), &st));
}

void test_openmeteo_synthetic(void)
{
    const char *j =
        "{\"latitude\":39.54,\"longitude\":116.68,"
        "\"current\":{\"temperature_2m\":18.4,\"relative_humidity_2m\":52,"
        "\"apparent_temperature\":17.9,\"weather_code\":3},"
        "\"daily\":{\"time\":[\"2026-09-27\",\"2026-09-28\",\"2026-09-29\",\"2026-09-30\"],"
        "\"weather_code\":[3,61,95,0],"
        "\"temperature_2m_max\":[24.1,20.5,17.0,19.2],"
        "\"temperature_2m_min\":[12.8,11.0,8.3,9.5]}}";
    WeatherStatus st = {};
    TEST_ASSERT_EQUAL_INT(WPARSE_OK, weather_parse_openmeteo(j, strlen(j), &st));
    TEST_ASSERT_EQUAL_INT16(184, st.tempNow);
    TEST_ASSERT_EQUAL_UINT8(52, st.humidity);
    TEST_ASSERT_EQUAL_INT16(179, st.feelsLike);
    TEST_ASSERT_EQUAL_INT(WICON_CLOUDY, st.iconNow);
    TEST_ASSERT_EQUAL_STRING("阴", st.textNow);
    /* 只取前 3 日（第 4 天 9-30 code 0 不入库） */
    TEST_ASSERT_EQUAL_INT16(2026, st.days[2].dateY);
    TEST_ASSERT_EQUAL_UINT8(29, st.days[2].dateD);
    TEST_ASSERT_EQUAL_INT(WICON_THUNDERSTORMS, st.days[2].icon); /* code 95 */
    TEST_ASSERT_EQUAL_INT16(170, st.days[2].tMax);
    TEST_ASSERT_EQUAL_INT16(83, st.days[2].tMin);
}

void test_icon_from_type(void)
{
    TEST_ASSERT_EQUAL_INT(WICON_CLEAR_DAY, weather_icon_from_type("晴", false));
    TEST_ASSERT_EQUAL_INT(WICON_CLEAR_NIGHT, weather_icon_from_type("晴", true));
    TEST_ASSERT_EQUAL_INT(WICON_PARTLY_CLOUDY_DAY, weather_icon_from_type("多云", false));
    TEST_ASSERT_EQUAL_INT(WICON_PARTLY_CLOUDY_NIGHT, weather_icon_from_type("多云", true));
    TEST_ASSERT_EQUAL_INT(WICON_CLOUDY, weather_icon_from_type("阴", false));
    /* 长词优先：雷阵雨伴有冰雹不能被"阵雨"抢先 */
    TEST_ASSERT_EQUAL_INT(WICON_THUNDERSTORMS, weather_icon_from_type("雷阵雨伴有冰雹", false));
    TEST_ASSERT_EQUAL_INT(WICON_THUNDERSTORMS, weather_icon_from_type("雷阵雨", false));
    TEST_ASSERT_EQUAL_INT(WICON_RAIN, weather_icon_from_type("阵雨", false));
    TEST_ASSERT_EQUAL_INT(WICON_RAIN, weather_icon_from_type("小雨", false));
    TEST_ASSERT_EQUAL_INT(WICON_EXTREME_RAIN, weather_icon_from_type("大暴雨", false));
    TEST_ASSERT_EQUAL_INT(WICON_EXTREME_RAIN, weather_icon_from_type("特大暴雨", false));
    TEST_ASSERT_EQUAL_INT(WICON_SLEET, weather_icon_from_type("雨夹雪", false));
    TEST_ASSERT_EQUAL_INT(WICON_SLEET, weather_icon_from_type("冻雨", false));
    TEST_ASSERT_EQUAL_INT(WICON_SNOW, weather_icon_from_type("小雪", false));
    TEST_ASSERT_EQUAL_INT(WICON_EXTREME_SNOW, weather_icon_from_type("暴雪", false));
    TEST_ASSERT_EQUAL_INT(WICON_FOG, weather_icon_from_type("雾", false));
    TEST_ASSERT_EQUAL_INT(WICON_HAZE, weather_icon_from_type("霾", false));
    TEST_ASSERT_EQUAL_INT(WICON_DUST, weather_icon_from_type("扬沙", false));
    TEST_ASSERT_EQUAL_INT(WICON_DUST, weather_icon_from_type("强沙尘暴", false));
    TEST_ASSERT_EQUAL_INT(WICON_NOT_AVAILABLE, weather_icon_from_type("龙卷风", false));
    TEST_ASSERT_EQUAL_INT(WICON_NOT_AVAILABLE, weather_icon_from_type("", false));
    TEST_ASSERT_EQUAL_INT(WICON_NOT_AVAILABLE, weather_icon_from_type(NULL, false));
}

void test_icon_from_wmo(void)
{
    const char *txt = NULL;
    TEST_ASSERT_EQUAL_INT(WICON_CLEAR_DAY, weather_icon_from_wmo(0, false, &txt));
    TEST_ASSERT_EQUAL_STRING("晴", txt);
    TEST_ASSERT_EQUAL_INT(WICON_CLEAR_NIGHT, weather_icon_from_wmo(0, true, NULL));
    TEST_ASSERT_EQUAL_INT(WICON_PARTLY_CLOUDY_DAY, weather_icon_from_wmo(2, false, NULL));
    TEST_ASSERT_EQUAL_INT(WICON_CLOUDY, weather_icon_from_wmo(3, false, NULL));
    TEST_ASSERT_EQUAL_INT(WICON_FOG, weather_icon_from_wmo(45, false, NULL));
    TEST_ASSERT_EQUAL_INT(WICON_RAIN, weather_icon_from_wmo(61, false, NULL));
    TEST_ASSERT_EQUAL_INT(WICON_EXTREME_RAIN, weather_icon_from_wmo(65, false, NULL));
    TEST_ASSERT_EQUAL_INT(WICON_SLEET, weather_icon_from_wmo(66, false, NULL));
    TEST_ASSERT_EQUAL_INT(WICON_SNOW, weather_icon_from_wmo(71, false, NULL));
    TEST_ASSERT_EQUAL_INT(WICON_EXTREME_SNOW, weather_icon_from_wmo(75, false, NULL));
    TEST_ASSERT_EQUAL_INT(WICON_THUNDERSTORMS, weather_icon_from_wmo(95, false, NULL));
    TEST_ASSERT_EQUAL_INT(WICON_NOT_AVAILABLE, weather_icon_from_wmo(42, false, NULL));
}

void test_ymd_weekday(void)
{
    int16_t y;
    uint8_t m, d;
    TEST_ASSERT_TRUE(weather_parse_ymd("2026-09-27", &y, &m, &d));
    TEST_ASSERT_EQUAL_INT16(2026, y);
    TEST_ASSERT_EQUAL_UINT8(9, m);
    TEST_ASSERT_EQUAL_UINT8(27, d);
    TEST_ASSERT_FALSE(weather_parse_ymd("2026/09/27", &y, &m, &d));
    TEST_ASSERT_FALSE(weather_parse_ymd("1899-12-31", &y, &m, &d));
    TEST_ASSERT_EQUAL_UINT8(0, weather_day_of_week(2026, 9, 27));  /* 周日 */
    TEST_ASSERT_EQUAL_UINT8(4, weather_day_of_week(2026, 10, 1));  /* 周四 */
    TEST_ASSERT_EQUAL_UINT8(4, weather_day_of_week(2026, 10, 8));  /* 国庆假期末周四 */
    TEST_ASSERT_EQUAL_UINT8(0, weather_day_of_week(2027, 2, 7));   /* 2027-02-07 周日 */
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_itboy_real_sample);
    RUN_TEST(test_itboy_bad_json_portal);
    RUN_TEST(test_itboy_truncated);
    RUN_TEST(test_itboy_empty_fields);
    RUN_TEST(test_openmeteo_synthetic);
    RUN_TEST(test_icon_from_type);
    RUN_TEST(test_icon_from_wmo);
    RUN_TEST(test_ymd_weekday);
    return UNITY_END();
}

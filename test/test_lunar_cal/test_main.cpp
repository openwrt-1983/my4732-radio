/**
 * @file test_main.cpp
 * @brief 农历/节气/节日单元测试（native + Unity；docs/日历天气方案.md §5 互审 P0-2/P2-16）
 *
 * 锚点来源：权威万年历常识日期（2026/2027 春节、2025 闰六月、2023 闰二月、
 * 2026 全年节气对照解码验证表）。运行：pio test -e native -f test_lunar_cal
 */
#include <string.h>
#include "LunarCal.h"
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

static struct LunarDate ld_of(int y, int m, int d)
{
    struct LunarDate ld = {0, 0, 0, 0};
    lunar_from_solar(y, (uint8_t)m, (uint8_t)d, &ld);
    return ld;
}

void test_boundaries(void)
{
    struct LunarDate ld;
    TEST_ASSERT_FALSE(lunar_from_solar(1899, 12, 31, &ld));
    TEST_ASSERT_FALSE(lunar_from_solar(1900, 1, 30, &ld));
    TEST_ASSERT_TRUE(lunar_from_solar(1900, 1, 31, &ld)); /* 基准日=正月初一 */
    TEST_ASSERT_EQUAL_INT16(1900, ld.year);
    TEST_ASSERT_EQUAL_UINT8(1, ld.month);
    TEST_ASSERT_EQUAL_UINT8(1, ld.day);
    TEST_ASSERT_FALSE(lunar_from_solar(2101, 6, 1, &ld));
    TEST_ASSERT_NULL(lunar_term_name(2101, 3, 1));
    TEST_ASSERT_NULL(lunar_term_name(2026, 13, 1));
    /* 越界防御：不能写 out */
    ld = ld_of(1800, 5, 5);
    TEST_ASSERT_EQUAL_INT16(0, ld.year);
}

void test_spring_festival(void)
{
    struct LunarDate ld = ld_of(2026, 2, 17);
    TEST_ASSERT_EQUAL_INT16(2026, ld.year);
    TEST_ASSERT_EQUAL_UINT8(1, ld.month);
    TEST_ASSERT_EQUAL_UINT8(1, ld.day);
    TEST_ASSERT_EQUAL_UINT8(0, ld.leap);
    TEST_ASSERT_EQUAL_STRING("春节", lunar_festival(2026, 2, 17));

    ld = ld_of(2027, 2, 6);
    TEST_ASSERT_EQUAL_UINT8(1, ld.month);
    TEST_ASSERT_EQUAL_UINT8(1, ld.day);
    TEST_ASSERT_EQUAL_STRING("春节", lunar_festival(2027, 2, 6));
}

void test_mid_autumn_and_today(void)
{
    struct LunarDate ld = ld_of(2026, 9, 25);
    TEST_ASSERT_EQUAL_UINT8(8, ld.month);
    TEST_ASSERT_EQUAL_UINT8(15, ld.day);
    TEST_ASSERT_EQUAL_STRING("中秋节", lunar_festival(2026, 9, 25));

    ld = ld_of(2026, 9, 27); /* 方案文档示例日：八月十七 */
    char txt[24];
    lunar_date_text(&ld, txt, sizeof(txt));
    TEST_ASSERT_EQUAL_STRING("八月十七", txt);
    TEST_ASSERT_NULL(lunar_festival(2026, 9, 27));
}

void test_leap_months(void)
{
    /* 2025 闰六月（7-25 起）；2023 闰二月（3-22 起） */
    struct LunarDate ld = ld_of(2025, 7, 25);
    TEST_ASSERT_EQUAL_UINT8(6, ld.month);
    TEST_ASSERT_EQUAL_UINT8(1, ld.day);
    TEST_ASSERT_EQUAL_UINT8(1, ld.leap);
    char txt[24];
    lunar_date_text(&ld, txt, sizeof(txt));
    TEST_ASSERT_EQUAL_STRING("闰六月", txt); /* 初一并月名 */

    ld = ld_of(2025, 7, 24); /* 闰月前一天=平六月的最后一天 */
    TEST_ASSERT_EQUAL_UINT8(6, ld.month);
    TEST_ASSERT_EQUAL_UINT8(0, ld.leap);

    ld = ld_of(2023, 3, 22);
    TEST_ASSERT_EQUAL_UINT8(2, ld.month);
    TEST_ASSERT_EQUAL_UINT8(1, ld.day);
    TEST_ASSERT_EQUAL_UINT8(1, ld.leap);
}

void test_terms_2026(void)
{
    /* 对照解码表（2026 全年，组内 m1/d1/m2/d2 与权威万年历一致） */
    TEST_ASSERT_EQUAL_STRING("小寒", lunar_term_name(2026, 1, 5));
    TEST_ASSERT_EQUAL_STRING("大寒", lunar_term_name(2026, 1, 20));
    TEST_ASSERT_EQUAL_STRING("立春", lunar_term_name(2026, 2, 4));
    TEST_ASSERT_EQUAL_STRING("雨水", lunar_term_name(2026, 2, 18));
    TEST_ASSERT_EQUAL_STRING("惊蛰", lunar_term_name(2026, 3, 5));
    TEST_ASSERT_EQUAL_STRING("春分", lunar_term_name(2026, 3, 20));
    TEST_ASSERT_EQUAL_STRING("清明", lunar_term_name(2026, 4, 5));
    TEST_ASSERT_EQUAL_STRING("谷雨", lunar_term_name(2026, 4, 20));
    TEST_ASSERT_EQUAL_STRING("立夏", lunar_term_name(2026, 5, 5));
    TEST_ASSERT_EQUAL_STRING("小满", lunar_term_name(2026, 5, 21));
    TEST_ASSERT_EQUAL_STRING("芒种", lunar_term_name(2026, 6, 5));
    TEST_ASSERT_EQUAL_STRING("夏至", lunar_term_name(2026, 6, 21));
    TEST_ASSERT_EQUAL_STRING("小暑", lunar_term_name(2026, 7, 7));
    TEST_ASSERT_EQUAL_STRING("大暑", lunar_term_name(2026, 7, 23));
    TEST_ASSERT_EQUAL_STRING("立秋", lunar_term_name(2026, 8, 7));
    TEST_ASSERT_EQUAL_STRING("处暑", lunar_term_name(2026, 8, 23));
    TEST_ASSERT_EQUAL_STRING("白露", lunar_term_name(2026, 9, 7));
    TEST_ASSERT_EQUAL_STRING("秋分", lunar_term_name(2026, 9, 23));
    TEST_ASSERT_EQUAL_STRING("寒露", lunar_term_name(2026, 10, 8));
    TEST_ASSERT_EQUAL_STRING("霜降", lunar_term_name(2026, 10, 23));
    TEST_ASSERT_EQUAL_STRING("立冬", lunar_term_name(2026, 11, 7));
    TEST_ASSERT_EQUAL_STRING("小雪", lunar_term_name(2026, 11, 22));
    TEST_ASSERT_EQUAL_STRING("大雪", lunar_term_name(2026, 12, 7));
    TEST_ASSERT_EQUAL_STRING("冬至", lunar_term_name(2026, 12, 22));
    /* 非节气日 */
    TEST_ASSERT_NULL(lunar_term_name(2026, 9, 27));
}

void test_festivals(void)
{
    TEST_ASSERT_EQUAL_STRING("元旦", lunar_festival(2026, 1, 1));
    TEST_ASSERT_EQUAL_STRING("劳动节", lunar_festival(2026, 5, 1));
    TEST_ASSERT_EQUAL_STRING("国庆节", lunar_festival(2026, 10, 1));
    TEST_ASSERT_EQUAL_STRING("端午节", lunar_festival(2026, 6, 19)); /* 五月初五 */
    TEST_ASSERT_EQUAL_STRING("除夕", lunar_festival(2027, 2, 5));    /* 2027-02-06 春节前夜 */
    TEST_ASSERT_EQUAL_STRING("元宵节", lunar_festival(2026, 3, 3));  /* 正月十五 */
    TEST_ASSERT_EQUAL_STRING("重阳节", lunar_festival(2026, 10, 18));/* 九月初九（八月 29 天推得） */
    TEST_ASSERT_NULL(lunar_festival(2026, 9, 27));
}

void test_weekday_and_month(void)
{
    TEST_ASSERT_EQUAL_UINT8(0, lunar_weekday(2026, 9, 27)); /* 周日 */
    TEST_ASSERT_EQUAL_UINT8(4, lunar_weekday(2026, 10, 1)); /* 周四 */
    TEST_ASSERT_EQUAL_UINT8(1, lunar_weekday(2024, 1, 1));  /* 2024 元旦周一 */
    TEST_ASSERT_EQUAL_UINT8(28, solar_month_days(2026, 2));
    TEST_ASSERT_EQUAL_UINT8(29, solar_month_days(2028, 2));
    TEST_ASSERT_EQUAL_UINT8(31, solar_month_days(2026, 10));
    TEST_ASSERT_EQUAL_UINT8(30, solar_month_days(2026, 9));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_boundaries);
    RUN_TEST(test_spring_festival);
    RUN_TEST(test_mid_autumn_and_today);
    RUN_TEST(test_leap_months);
    RUN_TEST(test_terms_2026);
    RUN_TEST(test_festivals);
    RUN_TEST(test_weekday_and_month);
    return UNITY_END();
}

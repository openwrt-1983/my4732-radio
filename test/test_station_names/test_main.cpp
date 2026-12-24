/**
 * @file test_main.cpp
 * @brief StationNames.h 频率→台名二分查表单测（native；配置文件支持 v2.1）
 */
#include <unity.h>
#include "../../../../lib/Radio/StationNames.h"

void setUp(void) {}
void tearDown(void) {}

void test_first_entry(void)     /* 表首条 */
{
    TEST_ASSERT_EQUAL_STRING("北京人民广播电台文艺广播", radio_station_name(87600));
}

void test_last_entry(void)      /* 表末条（异常行修正并入的 108.0MHz） */
{
    TEST_ASSERT_EQUAL_STRING("廊坊人民广播电台戏曲曲艺频道", radio_station_name(108000));
}

void test_middle_entry(void)
{
    TEST_ASSERT_EQUAL_STRING("保定燕赵之声", radio_station_name(94500));
}

void test_miss_below(void)      /* 下界外未命中 */
{
    TEST_ASSERT_NULL(radio_station_name(87500));
}

void test_miss_non_grid(void)   /* 非网格频点未命中（二分正确性） */
{
    TEST_ASSERT_NULL(radio_station_name(94550));
    TEST_ASSERT_NULL(radio_station_name(99999));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_first_entry);
    RUN_TEST(test_last_entry);
    RUN_TEST(test_middle_entry);
    RUN_TEST(test_miss_below);
    RUN_TEST(test_miss_non_grid);
    return UNITY_END();
}

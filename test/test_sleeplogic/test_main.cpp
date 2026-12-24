/**
 * @file test_main.cpp
 * @brief 定时休眠纯逻辑单元测试（native + Unity；直接 include SleepTimerLogic.h）
 *
 * 运行：pio test -e native（必须显式指定 -e）
 * 覆盖（方案 §7，互审 P1-2 补闭环）：到点/未到点/未 armed/零时长/millis 回绕边界。
 */
#include <stdint.h>
#include <unity.h>
#include "../../../../lib/SleepTimer/SleepTimerLogic.h"

void setUp(void) {}
void tearDown(void) {}

void test_not_armed_never_fires(void)
{
    TEST_ASSERT_FALSE(sleep_should_fire(false, 0, 3600000, 60));
    TEST_ASSERT_FALSE(sleep_should_fire(false, 0, 4000000000u, 60));
}

void test_zero_minutes_never_fires(void)
{
    TEST_ASSERT_FALSE(sleep_should_fire(true, 0, 999999, 0));
}

void test_deadline(void)
{
    /* 1 小时档：3599.999s 未到、3600s 恰到 */
    TEST_ASSERT_FALSE(sleep_should_fire(true, 1000, 1000 + 3600000u - 1, 60));
    TEST_ASSERT_TRUE(sleep_should_fire(true, 1000, 1000 + 3600000u, 60));
    TEST_ASSERT_TRUE(sleep_should_fire(true, 1000, 1000 + 3600000u + 1, 60));
    /* 1 分钟档 */
    TEST_ASSERT_FALSE(sleep_should_fire(true, 0, 59999, 1));
    TEST_ASSERT_TRUE(sleep_should_fire(true, 0, 60000, 1));
}

void test_millis_wraparound(void)
{
    /* startMs 邻近 2^32：无符号减法回绕后经过时长仍正确（49.7 天边界） */
    uint32_t start = 0xFFFFFFFFu - 1000u; /* 起点距回绕 1s */
    TEST_ASSERT_FALSE(sleep_should_fire(true, start, start + 59999u, 1));
    TEST_ASSERT_TRUE(sleep_should_fire(true, start, start + 60000u, 1));
    TEST_ASSERT_TRUE(sleep_should_fire(true, start, start + 3600000u, 60));
    /* 完全跨缝：start 距回绕 256ms，now=回绕后 59744 → 经过恰 60000ms（1 分钟档到点） */
    TEST_ASSERT_TRUE(sleep_should_fire(true, 0xFFFFFF00u, 0xFFFFFF00u + 60000u, 1));
    /* 跨缝但未到点：经过仅 1256ms */
    TEST_ASSERT_FALSE(sleep_should_fire(true, 0xFFFFFF00u, 1000, 1));
}

void test_large_minutes(void)
{
    /* 3 小时档（3h=10,800,000ms < 2^31，无符号乘法安全） */
    TEST_ASSERT_FALSE(sleep_should_fire(true, 0, 10799999u, 180));
    TEST_ASSERT_TRUE(sleep_should_fire(true, 0, 10800000u, 180));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_not_armed_never_fires);
    RUN_TEST(test_zero_minutes_never_fires);
    RUN_TEST(test_deadline);
    RUN_TEST(test_millis_wraparound);
    RUN_TEST(test_large_minutes);
    return UNITY_END();
}

/* 闹钟纯逻辑单元测试（native + Unity；直接 include AlarmClockLogic.h）
 * 覆盖：alarmNextTrigger（过点+24h / days 掩码 / lastFireTs 时刻比较 P0-3 /
 *       tz 无效 / 仅一次）、alarmTimeValid、alarmSnoozeMinAt。
 * 时区无关：midnight/nowSecOfDay 由测试构造传入。 */
#include <stdint.h>
#include <unity.h>
#include "../../../../lib/AlarmClock/AlarmClockLogic.h"

void setUp(void) {}
void tearDown(void) {}

/* 一天基点：取 alarmTimeValid 区间内的任意 epoch 作"今天本地 0 点"。
 * 纯逻辑层不做日历换算——midnight 由调用方给，这里用一致基线 T0。
 * 周四=4（bit4 入 days 掩码 0x10）。 */
static const uint32_t T0 = 1790000000UL; /* 2026-09 区间，落在 EPOCH_MIN/MAX 内 */
static int WD = 4; /* 测试假定今天周四 */

void test_time_valid(void)
{
    TEST_ASSERT_TRUE(alarmTimeValid(1546300800UL, 1));   /* 2019-01-01 下界 */
    TEST_ASSERT_TRUE(alarmTimeValid(1790000000UL, 1));
    TEST_ASSERT_FALSE(alarmTimeValid(1546300799UL, 1));  /* 早于下界 */
    TEST_ASSERT_FALSE(alarmTimeValid(1790000000UL, 0));  /* tz 未设 */
    TEST_ASSERT_FALSE(alarmTimeValid(0, 1));
}

void test_everyday_before_target(void)
{
    /* 现在 06:00，目标 07:00 → 今天 07:00 */
    uint32_t next = alarmNextTrigger(7, 0, 0x7F, T0, 6 * 3600, WD, 1, 0);
    TEST_ASSERT_EQUAL_UINT32(T0 + 7 * 3600, next);
}

void test_everyday_after_target(void)
{
    /* 现在 08:00，目标 07:00 → 明天 07:00（P0-3 修正核心：跨日仍臂） */
    uint32_t next = alarmNextTrigger(7, 0, 0x7F, T0, 8 * 3600, WD, 1, 0);
    TEST_ASSERT_EQUAL_UINT32(T0 + 86400 + 7 * 3600, next);
}

void test_lastfire_guard_allows_tomorrow(void)
{
    /* P0-3：今早 07:00 已响（last=T0+7h+120s），现在 08:00 算出明天 07:00 → 放行 */
    uint32_t last = T0 + 7 * 3600 + 120;
    uint32_t next = alarmNextTrigger(7, 0, 0x7F, T0, 8 * 3600, WD, 1, last);
    TEST_ASSERT_EQUAL_UINT32(T0 + 86400 + 7 * 3600, next);
}

void test_lastfire_guard_blocks_retrigger(void)
{
    /* 掩码模式：今天 07:00 已触发过（last），现在 06:59 重算 → 今天的 next 被跳过、
     * 臂明天（continue 语义，"每天"跨日成立）；仅一次模式才整臂禁用 */
    uint32_t last = T0 + 7 * 3600 + 30;
    uint32_t next = alarmNextTrigger(7, 0, 0x7F, T0, 6 * 3600 + 59 * 60 + 30, WD, 1, last);
    TEST_ASSERT_EQUAL_UINT32(T0 + 86400 + 7 * 3600, next);
    /* 仅一次：next(明天 07:30) <= last+60 才禁用——构造"该时刻刚触发过"：last=next 时刻 */
    uint32_t fired = T0 + 86400 + 7 * 3600 + 1800;
    next = alarmNextTrigger(7, 30, 0, T0 + 86400, 7 * 3600, WD, 1, fired);
    TEST_ASSERT_EQUAL_UINT32(0, next);
}

void test_days_mask(void)
{
    /* 今天周四(4)，目标未过：days 只有周五(5)/周六(6) → 明天 07:00 */
    uint32_t next = alarmNextTrigger(7, 0, 0x20 | 0x40, T0, 6 * 3600, WD, 1, 0);
    TEST_ASSERT_EQUAL_UINT32(T0 + 86400 + 7 * 3600, next);
    /* days 只有今天(4) → 今天 */
    next = alarmNextTrigger(7, 0, 0x10, T0, 6 * 3600, WD, 1, 0);
    TEST_ASSERT_EQUAL_UINT32(T0 + 7 * 3600, next);
    /* days 只有今天但已过点、且无后续命中日 → 0（掩码 7 天无命中） */
    next = alarmNextTrigger(7, 0, 0x10, T0, 8 * 3600, WD, 1, 0);
    TEST_ASSERT_EQUAL_UINT32(0, next);
}

void test_once_mode(void)
{
    /* 仅一次：未过点 → 今天；已过 → 明天 */
    uint32_t next = alarmNextTrigger(7, 30, 0, T0, 7 * 3600, WD, 1, 0);
    TEST_ASSERT_EQUAL_UINT32(T0 + 7 * 3600 + 1800, next);
    next = alarmNextTrigger(7, 30, 0, T0, 8 * 3600, WD, 1, 0);
    TEST_ASSERT_EQUAL_UINT32(T0 + 86400 + 7 * 3600 + 1800, next);
}

void test_invalid_inputs(void)
{
    TEST_ASSERT_EQUAL_UINT32(0, alarmNextTrigger(24, 0, 0x7F, T0, 0, WD, 1, 0));
    TEST_ASSERT_EQUAL_UINT32(0, alarmNextTrigger(7, 60, 0x7F, T0, 0, WD, 1, 0));
    TEST_ASSERT_EQUAL_UINT32(0, alarmNextTrigger(7, 0, 0x7F, T0, 0, WD, 0, 0)); /* tz 未设 */
}

void test_snooze_table(void)
{
    TEST_ASSERT_EQUAL_UINT8(1, alarmSnoozeMinAt(0));
    TEST_ASSERT_EQUAL_UINT8(5, alarmSnoozeMinAt(1));
    TEST_ASSERT_EQUAL_UINT8(10, alarmSnoozeMinAt(2));
    TEST_ASSERT_EQUAL_UINT8(5, alarmSnoozeMinAt(9)); /* 越界回默认 */
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_time_valid);
    RUN_TEST(test_everyday_before_target);
    RUN_TEST(test_everyday_after_target);
    RUN_TEST(test_lastfire_guard_allows_tomorrow);
    RUN_TEST(test_lastfire_guard_blocks_retrigger);
    RUN_TEST(test_days_mask);
    RUN_TEST(test_once_mode);
    RUN_TEST(test_invalid_inputs);
    RUN_TEST(test_snooze_table);
    return UNITY_END();
}

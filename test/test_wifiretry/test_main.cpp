/**
 * @file test_main.cpp
 * @brief WiFi 连接快速失败判定单测（native + Unity）
 *
 * 覆盖：沉降窗（迟到事件不采信）、hold 窗、terminalMs=0 不判、millis 回绕、
 * 原因码终态表。运行：pio test -e native -f test_wifiretry
 */
#include <unity.h>
#include "WifiRetryLogic.h"

void setUp(void) {}
void tearDown(void) {}

/* ---- 未观测到终态：永不判失败 ---- */
void test_no_terminal(void)
{
    TEST_ASSERT_FALSE(wrFailFastDue(0, 100000, WR_FAILFAST_HOLD_MS));
    TEST_ASSERT_FALSE(wrFailFastDueSince(0, 0, 100000, 2000, 300));
}

/* ---- hold 窗：事件后不足 holdMs 不判、恰到即判 ---- */
void test_hold_window(void)
{
    TEST_ASSERT_FALSE(wrFailFastDue(1000, 1299, 300));
    TEST_ASSERT_TRUE(wrFailFastDue(1000, 1300, 300));
    TEST_ASSERT_TRUE(wrFailFastDue(1000, 9000, 300));
}

/* ---- 沉降窗：尝试起点+2000ms 之前的事件不采信（上一轮扫描迟到）---- */
void test_settle_window(void)
{
    uint32_t start = 10000;
    /* 事件在起点+1000（沉降窗内）→ 不判，即使已经过了 hold */
    TEST_ASSERT_FALSE(wrFailFastDueSince(11000, start, 12000, 2000, 300));
    /* 事件恰在沉降窗边界 → 采信（再过 300ms 判） */
    TEST_ASSERT_FALSE(wrFailFastDueSince(12000, start, 12200, 2000, 300));
    TEST_ASSERT_TRUE(wrFailFastDueSince(12000, start, 12300, 2000, 300));
    /* 事件在沉降窗之后 → 正常按 hold 判 */
    TEST_ASSERT_TRUE(wrFailFastDueSince(13500, start, 13900, 2000, 300));
}

/* ---- millis 回绕：无符号差值仍正确 ---- */
void test_wrap(void)
{
    uint32_t tm = 0xFFFFF000u;
    TEST_ASSERT_FALSE(wrFailFastDue(tm, 0xFFFFF100u, 300));
    TEST_ASSERT_TRUE(wrFailFastDue(tm, 0xFFFFF200u, 300));
    /* 沉降窗跨回绕：起点 0xFFFFF900 + 2000ms → 边界 0x000000D0（溢出后） */
    TEST_ASSERT_FALSE(wrFailFastDueSince(0x00000040u, 0xFFFFF900u, 0x00000300u, 2000, 300));
    TEST_ASSERT_FALSE(wrFailFastDueSince(0x00000100u, 0xFFFFF900u, 0x00000150u, 2000, 300));
    TEST_ASSERT_TRUE(wrFailFastDueSince(0x00000100u, 0xFFFFF900u, 0x00000300u, 2000, 300));
}

/* ---- 终态原因分档：201/202 硬失败；203/15/204 软失败（需连续 2 次，见事件层）---- */
void test_reason_table(void)
{
    TEST_ASSERT_TRUE(wrReasonHard(201));  /* NO_AP_FOUND */
    TEST_ASSERT_TRUE(wrReasonHard(202));  /* AUTH_FAIL */
    TEST_ASSERT_FALSE(wrReasonHard(203));
    TEST_ASSERT_FALSE(wrReasonHard(15));

    TEST_ASSERT_TRUE(wrReasonSoft(203));  /* ASSOC_FAIL */
    TEST_ASSERT_TRUE(wrReasonSoft(15));   /* 4WAY_HANDSHAKE_TIMEOUT */
    TEST_ASSERT_TRUE(wrReasonSoft(204));  /* HANDSHAKE_TIMEOUT */
    TEST_ASSERT_FALSE(wrReasonSoft(201));

    TEST_ASSERT_TRUE(wrReasonTerminal(201));
    TEST_ASSERT_TRUE(wrReasonTerminal(204));
    TEST_ASSERT_FALSE(wrReasonTerminal(0));   /* UNSPECIFIED */
    TEST_ASSERT_FALSE(wrReasonTerminal(8));   /* ASSOC_LEAVE（主动断开） */
    TEST_ASSERT_FALSE(wrReasonTerminal(200)); /* BEACON_TIMEOUT（掉线，仍在重试） */
    TEST_ASSERT_FALSE(wrReasonTerminal(205)); /* CONNECTION_FAIL（连接中瞬态） */
}

/* ---- 生产常量本身可用（防宏改动后测试仍按旧字面量通过）---- */
void test_production_constants(void)
{
    uint32_t start = 10000;
    TEST_ASSERT_FALSE(wrFailFastDueSince(start + WR_FAILFAST_SETTLE_MS - 1, start,
                                         start + 99999, WR_FAILFAST_SETTLE_MS,
                                         WR_FAILFAST_HOLD_MS));
    TEST_ASSERT_TRUE(wrFailFastDueSince(start + WR_FAILFAST_SETTLE_MS, start,
                                        start + WR_FAILFAST_SETTLE_MS + WR_FAILFAST_HOLD_MS,
                                        WR_FAILFAST_SETTLE_MS, WR_FAILFAST_HOLD_MS));
}

/* ---- 软失败连击：窗内累加、窗外重计、跨回绕 ---- */
void test_soft_streak(void)
{
    TEST_ASSERT_EQUAL_UINT8(1, wrSoftStreakNext(0, 0, 1000, WR_SOFT_WINDOW_MS));
    TEST_ASSERT_EQUAL_UINT8(2, wrSoftStreakNext(1, 1000, 4000, WR_SOFT_WINDOW_MS));
    TEST_ASSERT_EQUAL_UINT8(3, wrSoftStreakNext(2, 4000, 9000, WR_SOFT_WINDOW_MS)); /* 恰 5s */
    TEST_ASSERT_EQUAL_UINT8(1, wrSoftStreakNext(3, 4000, 9001, WR_SOFT_WINDOW_MS)); /* 超窗 */
    /* 回绕：last=0xFFFFF000，now=0x00000100（差值 0x1100=4352 < 5000）→ 连击 */
    TEST_ASSERT_EQUAL_UINT8(2, wrSoftStreakNext(1, 0xFFFFF000u, 0x00000100u, WR_SOFT_WINDOW_MS));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_no_terminal);
    RUN_TEST(test_hold_window);
    RUN_TEST(test_settle_window);
    RUN_TEST(test_wrap);
    RUN_TEST(test_reason_table);
    RUN_TEST(test_production_constants);
    RUN_TEST(test_soft_streak);
    return UNITY_END();
}

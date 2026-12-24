/**
 * @file test_main.cpp
 * @brief 延时关网纯逻辑核单元测试（native + Unity，§17.15）
 *
 * 运行：pio test -e native
 * 覆盖：挂臂→到期 CLOSE、未到期 KEEP、条件拦截=KEEP 滑窗（绝不清锚——互审 P0-1
 * 语义钉死）、借位序列（借→滑→退→到期关）、他方接管 CANCEL、重复挂臂保留原期限
 * （P2-2）、显式取消、owner==NONE 可关、uint32 回绕安全。
 */
#include <stdint.h>
#include "../../../../lib/WifiCreds/WifiCloseDelay.h"
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

static const uint32_t T0 = 100000; /* 任意起点（差值口径，不依赖绝对值） */
static const uint32_t WIN = WIFI_IDLE_KEEP_MS;

static WifiKeepConds conds(bool want = false, bool borrowed = false,
                           bool busy = false, bool mine = true)
{
    WifiKeepConds c = {want, borrowed, busy, mine};
    return c;
}

/* 挂臂 → 未到期 KEEP → 到期 CLOSE（锚被消费） */
void test_arm_expire_close(void)
{
    WifiKeep k = {false, 0};
    TEST_ASSERT_EQUAL(WKA_IDLE, wifiKeepTick(k, T0, conds()));
    wifiKeepArm(k, T0);
    TEST_ASSERT_TRUE(k.armed);
    TEST_ASSERT_EQUAL(WKA_KEEP, wifiKeepTick(k, T0 + WIN - 1, conds()));
    TEST_ASSERT_TRUE(k.armed);
    TEST_ASSERT_EQUAL(WKA_CLOSE, wifiKeepTick(k, T0 + WIN, conds()));
    TEST_ASSERT_FALSE(k.armed);
}

/* 条件拦截=KEEP 滑窗：借位期到期不清锚，退位后自然到期（互审 P0-1 主用例） */
void test_borrowed_keep_slide_then_close(void)
{
    WifiKeep k = {false, 0};
    wifiKeepArm(k, T0);
    /* 借位开始（无论到期与否）：KEEP 且 deadline 滑窗 */
    TEST_ASSERT_EQUAL(WKA_KEEP, wifiKeepTick(k, T0 + WIN + 1, conds(false, true)));
    TEST_ASSERT_TRUE(k.armed);
    TEST_ASSERT_EQUAL_UINT32(T0 + WIN + 1 + WIN, k.deadlineMs); /* 滑窗重算 */
    /* 借位期再长也不关 */
    TEST_ASSERT_EQUAL(WKA_KEEP, wifiKeepTick(k, T0 + WIN + 1 + WIN + 5000, conds(false, true)));
    TEST_ASSERT_TRUE(k.armed);
    /* 退位后：新窗口从最后一次滑窗起算，到期才 CLOSE */
    TEST_ASSERT_EQUAL(WKA_KEEP, wifiKeepTick(k, T0 + WIN + 1 + WIN + 5000 + WIN - 1, conds()));
    TEST_ASSERT_EQUAL(WKA_CLOSE, wifiKeepTick(k, T0 + WIN + 1 + WIN + 5000 + WIN, conds()));
}

/* 他方接管 owner → CANCEL（消费锚不关；天气锚被网收进页接管的真机序列） */
void test_owner_takeover_cancel(void)
{
    WifiKeep k = {false, 0};
    wifiKeepArm(k, T0);
    TEST_ASSERT_EQUAL(WKA_CANCEL, wifiKeepTick(k, T0 + 10, conds(false, false, false, false)));
    TEST_ASSERT_FALSE(k.armed);
    /* 已消费：后续 tick 恒 IDLE，不再关 */
    TEST_ASSERT_EQUAL(WKA_IDLE, wifiKeepTick(k, T0 + WIN + 10000, conds()));
}

/* 重复挂臂保留原期限（radioCreate 冗余 STOP 不刷长窗口，互审 P2-2） */
void test_rearm_keeps_original_deadline(void)
{
    WifiKeep k = {false, 0};
    wifiKeepArm(k, T0);
    wifiKeepArm(k, T0 + 60000);
    TEST_ASSERT_EQUAL_UINT32(T0 + WIN, k.deadlineMs);
    TEST_ASSERT_EQUAL(WKA_CLOSE, wifiKeepTick(k, T0 + WIN, conds()));
}

/* 显式取消（进页顶部无条件 / FORCE 已处理）：armed 复位，tick 恒 IDLE */
void test_explicit_cancel(void)
{
    WifiKeep k = {false, 0};
    wifiKeepArm(k, T0);
    wifiKeepCancel(k);
    TEST_ASSERT_EQUAL(WKA_IDLE, wifiKeepTick(k, T0 + WIN, conds()));
}

/* wantWifi / busyElsewhere 各自独立拦截且滑窗 */
void test_each_cond_blocks_and_slides(void)
{
    WifiKeep k = {false, 0};
    wifiKeepArm(k, T0);
    TEST_ASSERT_EQUAL(WKA_KEEP, wifiKeepTick(k, T0 + WIN, conds(true))); /* 页又活动 */
    TEST_ASSERT_TRUE(k.armed);
    TEST_ASSERT_EQUAL(WKA_KEEP, wifiKeepTick(k, T0 + WIN, conds(false, false, true))); /* OTA 在途 */
    TEST_ASSERT_TRUE(k.armed);
}

/* owner==NONE（give-up 空转残留）仍可关：调用方把 NONE 映射为 ownerMine=true
 * （netradio: NETRADIO|NONE，互审 P2-4 放宽）；他方 owner 才是 CANCEL（上行用例） */
void test_owner_none_still_closes(void)
{
    WifiKeep k = {false, 0};
    wifiKeepArm(k, T0);
    TEST_ASSERT_EQUAL(WKA_CLOSE, wifiKeepTick(k, T0 + WIN, conds(false, false, false, true)));
}

/* uint32 回绕安全：arm 于 0xFFFFFF00，deadline 跨 0，到期差值判定正确 */
void test_wraparound(void)
{
    WifiKeep k = {false, 0};
    const uint32_t W0 = 0xFFFFFF00UL;
    wifiKeepArm(k, W0);
    TEST_ASSERT_EQUAL_UINT32(W0 + WIN, k.deadlineMs); /* 回绕后的绝对值 */
    TEST_ASSERT_EQUAL(WKA_KEEP, wifiKeepTick(k, W0 + WIN - 1, conds()));
    TEST_ASSERT_EQUAL(WKA_CLOSE, wifiKeepTick(k, W0 + WIN, conds()));
}

/* 滑窗本身回绕安全：借位横跨 0 点 */
void test_wraparound_slide(void)
{
    WifiKeep k = {false, 0};
    const uint32_t W0 = 0xFFFFFFF0UL;
    wifiKeepArm(k, W0);
    TEST_ASSERT_EQUAL(WKA_KEEP, wifiKeepTick(k, W0 + 100, conds(false, true))); /* 跨 0 后借位 */
    TEST_ASSERT_TRUE(k.armed);
    TEST_ASSERT_EQUAL(WKA_CLOSE, wifiKeepTick(k, W0 + 100 + WIN, conds()));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_arm_expire_close);
    RUN_TEST(test_borrowed_keep_slide_then_close);
    RUN_TEST(test_owner_takeover_cancel);
    RUN_TEST(test_rearm_keeps_original_deadline);
    RUN_TEST(test_explicit_cancel);
    RUN_TEST(test_each_cond_blocks_and_slides);
    RUN_TEST(test_owner_none_still_closes);
    RUN_TEST(test_wraparound);
    RUN_TEST(test_wraparound_slide);
    return UNITY_END();
}

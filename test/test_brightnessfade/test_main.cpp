/**
 * @file test_main.cpp
 * @brief 背光渐变状态机单元测试（native + Unity，docs/亮度变暗方案.md §11.5）
 *
 * 运行：pio test -e native
 * 覆盖：插值中点/端点/单调递减、完成拍自收、P0 判定序（渐灭推进先于熄屏早退）、
 * ping/apply 取消后无写入、elapsed 突刺一步到终点、dur=0 直达、起渐暗 min 规则、
 * off 优先双到期、uint32 回绕安全。
 */
#include <stdint.h>
#include "../../../../lib/Brightness/BrightnessFade.h"
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

static const uint32_t T0 = 100000; /* 任意起点（差值计时，不依赖绝对值） */

/* 渐暗中点值：75%(191)→10%(25)，800ms 中点 = 191 + (25-191)*400/800 = 108 */
void test_dim_fade_midpoint(void)
{
    BlFader f;
    f.start(191, 25, T0, 800);
    BlTickIo io = f.tick(T0 + 400, false, true, 0, 0, 0, 191, 75, 10);
    TEST_ASSERT_TRUE(io.write);
    TEST_ASSERT_EQUAL_UINT8(108, io.writeDuty);
    TEST_ASSERT_FALSE(io.fadeDone);
    TEST_ASSERT_TRUE(f.on);
}

/* 渐灭续降：DIM 10%(25)→0，1200ms 采样序列单调不增、端点精确 */
void test_off_fade_monotonic_endpoints(void)
{
    BlFader f;
    f.start(25, 0, T0, 1200);
    const uint32_t el[] = {0, 300, 600, 900, 1200};
    const uint8_t want[] = {25, 19, 13, 7, 0};
    uint8_t prev = 255;
    for (int i = 0; i < 5; i++)
    {
        BlTickIo io = f.tick(T0 + el[i], true, false, 0, 0, 0, 25, 75, 10);
        TEST_ASSERT_TRUE(io.write);
        TEST_ASSERT_EQUAL_UINT8(want[i], io.writeDuty);
        TEST_ASSERT_LESS_OR_EQUAL_UINT8(prev, io.writeDuty); /* 单调不增（writeDuty<=prev） */
        prev = io.writeDuty;
    }
    TEST_ASSERT_FALSE(f.on); /* 完成拍自收 */
}

/* P0 判定序回归：渐灭中（offState=true）推进不被熄屏早退掐死 */
void test_p0_fade_advance_before_offstate_early_return(void)
{
    BlFader f;
    f.start(191, 0, T0, 1200);
    BlTickIo io = f.tick(T0 + 600, true, false, 0, 0, 0, 191, 75, 10);
    TEST_ASSERT_TRUE(io.write); /* 旧判定序（先 offState 早退）此处无写入=屏恒亮 */
    TEST_ASSERT_EQUAL_UINT8(96, io.writeDuty); /* 191-191*600/1200=95.5→95? 191+(0-191)*600/1200=191-95.5→95 */
    io = f.tick(T0 + 1200, true, false, 0, 0, 0, 191, 75, 10);
    TEST_ASSERT_TRUE(io.fadeDone);
    TEST_ASSERT_EQUAL_UINT8(0, io.writeDuty);
    io = f.tick(T0 + 1300, true, false, 0, 0, 0, 0, 75, 10);
    TEST_ASSERT_FALSE(io.write); /* 完成后熄屏早退接管 */
}

/* ping 取消（D2 瞬时恢复）后 10 拍无新写入：活动打点重置 idle，不得再起渐变 */
void test_ping_cancel_no_writes_10_ticks(void)
{
    BlFader f;
    f.start(191, 25, T0, 800);
    f.cancel(); /* ping 路径 */
    for (int i = 0; i < 10; i++)
    {
        BlTickIo io = f.tick(T0 + 16 * (i + 1), false, false, 16 * (i + 1) /* ping 已重置活动 */, 15, 3, 191, 75, 10);
        TEST_ASSERT_FALSE(io.write);
        TEST_ASSERT_FALSE(io.startDim);
        TEST_ASSERT_FALSE(io.startOff);
    }
}

/* apply 取消（喉咙清态）后 tick 无渐变写入 */
void test_apply_cancel_no_fade_write(void)
{
    BlFader f;
    f.start(25, 0, T0, 1200);
    f.cancel(); /* apply 路径 */
    BlTickIo io = f.tick(T0 + 100, false, false, 100, 60, 0, 191, 75, 10);
    TEST_ASSERT_FALSE(io.write);
}

/* elapsed 突刺（冻结解冻/深睡屏障 ~5.3s）：一步到终点，不溢出不续渐变 */
void test_elapsed_spike_jumps_to_target(void)
{
    BlFader f;
    f.start(25, 0, T0, 1200);
    BlTickIo io = f.tick(T0 + 5000, true, false, 0, 0, 0, 25, 75, 10);
    TEST_ASSERT_TRUE(io.write);
    TEST_ASSERT_EQUAL_UINT8(0, io.writeDuty);
    TEST_ASSERT_TRUE(io.fadeDone);
}

/* dur=0 直达（防御） */
void test_zero_duration_direct_to_target(void)
{
    BlFader f;
    f.start(191, 25, T0, 0);
    BlTickIo io = f.tick(T0 + 16, false, true, 0, 0, 0, 191, 75, 10);
    TEST_ASSERT_TRUE(io.write);
    TEST_ASSERT_EQUAL_UINT8(25, io.writeDuty);
    TEST_ASSERT_TRUE(io.fadeDone);
}

/* 起渐暗判定：min 规则（75%→10% 上限 / 5%→不升亮保持 5%）+ 起点写 curDuty */
void test_start_dim_cap_and_low_pct(void)
{
    BlFader f;
    BlTickIo io = f.tick(T0, false, false, 3000, 0, 3, 191, 75, 10);
    TEST_ASSERT_TRUE(io.startDim);
    TEST_ASSERT_EQUAL_UINT8(10, io.dimPct);
    TEST_ASSERT_EQUAL_UINT8(191, io.writeDuty); /* 起点写当前占空比 */
    TEST_ASSERT_EQUAL_UINT8(25, f.to);          /* 目标=dutyOfPct(10) */

    BlFader f2;
    BlTickIo io2 = f2.tick(T0, false, false, 3000, 0, 3, 13, 5, 10);
    TEST_ASSERT_TRUE(io2.startDim);
    TEST_ASSERT_EQUAL_UINT8(5, io2.dimPct); /* 用户 5% 低于上限：不反向升亮 */
    TEST_ASSERT_EQUAL_UINT8(12, f2.to);     /* dutyOfPct(5)=12.75→12 */
}

/* off 优先双到期：同拍同时过 dim/off 阈值 → 只起渐灭（已熄屏变暗无效） */
void test_off_priority_on_double_expiry(void)
{
    BlFader f;
    BlTickIo io = f.tick(T0, false, false, 9000, 8, 3, 191, 75, 10);
    TEST_ASSERT_TRUE(io.startOff);
    TEST_ASSERT_FALSE(io.startDim);
    TEST_ASSERT_TRUE(f.on);
    TEST_ASSERT_EQUAL_UINT8(0, f.to);
}

/* uint32 回绕安全：startMs 邻近回绕点，now 回绕后差值正确 */
void test_tick_wraparound_safe(void)
{
    BlFader f;
    f.start(25, 0, 0xFFFFFF9Cu /* -100 */, 1200);
    BlTickIo io = f.tick(50u /* 回绕后 */, true, false, 0, 0, 0, 25, 75, 10);
    TEST_ASSERT_TRUE(io.write);
    TEST_ASSERT_EQUAL_UINT8(22, io.writeDuty); /* el=150：25+(0-25)*150/1200=25-3.125→22 */
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_dim_fade_midpoint);
    RUN_TEST(test_off_fade_monotonic_endpoints);
    RUN_TEST(test_p0_fade_advance_before_offstate_early_return);
    RUN_TEST(test_ping_cancel_no_writes_10_ticks);
    RUN_TEST(test_apply_cancel_no_fade_write);
    RUN_TEST(test_elapsed_spike_jumps_to_target);
    RUN_TEST(test_zero_duration_direct_to_target);
    RUN_TEST(test_start_dim_cap_and_low_pct);
    RUN_TEST(test_off_priority_on_double_expiry);
    RUN_TEST(test_tick_wraparound_safe);
    return UNITY_END();
}

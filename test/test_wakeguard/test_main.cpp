/**
 * @file test_main.cpp
 * @brief WakeGuard 唤醒吞拍守卫单元测试（native + Unity，时间线注入式）
 *
 * 运行：pio test -e native
 * 覆盖：docs/亮度变暗方案.md §10.2 互审时间线 A~F（快按/慢按/长按/按住旋转/双击/
 * 双击第二击按住）+ 静默窗重臂 + latch 3s 上限 fail-open + 屏熄于按压中的松手沿。
 */
#include <stdint.h>
#include "../../../../lib/AppUI/WakeGuard.h"
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

/* 快按链（互审时间线 A）：PD@0 吞(醒) → PU@120 吞 → CLICK@370 吞（重臂窗内）→ 停 400ms 放行 */
void test_quick_click_chain_all_swallowed(void)
{
    WakeGuard g;
    TEST_ASSERT_TRUE(g.feed(DIAL_PRESS_DOWN, 0, true));
    TEST_ASSERT_TRUE(g.feed(DIAL_PRESS_UP, 120, false));
    TEST_ASSERT_TRUE(g.feed(DIAL_CLICK, 370, false));   /* 250ms 确认沿，窗 120+300=420 > 370 */
    TEST_ASSERT_FALSE(g.feed(DIAL_CLICK, 770, false));  /* 静默 400ms 后放行 */
}

/* 慢按（时间线 B）：PD@0 → PU@400（出静默窗但 latch 吞）→ CLICK@650（松手重臂窗吞） */
void test_slow_press_latch_covers_tail(void)
{
    WakeGuard g;
    TEST_ASSERT_TRUE(g.feed(DIAL_PRESS_DOWN, 0, true));
    TEST_ASSERT_TRUE(g.feed(DIAL_PRESS_UP, 400, false));  /* latch 无条件吞 */
    TEST_ASSERT_TRUE(g.feed(DIAL_CLICK, 650, false));     /* PU 重臂窗 400+300=700 > 650 */
    TEST_ASSERT_FALSE(g.feed(DIAL_CLICK, 1050, false));   /* 停 400ms 放行 */
}

/* 长按（时间线 C）：PD@0 → LONG_PRESS@600 latch 吞 → PU@800 吞+重臂 */
void test_long_press_swallowed(void)
{
    WakeGuard g;
    TEST_ASSERT_TRUE(g.feed(DIAL_PRESS_DOWN, 0, true));
    TEST_ASSERT_TRUE(g.feed(DIAL_LONG_PRESS, 600, false)); /* latch 吞（>静默窗 300） */
    TEST_ASSERT_TRUE(g.feed(DIAL_PRESS_UP, 800, false));
    TEST_ASSERT_FALSE(g.feed(DIAL_CLICK, 1200, false));    /* 松手 400ms 后放行 */
}

/* 按住旋转（时间线 D）：PD@0 → HOLD_UP@450 latch 吞 → PU@700 吞 */
void test_hold_rotate_swallowed(void)
{
    WakeGuard g;
    TEST_ASSERT_TRUE(g.feed(DIAL_PRESS_DOWN, 0, true));
    TEST_ASSERT_TRUE(g.feed(DIAL_HOLD_UP, 450, false));
    TEST_ASSERT_TRUE(g.feed(DIAL_PRESS_UP, 700, false));
    TEST_ASSERT_FALSE(g.feed(DIAL_UP, 1100, false));
}

/* 双击（时间线 E）：PD@0→PU@80→PD@330（窗内新按下→二次 latch）→PU@400→DOUBLE_CLICK@400 全吞 */
void test_double_click_all_swallowed(void)
{
    WakeGuard g;
    TEST_ASSERT_TRUE(g.feed(DIAL_PRESS_DOWN, 0, true));
    TEST_ASSERT_TRUE(g.feed(DIAL_PRESS_UP, 80, false));
    TEST_ASSERT_TRUE(g.feed(DIAL_PRESS_DOWN, 330, false)); /* 静默窗 80+300=380 > 330 → 吞+latch */
    TEST_ASSERT_TRUE(g.feed(DIAL_PRESS_UP, 400, false));
    TEST_ASSERT_TRUE(g.feed(DIAL_DOUBLE_CLICK, 400, false)); /* PU 重臂窗 400+300=700 */
    TEST_ASSERT_FALSE(g.feed(DIAL_CLICK, 1100, false));
}

/* 双击第二击按住（时间线 F）：二击 PD@330 latch → PU@680 → DOUBLE_CLICK@680 吞 */
void test_double_click_second_press_held(void)
{
    WakeGuard g;
    TEST_ASSERT_TRUE(g.feed(DIAL_PRESS_DOWN, 0, true));
    TEST_ASSERT_TRUE(g.feed(DIAL_PRESS_UP, 80, false));
    TEST_ASSERT_TRUE(g.feed(DIAL_PRESS_DOWN, 330, false));
    TEST_ASSERT_TRUE(g.feed(DIAL_PRESS_UP, 680, false));      /* latch 吞（330+3000 未超时） */
    TEST_ASSERT_TRUE(g.feed(DIAL_DOUBLE_CLICK, 680, false));  /* 重臂窗 680+300=980 吞 */
    TEST_ASSERT_FALSE(g.feed(DIAL_CLICK, 1380, false));
}

/* 熄屏旋转（无按压）：首拍醒+吞，连续旋转重臂吞，停 300ms 放行 */
void test_rotation_quiescence_rearm(void)
{
    WakeGuard g;
    TEST_ASSERT_TRUE(g.feed(DIAL_UP, 0, true));
    TEST_ASSERT_TRUE(g.feed(DIAL_UP, 100, false));  /* 重臂 */
    TEST_ASSERT_TRUE(g.feed(DIAL_UP, 200, false));  /* 重臂 */
    TEST_ASSERT_TRUE(g.feed(DIAL_UP, 450, false));  /* 200+300=500 > 450 → 仍吞+重臂 */
    TEST_ASSERT_FALSE(g.feed(DIAL_UP, 800, false)); /* 450+300=750 < 800 → 放行 */
}

/* latch 3s 上限 fail-open：PRESS_UP 丢失（满环直丢）不永久锁死 */
void test_latch_cap_fail_open(void)
{
    WakeGuard g;
    TEST_ASSERT_TRUE(g.feed(DIAL_PRESS_DOWN, 0, true));
    TEST_ASSERT_TRUE(g.feed(DIAL_LONG_PRESS, 600, false));  /* latch 内 */
    TEST_ASSERT_TRUE(g.feed(DIAL_HOLD_UP, 2500, false));    /* 仍未超 3s */
    TEST_ASSERT_FALSE(g.feed(DIAL_CLICK, 3100, false));     /* 超时 fail-open 放行 */
}

/* 屏熄于按压中：PD 在亮屏期已执行（未醒），屏熄后松手沿作唤醒拍 → 吞+闭 latch 防悬挂 */
void test_press_held_across_off_release_wakes(void)
{
    WakeGuard g;
    TEST_ASSERT_FALSE(g.feed(DIAL_PRESS_DOWN, 0, false)); /* 亮屏正常执行 */
    TEST_ASSERT_TRUE(g.feed(DIAL_PRESS_UP, 3500, true));  /* 屏已熄：唤醒拍=松手沿 */
    TEST_ASSERT_FALSE(g.feed(DIAL_CLICK, 3900, false));   /* 3500+300=3800 < 3900 放行 */
}

/* 非熄屏唤醒路径零扰动：ping 恒 false 时守卫完全不激活 */
void test_no_off_no_interference(void)
{
    WakeGuard g;
    TEST_ASSERT_FALSE(g.feed(DIAL_PRESS_DOWN, 0, false));
    TEST_ASSERT_FALSE(g.feed(DIAL_PRESS_UP, 30, false));
    TEST_ASSERT_FALSE(g.feed(DIAL_CLICK, 300, false));
    TEST_ASSERT_FALSE(g.feed(DIAL_UP, 500, false));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_quick_click_chain_all_swallowed);
    RUN_TEST(test_slow_press_latch_covers_tail);
    RUN_TEST(test_long_press_swallowed);
    RUN_TEST(test_hold_rotate_swallowed);
    RUN_TEST(test_double_click_all_swallowed);
    RUN_TEST(test_double_click_second_press_held);
    RUN_TEST(test_rotation_quiescence_rearm);
    RUN_TEST(test_latch_cap_fail_open);
    RUN_TEST(test_press_held_across_off_release_wakes);
    RUN_TEST(test_no_off_no_interference);
    return UNITY_END();
}

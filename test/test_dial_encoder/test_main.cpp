/**
 * @file test_main.cpp
 * @brief DialEncoder 手势状态机单元测试（native + Unity，时序注入式）
 *
 * 运行：pio test -e native（必须显式指定 -e，否则会连固件环境一起测）
 * 覆盖：解码方向/残差、消抖、短按/双击/长按阈值边界、按住旋转、冲销逻辑、回绕安全。
 */
#include <stdint.h>
#include "DialEncoder.h"
#include <unity.h>

/* ---- 事件记录缓冲（回调用） ---- */
static DialEvent s_ev[64];
static int8_t s_steps[64];
static int s_n = 0;

static void on_ev(DialEvent e, int8_t s, void *userData)
{
    (void)userData;
    if (s_n < 64)
    {
        s_ev[s_n] = e;
        s_steps[s_n] = s;
    }
    s_n++;
}

/* ---- 虚拟时钟与输入注入（feed 一步 = 5ms） ---- */
static DialEncoder s_enc;
static uint32_t s_t = 0;
static bool s_p = false; /* 最近按压状态，settle() 期间维持不变 */

static void feed(bool a, bool b, bool p)
{
    s_p = p; /* settle 沿用最近的按压状态 */
    s_enc.update(a, b, p, s_t);
    while (s_enc.poll())
        ; /* 采样/分发解耦（2026-09-29）：事件入 SPSC 环，feed 内出环保持原同步语义 */
    s_t += 5;
}

/* 静置：喂无变化输入推进时钟（AB=00，按压状态沿用 s_p） */
static void settle(uint32_t ms)
{
    for (uint32_t x = 0; x < ms / 5; x++)
        feed(false, false, s_p);
}

/* 一格棘轮灰码序列（4 解码计数）；p = 期间按住状态。
 * DOWN：00→01→11→10→00，invert=true 时解码为 DIAL_DOWN steps=-1；
 * UP：00→10→11→01→00，invert=true 时解码为 DIAL_UP steps=+1。 */
static void detentSeq(bool p, bool up)
{
    if (up) { feed(1,0,p); feed(1,1,p); feed(0,1,p); feed(0,0,p); }
    else    { feed(0,1,p); feed(1,1,p); feed(1,0,p); feed(0,0,p); }
}
static void detentUp()   { detentSeq(false, true); }
static void detentDown() { detentSeq(false, false); }

static void press()   { feed(0, 0, true); }
static void release() { feed(0, 0, false); }

void setUp(void)
{
    s_n = 0;
    s_t = 100; /* 跳过开机 20ms 消抖基线窗（m_lastEdgeMs 初值 0） */
    s_enc.begin(on_ev, 0, /* invert= */ true);
}

void tearDown(void)
{
}

/* ================= 旋转解码用例 ================= */

void test_idle_no_events(void)
{
    settle(100);
    TEST_ASSERT_EQUAL(0, s_n);
}

void test_detent_down_up(void)
{
    detentDown();
    TEST_ASSERT_EQUAL(1, s_n);
    TEST_ASSERT_EQUAL(DIAL_DOWN, s_ev[0]);
    TEST_ASSERT_EQUAL_INT8(-1, s_steps[0]);
    detentUp();
    TEST_ASSERT_EQUAL(2, s_n);
    TEST_ASSERT_EQUAL(DIAL_UP, s_ev[1]);
    TEST_ASSERT_EQUAL_INT8(+1, s_steps[1]);
}

void test_invert_false_flips_direction(void)
{
    s_enc.begin(on_ev, 0, false); /* 不取反：DOWN 灰码解码为正方向 */
    detentDown();
    TEST_ASSERT_EQUAL(1, s_n);
    TEST_ASSERT_EQUAL(DIAL_UP, s_ev[0]);
    TEST_ASSERT_EQUAL_INT8(+1, s_steps[0]);
}

void test_fast_rotate_8_detents(void)
{
    for (int i = 0; i < 8; i++)
        detentDown();
    /* 每格达标即发，可能逐格成事件；宽松断言 steps 总和 */
    int total = 0;
    for (int i = 0; i < s_n; i++)
        total += s_steps[i];
    TEST_ASSERT_EQUAL_INT32(-8, total);
}

void test_half_detent_residue(void)
{
    /* 半格：只走 2 解码计数 → 无事件（残差保留） */
    feed(0,1,false);
    feed(1,1,false);
    TEST_ASSERT_EQUAL(0, s_n);
    /* 续走同向 2 计数 → 满一格，1 事件 steps=-1 */
    feed(1,0,false);
    feed(0,0,false);
    TEST_ASSERT_EQUAL(1, s_n);
    TEST_ASSERT_EQUAL(DIAL_DOWN, s_ev[0]);
    TEST_ASSERT_EQUAL_INT8(-1, s_steps[0]);
    /* 残差已清零：再走 1 格正常独立成事件 */
    detentDown();
    TEST_ASSERT_EQUAL(2, s_n);
    TEST_ASSERT_EQUAL(DIAL_DOWN, s_ev[1]);
}

void test_reverse_cancel_no_event(void)
{
    /* +2 计数（00→01→11）后原路反向 -2（11→01→00）：残差对冲归零，无事件 */
    feed(0,1,false);
    feed(1,1,false);
    feed(0,1,false);
    feed(0,0,false);
    TEST_ASSERT_EQUAL(0, s_n);
}

/* ================= 按压手势用例 ================= */

void test_click_basic(void)
{
    press();
    settle(50);
    release();
    settle(300); /* 超双击窗口，CLICK 延迟确认 */
    /* 序列 [PD, PU, CLICK] */
    TEST_ASSERT_EQUAL(3, s_n);
    TEST_ASSERT_EQUAL(DIAL_PRESS_DOWN, s_ev[0]);
    TEST_ASSERT_EQUAL(DIAL_PRESS_UP, s_ev[1]);
    TEST_ASSERT_EQUAL(DIAL_CLICK, s_ev[2]);
}

void test_double_click_in_window(void)
{
    press(); settle(50); release();
    settle(100); /* 100ms < 250ms 窗口 */
    press(); settle(50); release();
    /* 第二击松开时确认 DOUBLE，全程无 CLICK */
    TEST_ASSERT_EQUAL(5, s_n);
    TEST_ASSERT_EQUAL(DIAL_DOUBLE_CLICK, s_ev[4]);
    for (int i = 0; i < s_n; i++)
        TEST_ASSERT_NOT_EQUAL(DIAL_CLICK, s_ev[i]);
}

void test_two_clicks_outside_window(void)
{
    press(); settle(50); release();
    settle(251); /* 窗口外：第一击已确认 CLICK */
    press(); settle(50); release();
    settle(300);
    /* [PD, PU, CLICK, PD, PU, CLICK] = 6 事件、2 个 CLICK */
    int clicks = 0;
    for (int i = 0; i < s_n; i++)
        if (s_ev[i] == DIAL_CLICK)
            clicks++;
    TEST_ASSERT_EQUAL(2, clicks);
}

void test_long_press_boundary_599(void)
{
    press();
    settle(545); /* 按住 545ms < 600ms */
    release();
    settle(300);
    /* 无 LONG_PRESS，末位是 CLICK */
    for (int i = 0; i < s_n; i++)
        TEST_ASSERT_NOT_EQUAL(DIAL_LONG_PRESS, s_ev[i]);
    TEST_ASSERT_EQUAL(DIAL_CLICK, s_ev[s_n - 1]);
}

void test_long_press_at_600(void)
{
    press();
    settle(600); /* 按住达阈值即发（不等松开），此时仍按住 */
    TEST_ASSERT_EQUAL(2, s_n);
    TEST_ASSERT_EQUAL(DIAL_LONG_PRESS, s_ev[1]);
    release();
    settle(300);
    /* [PD, LONG, PU]，松开后无 CLICK */
    TEST_ASSERT_EQUAL(3, s_n);
    TEST_ASSERT_EQUAL(DIAL_PRESS_UP, s_ev[2]);
}

void test_long_no_repeat(void)
{
    press();
    settle(2000); /* 长按单次触发：持住 2 秒仅 1 个 LONG */
    release();
    settle(300);
    /* [PD, LONG, PU] 恰 3 事件 */
    TEST_ASSERT_EQUAL(3, s_n);
    TEST_ASSERT_EQUAL(DIAL_LONG_PRESS, s_ev[1]);
    TEST_ASSERT_EQUAL(DIAL_PRESS_UP, s_ev[2]);
}

void test_hold_rotate_no_long_press(void)
{
    press();
    settle(50);
    for (int i = 0; i < 3; i++)
        detentSeq(true, false);
    settle(560); /* 总按住 670ms，consumed → 不发 LONG */
    release();
    settle(300);
    /* [PD, HD, HD, HD, PU] = 5 事件，无 LONG/CLICK */
    TEST_ASSERT_EQUAL(5, s_n);
    for (int i = 1; i <= 3; i++)
    {
        TEST_ASSERT_EQUAL(DIAL_HOLD_DOWN, s_ev[i]);
        TEST_ASSERT_EQUAL_INT8(-1, s_steps[i]);
    }
    TEST_ASSERT_EQUAL(DIAL_PRESS_UP, s_ev[4]);
    for (int i = 0; i < s_n; i++)
        TEST_ASSERT_NOT_EQUAL(DIAL_LONG_PRESS, s_ev[i]);
}

void test_long_then_rotate_holds(void)
{
    press();
    settle(600); /* LONG 已发 */
    detentSeq(true, false);
    detentSeq(true, false);
    release();
    settle(300);
    /* [PD, LONG, HD, HD, PU] = 5 事件（consumed 不封锁 HOLD） */
    TEST_ASSERT_EQUAL(5, s_n);
    TEST_ASSERT_EQUAL(DIAL_HOLD_DOWN, s_ev[2]);
    TEST_ASSERT_EQUAL(DIAL_HOLD_DOWN, s_ev[3]);
    TEST_ASSERT_EQUAL(DIAL_PRESS_UP, s_ev[4]);
}

void test_pending_rotate_override(void)
{
    press(); settle(50); release();
    /* pending 中旋转：先补发 CLICK（冲销），再发旋转事件 */
    detentDown();
    /* [PD, PU, CLICK, DOWN] */
    TEST_ASSERT_EQUAL(4, s_n);
    TEST_ASSERT_EQUAL(DIAL_CLICK, s_ev[2]);
    /* pending 已清除：随后静置不再补发 CLICK */
    settle(300);
    TEST_ASSERT_EQUAL(4, s_n);
    /* 冲销后再短按 → 普通单击（非双击） */
    press(); settle(50); release();
    settle(300);
    /* [PD, PU, CLICK, DOWN, PD, PU, CLICK] 总 7 事件、恰 2 个 CLICK、无 DOUBLE */
    TEST_ASSERT_EQUAL(7, s_n);
    int clicks = 0, doubles = 0;
    for (int i = 0; i < s_n; i++)
    {
        if (s_ev[i] == DIAL_CLICK) clicks++;
        if (s_ev[i] == DIAL_DOUBLE_CLICK) doubles++;
    }
    TEST_ASSERT_EQUAL(2, clicks);
    TEST_ASSERT_EQUAL(0, doubles);
}

void test_same_tick_press_rotate(void)
{
    /* 消抖确认按压的同一 tick 有 AB 变化：该旋转归 HOLD 路径 */
    feed(0,1,true); /* t=100：按下确认（100-0≥20）与解码同 tick，PD 立即发 */
    TEST_ASSERT_EQUAL(1, s_n);
    TEST_ASSERT_EQUAL(DIAL_PRESS_DOWN, s_ev[0]);
    feed(1,1,true); feed(1,0,true); feed(0,0,true); /* 完成该格剩余 3 计数 */
    /* [PD, HOLD_DOWN] */
    TEST_ASSERT_EQUAL(2, s_n);
    TEST_ASSERT_EQUAL(DIAL_HOLD_DOWN, s_ev[1]);
    TEST_ASSERT_EQUAL_INT8(-1, s_steps[1]);
}

void test_triple_click(void)
{
    press(); settle(50); release();
    settle(100);
    press(); settle(50); release();
    press(); settle(50); release();
    settle(300);
    /* c1 被吞、c2 松开→DOUBLE、c3 → CLICK：[PD,PU,PD,PU,DOUBLE,PD,PU,CLICK] = 8 事件 */
    TEST_ASSERT_EQUAL(8, s_n);
    TEST_ASSERT_EQUAL(DIAL_DOUBLE_CLICK, s_ev[4]);
    TEST_ASSERT_EQUAL(DIAL_CLICK, s_ev[7]);
}

void test_wraparound_timestamps(void)
{
    s_t = 0xFFFFF000u; /* 时钟置于接近 2^32，settle(50) 中途回绕 */
    press(); settle(50); release();
    settle(300);
    /* 回绕后行为不变：[PD, PU, CLICK] */
    TEST_ASSERT_EQUAL(3, s_n);
    TEST_ASSERT_EQUAL(DIAL_CLICK, s_ev[2]);
}

/* 事件环新语义（2026-09-29）：update 只入环，poll 才出环分发。
 * 手喂一格棘轮（不经 feed，避免其自动 poll），事件应滞留环中，poll 后补发 */
void test_events_buffered_until_poll(void)
{
    s_enc.update(1, 0, false, s_t); s_t += 5;
    s_enc.update(1, 1, false, s_t); s_t += 5;
    s_enc.update(0, 1, false, s_t); s_t += 5;
    s_enc.update(0, 0, false, s_t); s_t += 5;
    int bufferedAt = s_n;
    TEST_ASSERT_EQUAL(0, bufferedAt); /* 未 poll：一格 UP 仍挂在环里 */
    while (s_enc.poll())
        ;
    TEST_ASSERT_EQUAL(1, s_n); /* poll 后补发且恰为一条 */
}

void test_update_before_begin_safe(void)
{
    /* begin 前调 update：无崩溃、无事件（成员类内默认初始化） */
    DialEncoder e2;
    e2.update(0, 0, 1, 100);
    e2.update(0, 0, 0, 125);
    e2.update(0, 0, 0, 100000);
    TEST_ASSERT_EQUAL(0, s_n);
}

/* ================= 30格半周期档（拨轮格数方案：countsPerDetent=2） =================
 * 30格/15脉冲编码器（如 EC11B15202AA）每格只走 2 解码计数，停相位在 00↔11 交替；
 * UP 一格 = 00→10→11（+2）或 11→01→00（+2），DOWN 为其逆序。 */

/* 以 2 计数/格档 begin（设置页「拨轮格数=30格」档解码语义） */
static void beginDialDet30(void)
{
    DialConfig cfg;
    cfg.countsPerDetent = 2;
    s_enc.begin(on_ev, 0, /* invert= */ true, cfg);
}

void test_dialdet30_step_per_detent(void)
{
    /* 每格恰 1 步：连续两格（停相位交替 00/11 起步）各发一条 UP，无积压无吞格 */
    beginDialDet30();
    feed(1, 0, false); feed(1, 1, false); /* 第一格：00→10→11（+2） */
    TEST_ASSERT_EQUAL(1, s_n);
    TEST_ASSERT_EQUAL(DIAL_UP, s_ev[0]);
    TEST_ASSERT_EQUAL_INT8(+1, s_steps[0]);
    feed(0, 1, false); feed(0, 0, false); /* 第二格：11→01→00（+2） */
    TEST_ASSERT_EQUAL(2, s_n);
    TEST_ASSERT_EQUAL(DIAL_UP, s_ev[1]);
    TEST_ASSERT_EQUAL_INT8(+1, s_steps[1]);
}

void test_dialdet30_reverse(void)
{
    /* 换向：一格 UP 后原路一格 DOWN，各 1 步（残差方向语义正确） */
    beginDialDet30();
    feed(1, 0, false); feed(1, 1, false); /* UP 一格，停在 11 */
    feed(1, 0, false); feed(0, 0, false); /* DOWN 一格：11→10→00（-2） */
    TEST_ASSERT_EQUAL(2, s_n);
    TEST_ASSERT_EQUAL(DIAL_UP, s_ev[0]);
    TEST_ASSERT_EQUAL(DIAL_DOWN, s_ev[1]);
    TEST_ASSERT_EQUAL_INT8(-1, s_steps[1]);
}

void test_dialdet30_default_mode_two_detents_one_step(void)
{
    /* 30格件配 15格档（默认 4 计数/格）= 用户报障机理：两格才发 1 步（同
     * test_half_detent_residue，此处以 30格停相位序列固化全链语义） */
    feed(1, 0, false); feed(1, 1, false); /* 第一格：无事件 */
    feed(0, 1, false); feed(0, 0, false); /* 第二格：凑满 4 计数 → 1 步 */
    TEST_ASSERT_EQUAL(1, s_n);
    TEST_ASSERT_EQUAL(DIAL_UP, s_ev[0]);
}

void test_set_counts_live(void)
{
    /* 运行期切档（设置页即时生效）：残差被清，无幻影步；切后每格 1 步 */
    feed(1, 0, false); feed(1, 1, false); feed(0, 1, false); /* 3 计数（残差 3） */
    TEST_ASSERT_EQUAL(0, s_n);
    s_enc.setCountsPerDetent(2); /* 切 30格档：残差清零 */
    feed(0, 0, false);           /* 回到停相位（0 计数）：不冒步 */
    TEST_ASSERT_EQUAL(0, s_n);
    feed(1, 0, false); feed(1, 1, false); /* 新档一格 = 1 步 */
    TEST_ASSERT_EQUAL(1, s_n);
    TEST_ASSERT_EQUAL(DIAL_UP, s_ev[0]);
    TEST_ASSERT_EQUAL_INT8(+1, s_steps[0]);
}

void test_counts_dirty_value_clamped(void)
{
    /* countsPerDetent=0（脏值）：按默认 4 处理，不除零 */
    DialConfig cfg;
    cfg.countsPerDetent = 0;
    s_enc.begin(on_ev, 0, true, cfg);
    feed(1, 0, false); feed(1, 1, false); /* 2 计数：<4 无事件 */
    TEST_ASSERT_EQUAL(0, s_n);
    feed(0, 1, false); feed(0, 0, false); /* 满 4 → 1 步 */
    TEST_ASSERT_EQUAL(1, s_n);
    TEST_ASSERT_EQUAL(DIAL_UP, s_ev[0]);
    /* setter 同款防御：负值回默认 4 */
    s_enc.setCountsPerDetent(-1);
    feed(1, 0, false); feed(1, 1, false);
    TEST_ASSERT_EQUAL(1, s_n); /* 仍按 4：半格无事件 */
    feed(0, 1, false); feed(0, 0, false);
    TEST_ASSERT_EQUAL(2, s_n);
}

void test_set_counts_before_begin_noop(void)
{
    /* begin 前调 setCountsPerDetent：安全空操作（与 update 同风格），档位不预生效 */
    DialEncoder e3;
    e3.setCountsPerDetent(2); /* 未 begin：忽略 */
    e3.begin(on_ev, 0, true); /* 默认档 4 生效 */
    e3.update(1, 0, false, 100);
    e3.update(1, 1, false, 105); /* 2 计数：若档=2 泄漏会冒 1 步 */
    while (e3.poll())
        ;
    TEST_ASSERT_EQUAL(0, s_n);
    e3.update(0, 1, false, 110);
    e3.update(0, 0, false, 115); /* 满 4 计数 → 1 步（档仍为 4） */
    while (e3.poll())
        ;
    TEST_ASSERT_EQUAL(1, s_n);
    TEST_ASSERT_EQUAL(DIAL_UP, s_ev[0]);
}

void test_set_counts_keep_gesture_states(void)
{
    /* 切档只动解码除数，手势状态机不受影响：切 30格档后双击/长按时序照常 */
    s_enc.setCountsPerDetent(2);
    press(); settle(50); release();
    press(); settle(50); release();
    /* [PD,PU,PD,PU,DOUBLE] */
    TEST_ASSERT_EQUAL(5, s_n);
    TEST_ASSERT_EQUAL(DIAL_DOUBLE_CLICK, s_ev[4]);
    press(); settle(650); /* 按住 650ms ≥ 阈值 600：长按即发（PD 先行） */
    TEST_ASSERT_EQUAL(7, s_n);
    TEST_ASSERT_EQUAL(DIAL_LONG_PRESS, s_ev[6]);
    release();
    TEST_ASSERT_EQUAL(8, s_n);
    TEST_ASSERT_EQUAL(DIAL_PRESS_UP, s_ev[7]);
}

/* ================= main() ================= */

int main()
{
    UNITY_BEGIN();
    RUN_TEST(test_idle_no_events);
    RUN_TEST(test_detent_down_up);
    RUN_TEST(test_invert_false_flips_direction);
    RUN_TEST(test_fast_rotate_8_detents);
    RUN_TEST(test_half_detent_residue);
    RUN_TEST(test_reverse_cancel_no_event);
    RUN_TEST(test_click_basic);
    RUN_TEST(test_double_click_in_window);
    RUN_TEST(test_two_clicks_outside_window);
    RUN_TEST(test_long_press_boundary_599);
    RUN_TEST(test_long_press_at_600);
    RUN_TEST(test_long_no_repeat);
    RUN_TEST(test_hold_rotate_no_long_press);
    RUN_TEST(test_long_then_rotate_holds);
    RUN_TEST(test_pending_rotate_override);
    RUN_TEST(test_same_tick_press_rotate);
    RUN_TEST(test_triple_click);
    RUN_TEST(test_wraparound_timestamps);
    RUN_TEST(test_events_buffered_until_poll);
    RUN_TEST(test_update_before_begin_safe);
    RUN_TEST(test_dialdet30_step_per_detent);
    RUN_TEST(test_dialdet30_reverse);
    RUN_TEST(test_dialdet30_default_mode_two_detents_one_step);
    RUN_TEST(test_set_counts_live);
    RUN_TEST(test_counts_dirty_value_clamped);
    RUN_TEST(test_set_counts_before_begin_noop);
    RUN_TEST(test_set_counts_keep_gesture_states);
    return UNITY_END();
}

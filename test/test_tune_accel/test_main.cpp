/**
 * @file test_main.cpp
 * @brief TuneAccel 手动调谐拨轮加速状态机单元测试（native + Unity，时间注入式）
 *
 * 运行：pio test -e native（必须显式指定 -e）
 * 覆盖（方案 §33.2/§33.4 + 互审 P2-5 边界三类 + 边界复核口径）：
 * 升档四段、停顿重置（含 dt==450 等值边界、≤400ms 间隙一律连续——
 * 2026-10-13 用户口径二拍）、反转减半（含恰落档位边界、连续两次）、
 * 多格合并、首事件、uint32 回绕、reset、脏值防御、
 * 贴 lo 吸底/贴 hi 吸顶幂等锁定（组合 uiNormalRotate 逐格循环复刻）。
 */
#include <stdint.h>
#include <unity.h>
#include "../../../../lib/TuneAccel/TuneAccel.h"
#include "../../../../lib/Radio/RadioLogic.h" /* 组合用例：边界语义锁定 */

static TuneAccel s_acc;
static uint32_t s_t = 10000; /* 非零起点，避开 m_lastMs=0 初值巧合 */

void setUp(void) { s_acc.reset(); s_t = 10000; }
void tearDown(void) {}

/* 快拨一格（间隔 30ms=快拨典型格间隔，≪150ms 停顿门） */
static int flick(int dir, uint32_t dtMs = 30)
{
    s_t += dtMs;
    return s_acc.feed(dir, 1, s_t);
}

/* ---- 首事件与升档四段（档位表 1-5→×1 6-14→×2 15-29→×4 ≥30→×8） ---- */
void test_first_event_mult1(void)
{
    TEST_ASSERT_EQUAL_INT(1, s_acc.feed(+1, 1, s_t)); /* 首事件（无间隔概念）必 ×1 */
}

void test_gear_ladder(void)
{
    TEST_ASSERT_EQUAL_INT(1, flick(+1)); /* conn=1 */
    TEST_ASSERT_EQUAL_INT(1, flick(+1)); /* conn=2 */
    TEST_ASSERT_EQUAL_INT(1, flick(+1)); /* conn=3 */
    TEST_ASSERT_EQUAL_INT(1, flick(+1)); /* conn=4 */
    TEST_ASSERT_EQUAL_INT(1, flick(+1)); /* conn=5：前 1/3 圈精调保护 */
    TEST_ASSERT_EQUAL_INT(2, flick(+1)); /* conn=6：升 ×2 */
    TEST_ASSERT_EQUAL_INT(2, flick(+1)); /* conn=14 内 */
    /* 快拨到 conn=15（再 9 格） */
    for (int i = 0; i < 8; i++) flick(+1); /* conn=6+8=14 */
    TEST_ASSERT_EQUAL_INT(4, flick(+1)); /* conn=15：升 ×4 */
    /* 快拨到 conn=30 */
    for (int i = 0; i < 14; i++) flick(+1); /* conn=29 */
    TEST_ASSERT_EQUAL_INT(8, flick(+1)); /* conn=30：升 ×8 满档 */
}

void test_multigrid_event(void)
{
    /* DialEncoder 合并多格：单事件 n=10，首事件即 conn=10 → ×2 */
    TEST_ASSERT_EQUAL_INT(20, s_acc.feed(+1, 10, s_t));
    /* 合并事件与逐格事件在连击累计上等价：conn=10+1=11 → ×2 档 */
    TEST_ASSERT_EQUAL_INT(2, flick(+1));
}

/* ---- 停顿重置（RESET_MS=450 严格大于门；等值边界=P2-5） ---- */
void test_pause_reset(void)
{
    for (int i = 0; i < 10; i++) flick(+1); /* conn=10 → ×2 */
    TEST_ASSERT_EQUAL_INT(1, flick(+1, 500)); /* 停顿 500ms>450：重置（"慢慢转"），×1 */
    TEST_ASSERT_EQUAL_INT(1, flick(+1));      /* 新一轮 conn=2 仍 ×1 */
}

void test_pause_eq_450_not_reset(void)
{
    for (int i = 0; i < 5; i++) flick(+1);   /* conn=5 */
    TEST_ASSERT_EQUAL_INT(2, flick(+1, 450)); /* dt==450 不 >450：连续，conn=6 → ×2 */
}

/* ---- 圈间回势间隙（2026-10-13 用户口径二拍：≤400ms 一律算连续轮转） ---- */
void test_circle_gap_keeps_gear(void)
{
    /* 快拨一圈（15 格进 ×4）→ 圈间停 100ms → 续拨仍 ×4 档（连击保持不掉档） */
    for (int i = 0; i < 15; i++) flick(+1);  /* conn=15 → ×4 */
    TEST_ASSERT_EQUAL_INT(4, flick(+1, 100)); /* 间隙 100ms：conn=16 → ×4 */
    TEST_ASSERT_EQUAL_INT(4, flick(+1, 180)); /* 短暂犹豫 180ms：conn=17 → ×4 */
    TEST_ASSERT_EQUAL_INT(4, flick(+1, 400)); /* 400ms 上沿仍连续：conn=18 → ×4 */
}

/* ---- 反转减半（含恰落档位边界、连续两次） ---- */
void test_reversal_halves(void)
{
    for (int i = 0; i < 30; i++) flick(+1); /* conn=30 → ×8 */
    /* 反转：conn = 30/2 + 1 = 16 → ×4 档（15-29） */
    TEST_ASSERT_EQUAL_INT(4, flick(-1));
    /* 再反转：conn = 16/2 + 1 = 9 → ×2 档（6-14）——连续反转两次各减半 */
    TEST_ASSERT_EQUAL_INT(2, flick(+1));
}

void test_reversal_boundary(void)
{
    for (int i = 0; i < 15; i++) flick(+1); /* conn=15（恰 ×4 下沿） */
    /* 反转：conn = 15/2 + 1 = 8 → 落 ×2 档（跨档位边界下落） */
    TEST_ASSERT_EQUAL_INT(2, flick(-1));
    /* 再反转：conn = 8/2 + 1 = 5 → 落 ×1 档（精调保护） */
    TEST_ASSERT_EQUAL_INT(1, flick(+1));
}

/* ---- uint32 回绕（无符号减法家法） ---- */
void test_wraparound(void)
{
    s_t = 0xFFFFFF00u;
    TEST_ASSERT_EQUAL_INT(1, s_acc.feed(+1, 1, s_t));          /* 首事件 */
    TEST_ASSERT_EQUAL_INT(1, s_acc.feed(+1, 1, 0xFFFFFF20u));  /* 跨回绕前 +32ms */
    TEST_ASSERT_EQUAL_INT(1, s_acc.feed(+1, 1, 0x10u));        /* 回绕后：dt=0x10-0xFFFFFF20=48ms<150 连击 */
    TEST_ASSERT_EQUAL_INT(1, s_acc.feed(+1, 1, 0x30u));        /* conn=4 仍 ×1（<6 未升档，回绕不影响档位） */
}

/* ---- reset 与脏值防御 ---- */
void test_reset_api(void)
{
    for (int i = 0; i < 30; i++) flick(+1); /* ×8 满档 */
    s_acc.reset();
    TEST_ASSERT_EQUAL_INT(1, flick(+1)); /* reset 后新轮 ×1 */
}

void test_dirty_n(void)
{
    TEST_ASSERT_EQUAL_INT(1, s_acc.feed(+1, 0, s_t));  /* n=0 脏值按一格 */
    TEST_ASSERT_EQUAL_INT(1, s_acc.feed(+1, -3, s_t)); /* 负脏值按一格：conn=2 仍 ×1 档（1-5） */
}

/* ---- 边界语义锁定（§33.2 边界复核：贴 lo 吸底 / 贴 hi 吸顶，幂等） ----
 * 复刻 uiNormalRotate SM_MANUAL 逐格循环（TuneAccel 放大 + radioAlignDown），
 * 锁定放大后在边界处幂等不动（防将来改批量/改环绕引入行为漂移） */
static uint32_t manualStep(uint8_t band, uint16_t step, uint32_t f, int dir, int n)
{
    for (int i = 0; i < n; i++)
        f = radioAlignDown(band, step,
                           f + (dir > 0 ? (uint32_t)step : 0u - (uint32_t)step));
    return f;
}

void test_floor_lock(void)
{
    /* 默认宽表 VHF 64000-108000 step=100：贴 lo 下拨（放大 ×8）吸底幂等 */
    uint32_t f = RADIO_BANDS[BAND_VHF].loKhz;
    TEST_ASSERT_EQUAL_UINT32(f, manualStep(BAND_VHF, 100, f, -1, 8));
    TEST_ASSERT_EQUAL_UINT32(f, manualStep(BAND_VHF, 100, f, -1, 64));
}

void test_ceil_lock(void)
{
    /* 贴顶（hi 对齐网格点）上拨吸顶幂等；超程多格同样钳在顶 */
    uint32_t top = radioAlignDown(BAND_VHF, 100, RADIO_BANDS[BAND_VHF].hiKhz);
    TEST_ASSERT_EQUAL_UINT32(top, manualStep(BAND_VHF, 100, top, +1, 8));
    TEST_ASSERT_EQUAL_UINT32(top, manualStep(BAND_VHF, 100, top, +1, 64));
    TEST_ASSERT_TRUE(top <= RADIO_BANDS[BAND_VHF].hiKhz);
}

void test_accel_combo_monotonic_in_band(void)
{
    /* 组合冒烟：TuneAccel 放大后连拨 40 格（正向 30ms 间隔），频率单调不减、
     * 不越 hi；精确终点手算锁定——conn1-5 各+100(500)、conn6-14 各+200(1800)、
     * conn15-29 各+400(6000)、conn30-40 各+800(8800)：90000+17100=107100 */
    s_acc.reset();
    uint32_t f = 90000;
    s_t = 10000;
    for (int i = 0; i < 40; i++)
    {
        s_t += 30;
        int na = s_acc.feed(+1, 1, s_t);
        uint32_t nf = manualStep(BAND_VHF, 100, f, +1, na);
        TEST_ASSERT_TRUE(nf >= f);
        f = nf;
        TEST_ASSERT_TRUE(f <= RADIO_BANDS[BAND_VHF].hiKhz);
    }
    TEST_ASSERT_EQUAL_UINT32(107100, f);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_first_event_mult1);
    RUN_TEST(test_gear_ladder);
    RUN_TEST(test_multigrid_event);
    RUN_TEST(test_pause_reset);
    RUN_TEST(test_pause_eq_450_not_reset);
    RUN_TEST(test_circle_gap_keeps_gear);
    RUN_TEST(test_reversal_halves);
    RUN_TEST(test_reversal_boundary);
    RUN_TEST(test_wraparound);
    RUN_TEST(test_reset_api);
    RUN_TEST(test_dirty_n);
    RUN_TEST(test_floor_lock);
    RUN_TEST(test_ceil_lock);
    RUN_TEST(test_accel_combo_monotonic_in_band);
    return UNITY_END();
}

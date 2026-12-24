/**
 * @file test_main.cpp
 * @brief 电池电量纯逻辑单元测试（native + Unity；直接 include BatteryLogic.h 纯头）
 *
 * 运行：pio test -e native（必须显式指定 -e）
 * 覆盖（docs/电池电量自校准方案.md v1.2 §5.1）：
 *   1 插值/钳位/比例校正  2 曲线表健康性  3 预热序列（P0-2 回归）
 *   4 学习状态机八条路径（a 斜坡无平台 b CC+CV 期望时刻触发 c 未满保持拔线
 *     d 悬浮 e 尖峰清零重计 f 开机即恒定 g 放电台阶伪锁存 h 极慢充永不武装）
 *   5 有效域出域循环与配额保留  6 单调锁+死区+锁方向门槛  7 充电判定行为不变
 *
 * 合成序列标定（EMA τ=600tick 的斜坡稳态滞后 = d×(N−1)，d=mV/tick）：
 *   1mV/24tick → r=5mV/min → L≈25mV；1mV/96tick → L≈6.2mV(<8 不武装)。
 *   切平台后 err 从 25 衰减入阈 8 需 599×ln(25/8)≈682 tick，+240 保持 ≈922 tick。
 */
#include <stdint.h>
#include <unity.h>
#include "../../../../lib/Battery/BatteryLogic.h"

void setUp(void) {}
void tearDown(void) {}

/* ==================== 公共辅助 ==================== */

static Batlg L;
static int g_learnedCnt;
static uint16_t g_learnedVal;
static long g_tickIdx;
static long g_learnedTick;

/* 供局部实例循环喂入（用例 7 用局部 Batlg 验证与全局态无关） */
static void feedNInto(Batlg *s, uint32_t mv, long n)
{
    while (n-- > 0) batlg_tick(s, mv);
}

static void lreset(uint16_t full)
{
    batlg_reset(&L, full);
    g_learnedCnt = 0;
    g_learnedVal = 0;
    g_tickIdx = 0;
    g_learnedTick = -1;
}

static void feed(uint32_t mv)
{
    uint16_t r = batlg_tick(&L, mv);
    g_tickIdx++;
    if (r != 0)
    {
        g_learnedCnt++;
        g_learnedVal = r;
        g_learnedTick = g_tickIdx;
    }
}

static void feedN(uint32_t mv, long n)
{
    while (n-- > 0) feed(mv);
}

/* 慢斜坡：每 stepEvery 个 tick ±stepMv（近似 CC 恒流段/缓放电） */
static void feedRamp(long ticks, uint32_t startMv, int stepEvery, int stepMv)
{
    for (long t = 0; t < ticks; t++)
        feed(startMv + (t / stepEvery) * (uint32_t)stepMv);
}

/* ==================== 用例 1：曲线查表 ==================== */

void test_curve_interp_exact_points(void)
{
    /* 表上整点精确命中 */
    TEST_ASSERT_EQUAL_INT32(50, batlg_curve_pct(3840, 4200));
    TEST_ASSERT_EQUAL_INT32(75, batlg_curve_pct(3980, 4200));
    TEST_ASSERT_EQUAL_INT32(70, batlg_curve_pct(3950, 4200));
    TEST_ASSERT_EQUAL_INT32(95, batlg_curve_pct(4150, 4200));
    /* 段内插值（hi − into×pspan/span 下取整）：3930 ∈ [3910,3950) → 70−20×5/40=68 */
    TEST_ASSERT_EQUAL_INT32(68, batlg_curve_pct(3930, 4200));
}

void test_curve_clamp(void)
{
    TEST_ASSERT_EQUAL_INT32(100, batlg_curve_pct(4200, 4200));
    TEST_ASSERT_EQUAL_INT32(100, batlg_curve_pct(4300, 4200));
    TEST_ASSERT_EQUAL_INT32(0, batlg_curve_pct(3250, 4200));
    TEST_ASSERT_EQUAL_INT32(0, batlg_curve_pct(3000, 4200));
}

void test_curve_ratio_correction(void)
{
    /* 比例校正（合法锚点 4180）：4150×4200/4180=4169 → 100−31×5/50=97 */
    TEST_ASSERT_EQUAL_INT32(97, batlg_curve_pct(4150, 4180));
    /* 上界锚点：表底提前归零 ≤1%（3271×4200/4240=3240 < 3250 → 0） */
    TEST_ASSERT_EQUAL_INT32(0, batlg_curve_pct(3271, 4240));
    TEST_ASSERT_EQUAL_INT32(100, batlg_curve_pct(4300, 4240));
}

void test_curve_bad_learnedfull_fallback(void)
{
    /* NVS 异常值防御：越界 learnedFull 回默认 4200（除零随此消失） */
    TEST_ASSERT_EQUAL_INT32(50, batlg_curve_pct(3840, 0));
    TEST_ASSERT_EQUAL_INT32(50, batlg_curve_pct(3840, 9999));
}

/* ==================== 用例 2：表健康性 ==================== */

void test_table_strictly_monotonic(void)
{
    for (int i = 0; i + 1 < BATLG_NPTS; i++)
    {
        TEST_ASSERT_TRUE(BATLG_MV_TAB[i] > BATLG_MV_TAB[i + 1]);
        TEST_ASSERT_TRUE(BATLG_PCT_TAB[i] > BATLG_PCT_TAB[i + 1]);
    }
    TEST_ASSERT_EQUAL_UINT16(4200, BATLG_MV_TAB[0]);
    TEST_ASSERT_EQUAL_UINT16(3250, BATLG_MV_TAB[BATLG_NPTS - 1]);
    TEST_ASSERT_EQUAL_UINT16(100, BATLG_PCT_TAB[0]);
    TEST_ASSERT_EQUAL_UINT16(0, BATLG_PCT_TAB[BATLG_NPTS - 1]);
}

/* ==================== 用例 3：预热序列（P0-2 回归） ==================== */

void test_warmup_follows_truth_no_zero_freeze(void)
{
    Batlg W;
    batlg_reset(&W, 4200);
    /* 满窗（12 样本）前用瞬时值跟随：首 tick 即真值 64（3900 → 65−10×5/40），绝非 0 */
    batlg_tick(&W, 3900);
    TEST_ASSERT_EQUAL_INT32(64, batlg_pct(&W));
    /* 递增样本过满窗切换点：pct 全程跟随真值量级，不允许被欠样本均值压 0 后锁死 */
    for (int k = 1; k <= 30; k++)
    {
        batlg_tick(&W, 3900 + 10 * k);
        TEST_ASSERT_TRUE(batlg_pct(&W) >= 60);
        TEST_ASSERT_TRUE(batlg_pct(&W) <= 100);
    }
}

/* ==================== 用例 4：学习状态机 ==================== */

/* 4a：恒流斜坡（0.5mV/6s，真实 CC 段量级）一直爬到域顶，无 CV 平台 → 不触发 */
void test_a_ramp_no_plateau_never_learns(void)
{
    lreset(4200);
    /* 3800→4240 每 24 tick +1mV：10560 tick，滞后 L≈25mV → armed 置位但无平台 */
    feedRamp(10560, 3800, 24, 1);
    TEST_ASSERT_EQUAL_INT32(0, g_learnedCnt);
    TEST_ASSERT_TRUE(L.armed); /* 武装成立，拦它的是"无平台段" */
}

/* 4b：CC 爬升后切 CV 平台 → 触发一次，学习值≈平台值。
 * 触发延时实测锚定 1039 tick（整数 EMA 衰减入阈 err≤7 需 599×ln(25/7)≈762，
 * +240 保持 + fast 12 窗过渡），窗口 ±5%：[987,1091] */
void test_b_cc_then_cv_learns_at_expected_time(void)
{
    lreset(4200);
    feedRamp(9600, 3800, 24, 1); /* CC：3800→4199 */
    long t0 = g_tickIdx;         /* 切平台 */
    feedN(4200, 3000);
    TEST_ASSERT_EQUAL_INT32(1, g_learnedCnt);
    TEST_ASSERT_TRUE(g_learnedVal >= 4180 && g_learnedVal <= 4220);
    long delay = g_learnedTick - t0;
    TEST_ASSERT_TRUE(delay >= 987 && delay <= 1091);
}

/* 4c：平台计数进行中拔线（电压跌出判出阈值）→ 会话关 → 不学习 */
void test_c_unplug_before_hold_no_learn(void)
{
    lreset(4200);
    feedRamp(9600, 3800, 24, 1);
    feedN(4200, 900); /* 平台 900 tick：err 已入阈计数中但 <240+衰减需求 */
    feed(4000);       /* 拔线：≤4100 阈值判出 */
    feedN(4000, 1000);
    TEST_ASSERT_EQUAL_INT32(0, g_learnedCnt);
}

/* 4d：空机 USB 悬浮（恒 4293）→ 阈值判入开会话但非悬浮门槛拦截 → 不学习 */
void test_d_usb_floating_never_learns(void)
{
    lreset(4200);
    feedN(4293, 7200); /* 1 小时 */
    TEST_ASSERT_EQUAL_INT32(0, g_learnedCnt);
    TEST_ASSERT_EQUAL_INT32(100, batlg_pct(&L)); /* 悬浮显示钳 100 */
}

/* 4e：平台计数中的大尖峰经 fast 12 样本窗传播为 ~12 tick 越界 → 清零重计；
 * 无论孤立/三连，最终必须仍触发（推迟有界）且学习值正确——
 * 清零重计对"穿透 12 均值的真扰动"是正确行为（ADC 噪声级扰动被 fast 滤除不越界） */
static long run_cv_with_spikes(int spikeMode)
{
    lreset(4200);
    feedRamp(9600, 3800, 24, 1);
    for (long t = 0; t < 4000; t++)
    {
        if (spikeMode == 1 && (t == 700 || t == 710)) { feed(4400); continue; }
        if (spikeMode == 2 && (t >= 700 && t <= 702)) { feed(4400); continue; }
        feed(4200);
        if (g_learnedCnt > 0) return g_learnedTick - 9600;
    }
    return -1;
}

void test_e_spikes_delay_but_still_learn(void)
{
    long dClean = run_cv_with_spikes(0);
    long dIso = run_cv_with_spikes(1);
    long dTri = run_cv_with_spikes(2);
    TEST_ASSERT_TRUE(dClean >= 987 && dClean <= 1091);
    TEST_ASSERT_TRUE(dIso > 0);
    TEST_ASSERT_TRUE(dTri > 0);
    /* 尖峰清零重计：推迟 = 出窗(~12) + 保持(240) + 余量，有界 */
    TEST_ASSERT_TRUE(dIso - dClean < 400);
    TEST_ASSERT_TRUE(dTri - dClean < 400);
    TEST_ASSERT_EQUAL_INT32(1, g_learnedCnt); /* 最后跑的序列恰学习一次 */
}

/* 4f：开机即恒定（满电电池不插电开机、阈值路径误亮 charging、EMA 刚初始化）
 * → 永不武装 → 1 小时无学习（互审第 2 轮 P1-A 路径 1） */
void test_f_poweron_at_full_never_learns(void)
{
    lreset(4200);
    feedN(4200, 7200);
    TEST_ASSERT_EQUAL_INT32(0, g_learnedCnt);
    TEST_ASSERT_FALSE(L.armed);
    TEST_ASSERT_TRUE(L.charging); /* 误亮确实发生（真实场景前提） */
}

/* 4g：放电中 +40mV 台阶 → s_charging 伪锁存为真，武装成立，
 * 但整段读数净下降 → 净升约束拦截（互审第 2 轮 P1-A 路径 4） */
void test_g_discharge_step_latch_blocked_by_net_rise(void)
{
    lreset(4200);
    feedRamp(1200, 4150, 24, -1); /* 缓降 4150→4101（−2.5mV/min，趋势不激活） */
    feed(4140);                   /* 关功放负载台阶 +40mV */
    feedN(4140, 6000);            /* 平稳：+36mV/窗 → 趋势判入并锁存；EMA 追平 → 平台计数达成 */
    TEST_ASSERT_EQUAL_INT32(0, g_learnedCnt);
    TEST_ASSERT_TRUE(L.armed);    /* 台阶确实把武装位抬起来了 */
    TEST_ASSERT_TRUE(L.charging); /* 伪锁存确实发生 */
}

/* 4h：极慢充（1mV/96tick ≈ 1.25mV/min，滞后 ≈6.2mV < 8）→ 永不武装 → 不学习 */
void test_h_ultra_slow_charge_never_arms(void)
{
    lreset(4200);
    feedRamp(32640, 3900, 96, 1); /* 3900→4240 全程域内爬升 */
    TEST_ASSERT_EQUAL_INT32(0, g_learnedCnt);
    TEST_ASSERT_FALSE(L.armed);
}

/* ==================== 用例 5：有效域出域循环与配额保留 ==================== */

/* 出域窗口的现实形态只有 (4240,4250)（<4100 平台会被判出关会话；≥4250 是悬浮）：
 * 4245 平台反复触发判定均出域 → 不学习且不消耗配额；转 4200 后同会话仍可学习 */
void test_domain_out_then_in_quota_not_consumed(void)
{
    lreset(4200);
    feedRamp(8400, 3900, 24, 2); /* 快爬 3900→4244（6s 窗 delta 2mV 趋势不判入，≥4180 阈值判入） */
    feedN(4245, 3000);           /* 域外平台：判定→出域→归零→重计，循环 */
    TEST_ASSERT_EQUAL_INT32(0, g_learnedCnt);
    feedN(4200, 4000);           /* 台阶回域内平台 → 同会话域内达成 → 学习 */
    TEST_ASSERT_EQUAL_INT32(1, g_learnedCnt);
    TEST_ASSERT_TRUE(g_learnedVal >= 4190 && g_learnedVal <= 4210);
}

/* ==================== 用例 6：单调锁 + 死区 + 锁方向门槛 ==================== */

void test_monotonic_discharge_glitch_no_rebound(void)
{
    lreset(4200);
    int32_t prev = 100;
    for (long t = 0; t < 3000; t++)
    {
        uint32_t mv = 4000 - (t / 24); /* 缓降 2.5mV/min */
        if (t == 1200) mv += 20;       /* 单点 +20mV 毛刺（≈3% 电量） */
        batlg_tick(&L, mv);
        TEST_ASSERT_TRUE(batlg_pct(&L) <= prev); /* 放电中显示只降不升 */
        prev = batlg_pct(&L);
    }
    TEST_ASSERT_TRUE(prev < 90); /* 全程确有下降（非死值断言） */
}

void test_display_deadzone(void)
{
    lreset(4200);
    feedN(3980, 2000); /* 静置稳定：3980 → 75% */
    TEST_ASSERT_EQUAL_INT32(75, batlg_pct(&L));
    feedN(3970, 100); /* pctCur=74，Δ1 < 死区 → 不刷新 */
    TEST_ASSERT_EQUAL_INT32(75, batlg_pct(&L));
    feedN(3955, 200); /* pctCur=71，Δ4 ≥ 死区 → 跳到 71 */
    TEST_ASSERT_EQUAL_INT32(71, batlg_pct(&L));
}

void test_lock_direction_gate(void)
{
    lreset(4200);
    feedN(4150, 2000); /* 基线：4150∈(4100,4180) 无阈值、无趋势 → charging false */
    TEST_ASSERT_FALSE(L.charging);
    TEST_ASSERT_FALSE(L.lockChg);
    /* 假充电边沿：+6mV/6s ×4 步 → 4174，趋势 3 轮判入（<4180 不走阈值） */
    for (int k = 0; k < 4; k++) feedN(4150 + 6 * (k + 1), 12);
    feedN(4174, 200); /* 锁存 100s（<3min 门槛） */
    TEST_ASSERT_TRUE(L.charging);  /* 误判成立 */
    TEST_ASSERT_FALSE(L.lockChg);  /* 持续不足 3min，锁不开 */
    /* 回落：−6mV/6s → 反向趋势判出，继续放电 */
    for (int k = 0; k < 12; k++) feedN(4174 - 6 * (k + 1), 12);
    feedN(4102, 200);
    TEST_ASSERT_FALSE(L.charging);
    /* 真充电：恒 4190 ≥4180 阈值判入，持续 >3min → 开锁，显示上调到查表值 */
    feedN(4190, 2500);
    TEST_ASSERT_TRUE(L.lockChg);
    TEST_ASSERT_EQUAL_INT32(99, batlg_pct(&L)); /* curve(4190)=100−10×5/50 */
}

/* ==================== 用例 7：充电软判定行为不变（等价重构锁定） ==================== */

void test_charging_threshold_paths(void)
{
    Batlg W;
    batlg_reset(&W, 4200);
    batlg_tick(&W, 4200); /* ≥4180 即时判入（tick 1） */
    TEST_ASSERT_TRUE(W.charging);

    batlg_reset(&W, 4200);
    feedNInto(&W, 4000, 300); /* 恒 4000：恒 false */
    TEST_ASSERT_FALSE(W.charging);

    batlg_reset(&W, 4200);
    batlg_tick(&W, 4095);
    feedNInto(&W, 4185, 5); /* 跳 4185 → 判入 */
    TEST_ASSERT_TRUE(W.charging);
    feedNInto(&W, 4170, 400); /* 4170 ∈ (4100,4180)：无阈值干预，锁存 */
    TEST_ASSERT_TRUE(W.charging);
    feedNInto(&W, 4095, 5); /* ≤4100 判出 */
    TEST_ASSERT_FALSE(W.charging);
}

void test_charging_trend_paths(void)
{
    Batlg W;
    /* 预热期（历史未满 24）趋势待命：(4100,4180) 开区间内缓升不判入 */
    batlg_reset(&W, 4200);
    for (int k = 0; k < 22; k++) batlg_tick(&W, 4104 + 6 * (k / 12));
    TEST_ASSERT_FALSE(W.charging);

    /* 满窗后 +6mV/6s 缓升 → 趋势 3 轮确认判入（电压全程在趋势开区间） */
    batlg_reset(&W, 4200);
    for (int k = 0; k < 30; k++) batlg_tick(&W, 4104);
    for (int k = 0; k < 40; k++) batlg_tick(&W, 4104 + 6 * (k / 12));
    TEST_ASSERT_TRUE(W.charging);

    /* 4120 平台锁存（无阈值干预、无反趋势 → 保持） */
    feedNInto(&W, 4120, 600);
    TEST_ASSERT_TRUE(W.charging);

    /* −6mV/6s 缓降（停在 >4100）→ 反向趋势 3 轮判出 */
    for (int k = 0; k < 40; k++) batlg_tick(&W, 4120 - 6 * (k / 12));
    feedNInto(&W, 4104, 100);
    TEST_ASSERT_FALSE(W.charging);
}

/* ==================== 用例 8：resync 上调重同步逃生门（§9 冻结修复） ==================== */

/* 8a 冻结复现回归（方案 §9.6-A 序列）：放电到低位 → 插电恒流充电，
 * 旧实现显示冻结在插电前值（真机 3900mV 显 7%）；resync 须阶梯跟随恢复 */
void test_resync_freeze_recovery(void)
{
    lreset(4200);
    long t = 0;
    for (; t < 12000; t++) batlg_tick(&L, 4150 - (t / 24)); /* 放电 4150→3651 */
    int frozen = L.pctDisp;
    TEST_ASSERT_TRUE(frozen <= 15); /* 冻结起点在低位 */
    int jumps = 0, firstJump = -1, prev = L.pctDisp;
    for (int k = 0; k < 9000; k++, t++)
    {
        uint32_t mv = 3675 + (uint32_t)(k / 24);
        if (k == 0) mv += 15; /* 插电台阶 */
        batlg_tick(&L, mv);
        if (L.pctDisp != prev) { jumps++; if (firstJump < 0) firstJump = k; prev = L.pctDisp; }
    }
    /* 首跳 = gap% 攒到 12 的累积（~1400 tick）+600 保持 +fast 过渡；0.5C 下 ~17.5min。
     * 无 mV 门原型实测 1956，加 40mV 门后略延后 */
    TEST_ASSERT_TRUE(firstJump >= 1500 && firstJump <= 3000);
    TEST_ASSERT_TRUE(jumps >= 2);              /* 阶梯多跳 */
    TEST_ASSERT_TRUE(L.pctDisp >= 60);         /* 1h 充电后跟随到高位 */
}

/* 8b 功放台阶不误触发：+60mV 台阶（display 差 14%）持续 480 tick（<5min）后回落
 * → resync 计数清零，全程不得上调 */
void test_resync_short_step_no_jump(void)
{
    lreset(4200);
    feedN(3840, 2500); /* 稳态：pctDisp=50 */
    TEST_ASSERT_EQUAL_INT32(50, batlg_pct(&L));
    int maxSeen = 0;
    feedN(3900, 480); /* 台阶 +60mV：gap 14%/60mV 过双门，计数 480<600 */
    maxSeen = L.pctDisp;
    for (long t = 0; t < 2400; t++) batlg_tick(&L, 3844 - t / 24); /* 回落缓放 */
    if (L.pctDisp > maxSeen) maxSeen = L.pctDisp;
    TEST_ASSERT_TRUE(maxSeen <= 50); /* 全程无上调（回落段只许降） */
}

/* 8c 边界：双门持续满 600 tick 必跳（fast 12 窗过渡占 ~10 tick，落在 600~700 间） */
void test_resync_boundary_fires_after_hold(void)
{
    lreset(4200);
    feedN(3840, 2500); /* pctDisp=50, pctDispMv=3840 */
    feedN(3900, 600);  /* 台阶后 600 tick：计数 ~590 未满 */
    TEST_ASSERT_EQUAL_INT32(50, batlg_pct(&L)); /* 尚未跳 */
    feedN(3900, 200);  /* 再 200 tick：计数早已满 */
    TEST_ASSERT_EQUAL_INT32(64, batlg_pct(&L)); /* 已强制跟随 curve(3900)=64 */
}

/* 8d 不累计：480 tick 台阶 + 回落清零 + 480 tick 台阶 → 两次都不足 600，不跳 */
void test_resync_no_accumulate(void)
{
    lreset(4200);
    feedN(3840, 2500);
    int maxSeen = L.pctDisp;
    feedN(3900, 480);                        /* 第一段 480 */
    for (long t = 0; t < 200; t++) batlg_tick(&L, 3840); /* 回落基段：清零 */
    maxSeen = (L.pctDisp > maxSeen) ? L.pctDisp : maxSeen;
    feedN(3900, 480);                        /* 第二段 480（若累计则 960>600 会跳） */
    maxSeen = (L.pctDisp > maxSeen) ? L.pctDisp : maxSeen;
    for (long t = 0; t < 1000; t++) batlg_tick(&L, 3839 - t / 24); /* 缓放收尾 */
    TEST_ASSERT_TRUE(maxSeen <= 50);         /* 全程无上调 → 严格清零语义成立 */
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_curve_interp_exact_points);
    RUN_TEST(test_curve_clamp);
    RUN_TEST(test_curve_ratio_correction);
    RUN_TEST(test_curve_bad_learnedfull_fallback);
    RUN_TEST(test_table_strictly_monotonic);
    RUN_TEST(test_warmup_follows_truth_no_zero_freeze);
    RUN_TEST(test_a_ramp_no_plateau_never_learns);
    RUN_TEST(test_b_cc_then_cv_learns_at_expected_time);
    RUN_TEST(test_c_unplug_before_hold_no_learn);
    RUN_TEST(test_d_usb_floating_never_learns);
    RUN_TEST(test_e_spikes_delay_but_still_learn);
    RUN_TEST(test_f_poweron_at_full_never_learns);
    RUN_TEST(test_g_discharge_step_latch_blocked_by_net_rise);
    RUN_TEST(test_h_ultra_slow_charge_never_arms);
    RUN_TEST(test_domain_out_then_in_quota_not_consumed);
    RUN_TEST(test_monotonic_discharge_glitch_no_rebound);
    RUN_TEST(test_display_deadzone);
    RUN_TEST(test_lock_direction_gate);
    RUN_TEST(test_charging_threshold_paths);
    RUN_TEST(test_charging_trend_paths);
    RUN_TEST(test_resync_freeze_recovery);
    RUN_TEST(test_resync_short_step_no_jump);
    RUN_TEST(test_resync_boundary_fires_after_hold);
    RUN_TEST(test_resync_no_accumulate);
    return UNITY_END();
}

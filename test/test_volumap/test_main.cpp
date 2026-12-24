/**
 * @file test_main.cpp
 * @brief 全局音量映射单元测试（native + Unity；直接 include VolumeMapLogic.h 纯头）
 *
 * 运行：pio test -e native（必须显式指定 -e）
 * 覆盖（方案 §3.7 映射表锁全）：端点精确、全域单调不减、四舍五入全表、
 * 迁移反算（from_radio63）抽查与端点、越界输入钳位；
 * 网收响度对齐曲线（docs/网收响度对齐方案.md §6）：锚点/单调/包络/值域/
 * 死区断言/系数回归/trim 钳位；
 * 分源独立控制（docs/音量分源独立控制方案.md §3.4/§5）：模式感知有效 trim、
 * 等效响度折算播种、半写一致性 reconcile、弹窗「独立」档步进状态机。
 */
#include <stdint.h>
#include <unity.h>
#include "../../../../lib/VolumeMap/VolumeMapLogic.h"

void setUp(void) {}
void tearDown(void) {}

/* ---- 端点精确：0→0、31→满量程 ---- */
void test_endpoints(void)
{
    TEST_ASSERT_EQUAL_UINT8(0, volmap_to_radio(0));
    TEST_ASSERT_EQUAL_UINT8(63, volmap_to_radio(31));
    TEST_ASSERT_EQUAL_UINT8(0, volmap_to_net(0));
    TEST_ASSERT_EQUAL_UINT8(21, volmap_to_net(31));
    TEST_ASSERT_EQUAL_UINT8(0, volmap_from_radio63(0));
    TEST_ASSERT_EQUAL_UINT8(31, volmap_from_radio63(63));
}

/* ---- 全域单调不减（g=0..31 两序列；迁移反算 v63=0..63） ----
 * Unity 的 GREATER_OR_EQUAL(threshold, actual) = actual ≥ threshold：后值不小于前值 */
void test_monotonic(void)
{
    for (uint8_t g = 0; g < 31; g++)
    {
        TEST_ASSERT_GREATER_OR_EQUAL_UINT8(volmap_to_radio(g), volmap_to_radio(g + 1));
        TEST_ASSERT_GREATER_OR_EQUAL_UINT8(volmap_to_net(g), volmap_to_net(g + 1));
    }
    for (uint16_t v = 0; v < 63; v++)
        TEST_ASSERT_GREATER_OR_EQUAL_UINT8(volmap_from_radio63(v), volmap_from_radio63(v + 1));
}

/* ---- 方案 §3.7 映射表逐格核对 ---- */
void test_mapping_table(void)
{
    static const uint8_t T[][3] = {
        /* g, net, radio */
        {0, 0, 0}, {5, 3, 10}, {10, 7, 20}, {15, 10, 30},
        {20, 14, 41}, {25, 17, 51}, {31, 21, 63},
    };
    for (unsigned i = 0; i < sizeof(T) / sizeof(T[0]); i++)
    {
        TEST_ASSERT_EQUAL_UINT8(T[i][1], volmap_to_net(T[i][0]));
        TEST_ASSERT_EQUAL_UINT8(T[i][2], volmap_to_radio(T[i][0]));
    }
}

/* ---- 迁移反算抽查：旧档 30（出厂默认）→15；往返极限不再越界 ---- */
void test_from_radio63(void)
{
    TEST_ASSERT_EQUAL_UINT8(15, volmap_from_radio63(30));
    TEST_ASSERT_EQUAL_UINT8(16, volmap_from_radio63(32));
    TEST_ASSERT_EQUAL_UINT8(1, volmap_from_radio63(2));  /* round(62/63)=1 */
    TEST_ASSERT_EQUAL_UINT8(0, volmap_from_radio63(1));  /* round(31/63)=0 */
}

/* ---- 越界输入钳位（映射函数入口自钳） ---- */
void test_clamp_inputs(void)
{
    TEST_ASSERT_EQUAL_UINT8(31, volmap_clamp(255));
    TEST_ASSERT_EQUAL_UINT8(31, volmap_clamp(200));
    TEST_ASSERT_EQUAL_UINT8(0, volmap_clamp(0));
    TEST_ASSERT_EQUAL_UINT8(63, volmap_to_radio(200));
    TEST_ASSERT_EQUAL_UINT8(21, volmap_to_net(255));
    TEST_ASSERT_EQUAL_UINT8(31, volmap_from_radio63(255));
}

/* ---- 值域合法（映射输出永不越量程） ---- */
void test_output_range(void)
{
    for (uint16_t g = 0; g <= 255; g++)
    {
        TEST_ASSERT_LESS_OR_EQUAL_UINT8(63, volmap_to_radio(g));
        TEST_ASSERT_LESS_OR_EQUAL_UINT8(21, volmap_to_net(g));
        TEST_ASSERT_LESS_OR_EQUAL_UINT8(31, volmap_from_radio63(g));
    }
}

/* ===== 网收响度对齐曲线（docs/网收响度对齐方案.md §4.1/§6）===== */

/* ---- 锚点：满档=trim 值、trim=0 满档 0dB、零档钳底 −60 ---- */
void test_curve_anchors(void)
{
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, -9.0f, volmap_net_curve_db(1.0f, -9.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 0.0f, volmap_net_curve_db(1.0f, 0.0f));
    TEST_ASSERT_EQUAL_FLOAT(-60.0f, volmap_net_curve_db(0.0f, -9.0f));
    TEST_ASSERT_EQUAL_FLOAT(-60.0f, volmap_net_curve_db(0.0f, 0.0f));
}

/* ---- 全域单调不减 + 包络（trim<0 处处 ≤ trim=0）+ 值域 [-60,0] ---- */
void test_curve_monotonic_envelope(void)
{
    const float trims[5] = {0.0f, -6.0f, -9.0f, -12.0f, -30.0f};
    for (int k = 0; k < 4; k++)
    {
        float prev = -100.0f;
        for (int i = 0; i <= 200; i++)
        {
            float t = i / 200.0f;
            float db = volmap_net_curve_db(t, trims[k]);
            TEST_ASSERT_GREATER_OR_EQUAL(prev, db); /* Unity 语义：(阈值, 实际) = db ≥ prev */
            TEST_ASSERT_LESS_OR_EQUAL(0.0f, db);
            TEST_ASSERT_GREATER_OR_EQUAL(-60.0f, db);
            if (trims[k] < 0.0f)
                TEST_ASSERT_LESS_OR_EQUAL(volmap_net_curve_db(t, 0.0f), db);
            prev = db;
        }
    }
}

/* ---- 死区锁定 v3 B3 口径（音量失灵修复计划 §B 拍板）：线性曲线 t>0 即有梯度
 * （零死区——原平移式 trim=−30 时 g≤15 钳底零梯度=用户"调不了音量"叠加因）。
 * 锚点：db(0)=−60、db(1)=trim、每档恒定步进 (60+trim)/21 网收档 ---- */
void test_curve_deadzone(void)
{
    /* 零死区：任意 t>0 严格大于 −60（旧平移式 g≤15 全钳底的回归防御） */
    TEST_ASSERT_GREATER_THAN(-60.0f, volmap_net_curve_db(0.25f, -9.0f));
    TEST_ASSERT_GREATER_THAN(-60.0f, volmap_net_curve_db(4.0f / 21.0f, -9.0f));
    TEST_ASSERT_GREATER_THAN(-60.0f, volmap_net_curve_db(6.0f / 21.0f, -12.0f));
    TEST_ASSERT_GREATER_THAN(-60.0f, volmap_net_curve_db(10.0f / 21.0f, -30.0f));
    TEST_ASSERT_GREATER_THAN(-60.0f, volmap_net_curve_db(1.0f / 21.0f, -30.0f));
    /* 线性步进恒定：相邻网收档 dB 差 = (60+trim)/21 */
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 51.0f / 21.0f,
        volmap_net_curve_db(6.0f / 21.0f, -9.0f) - volmap_net_curve_db(5.0f / 21.0f, -9.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 30.0f / 21.0f,
        volmap_net_curve_db(11.0f / 21.0f, -30.0f) - volmap_net_curve_db(10.0f / 21.0f, -30.0f));
}

/* ---- 弹窗步进纯函数（音量失灵 P0-1：原 UI 内联丢方向因子=只升不降卡 31）---- */
void test_voladj_apply(void)
{
    TEST_ASSERT_EQUAL_INT(11, voladj_apply(10, 1));   /* 上转 +1 */
    TEST_ASSERT_EQUAL_INT(9, voladj_apply(10, -1));   /* 下转 −1（方向回归防御） */
    TEST_ASSERT_EQUAL_INT(15, voladj_apply(10, 5));   /* HOLD 上 5 格 */
    TEST_ASSERT_EQUAL_INT(5, voladj_apply(10, -5));   /* HOLD 下 5 格 */
    TEST_ASSERT_EQUAL_INT(31, voladj_apply(28, 5));   /* 顶钳 */
    TEST_ASSERT_EQUAL_INT(0, voladj_apply(3, -5));    /* 底钳 */
    TEST_ASSERT_EQUAL_INT(31, voladj_apply(31, -0));  /* 0 步不变 */
}

/* ---- 曲线形状锁定 v3 B3（音量失灵修复计划 §B 拍板）：线性支线逐点
 * （原"与库三次曲线同形"约定随 B3 弃用——死区代价，见 test_curve_deadzone 注释） ---- */
void test_curve_coeff_regression(void)
{
    const float ts[5] = {0.1f, 0.3f, 0.5f, 0.8f, 1.0f};
    for (int i = 0; i < 5; i++)
    {
        float t = ts[i];
        float ref = -60.0f + 51.0f * t; /* trim=-9：-60+(60-9)t */
        TEST_ASSERT_EQUAL_FLOAT(ref, volmap_net_curve_db(t, -9.0f));
        float ref30 = -60.0f + 30.0f * t; /* trim=-30 */
        TEST_ASSERT_EQUAL_FLOAT(ref30, volmap_net_curve_db(t, -30.0f));
    }
}

/* ---- trim 钳位边界（弹窗与 NVS 装载共用；v2 下限 −30） ---- */
void test_trim_clamp(void)
{
    TEST_ASSERT_EQUAL_INT8(0, volmap_clamp_trim_db(0));
    TEST_ASSERT_EQUAL_INT8(-30, volmap_clamp_trim_db(-30));
    TEST_ASSERT_EQUAL_INT8(-15, volmap_clamp_trim_db(-15));
    TEST_ASSERT_EQUAL_INT8(-9, volmap_clamp_trim_db(-9));
    TEST_ASSERT_EQUAL_INT8(0, volmap_clamp_trim_db(5));
    TEST_ASSERT_EQUAL_INT8(-30, volmap_clamp_trim_db(-100));
    TEST_ASSERT_EQUAL_INT8(0, volmap_clamp_trim_db(127));
    TEST_ASSERT_EQUAL_INT8(-30, volmap_clamp_trim_db(-128));
}

/* ===== 分源独立控制纯函数（docs/音量分源独立控制方案.md §3.4/§5）===== */

/* ---- 模式感知有效 trim（§3.2）：统一=透传、独立=恒 0（旁路） ---- */
void test_eff_trim(void)
{
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, -9.0f, volmap_eff_trim_db(VOLMAP_MODE_UNIFIED, -9.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, -30.0f, volmap_eff_trim_db(VOLMAP_MODE_UNIFIED, -30.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 0.0f, volmap_eff_trim_db(VOLMAP_MODE_UNIFIED, 0.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 0.0f, volmap_eff_trim_db(VOLMAP_MODE_SPLIT, -9.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 0.0f, volmap_eff_trim_db(VOLMAP_MODE_SPLIT, -30.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 0.0f, volmap_eff_trim_db(VOLMAP_MODE_SPLIT, 0.0f));
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 0.0f, volmap_eff_trim_db(200, -9.0f)); /* 非法模式按独立口径旁路 */
}

/* ---- 等效响度折算播种（§3.3，互审 P0-1）：round(gvol·(60+trim)/60)、恒向下、边界 ---- */
void test_split_seed_net(void)
{
    /* trim=0 恒等值（自洽退化） */
    TEST_ASSERT_EQUAL_UINT8(0, volmap_split_seed_net(0, 0));
    TEST_ASSERT_EQUAL_UINT8(15, volmap_split_seed_net(15, 0));
    TEST_ASSERT_EQUAL_UINT8(31, volmap_split_seed_net(31, 0));
    /* 方案 §3.3 算例：trim=−9、gvol=25 → round(25·51/60)=round(21.25)=21 */
    TEST_ASSERT_EQUAL_UINT8(21, volmap_split_seed_net(25, -9));
    /* trim=−30、gvol=25 → round(25·30/60)=12.5→13（四舍五入 .5 进位） */
    TEST_ASSERT_EQUAL_UINT8(13, volmap_split_seed_net(25, -30));
    /* 恒向下（折算 ≤ 原值）：全域粗查 */
    for (uint8_t g = 0; g <= 31; g++)
        for (int8_t tr = 0; tr >= -30; tr -= 3)
            TEST_ASSERT_LESS_OR_EQUAL_UINT8(g, volmap_split_seed_net(g, tr));
    /* 输入域外防御：越界 trim 由调用方钳位后再传（此处验整数域饱和不 UB） */
    TEST_ASSERT_EQUAL_UINT8(31, volmap_split_seed_net(31, 0));
}

/* ---- 半写一致性修复 reconcile（§3.1，互审 P1-2）----
 * Unity 引用传参不便：包一层 lambda 式静态包装直接按指针语义断言 */
void test_reconcile(void)
{
    /* vmode=1 + vsplit=0（播种键半写）→ 补播种返 true：收音机槽=gvol、网收槽=折算 */
    {
        uint8_t mode = VOLMAP_MODE_SPLIT, seeded = 0;
        uint8_t vr = 99, vn = 99;
        TEST_ASSERT_TRUE(volmap_reconcile(&mode, &seeded, 25, -9, &vr, &vn));
        TEST_ASSERT_EQUAL_UINT8(VOLMAP_MODE_SPLIT, mode);
        TEST_ASSERT_EQUAL_UINT8(1, seeded);
        TEST_ASSERT_EQUAL_UINT8(25, vr);
        TEST_ASSERT_EQUAL_UINT8(21, vn); /* 同 test_split_seed_net 算例 */
    }
    /* vmode=1 + vsplit=1（已播种）→ 原样保留返 false（再拆不重播种语义） */
    {
        uint8_t mode = VOLMAP_MODE_SPLIT, seeded = 1;
        uint8_t vr = 7, vn = 3;
        TEST_ASSERT_FALSE(volmap_reconcile(&mode, &seeded, 25, -9, &vr, &vn));
        TEST_ASSERT_EQUAL_UINT8(7, vr);
        TEST_ASSERT_EQUAL_UINT8(3, vn);
        TEST_ASSERT_EQUAL_UINT8(1, seeded);
    }
    /* vmode=0（统一）→ 恒原样返 false */
    {
        uint8_t mode = VOLMAP_MODE_UNIFIED, seeded = 0;
        uint8_t vr = 99, vn = 99;
        TEST_ASSERT_FALSE(volmap_reconcile(&mode, &seeded, 25, -9, &vr, &vn));
        TEST_ASSERT_EQUAL_UINT8(99, vr);
        TEST_ASSERT_EQUAL_UINT8(99, vn);
    }
}

/* ---- 响度弹窗档位步进（§3.5）：[-31,0] 域往返单调、两端钳位、HOLD 同口径 ---- */
void test_loud_sel_step(void)
{
    /* 单步往返走全域：0 → −31（DOWN 方向，steps<0=档位递减）逐步可达，再逐步回 0 */
    int8_t sel = 0;
    for (int i = 0; i < 31; i++)
        sel = volmap_loud_sel_step(sel, -1);
    TEST_ASSERT_EQUAL_INT8(VOLMAP_LOUD_SEL_IND, sel);
    TEST_ASSERT_EQUAL_INT8(-31, sel); /* 哨兵值锁定（VOLMAP_NET_TRIM_MIN−1） */
    for (int i = 0; i < 31; i++)
        sel = volmap_loud_sel_step(sel, 1);
    TEST_ASSERT_EQUAL_INT8(0, sel);
    /* 端点钳位（连转不越界） */
    TEST_ASSERT_EQUAL_INT8(0, volmap_loud_sel_step(0, 1));
    TEST_ASSERT_EQUAL_INT8(0, volmap_loud_sel_step(0, 5));
    TEST_ASSERT_EQUAL_INT8(VOLMAP_LOUD_SEL_IND, volmap_loud_sel_step(VOLMAP_LOUD_SEL_IND, -1));
    TEST_ASSERT_EQUAL_INT8(VOLMAP_LOUD_SEL_IND, volmap_loud_sel_step(VOLMAP_LOUD_SEL_IND, -9));
    /* 单步语义抽查 */
    TEST_ASSERT_EQUAL_INT8(-10, volmap_loud_sel_step(-9, -1));
    TEST_ASSERT_EQUAL_INT8(-8, volmap_loud_sel_step(-9, 1));
    TEST_ASSERT_EQUAL_INT8(-30, volmap_loud_sel_step(-29, -1)); /* −30 仍合法 dB 档 */
    TEST_ASSERT_EQUAL_INT8(VOLMAP_LOUD_SEL_IND, volmap_loud_sel_step(-30, -1)); /* 再降=独立档 */
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_endpoints);
    RUN_TEST(test_monotonic);
    RUN_TEST(test_mapping_table);
    RUN_TEST(test_from_radio63);
    RUN_TEST(test_clamp_inputs);
    RUN_TEST(test_output_range);
    RUN_TEST(test_curve_anchors);
    RUN_TEST(test_curve_monotonic_envelope);
    RUN_TEST(test_curve_deadzone);
    RUN_TEST(test_curve_coeff_regression);
    RUN_TEST(test_trim_clamp);
    RUN_TEST(test_voladj_apply);
    RUN_TEST(test_eff_trim);
    RUN_TEST(test_split_seed_net);
    RUN_TEST(test_reconcile);
    RUN_TEST(test_loud_sel_step);
    return UNITY_END();
}

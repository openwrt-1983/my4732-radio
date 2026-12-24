/**
 * @file test_main.cpp
 * @brief 四物理按键：手势状态机 + 上下文绑定矩阵单元测试（native + Unity；时序注入式）
 *
 * 运行：pio test -e native（docs/物理按键与全场景绑定方案.md §14）
 * 覆盖：出厂默认表；**不变量（每格默认动作 ∈ 该上下文掩码）**；求值五步顺序；
 * 改绑/单格清除/全清/越界；消抖；单击（绑定感知零延迟 vs 250ms 窗延迟）；
 * 双击；长按（600ms 单次/不连发/松开无补偿）；四条边界；上电静默窗。
 *
 * 注：采样只覆盖键1..3（键4=拨轮中键，由 DialEncoder 驱动，不经本模块采样）。
 */
#include <stdint.h>
#include <string.h>
#include "HwKeys.h"
#include <unity.h>

/* ---- 事件记录 ---- */
static uint8_t s_evKey[64];
static uint8_t s_evGes[64];
static int s_n = 0;

static void drain(void)
{
    while (hwKeysPoll())
    {
        if (s_n < 64)
        {
            s_evKey[s_n] = hwKeysEventKey();
            s_evGes[s_n] = (uint8_t)hwKeysEventGesture();
        }
        s_n++;
    }
}

/* ---- 虚拟时钟与电平注入（feed 一步 = 5ms；起步 t=1000 避开 200ms 上电静默窗） ---- */
static uint32_t s_t = 1000;
static uint16_t s_mask = 0;

static void feed(void)
{
    hwKeysFeedRaw(s_t, s_mask);
    drain();
    s_t += 5;
}

/* 置键电平并喂 durationMs（5ms 粒度） */
static void hold(uint8_t key, bool pressed, uint32_t durationMs)
{
    if (pressed) s_mask |= (uint16_t)(1u << (key - 1));
    else s_mask &= (uint16_t)~(1u << (key - 1));
    for (uint32_t d = 0; d < durationMs; d += 5)
        feed();
}

/* ---- 当前上下文（手势判定用；AppUI 侧以函数指针注入，这里用可切换的测试桩） ---- */
static uint8_t s_ctx = CTX_GLOBAL;
static uint8_t testCtxFn(void) { return s_ctx; }

static void resetAll(void)
{
    hwKeysBegin();          /* native：present=false（无 GPIO），覆盖表回空（走出厂默认） */
    hwKeysSetCtxFn(testCtxFn);
    s_ctx = CTX_GLOBAL;
    s_t = 1000;
    s_mask = 0;
    s_n = 0;
}

/* ================= 出厂默认表 ================= */

void test_default_table(void)
{
    hwKeysBegin();
    /* 键1：菜单 / 收藏列表 / 收藏切换（收音机+网收） */
    TEST_ASSERT_EQUAL(KA_MENU, hwKeysDefaultAct(CTX_GLOBAL, 1, KG_CLICK));
    TEST_ASSERT_EQUAL(KA_FAV_LIST, hwKeysDefaultAct(CTX_GLOBAL, 1, KG_DOUBLE));
    TEST_ASSERT_EQUAL(KA_FAV_TOGGLE, hwKeysDefaultAct(CTX_GLOBAL, 1, KG_LONG));
    TEST_ASSERT_EQUAL(KA_FAV_TOGGLE, hwKeysDefaultAct(CTX_RADIO_MANUAL, 1, KG_LONG));
    TEST_ASSERT_EQUAL(KA_FAV_TOGGLE, hwKeysDefaultAct(CTX_NET_PLAY, 1, KG_LONG));
    /* 键2/键3：单击=旋钮向下/向上（2026-10-29 终审方向：键2=上一个/向左、键3=下一个/向右）；
     * 长按搜台与单击同向；类别保持 */
    TEST_ASSERT_EQUAL(KA_ROT_DOWN, hwKeysDefaultAct(CTX_GLOBAL, 2, KG_CLICK));
    TEST_ASSERT_EQUAL(KA_NONE, hwKeysDefaultAct(CTX_GLOBAL, 2, KG_DOUBLE));
    TEST_ASSERT_EQUAL(KA_SEEK_DN, hwKeysDefaultAct(CTX_RADIO_AUTO, 2, KG_LONG));
    TEST_ASSERT_EQUAL(KA_CAT_PREV, hwKeysDefaultAct(CTX_NET_LIST, 2, KG_LONG));
    TEST_ASSERT_EQUAL(KA_ROT_UP, hwKeysDefaultAct(CTX_GLOBAL, 3, KG_CLICK));
    TEST_ASSERT_EQUAL(KA_SEEK_UP, hwKeysDefaultAct(CTX_RADIO_PRESET, 3, KG_LONG));
    TEST_ASSERT_EQUAL(KA_CAT_NEXT, hwKeysDefaultAct(CTX_NET_PLAY, 3, KG_LONG));
    /* 键4：三手势全透传（与拨轮中键逐字节一致） */
    TEST_ASSERT_EQUAL(KA_D_CLICK, hwKeysDefaultAct(CTX_GLOBAL, 4, KG_CLICK));
    TEST_ASSERT_EQUAL(KA_D_DOUBLE, hwKeysDefaultAct(CTX_RADIO_MANUAL, 4, KG_DOUBLE));
    TEST_ASSERT_EQUAL(KA_D_LONG, hwKeysDefaultAct(CTX_WEATHER, 4, KG_LONG));
}

/* 不变量：出厂默认每格动作必须 ∈ 该上下文的作用范围掩码（否则设置页看不到生效值） */
void test_default_in_scope_invariant(void)
{
    hwKeysBegin();
    for (int key = 1; key <= HWK_KEY_N; key++)
        for (int g = 0; g < HWK_GESTURE_N; g++)
            for (int c = 0; c < CTX_COUNT; c++)
            {
                uint8_t act = hwKeysDefaultAct((uint8_t)c, (uint8_t)key, (KeyGesture)g);
                TEST_ASSERT_TRUE_MESSAGE(hwKeysActInScope((uint8_t)c, act),
                                         "出厂默认动作不在该上下文允许范围内");
            }
}

/* ================= 求值顺序 ================= */

void test_resolve_priority(void)
{
    hwKeysBegin();
    /* 未改：走出厂当前上下文（2026-10-29 终审：键2=旋钮向下） */
    TEST_ASSERT_EQUAL(KA_ROT_DOWN, hwKeysResolveAct(CTX_RADIO_MANUAL, 2, KG_CLICK, NULL));
    /* ① 用户覆盖当前上下文 → 命中 */
    hwKeysSetBinding(2, KG_CLICK, CTX_RADIO_MANUAL, KA_FAV_LIST);
    TEST_ASSERT_EQUAL(KA_FAV_LIST, hwKeysResolveAct(CTX_RADIO_MANUAL, 2, KG_CLICK, NULL));
    /* 其它上下文不受影响 */
    TEST_ASSERT_EQUAL(KA_ROT_DOWN, hwKeysResolveAct(CTX_NET_LIST, 2, KG_CLICK, NULL));
    /* ② 用户全局覆盖 → 压过出厂上下文默认（对所有上下文生效） */
    hwKeysSetBinding(2, KG_CLICK, CTX_GLOBAL, KA_MENU);
    TEST_ASSERT_EQUAL(KA_MENU, hwKeysResolveAct(CTX_NET_LIST, 2, KG_CLICK, NULL));
    /* ① 优先于 ②：当前上下文的显式覆盖仍胜出 */
    TEST_ASSERT_EQUAL(KA_FAV_LIST, hwKeysResolveAct(CTX_RADIO_MANUAL, 2, KG_CLICK, NULL));
    /* isUser 标记：用户覆盖=1，出厂=0 */
    bool isUser = false;
    hwKeysResolveAct(CTX_RADIO_MANUAL, 2, KG_CLICK, &isUser);
    TEST_ASSERT_TRUE(isUser);
    hwKeysResolveAct(CTX_HOME, 3, KG_CLICK, &isUser);
    TEST_ASSERT_FALSE(isUser);
}

void test_binding_set_clear(void)
{
    hwKeysBegin();
    hwKeysSetBinding(1, KG_DOUBLE, CTX_GLOBAL, KA_PLAYPAUSE); /* native：仅 RAM */
    TEST_ASSERT_EQUAL(KA_PLAYPAUSE, hwKeysResolveAct(CTX_GLOBAL, 1, KG_DOUBLE, NULL));
    TEST_ASSERT_EQUAL(KA_PLAYPAUSE, hwKeysGlobalAct(1, KG_DOUBLE));
    hwKeysSetBinding(1, KG_DOUBLE, CTX_GLOBAL, 200); /* 越界值拒收 */
    TEST_ASSERT_EQUAL(KA_PLAYPAUSE, hwKeysResolveAct(CTX_GLOBAL, 1, KG_DOUBLE, NULL));
    /* 单格清除（HWK_NO_OVERRIDE）→ 回落出厂 */
    hwKeysSetBinding(1, KG_DOUBLE, CTX_GLOBAL, HWK_NO_OVERRIDE);
    TEST_ASSERT_EQUAL(KA_FAV_LIST, hwKeysResolveAct(CTX_GLOBAL, 1, KG_DOUBLE, NULL));
    /* 全清 */
    hwKeysSetBinding(3, KG_CLICK, CTX_NET_PLAY, KA_HOME);
    TEST_ASSERT_TRUE(hwKeysHasOverride(3, KG_CLICK, CTX_NET_PLAY));
    hwKeysClearAll();
    TEST_ASSERT_FALSE(hwKeysHasOverride(3, KG_CLICK, CTX_NET_PLAY));
    TEST_ASSERT_FALSE(hwKeysSlotHasAnyOverride(3, KG_CLICK));
}

void test_out_of_range(void)
{
    hwKeysBegin();
    TEST_ASSERT_EQUAL(KA_NONE, hwKeysResolveAct(CTX_GLOBAL, 0, KG_CLICK, NULL));
    TEST_ASSERT_EQUAL(KA_NONE, hwKeysResolveAct(CTX_GLOBAL, 5, KG_CLICK, NULL));
    TEST_ASSERT_EQUAL(KA_NONE, hwKeysResolveAct(CTX_GLOBAL, 1, (KeyGesture)7, NULL));
    TEST_ASSERT_EQUAL(KA_NONE, hwKeysGlobalAct(0, KG_CLICK));
}

/* ================= 手势：消抖与静默窗 ================= */

void test_boot_quiet_window(void)
{
    resetAll();
    s_t = 10; /* 上电 200ms 内 */
    hold(1, true, 100);
    hold(1, false, 50);
    TEST_ASSERT_EQUAL(0, s_n); /* 静默窗内事件全丢弃 */
}

void test_debounce_short_glitch(void)
{
    resetAll();
    hold(1, true, 10);  /* 10ms 毛刺（<20ms 消抖） */
    hold(1, false, 300);
    TEST_ASSERT_EQUAL(0, s_n); /* 未过消抖不触发 */
}

/* ================= 手势：单击（绑定感知） ================= */

void test_click_immediate_when_double_none(void)
{
    resetAll();
    /* 键2 双击位=KA_NONE（出厂）：松开消抖确认后立即 CLICK（不等双击窗） */
    hold(2, true, 30);   /* 按下确认（20ms 消抖） */
    TEST_ASSERT_EQUAL(0, s_n);
    hold(2, false, 30);  /* 松开确认 */
    TEST_ASSERT_EQUAL(1, s_n);
    TEST_ASSERT_EQUAL(2, s_evKey[0]);
    TEST_ASSERT_EQUAL(KG_CLICK, s_evGes[0]);
}

void test_click_delayed_when_double_bound(void)
{
    resetAll();
    /* 键1 双击位=收藏列表（非空）：单击须过 250ms 双击窗才确认
     * （窗起点=松开消抖确认拍，比松开电平晚 20ms） */
    hold(1, true, 30);
    hold(1, false, 200);
    TEST_ASSERT_EQUAL(0, s_n); /* 窗内无事件 */
    for (int i = 0; i < 24; i++) feed(); /* 再 120ms：累计 320ms 过窗 */
    TEST_ASSERT_EQUAL(1, s_n);
    TEST_ASSERT_EQUAL(1, s_evKey[0]);
    TEST_ASSERT_EQUAL(KG_CLICK, s_evGes[0]);
}

/* ================= 手势：双击/长按/边界 ================= */

void test_double_click(void)
{
    resetAll();
    /* 键1 双击位=收藏列表（非空）→ 单击不立即派发，双击可识别 */
    hold(1, true, 30);
    hold(1, false, 30);
    TEST_ASSERT_EQUAL(0, s_n);
    hold(1, true, 30);   /* 第二击 */
    hold(1, false, 30);  /* 第二击松开=双击确认 */
    TEST_ASSERT_EQUAL(1, s_n);
    TEST_ASSERT_EQUAL(1, s_evKey[0]);
    TEST_ASSERT_EQUAL(KG_DOUBLE, s_evGes[0]);
}

void test_long_press_at_600_no_repeat(void)
{
    resetAll();
    hold(1, true, 650); /* 按住过 600ms（按下消抖 20ms 后起计） */
    TEST_ASSERT_EQUAL(1, s_n);
    TEST_ASSERT_EQUAL(KG_LONG, s_evGes[0]);
    hold(1, true, 2000); /* 继续按住：不连发 */
    TEST_ASSERT_EQUAL(1, s_n);
    hold(1, false, 50); /* 松开：无补偿事件（边界 2） */
    TEST_ASSERT_EQUAL(1, s_n);
}

void test_second_press_held_becomes_long(void)
{
    resetAll(); /* 边界 1：第二击按住 600ms → LONG（第一击被吞，无 CLICK/DOUBLE） */
    hold(1, true, 30);
    hold(1, false, 30);
    hold(1, true, 650);
    TEST_ASSERT_EQUAL(1, s_n);
    TEST_ASSERT_EQUAL(KG_LONG, s_evGes[0]);
    hold(1, false, 50);
    TEST_ASSERT_EQUAL(1, s_n); /* 长按已占用：无补偿 */
}

/* 长按位随上下文变化：键2 长按在全局=无操作（无实现→按住不触发），
 * 在收音机上下文=向上搜台（有实现→触发）——手势判定读的是当前上下文。 */
void test_long_slot_follows_context(void)
{
    resetAll();
    s_ctx = CTX_GLOBAL;
    hold(2, true, 700);
    TEST_ASSERT_EQUAL(0, s_n); /* 全局：键2 长按位=无操作 */
    hold(2, false, 50);
    resetAll();
    s_ctx = CTX_RADIO_MANUAL;
    hold(2, true, 700);
    TEST_ASSERT_EQUAL(1, s_n); /* 收音机：键2 长按=向上搜台 */
    TEST_ASSERT_EQUAL(KG_LONG, s_evGes[0]);
}

void test_long_none_release_no_click(void)
{
    resetAll();
    /* 边界 3：长按位改绑 KA_NONE 后按住 ≥600ms 松开 → 不补单击 */
    hwKeysSetBinding(2, KG_LONG, CTX_GLOBAL, KA_NONE);
    hold(2, true, 700);
    TEST_ASSERT_EQUAL(0, s_n); /* 长按位 NONE：按住不触发 */
    hold(2, false, 50);
    TEST_ASSERT_EQUAL(0, s_n); /* 松开也不补单击 */
}

void test_binding_snapshot_at_press_edge(void)
{
    resetAll();
    /* 边界 4：按下沿快照双击位——按下后改绑不改变本次判定 */
    hold(2, true, 30); /* 键2 按下（快照：双击位=NONE → 立即单击） */
    hwKeysSetBinding(2, KG_DOUBLE, CTX_GLOBAL, KA_HOME); /* 按住期间改绑双击位 */
    hold(2, false, 30);
    TEST_ASSERT_EQUAL(1, s_n); /* 仍按快照=立即单击 */
    TEST_ASSERT_EQUAL(KG_CLICK, s_evGes[0]);
    hwKeysSetBinding(2, KG_DOUBLE, CTX_GLOBAL, HWK_NO_OVERRIDE); /* 还原默认 */
}

void test_two_clicks_outside_window(void)
{
    resetAll();
    hold(2, true, 30);
    hold(2, false, 30);
    for (int i = 0; i < 70; i++) feed(); /* 350ms：过 250ms 窗 */
    TEST_ASSERT_EQUAL(1, s_n);
    TEST_ASSERT_EQUAL(KG_CLICK, s_evGes[0]);
    hold(2, true, 30);
    hold(2, false, 30);
    for (int i = 0; i < 70; i++) feed();
    TEST_ASSERT_EQUAL(2, s_n);
    TEST_ASSERT_EQUAL(KG_CLICK, s_evGes[1]); /* 窗外两击=两次单击 */
}

/* ================= 作用范围掩码 ================= */

void test_scope_mask(void)
{
    hwKeysBegin();
    /* 网收范围才允许「上/下一个类别」；全局范围不允许 */
    TEST_ASSERT_TRUE(hwKeysActInScope(CTX_NET_PLAY, KA_CAT_NEXT));
    TEST_ASSERT_FALSE(hwKeysActInScope(CTX_GLOBAL, KA_CAT_NEXT));
    TEST_ASSERT_FALSE(hwKeysActInScope(CTX_HOME, KA_CAT_NEXT));
    /* 收音机范围才允许搜台 */
    TEST_ASSERT_TRUE(hwKeysActInScope(CTX_RADIO_MANUAL, KA_SEEK_UP));
    TEST_ASSERT_FALSE(hwKeysActInScope(CTX_NET_LIST, KA_SEEK_UP));
    /* 「无操作」在任何范围可选 */
    TEST_ASSERT_TRUE(hwKeysActInScope(CTX_GLOBAL, KA_NONE));
    /* 上下文名表齐长 */
    TEST_ASSERT_EQUAL(CTX_COUNT, (int)(sizeof(KEY_CTX_NAMES) / sizeof(KEY_CTX_NAMES[0])));
}

/* ================= v1→v2 迁移换算（互审 P0-1：编号不同必须显式转换） ================= */

void test_v1_migration_table(void)
{
    TEST_ASSERT_EQUAL(KA_NONE, hwKeysV1ToNewAct(0));
    TEST_ASSERT_EQUAL(KA_FAV_ADD, hwKeysV1ToNewAct(1));
    TEST_ASSERT_EQUAL(KA_FAV_LIST, hwKeysV1ToNewAct(2));
    TEST_ASSERT_EQUAL(KA_PREV, hwKeysV1ToNewAct(3));
    TEST_ASSERT_EQUAL(KA_NEXT, hwKeysV1ToNewAct(4));
    TEST_ASSERT_EQUAL(KA_SEEK_UP, hwKeysV1ToNewAct(5));
    TEST_ASSERT_EQUAL(KA_SEEK_DN, hwKeysV1ToNewAct(6));
    TEST_ASSERT_EQUAL(KA_MENU, hwKeysV1ToNewAct(7));
    TEST_ASSERT_EQUAL(KA_SETTINGS, hwKeysV1ToNewAct(8));
    TEST_ASSERT_EQUAL(KA_PAGE_SWAP, hwKeysV1ToNewAct(9));
    TEST_ASSERT_EQUAL(KA_PLAYPAUSE, hwKeysV1ToNewAct(10));
    TEST_ASSERT_EQUAL(KA_HOME, hwKeysV1ToNewAct(11));
    TEST_ASSERT_EQUAL(KA_NONE, hwKeysV1ToNewAct(12)); /* 越界=v1 脏值 */
    /* v1 出厂默认判定（=用户没改过 → 不作覆盖 → 平滑拿到新默认） */
    TEST_ASSERT_TRUE(hwKeysV1IsDefault(0, 1));  /* 键1单击 v1默认=收藏当前 */
    TEST_ASSERT_TRUE(hwKeysV1IsDefault(1, 0));  /* 键1双击 v1默认=无 */
    TEST_ASSERT_TRUE(hwKeysV1IsDefault(9, 7));  /* 键4单击 v1默认=菜单 */
    TEST_ASSERT_TRUE(hwKeysV1IsDefault(11, 9)); /* 键4长按 v1默认=切换页面 */
    TEST_ASSERT_FALSE(hwKeysV1IsDefault(0, 2)); /* 键1单击改成收藏列表=用户改过 */
    TEST_ASSERT_FALSE(hwKeysV1IsDefault(9, 9)); /* 键4单击改成切换页面=用户改过 */
}

/* ================= main() ================= */

void setUp(void) {}
void tearDown(void) {}

int main()
{
    UNITY_BEGIN();
    RUN_TEST(test_default_table);
    RUN_TEST(test_default_in_scope_invariant);
    RUN_TEST(test_resolve_priority);
    RUN_TEST(test_binding_set_clear);
    RUN_TEST(test_out_of_range);
    RUN_TEST(test_boot_quiet_window);
    RUN_TEST(test_debounce_short_glitch);
    RUN_TEST(test_click_immediate_when_double_none);
    RUN_TEST(test_click_delayed_when_double_bound);
    RUN_TEST(test_double_click);
    RUN_TEST(test_long_press_at_600_no_repeat);
    RUN_TEST(test_second_press_held_becomes_long);
    RUN_TEST(test_long_slot_follows_context);
    RUN_TEST(test_long_none_release_no_click);
    RUN_TEST(test_binding_snapshot_at_press_edge);
    RUN_TEST(test_two_clicks_outside_window);
    RUN_TEST(test_scope_mask);
    RUN_TEST(test_v1_migration_table);
    return UNITY_END();
}

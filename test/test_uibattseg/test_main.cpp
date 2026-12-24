/**
 * @file test_main.cpp
 * @brief 五段电池纯逻辑单元测试（native + Unity；直接 include UiBattSeg.h 零依赖纯头）
 *
 * 运行：pio test -e native（必须显式指定 -e）
 * 覆盖（docs/主界面标题栏与电池分段方案.md §C.1/C.6）：
 *   1 段数边界（-1 无数据 / 0 空电告警 / 1/20/21/40/41/60/61/80/81/100 / 101 钳位）
 *   2 段色三档（1 红 / 2 黄 / 3+ 绿）与值正确性
 *   3 色档一致性（uiBattSegColorHex 与 UiTheme.h UI_RED/UI_WARN/UI_OK 同值）
 */
#include <stdint.h>
#include <unity.h>
#include "../../../../lib/UiTheme/UiBattSeg.h"

void setUp(void) {}
void tearDown(void) {}

/* ==================== 1 段数 ==================== */
static void test_seg_boundaries(void)
{
    TEST_ASSERT_EQUAL_UINT8(0, uiBattSegCount(-1));  /* 无数据（组件画全空槽） */
    TEST_ASSERT_EQUAL_UINT8(0, uiBattSegCount(-100));
    TEST_ASSERT_EQUAL_UINT8(1, uiBattSegCount(0));   /* 空电告警也亮 1 段红 */
    TEST_ASSERT_EQUAL_UINT8(1, uiBattSegCount(1));
    TEST_ASSERT_EQUAL_UINT8(1, uiBattSegCount(20));
    TEST_ASSERT_EQUAL_UINT8(2, uiBattSegCount(21));
    TEST_ASSERT_EQUAL_UINT8(2, uiBattSegCount(40));
    TEST_ASSERT_EQUAL_UINT8(3, uiBattSegCount(41));
    TEST_ASSERT_EQUAL_UINT8(3, uiBattSegCount(60));
    TEST_ASSERT_EQUAL_UINT8(4, uiBattSegCount(61));
    TEST_ASSERT_EQUAL_UINT8(4, uiBattSegCount(80));
    TEST_ASSERT_EQUAL_UINT8(5, uiBattSegCount(81));
    TEST_ASSERT_EQUAL_UINT8(5, uiBattSegCount(100));
    TEST_ASSERT_EQUAL_UINT8(5, uiBattSegCount(101)); /* 越界钳位（互审 P2-12） */
    TEST_ASSERT_EQUAL_UINT8(5, uiBattSegCount(1000));
}

/* ==================== 2 段色三档 ==================== */
static void test_seg_color_idx(void)
{
    TEST_ASSERT_EQUAL_UINT8(0, uiBattSegColorIdx(0)); /* 空槽无意义档，但不得越界 */
    TEST_ASSERT_EQUAL_UINT8(0, uiBattSegColorIdx(1)); /* 红 */
    TEST_ASSERT_EQUAL_UINT8(1, uiBattSegColorIdx(2)); /* 黄 */
    TEST_ASSERT_EQUAL_UINT8(2, uiBattSegColorIdx(3)); /* 绿 */
    TEST_ASSERT_EQUAL_UINT8(2, uiBattSegColorIdx(4));
    TEST_ASSERT_EQUAL_UINT8(2, uiBattSegColorIdx(5));
}

/* ==================== 3 色值与 UiTheme 常量同源 ==================== */
static void test_seg_color_hex(void)
{
    const uint32_t UI_RED = 0xE05A5Au, UI_WARN = 0xE8C820u, UI_OK = 0x00C860u;
    TEST_ASSERT_EQUAL_UINT32(UI_RED, uiBattSegColorHex(0));
    TEST_ASSERT_EQUAL_UINT32(UI_WARN, uiBattSegColorHex(1));
    TEST_ASSERT_EQUAL_UINT32(UI_OK, uiBattSegColorHex(2));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_seg_boundaries);
    RUN_TEST(test_seg_color_idx);
    RUN_TEST(test_seg_color_hex);
    return UNITY_END();
}

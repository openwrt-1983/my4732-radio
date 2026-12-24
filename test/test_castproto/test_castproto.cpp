/**
 * @file test_castproto.cpp
 * @brief §7.24 推送协议单选纯逻辑单测（CastServiceLogic.h：循环/拒绝位/迁移裁决）
 *
 * 覆盖：设置页短按循环 关→AP→DL→都打开(拒绝)→关（不卡死）、拒绝时生效值不变、
 * 旧固件双键迁移（双开→AirPlay / 单开沿用 / 全关）、循环回绕。
 */
#include <unity.h>
#include "CastServiceLogic.h"

void setUp(void) {}
void tearDown(void) {}

/* 循环序列：0→1→2→3→0（都打开是拒绝占位，不能卡住） */
void test_cycle_sequence(void)
{
    TEST_ASSERT_EQUAL_UINT8(1, cast_push_cycle_next(0));
    TEST_ASSERT_EQUAL_UINT8(2, cast_push_cycle_next(1));
    TEST_ASSERT_EQUAL_UINT8(3, cast_push_cycle_next(2));
    TEST_ASSERT_EQUAL_UINT8(0, cast_push_cycle_next(3));
}

/* 接受位：0/1/2 可落盘，3=拒绝 */
void test_cycle_accept(void)
{
    TEST_ASSERT_TRUE(cast_push_cycle_accept(0));
    TEST_ASSERT_TRUE(cast_push_cycle_accept(1));
    TEST_ASSERT_TRUE(cast_push_cycle_accept(2));
    TEST_ASSERT_FALSE(cast_push_cycle_accept(3));
}

/* 拒绝时保持生效值（DLNA 下尝试都打开=仍 DLNA），下一次尝试=关闭 */
void test_cycle_reject_keeps_current(void)
{
    TEST_ASSERT_EQUAL_UINT8(2, cast_push_cycle_apply(2, 3));
    TEST_ASSERT_EQUAL_UINT8(0, cast_push_cycle_apply(2, 0));
    TEST_ASSERT_EQUAL_UINT8(1, cast_push_cycle_apply(0, 1));
    TEST_ASSERT_EQUAL_UINT8(2, cast_push_cycle_apply(1, 2));
}

/* 迁移裁决：双开→AP、仅 AP→AP、仅 DL→DL、全关→OFF */
void test_migrate_choice(void)
{
    TEST_ASSERT_EQUAL_UINT8(1, cast_push_migrate_choice(true, true));
    TEST_ASSERT_EQUAL_UINT8(1, cast_push_migrate_choice(true, false));
    TEST_ASSERT_EQUAL_UINT8(2, cast_push_migrate_choice(false, true));
    TEST_ASSERT_EQUAL_UINT8(0, cast_push_migrate_choice(false, false));
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    UNITY_BEGIN();
    RUN_TEST(test_cycle_sequence);
    RUN_TEST(test_cycle_accept);
    RUN_TEST(test_cycle_reject_keeps_current);
    RUN_TEST(test_migrate_choice);
    return UNITY_END();
}

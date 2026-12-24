/**
 * @file test_subsync.cpp
 * @brief 订阅强制刷新：进度纯函数与状态模型单测（docs/播放中刷新订阅方案.md §6.1）
 */
#include <unity.h>
#include <string.h>
#include "SubSync.h"

void setUp(void) {}
void tearDown(void) {}

/* ===== 电台字节进度 ===== */
void test_radio_pct_bytes(void)
{
    TEST_ASSERT_EQUAL_INT(15, subSyncStagePct(SUB_KIND_RADIO, SUB_STAGE_DOWNLOAD, 0, 0)); /* 未知总量=阶段档 */
    TEST_ASSERT_EQUAL_INT(50, subSyncStagePct(SUB_KIND_RADIO, SUB_STAGE_DOWNLOAD, 50, 100));
    TEST_ASSERT_EQUAL_INT(100, subSyncStagePct(SUB_KIND_RADIO, SUB_STAGE_DOWNLOAD, 200, 100)); /* 超限 clamp */
    TEST_ASSERT_EQUAL_INT(0, subSyncStagePct(SUB_KIND_RADIO, SUB_STAGE_DOWNLOAD, -5, 100));
    TEST_ASSERT_EQUAL_INT(64, subSyncStagePct(SUB_KIND_RADIO, SUB_STAGE_DOWNLOAD, 163840, 256000)); /* 160KB/256KB */
    TEST_ASSERT_EQUAL_INT(75, subSyncStagePct(SUB_KIND_RADIO, SUB_STAGE_PARSE, 163840, 256000)); /* 解析档盖字节% */
}

/* ===== 未知总量时按阶段固定值（电台） ===== */
void test_radio_pct_stage_fallback(void)
{
    TEST_ASSERT_EQUAL_INT(5, subSyncStagePct(SUB_KIND_RADIO, SUB_STAGE_CONNECT, 0, 0));
    TEST_ASSERT_EQUAL_INT(15, subSyncStagePct(SUB_KIND_RADIO, SUB_STAGE_DOWNLOAD, 123, -1));
    TEST_ASSERT_EQUAL_INT(75, subSyncStagePct(SUB_KIND_RADIO, SUB_STAGE_PARSE, 0, 0));
    TEST_ASSERT_EQUAL_INT(90, subSyncStagePct(SUB_KIND_RADIO, SUB_STAGE_APPLY, 0, 0));
}

/* ===== 播客按 feed 进度（15 + 55*done/total） ===== */
void test_pod_pct_feeds(void)
{
    TEST_ASSERT_EQUAL_INT(15, subSyncStagePct(SUB_KIND_POD, SUB_STAGE_DOWNLOAD, 0, 3));
    TEST_ASSERT_EQUAL_INT(33, subSyncStagePct(SUB_KIND_POD, SUB_STAGE_DOWNLOAD, 1, 3));
    TEST_ASSERT_EQUAL_INT(51, subSyncStagePct(SUB_KIND_POD, SUB_STAGE_DOWNLOAD, 2, 3));
    TEST_ASSERT_EQUAL_INT(70, subSyncStagePct(SUB_KIND_POD, SUB_STAGE_DOWNLOAD, 3, 3));
    TEST_ASSERT_EQUAL_INT(90, subSyncStagePct(SUB_KIND_POD, SUB_STAGE_APPLY, 3, 3));
}

/* ===== 未知 kind 安全返回 0 ===== */
void test_pct_unknown_kind(void)
{
    TEST_ASSERT_EQUAL_INT(0, subSyncStagePct(99, SUB_STAGE_DOWNLOAD, 1, 2));
}

/* ===== 状态模型：forceActive 只认 PREPARE/RUN；msg 截断安全 ===== */
void test_state_phase_and_truncation(void)
{
    subSyncStateSet(SUB_PHASE_IDLE, SUB_KIND_RADIO, SUB_OK, "");
    TEST_ASSERT_FALSE(subSyncForceActive());

    subSyncStateSet(SUB_PHASE_PREPARE, SUB_KIND_RADIO, SUB_OK, "准备刷新");
    TEST_ASSERT_TRUE(subSyncForceActive());

    subSyncStateSet(SUB_PHASE_RUN, SUB_KIND_POD, SUB_OK, "下载中");
    TEST_ASSERT_TRUE(subSyncForceActive());

    subSyncStateSet(SUB_PHASE_DONE, SUB_KIND_POD, SUB_OK, "完成");
    TEST_ASSERT_FALSE(subSyncForceActive());

    char big[200];
    memset(big, 'x', sizeof(big));
    big[sizeof(big) - 1] = 0;
    subSyncStateSet(SUB_PHASE_FAIL, SUB_KIND_RADIO, SUB_ERR_HTTP, big);
    SubSyncState st;
    subSyncStateGet(&st);
    TEST_ASSERT_EQUAL_UINT8(SUB_PHASE_FAIL, st.phase);
    TEST_ASSERT_EQUAL_UINT8(SUB_ERR_HTTP, st.result);
    TEST_ASSERT_EQUAL_UINT32(sizeof(st.msg) - 1, strlen(st.msg)); /* 截断 + 总有终止符 */
}

/* ===== 读状态时 NULL 安全 ===== */
void test_state_null_safe(void)
{
    subSyncStateGet(NULL); /* 不崩即过 */
    subSyncStateSet(SUB_PHASE_IDLE, SUB_KIND_RADIO, SUB_OK, NULL);
    SubSyncState st;
    subSyncStateGet(&st);
    TEST_ASSERT_EQUAL_STRING("", st.msg);
}

/* ===== 结果码文案全覆盖（每码非空） ===== */
void test_result_text_all(void)
{
    for (int r = SUB_OK; r <= SUB_ERR_RESTORE; r++)
    {
        const char *t = subSyncResultText((uint8_t)r);
        TEST_ASSERT_NOT_NULL(t);
        TEST_ASSERT_TRUE(strlen(t) > 0);
    }
    TEST_ASSERT_EQUAL_STRING("刷新失败", subSyncResultText(200)); /* 未知码兜底 */
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_radio_pct_bytes);
    RUN_TEST(test_radio_pct_stage_fallback);
    RUN_TEST(test_pod_pct_feeds);
    RUN_TEST(test_pct_unknown_kind);
    RUN_TEST(test_state_phase_and_truncation);
    RUN_TEST(test_state_null_safe);
    RUN_TEST(test_result_text_all);
    return UNITY_END();
}

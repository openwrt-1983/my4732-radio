/**
 * @file test_main.cpp
 * @brief NTP 响应解析单测（native + Unity）
 *
 * 覆盖：正常响应、模式非 server、stratum=0（kiss-o'-death）、1970 前时间戳、
 * 短包/空指针、字节序（大端 transmit 时间戳）。运行：pio test -e native -f test_ntpparse
 */
#include <string.h>
#include <unity.h>
#include "NtpParse.h"

static uint8_t pkt[48];

static void build(uint8_t mode, uint8_t stratum, uint32_t ntpSec)
{
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = (uint8_t)((0 << 6) | (3 << 3) | (mode & 0x07)); /* LI=0 VN=3 Mode */
    pkt[1] = stratum;
    pkt[40] = (uint8_t)(ntpSec >> 24);
    pkt[41] = (uint8_t)(ntpSec >> 16);
    pkt[42] = (uint8_t)(ntpSec >> 8);
    pkt[43] = (uint8_t)(ntpSec);
}

void setUp(void) {}
void tearDown(void) {}

/* ---- 正常响应：NTP 秒 - 1900→1970 差值 ---- */
void test_valid(void)
{
    uint32_t epoch = 0;
    /* 2026-11-02 00:00:00 UTC = 1793491200 Unix → NTP = 1793491200 + 2208988800 */
    build(4, 2, 1793491200u + NTP_UNIX_DELTA);
    TEST_ASSERT_TRUE(ntpParseServerTime(pkt, sizeof(pkt), &epoch));
    TEST_ASSERT_EQUAL_UINT32(1793491200u, epoch);
}

/* ---- 模式不是 server（client=3）→ 拒 ---- */
void test_wrong_mode(void)
{
    uint32_t epoch = 0;
    build(3, 2, 1793491200u + NTP_UNIX_DELTA);
    TEST_ASSERT_FALSE(ntpParseServerTime(pkt, sizeof(pkt), &epoch));
}

/* ---- stratum=0（kiss-o'-death）→ 拒 ---- */
void test_stratum_zero(void)
{
    uint32_t epoch = 0;
    build(4, 0, 1793491200u + NTP_UNIX_DELTA);
    TEST_ASSERT_FALSE(ntpParseServerTime(pkt, sizeof(pkt), &epoch));
}

/* ---- 时间戳早于 1970（<= delta）→ 拒 ---- */
void test_before_1970(void)
{
    uint32_t epoch = 0;
    build(4, 2, NTP_UNIX_DELTA);      /* 恰 1970-01-01 */
    TEST_ASSERT_FALSE(ntpParseServerTime(pkt, sizeof(pkt), &epoch));
    build(4, 2, NTP_UNIX_DELTA - 1);
    TEST_ASSERT_FALSE(ntpParseServerTime(pkt, sizeof(pkt), &epoch));
}

/* ---- LI=3（clock not synchronized）→ 拒 ---- */
void test_li_not_synced(void)
{
    uint32_t epoch = 0;
    build(4, 2, 1793491200u + NTP_UNIX_DELTA);
    pkt[0] = (uint8_t)(pkt[0] | (3 << 6));
    TEST_ASSERT_FALSE(ntpParseServerTime(pkt, sizeof(pkt), &epoch));
}

/* ---- origin 回验：响应 24..27 必须回显请求 40..43 ---- */
void test_origin(void)
{
    uint8_t req[48];
    memset(req, 0, sizeof(req));
    req[40] = 0x12; req[41] = 0x34; req[42] = 0x56; req[43] = 0x78;
    build(4, 2, 1793491200u + NTP_UNIX_DELTA);
    pkt[24] = 0x12; pkt[25] = 0x34; pkt[26] = 0x56; pkt[27] = 0x78;
    TEST_ASSERT_TRUE(ntpOriginMatches(pkt, sizeof(pkt), req, sizeof(req)));
    pkt[27] = 0x79;
    TEST_ASSERT_FALSE(ntpOriginMatches(pkt, sizeof(pkt), req, sizeof(req)));
    TEST_ASSERT_FALSE(ntpOriginMatches(pkt, 47, req, sizeof(req)));
    TEST_ASSERT_FALSE(ntpOriginMatches(NULL, sizeof(pkt), req, sizeof(req)));
}

/* ---- 短包/空指针 → 拒 ---- */
void test_bounds(void)
{
    uint32_t epoch = 0;
    build(4, 2, 1793491200u + NTP_UNIX_DELTA);
    TEST_ASSERT_FALSE(ntpParseServerTime(pkt, 47, &epoch));
    TEST_ASSERT_FALSE(ntpParseServerTime(NULL, 48, &epoch));
    TEST_ASSERT_FALSE(ntpParseServerTime(pkt, 48, NULL));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_valid);
    RUN_TEST(test_wrong_mode);
    RUN_TEST(test_stratum_zero);
    RUN_TEST(test_before_1970);
    RUN_TEST(test_li_not_synced);
    RUN_TEST(test_origin);
    RUN_TEST(test_bounds);
    return UNITY_END();
}

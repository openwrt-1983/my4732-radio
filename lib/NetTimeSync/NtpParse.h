/**
 * @file NtpParse.h
 * @brief NTP 响应解析纯逻辑（header-only，native 单测可跑）
 *
 * 2026-11-02：对时提前到 3~5s 的「快路径」用一次性 NTP 查询（绕开 lwIP SNTP 的
 * 随机启动延迟）。本头只做 48 字节响应的校验/时间戳提取，便于单测覆盖。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define NTP_UNIX_DELTA 2208988800u /* NTP 1900 纪元 → Unix 1970 纪元（秒） */

/* 解析服务器响应：返回 true 时 *epochSec 为 Unix 秒。
 * 校验：LI!=3（已同步）、mode=4（server）、stratum>0（非 kiss-o'-death）、
 * transmit 时间戳晚于 1970。 */
static inline bool ntpParseServerTime(const uint8_t *rx, uint32_t len, uint32_t *epochSec)
{
    if (!rx || len < 48 || !epochSec)
        return false;
    uint8_t li = (uint8_t)(rx[0] >> 6);
    uint8_t mode = rx[0] & 0x07;
    uint8_t stratum = rx[1];
    uint32_t secs = ((uint32_t)rx[40] << 24) | ((uint32_t)rx[41] << 16) |
                    ((uint32_t)rx[42] << 8) | (uint32_t)rx[43];
    if (li == 3 || mode != 4 || stratum == 0 || secs <= NTP_UNIX_DELTA)
        return false;
    *epochSec = secs - NTP_UNIX_DELTA;
    return true;
}

/* origin 回验：服务器响应 bytes 24..27 应回显请求里的 transmit 时间戳 bytes 40..43
 * （RFC 5905 origin timestamp）。用于防同网段伪造应答。 */
static inline bool ntpOriginMatches(const uint8_t *rx, uint32_t len,
                                    const uint8_t *req, uint32_t reqLen)
{
    if (!rx || !req || len < 48 || reqLen < 48)
        return false;
    return rx[24] == req[40] && rx[25] == req[41] &&
           rx[26] == req[42] && rx[27] == req[43];
}

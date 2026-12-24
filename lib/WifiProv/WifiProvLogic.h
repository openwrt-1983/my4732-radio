/**
 * @file WifiProvLogic.h
 * @brief WiFi 配网纯逻辑（header-only，native 单测可跑；docs/WiFi配网方案.md §3/§7）
 *
 * 覆盖：QR 载荷构造（WIFI: 格式转义）、热点名生成、8 位数字密码生成（种子注入可测）、
 * /api/save 入参校验、断连原因→中文文案映射。本头不依赖 Arduino。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* QR 载荷上限：WIFI:T:WPA;S:(32B 最坏全转义=64) ;P:(63B 最坏=126) ;; +NUL = 208
 * （v1.1 热点取消密码后实际走 nopass 分支更短，上限保留覆盖 WPA 分支） */
#define WPROV_QR_CAP 224
#define WPROV_PASS_LEN 8 /* （历史值保留）热点密码已取消，此宏不再使用 */

/* ---- WIFI: 载荷转义：`\` `;` `,` `:` `"` 前缀反斜杠（ZXing/WiFi 二维码规范） ---- */
static size_t wprovEscape(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    for (const char *p = in; *p; p++)
    {
        bool esc = (*p == '\\' || *p == ';' || *p == ',' || *p == ':' || *p == '"');
        if (n + (esc ? 2 : 1) + 1 > cap)
            return 0; /* 容量不足 */
        if (esc)
            out[n++] = '\\';
        out[n++] = *p;
    }
    out[n] = 0;
    return n;
}

/* 构造 WIFI: 载荷（v1.1：热点开放无密码 → "WIFI:T:nopass;S:<ssid>;;"；
 * pass 非空时仍走 WPA 分支，保留分支能力与测试覆盖）。返回长度；非法/容量不足返回 0 */
static size_t wprovBuildQrPayload(const char *ssid, const char *pass, char *out, size_t cap)
{
    if (!ssid || !pass || !out || cap < 20)
        return 0;
    char es[96];
    if (!wprovEscape(ssid, es, sizeof(es)))
        return 0;
    int n;
    if (pass[0])
    {
        char ep[160];
        if (!wprovEscape(pass, ep, sizeof(ep)))
            return 0;
        n = snprintf(out, cap, "WIFI:T:WPA;S:%s;P:%s;;", es, ep);
    }
    else
    {
        n = snprintf(out, cap, "WIFI:T:nopass;S:%s;;", es);
    }
    if (n < 0 || (size_t)n >= cap)
        return 0;
    return (size_t)n;
}

/* 热点名：My4732Radio-XXXX（XXXX=MAC 尾 4 hex，多台设备防同名）。
 * macTail 为大写 hex 4 字符（由调用方从 MAC 提取）。返回 out。 */
static void wprovMakeApName(const char *macTail4Hex, char *out, size_t cap)
{
    snprintf(out, cap, "My4732Radio-%.4s", macTail4Hex ? macTail4Hex : "0000");
}

/* /api/save 入参校验：0=合法；1=SSID 空/超 32 UTF-8 字节；2=密码非空且不在 8..63 字节 */
static int wprovValidateCreds(const char *ssid, const char *pass)
{
    if (!ssid || !pass)
        return 1;
    size_t slen = strlen(ssid);
    if (slen == 0 || slen > 32)
        return 1;
    size_t plen = strlen(pass);
    if (plen != 0 && (plen < 8 || plen > 63))
        return 2;
    return 0;
}

/* WiFi 断连原因 → 中文（常用集；docs/WiFi配网方案.md §6.1）。reason=0 未知 */
static const char *wprovErrFromReason(uint8_t reason)
{
    switch (reason)
    {
    case 2:  /* AUTH_EXPIRE：鉴权超时（错密码最常见表现） */
    case 15: /* 4WAY_HANDSHAKE_TIMEOUT：握手超时（错密码次常见） */
    case 202: /* AUTH_FAIL */
    case 204: /* HANDSHAKE_TIMEOUT */
        return "密码错误或鉴权失败";
    case 201: /* NO_AP_FOUND */
        return "找不到该网络";
    default:
        break;
    }
    return "连接失败，请重试";
}

#ifdef __cplusplus
}
#endif

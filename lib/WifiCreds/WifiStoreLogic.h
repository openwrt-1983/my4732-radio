/**
 * @file WifiStoreLogic.h
 * @brief WiFi 凭据仓纯逻辑（header-only，native 单测可跑；docs/WiFi配网方案.md §5）
 *
 * 数据形状与 NVS 落盘一一对应（lib/WifiCreds/WifiCreds.cpp 持 RAM 镜像）：
 * 最多 WSTORE_CAP 组、同名去重置顶（最近配置优先）、满员淘汰末位、skip 首次引导跳过标志。
 * 本头不依赖 Arduino（native 测试直接相对路径 include）。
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

#define WSTORE_CAP 5    /* 凭据容量（v2：门户管理，用户决策点 2=5；家庭/单位/手机热点/备用×2） */
#define WSTORE_SSID_MAX 32 /* ESP32 SSID 上限（UTF-8 字节） */
#define WSTORE_PASS_MAX 63 /* WPA2 密码上限（字节） */

typedef struct WifiStoreRec
{
    char ssid[WSTORE_SSID_MAX + 1];
    char pass[WSTORE_PASS_MAX + 1]; /* 空串=开放网络 */
} WifiStoreRec;

typedef struct WifiStoreData
{
    WifiStoreRec rec[WSTORE_CAP]; /* [0]=最近优先 */
    uint8_t n;                    /* 0..WSTORE_CAP */
    bool skip;                    /* 首次引导跳过标志（与凭据同仓清除） */
} WifiStoreData;

/* 清空（含 skip 标志，回到首次引导态） */
static inline void wstoreClear(WifiStoreData *d)
{
    memset(d, 0, sizeof(*d));
}

/* 同名去重置顶+落盘语义（落盘由调用方做）：已存在则改密码并移到 [0]；
 * 不存在则插入 [0]，满员淘汰末位。返回该组新下标（恒 0）。 */
static inline int wstorePut(WifiStoreData *d, const char *ssid, const char *pass)
{
    size_t slen = strlen(ssid);
    if (slen == 0 || slen > WSTORE_SSID_MAX)
        return -1;
    size_t plen = strlen(pass);
    if (plen > WSTORE_PASS_MAX)
        return -1;

    int found = -1;
    for (int i = 0; i < d->n; i++)
        if (strcmp(d->rec[i].ssid, ssid) == 0) { found = i; break; }

    if (found < 0)
    {
        /* 新组：整体后移一格（满员时末位被覆盖=淘汰） */
        int ins = (d->n < WSTORE_CAP) ? d->n : WSTORE_CAP - 1;
        for (int i = ins; i > 0; i--)
            d->rec[i] = d->rec[i - 1];
        snprintf(d->rec[0].ssid, sizeof(d->rec[0].ssid), "%s", ssid);
        snprintf(d->rec[0].pass, sizeof(d->rec[0].pass), "%s", pass);
        if (d->n < WSTORE_CAP) d->n++;
    }
    else if (found > 0)
    {
        /* 已存在非首位：改密码+前移到 [0] */
        WifiStoreRec tmp = d->rec[found];
        snprintf(tmp.pass, sizeof(tmp.pass), "%s", pass);
        for (int i = found; i > 0; i--)
            d->rec[i] = d->rec[i - 1];
        d->rec[0] = tmp;
    }
    else
    {
        snprintf(d->rec[0].pass, sizeof(d->rec[0].pass), "%s", pass);
    }
    return 0;
}

/* 取第 idx 组（0=最近优先）；任一输出缓冲不足返回 false */
static inline bool wstoreGet(const WifiStoreData *d, uint8_t idx,
                             char *ssid, size_t scap, char *pass, size_t pcap)
{
    if (idx >= d->n)
        return false;
    const WifiStoreRec *r = &d->rec[idx];
    if (strlen(r->ssid) >= scap || strlen(r->pass) >= pcap)
        return false;
    strcpy(ssid, r->ssid);
    strcpy(pass, r->pass);
    return true;
}

/* 删除第 idx 组（越界返回 false）；后组前移保持"最近优先"序 */
static inline bool wstoreDel(WifiStoreData *d, uint8_t idx)
{
    if (idx >= d->n)
        return false;
    for (uint8_t i = idx; i < d->n - 1; i++)
        d->rec[i] = d->rec[i + 1];
    memset(&d->rec[d->n - 1], 0, sizeof(WifiStoreRec));
    d->n--;
    return true;
}

/* 置顶第 idx 组（门户"改为优先"）；越界/已在顶返回 false */
static inline bool wstoreTop(WifiStoreData *d, uint8_t idx)
{
    if (idx >= d->n || idx == 0)
        return false;
    WifiStoreRec t = d->rec[idx];
    for (uint8_t i = idx; i > 0; i--)
        d->rec[i] = d->rec[i - 1];
    d->rec[0] = t;
    return true;
}

static inline void wstoreSetSkip(WifiStoreData *d, bool skip) { d->skip = skip; }

/* UTF-8 整字符截断（cap 含 NUL；docs/WiFi设置与已存网络方案.md §4.1；语义对齐
 * ConfigStore ctxClipUtf8）：截到 cap-1 字节，截断点劈开多字节序列时整序列回退
 * （4 字节序列整弃；非法/GBK 字节宽容处理）。返回写入字节数（不含 NUL）。 */
static inline size_t wstoreClipUtf8(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (cap == 0)
        return 0;
    if (n > cap - 1)
        n = cap - 1;
    /* src[n] 是续字节（10xxxxxx）=截断点劈开序列：回退到该序列首字节整弃 */
    if (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80)
    {
        size_t start = n;
        while (start > 0 && ((unsigned char)src[start] & 0xC0) == 0x80)
            start--;
        n = start;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
    return n;
}

/* ===== 在场过滤（docs/WiFi择优连接方案.md v1.1 §2.1；2026-11-08 用户拍板
 * 「在场过滤+优先序」）：扫描结果×凭据仓 → 剔除不在场项后的仓序下标表。
 * 连接序=用户优先序（尊重「设为优先」），扫描只做在场性过滤不做 RSSI 重排。
 * SSID 精确匹配（区分大小写=WiFi 规范）；空串 SSID（野 AP）不参与匹配。 */
static inline uint8_t wstoreFilterPresent(const WifiStoreData *d,
                                          const char (*scanSsid)[WSTORE_SSID_MAX + 1],
                                          uint8_t scanCount,
                                          uint8_t *kept, uint8_t keptCap)
{
    uint8_t k = 0;
    if (!d || !scanSsid || !kept || keptCap == 0)
        return 0;
    for (uint8_t r = 0; r < d->n && k < keptCap; r++)
    {
        if (d->rec[r].ssid[0] == 0)
            continue;
        for (uint8_t i = 0; i < scanCount; i++)
        {
            if (scanSsid[i][0] != 0 && strcmp(scanSsid[i], d->rec[r].ssid) == 0)
            {
                kept[k++] = r; /* 仓序（用户优先序）保持，只剔不在场 */
                break;
            }
        }
    }
    return k;
}

#ifdef __cplusplus
}
#endif

/**
 * @file NetLogoLogic.h
 * @brief 台标图纯逻辑（header-only；固件/sim/native 三端共用，pio test -e native 覆盖）
 *
 * 覆盖点（台标图方案 v1.2 互审 P2-9：把格式/尺寸类错误挡在真机之前）：
 *   - RGB888 → RGB565（LVGL 原生序，与 NetRadioPlayUI RGB565() 宏同构，P0-2）
 *   - 源像素 → 48×48 瓦片盒滤波映射（P0-1/P0-3：scale=0 全尺寸解码的降采样口径）
 *   - cover URL 白名单（scheme==http 且 host 严格等值 pic.qtfm.cn）
 *   - Content-Length 校验（必须存在且 ≤ 上限；无 CL/chunked 拒收）
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#define NL_TILE_W 64
#define NL_TILE_H 66 /* v2.21.3 用户定版：台标 64×66（高至原序号行下缘=y86） */

/* RGB888 → RGB565（LVGL 原生序：R 高位；与播放页 RGB565() 宏逐位同构） */
static inline uint16_t nlRgb565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)((((uint16_t)r & 0xF8) << 8) | (((uint16_t)g & 0xFC) << 3) | ((uint16_t)b >> 3));
}

/* 源像素 → 瓦片像素（盒滤波落格）：floor 映射，每源像素恰落一格，多源同格靠累加器平均 */
static inline void nlTileMap(int srcW, int srcH, int sx, int sy, int *tx, int *ty)
{
    *tx = (int)((int32_t)sx * NL_TILE_W / srcW);
    *ty = (int)((int32_t)sy * NL_TILE_H / srcH);
    if (*tx >= NL_TILE_W) *tx = NL_TILE_W - 1; /* 除法边界防御（理论上到不了） */
    if (*ty >= NL_TILE_H) *ty = NL_TILE_H - 1;
}

/* cover URL 白名单：scheme 必须 http，host 必须严格等值 pic.qtfm.cn（不跟重定向的前置门）。
 * url 形如 "http://pic.qtfm.cn/2015/0514/x.jpg"；host 提取容忍无 path。 */
static inline bool nlCoverUrlOk(const char *url)
{
    static const char kScheme[] = "http://";
    static const char kHost[] = "pic.qtfm.cn";
    if (!url)
        return false;
    if (strncmp(url, kScheme, sizeof(kScheme) - 1) != 0)
        return false;
    const char *h = url + sizeof(kScheme) - 1;
    size_t hl = sizeof(kHost) - 1;
    if (strncmp(h, kHost, hl) != 0)
        return false;
    char c = h[hl]; /* host 后必须紧跟 '/' 或结尾（防 pic.qtfm.cn.evil.com 伪装） */
    return c == 0 || c == '/';
}

/* Content-Length 校验：必须 >0（无 CL/chunked 的 getSize()=-1 拒收）且 ≤ 上限 */
static inline bool nlClOk(int32_t cl, int32_t maxBytes)
{
    return cl > 0 && cl <= maxBytes;
}

/* 从 rapi JSON 提取 Data.cover URL（替 ArduinoJson DOM：省 2~4KB 内部堆瞬态——
 * 真机播放中内部空闲仅 15~20K，2026-10-03 实测回填）。响应实测仅一个 cover 字段；
 * URL 为纯 ASCII 无转义。返回 true=提取成功（out \0 结尾）。 */
static inline bool nlExtractCover(const char *json, size_t len, char *out, size_t cap)
{
    static const char kKey[] = "\"cover\":\"";
    if (!json || !out || cap < 2 || len < sizeof(kKey))
        return false;
    const char *end = json + len;
    const char *p = NULL;
    for (const char *s = json; s + sizeof(kKey) - 1 <= end; s++)
        if (*s == '"' && strncmp(s, kKey, sizeof(kKey) - 1) == 0)
        {
            p = s + sizeof(kKey) - 1;
            break;
        }
    if (!p)
        return false;
    const char *e = p;
    while (e < end && *e != '"')
        e++;
    if (e >= end)
        return false;
    size_t n = (size_t)(e - p);
    if (n == 0 || n >= cap)
        return false;
    memcpy(out, p, n);
    out[n] = 0;
    return true;
}

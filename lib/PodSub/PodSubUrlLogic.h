/**
 * @file PodSubUrlLogic.h
 * @brief 播客订阅链接识别纯函数（native 可测，无 Arduino 依赖）
 *
 * 背景（2026-11-10）：订阅清单 sub.txt 允许三类链接——
 *  1) RSS XML（原支持）；
 *  2) 喜马专辑页 https://www.ximalaya.com/album/<id>（HTML，非 RSS）；
 *  3) 专辑页带 .xml 后缀（本专辑无 RSS 输出，204）——按「XML 优先」仍先尝试 RSS。
 * 本文件只做「链接形态」判定，网络与解析在 PodSub.cpp。
 */
#pragma once

#include <ctype.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* 返回喜马拉雅专辑 id；非专辑页返回 0。
 * 支持：http(s)://(子域)?ximalaya.com/album/<digits>[.xml][?query]，允许端口。
 * 反例：非 ximalaya 域、路径非 /album/、无数字、数字溢出（>9 位）。 */
static inline uint32_t podsubParseXimalayaAlbumId(const char *url)
{
    if (!url)
        return 0;
    const char *p = strstr(url, "://");
    if (!p)
        return 0;
    p += 3;
    const char *host = p;
    const char *slash = strchr(host, '/');
    if (!slash)
        return 0;

    /* host 段（去端口）必须以 ximalaya.com 结尾，允许任意子域 */
    size_t hlen = (size_t)(slash - host);
    const char *colon = (const char *)memchr(host, ':', hlen);
    if (colon)
        hlen = (size_t)(colon - host);
    static const char kDom[] = "ximalaya.com";
    const size_t dlen = sizeof(kDom) - 1;
    if (hlen < dlen)
        return 0;
    if (strncmp(host + hlen - dlen, kDom, dlen) != 0)
        return 0;
    if (hlen > dlen && host[hlen - dlen - 1] != '.')
        return 0;

    /* path 必须以 /album/ + 数字开头 */
    static const char kPath[] = "/album/";
    const size_t plen = sizeof(kPath) - 1;
    if (strncmp(slash, kPath, plen) != 0)
        return 0;
    const char *d = slash + plen;
    if (!isdigit((unsigned char)*d))
        return 0;

    uint32_t id = 0;
    while (isdigit((unsigned char)*d))
    {
        uint32_t nd = id * 10u + (uint32_t)(*d - '0');
        if (nd < id || id > 99999999u) /* 溢出/超长（>9 位）保护 */
            return 0;
        id = nd;
        d++;
    }
    return id;
}

/* URL 的 path 是否以 .xml 结尾（忽略 ?query 与 #frag）。
 * 用于分派：.xml 一律 RSS 优先（专辑页 .xml 可能 204，解析失败再兜底专辑路径）。 */
static inline bool podsubUrlHasXmlSuffix(const char *url)
{
    if (!url)
        return false;
    const char *end = url + strlen(url);
    const char *q = strchr(url, '?');
    if (q)
        end = q;
    const char *h = strchr(url, '#');
    if (h && h < end)
        end = h;
    return (end - url) >= 4 && strncmp(end - 4, ".xml", 4) == 0;
}

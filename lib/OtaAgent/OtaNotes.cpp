/**
 * @file OtaNotes.cpp
 * @brief notes 拆行实现（附录 R v2；与 JS 侧口径一致——UTF-8 前导字节边界截断）
 */
#include "OtaNotes.h"
#include <string.h>

/* 拷 src 段到 out：≤maxBytes 且按 UTF-8 前导字节边界回退；控制字符→空格 */
static void noteCopy(const char *src, size_t len, char *out)
{
    if (len > OTA_NOTE_MAX)
        len = OTA_NOTE_MAX;
    /* 回退到前导字节边界：尾续字节（0x80-0xBF）丢弃 */
    while (len > 0 && ((unsigned char)src[len] & 0xC0) == 0x80)
        len--;
    size_t o = 0;
    for (size_t i = 0; i < len; i++)
    {
        unsigned char c = (unsigned char)src[i];
        out[o++] = (c < 0x20 || c == 0x7F) ? ' ' : (char)c; /* 控制字符→空格 */
    }
    out[o] = 0;
}

uint8_t otaNotesSplit(const char *src, char out[][OTA_NOTE_MAX + 1], uint8_t maxN)
{
    if (maxN > OTA_NOTES_MAX)
        maxN = OTA_NOTES_MAX;
    if (out)
        for (uint8_t i = 0; i < maxN; i++)
            out[i][0] = 0;
    if (!src || !out || maxN == 0)
        return 0;

    uint8_t n = 0;
    const char *p = src;
    while (*p && n < maxN)
    {
        const char *e = p;
        while (*e && *e != '\n')
            e++;
        size_t len = (size_t)(e - p);
        if (len > 0 && e[-1] == '\r')
            len--; /* \r\n 尾 */
        /* 前后空格/制表 trim（与 OtaUrl 口径一致：仅 0x20/0x09） */
        while (len > 0 && (p[0] == ' ' || p[0] == '\t'))
        {
            p++;
            len--;
        }
        while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t'))
            len--;
        if (len > 0)
            noteCopy(p, len, out[n++]);
        p = *e ? e + 1 : e;
    }
    return n;
}

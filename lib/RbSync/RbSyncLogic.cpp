/* 在线电台目录同步纯逻辑实现（互审 P1-7） */
#include "RbSyncLogic.h"
#include <string.h>

static inline bool utf8Cont(unsigned char c) { return (c & 0xC0) == 0x80; }

int rbTruncateUtf8(const char *s, int capBytes)
{
    if (!s || capBytes <= 0) return 0;
    int i = 0;
    while (s[i] && i < capBytes)
    {
        unsigned char c = (unsigned char)s[i];
        int len;
        if (c >= 0xF0) len = 4;
        else if (c >= 0xE0) len = 3;
        else if (c >= 0xC0) len = 2;
        else if (c >= 0x80) break; /* 续字节做首字节=坏序列，即停（不产出非法截断） */
        else len = 1;
        /* 越界或多字节序列不完整 → 停在当前码点前 */
        if (i + len > capBytes) break;
        bool bad = false;
        for (int k = 1; k < len; k++)
            if (!utf8Cont((unsigned char)s[i + k])) { bad = true; break; }
        if (bad) break;
        i += len;
    }
    return i;
}

bool rbValidName(const char *s, int *nameBytesOut)
{
    if (nameBytesOut) *nameBytesOut = 0;
    if (!s || !s[0]) return false;
    /* 严格 UTF-8 全串校验（P1-7）：续字节做首字节/序列不完整/超限均拒绝 */
    int n = 0;
    while (s[n])
    {
        unsigned char c = (unsigned char)s[n];
        int len;
        if (c >= 0xF0) len = 4;
        else if (c >= 0xE0) len = 3;
        else if (c >= 0xC0) len = 2;
        else if (c >= 0x80) return false; /* 续字节做首字节 */
        else len = 1;
        for (int k = 1; k < len; k++)
            if (!utf8Cont((unsigned char)s[n + k])) return false; /* 含 '\0' 截断尾 */
        n += len;
    }
    if (n == 0 || n > RB_NAME_MAX) return false;
    if (nameBytesOut) *nameBytesOut = n;
    return true;
}

bool rbValidUrl(const char *s)
{
    if (!s) return false;
    int n = 0;
    while (s[n]) n++;
    if (n == 0 || n > RB_URL_MAX) return false;
    if (strncmp(s, "http://", 7) == 0) return true;
    if (strncmp(s, "https://", 8) == 0) return true;
    return false;
}

int rbResolveDirUrl(const char *dirurl, const char *otabase, char *out, size_t cap)
{
    const char *pick = NULL;
    int src = 0;
    if (dirurl && dirurl[0])
    {
        pick = dirurl;
        src = 2;
    }
    else if (otabase && otabase[0])
    {
        pick = otabase;
        src = 1;
    }
    if (out)
        out[0] = 0;
    if (pick && out && cap > 0)
    {
        size_t n = strlen(pick);
        if (n >= cap)
            n = cap - 1;
        memcpy(out, pick, n);
        out[n] = 0;
    }
    return src;
}

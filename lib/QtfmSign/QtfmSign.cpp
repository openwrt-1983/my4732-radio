/* QTFM 签名直链实现——纯逻辑，sim/native/固件三端同一份代码（方案 §3.4/§8）
 * MD5 为 RFC 1321 算法的紧凑单发实现（公有领域，K/S 常量表由 python 按定义生成防手误），
 * 仅服务本模块的短消息（≤184B）场景。 */
#include "QtfmSign.h"
#include <string.h>
#include <stdio.h>
#include <time.h>

/* ===== MD5（单发，短消息） ===== */

static const uint32_t MD5_K[64] = {
    0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee,
    0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
    0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be,
    0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
    0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa,
    0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
    0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed,
    0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
    0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c,
    0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
    0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05,
    0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
    0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039,
    0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
    0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1,
    0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
};
static const uint8_t MD5_S[64] = {
    7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
    5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
    4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
    6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
};

static uint32_t md5Rot(uint32_t x, int c) { return (x << c) | (x >> (32 - c)); }

/* msg 上限 184B（填充后 ≤256B）；超限返回 false（本模块消息定长有界，防御而已） */
static bool md5_1shot(const uint8_t *msg, size_t n, uint8_t out[16])
{
    if (n > 184) return false;
    uint8_t buf[256];
    size_t total = ((n + 8) / 64 + 1) * 64;
    memcpy(buf, msg, n);
    buf[n] = 0x80;
    memset(buf + n + 1, 0, total - n - 1);
    uint64_t bits = (uint64_t)n * 8;
    memcpy(buf + total - 8, &bits, 8); /* 小端长度（x86/xtensa 均小端） */

    uint32_t a0 = 0x67452301, b0 = 0xefcdab89, c0 = 0x98badcfe, d0 = 0x10325476;
    for (size_t off = 0; off < total; off += 64)
    {
        uint32_t m[16];
        memcpy(m, buf + off, 64);
        uint32_t a = a0, b = b0, c = c0, d = d0;
        for (int i = 0; i < 64; i++)
        {
            uint32_t f;
            int g;
            if (i < 16) { f = (b & c) | (~b & d); g = i; }
            else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) % 16; }
            else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) % 16; }
            else { f = c ^ (b | ~d); g = (7 * i) % 16; }
            uint32_t tmp = d;
            d = c;
            c = b;
            b = b + md5Rot(a + f + MD5_K[i] + m[g], MD5_S[i]);
            a = tmp;
        }
        a0 += a; b0 += b; c0 += c; d0 += d;
    }
    memcpy(out, &a0, 4);
    memcpy(out + 4, &b0, 4);
    memcpy(out + 8, &c0, 4);
    memcpy(out + 12, &d0, 4);
    return true;
}

/* HMAC-MD5（key ≤ 64B；本模块密钥为短常量） */
static void hmacMd5(const uint8_t *key, size_t keyLen,
                    const uint8_t *msg, size_t msgLen, uint8_t out[16])
{
    uint8_t k[64], ipad[64], inner[64 + 184], mac[16];
    memset(k, 0, sizeof(k));
    if (keyLen > 64) { md5_1shot(key, keyLen, k); }
    else memcpy(k, key, keyLen);
    for (int i = 0; i < 64; i++) ipad[i] = k[i] ^ 0x36;
    memcpy(inner, ipad, 64);
    memcpy(inner + 64, msg, msgLen);
    md5_1shot(inner, 64 + msgLen, mac);
    for (int i = 0; i < 64; i++) ipad[i] = k[i] ^ 0x5c;
    uint8_t outer[64 + 16];
    memcpy(outer, ipad, 64);
    memcpy(outer + 64, mac, 16);
    md5_1shot(outer, 80, out);
}

/* ===== URL 签名 ===== */

#define QTFM_DEFAULT_KEY "Lwrpu$K5oP"
#define QTFM_TIME_FLOOR 1767225600LL /* 2026-01-01 00:00:00 UTC */

static char s_key[sizeof(QTFM_DEFAULT_KEY)];
static bool s_keyInit = false;

static const char *curKey(void)
{
    if (!s_keyInit)
    {
        strcpy(s_key, QTFM_DEFAULT_KEY);
        s_keyInit = true;
    }
    return s_key;
}

void qtfm_set_key(const char *key)
{
    if (!s_keyInit)
    {
        strcpy(s_key, QTFM_DEFAULT_KEY);
        s_keyInit = true;
    }
    if (key && key[0]) strncpy(s_key, key, sizeof(s_key) - 1), s_key[sizeof(s_key) - 1] = 0;
    else strcpy(s_key, QTFM_DEFAULT_KEY);
}

bool qtfm_time_ok(void)
{
    time_t now = time(NULL);
    return now > (time_t)QTFM_TIME_FLOOR;
}

/* 主机「等于或后缀」任一域名 */
static bool hostMatch(const char *h, size_t hLen)
{
    static const char *doms[2] = {"qingting.fm", "qtfm.cn"};
    for (int i = 0; i < 2; i++)
    {
        size_t dLen = strlen(doms[i]);
        if (hLen == dLen && memcmp(h, doms[i], dLen) == 0) return true;
        if (hLen > dLen && memcmp(h + hLen - dLen, doms[i], dLen) == 0 &&
            h[hLen - dLen - 1] == '.') return true;
    }
    return false;
}

bool qtfm_is_qtfm_url(const char *url)
{
    if (!url) return false;
    const char *p = url;
    if (strncmp(p, "http://", 7) == 0) p += 7;
    else if (strncmp(p, "https://", 8) == 0) p += 8;
    else return false;
    const char *slash = strchr(p, '/');
    if (!slash) return false;
    if (strncmp(slash, "/live/", 6) != 0) return false;
    return hostMatch(p, (size_t)(slash - p));
}

/* path 百分号编码（RFC 3986 unreserved 保留：A-Za-z0-9-_.~），输出大写 hex（与 python quote 一致） */
static void pctPath(const char *path, char *out, size_t cap)
{
    static const char *hex = "0123456789ABCDEF";
    size_t o = 0;
    for (const char *p = path; *p && o + 4 <= cap; p++)
    {
        unsigned char c = (unsigned char)*p;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~')
            out[o++] = (char)c;
        else
        {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 0xF];
        }
    }
    out[o] = 0;
}

bool qtfm_sign_url_at(char *url, size_t cap, int64_t nowSec)
{
    if (!url || !qtfm_is_qtfm_url(url)) return true;

    /* 剥除已有 query（目录陈旧签名自愈；降级裸链同样受益） */
    char *q = strchr(url, '?');
    if (q) *q = 0;
    size_t baseLen = strlen(url);
    if (nowSec <= QTFM_TIME_FLOOR) return baseLen < cap; /* 降级：裸链直连（§4；按注入时间判） */

    /* 模板恒为 <scheme>://<host>/live/...，path 即 host 后首个 '/'（不能从 url+7 找——
     * https 的 "://" 第二斜杠会误命中，签名串路径错=CDN 403） */
    const char *sch = strstr(url, "://");
    const char *path = sch ? strchr(sch + 3, '/') : NULL;
    if (!path) return true;
    char pEnc[192];
    pctPath(path, pEnc, sizeof(pEnc));
    uint64_t ts = (uint64_t)nowSec + 3600;
    char tsHex[24];
    snprintf(tsHex, sizeof(tsHex), "%llx", (unsigned long long)ts);

    char signStr[96 + sizeof(pEnc)];
    snprintf(signStr, sizeof(signStr), "app_id=web&path=%s&ts=%s", pEnc, tsHex);
    uint8_t mac[16];
    hmacMd5((const uint8_t *)curKey(), strlen(curKey()),
            (const uint8_t *)signStr, strlen(signStr), mac);

    char tail[16 + 32 + 8];
    int tn = snprintf(tail, sizeof(tail), "?app_id=web&ts=%s&sign=", tsHex);
    for (int i = 0; i < 16; i++) snprintf(tail + tn + i * 2, 3, "%02x", mac[i]);

    if (baseLen + strlen(tail) + 1 > cap) return false;
    memcpy(url + baseLen, tail, strlen(tail) + 1);
    return true;
}

bool qtfm_sign_url(char *url, size_t cap)
{
    return qtfm_sign_url_at(url, cap, (int64_t)time(NULL));
}

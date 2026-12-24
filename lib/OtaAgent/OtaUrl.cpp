/**
 * @file OtaUrl.cpp
 * @brief base_url 校验实现（规则顺序钉死，与 JS otaUrlClean 逐行对照；头文件见 OtaUrl.h）
 *
 * 规则顺序（两端一致，勿调换——96/97 字节边界用例依赖顺序）：
 *   1. trim（仅空格 0x20 / 制表符 0x09；不用 isspace——防 U+3000/NBSP 跨运行时歧义）
 *   2. 空 → CLEAR（清除语义：关 OTA+在线目录）
 *   3. 前缀 http:// 或 https:// 严格小写（设备端 strncmp 语义；不偷偷 lowercase）
 *   4. 逐字节仅可见 ASCII 0x21..0x7E（一条规则拒空白/全角空格/NBSP/中文/控制字符）
 *   5. 长度 ≤96 字节（OTA_URL_MAX）
 *   6. 尾部 '/' → WARN（提示不强改；设备裸串接，双斜杠靠服务端 merge_slashes 兜）
 */
#include "OtaUrl.h"
#include <string.h>

bool otaUrlValidate(const char *in, char *out, size_t cap, int *reason)
{
    if (reason)
        *reason = OTA_URL_ERR_INTERNAL;
    if (out)
        out[0] = 0;
    if (!in)
        return false;

    /* 1. trim 空格/制表符 */
    const char *b = in;
    while (*b == ' ' || *b == '\t')
        b++;
    size_t n = strlen(b);
    while (n > 0 && (b[n - 1] == ' ' || b[n - 1] == '\t'))
        n--;

    /* 2. 空=清除 */
    if (n == 0)
    {
        if (reason)
            *reason = OTA_URL_OK_CLEAR;
        return true;
    }

    /* 3. 小写协议前缀 + 主机名非空（"http:///x" 空主机为无效 URL，拒） */
    bool http = n >= 7 && strncmp(b, "http://", 7) == 0;
    bool https = n >= 8 && strncmp(b, "https://", 8) == 0;
    size_t hostOff = https ? 8 : 7;
    if ((!http && !https) || n == hostOff || b[hostOff] == '/')
    {
        if (reason)
            *reason = OTA_URL_ERR_PREFIX;
        return false;
    }

    /* 4. 可见 ASCII 逐字节 */
    for (size_t i = 0; i < n; i++)
    {
        unsigned char c = (unsigned char)b[i];
        if (c < 0x21 || c > 0x7E)
        {
            if (reason)
                *reason = OTA_URL_ERR_CHARS;
            return false;
        }
    }

    /* 5. 长度 ≤96 字节 */
    if (n > 96)
    {
        if (reason)
            *reason = OTA_URL_ERR_LEN;
        return false;
    }

    if (!out || cap < n + 1)
        return false; /* cap 不足=调用方 bug */
    memcpy(out, b, n);
    out[n] = 0;

    /* 6. 尾部斜杠 warn */
    if (reason)
        *reason = (b[n - 1] == '/') ? OTA_URL_OK_WARN : OTA_URL_OK;
    return true;
}

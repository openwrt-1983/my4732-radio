/**
 * @file OtaVersion.cpp
 * @brief 版本号解析/比较实现（纯 ASCII；头文件语义见 OtaVersion.h）
 */
#include "OtaVersion.h"
#include <string.h>

bool otaVersionParse(const char *s, OtaVersion *out)
{
    OtaVersion z = {0, 0, 0};
    if (out)
        *out = z;
    if (!s || !out)
        return false;

    /* 总长上限 "255.255.255"=11 + 余量；逐段解析，段间必须恰好一个 '.' */
    OtaVersion v = {0, 0, 0};
    uint8_t *seg[3] = {&v.major, &v.minor, &v.patch};
    int segIdx = 0, len = 0;
    for (const char *p = s; *p; p++)
    {
        if (++len > 15)
            return false; /* 超长拒绝（防病态长串） */
        if (*p == '.')
        {
            if (++segIdx > 2)
                return false; /* 多段 */
            continue;
        }
        if (*p < '0' || *p > '9')
            return false; /* 非数字（含前导空白/负号/字母） */
        uint16_t nv = (uint16_t)(*seg[segIdx] * 10 + (*p - '0'));
        if (nv > 255)
            return false; /* 段溢出 */
        *seg[segIdx] = (uint8_t)nv;
    }
    if (segIdx != 2)
        return false; /* 缺段（"2.21" 或 "2"） */
    *out = v;
    return true;
}

int otaVersionCompare(const OtaVersion *a, const OtaVersion *b)
{
    if (a->major != b->major)
        return a->major < b->major ? -1 : 1;
    if (a->minor != b->minor)
        return a->minor < b->minor ? -1 : 1;
    if (a->patch != b->patch)
        return a->patch < b->patch ? -1 : 1;
    return 0;
}

bool otaVersionNewer(const char *remote, const char *local)
{
    OtaVersion r, l;
    if (!otaVersionParse(remote, &r) || !otaVersionParse(local, &l))
        return false;
    return otaVersionCompare(&r, &l) > 0;
}

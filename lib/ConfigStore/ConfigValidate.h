/**
 * @file ConfigValidate.h
 * @brief 配置存储纯逻辑：校验 / 规范序列化 / CRC 回填校验 / 文件名解析
 *        （docs/设备配置门户方案.md §3.2 v10 定稿；无 Arduino 依赖，native 可测）
 *
 * 规范序列化（CRC 输入契约，十轮定稿）：固定字段顺序、cats 按 id 升序、整数十进制无前导零、
 * 字符串 JSON 最小转义（仅双引号与反斜杠加反斜杠；控制字符 \u00XX 小写 hex；斜杠不转义；
 * 非 ASCII 原样 UTF-8 字节）、禁止重复键、紧凑无空白、LF。
 * manifest 自身 CRC：`"crc":` 字段固定 10 位十进制，计算时填 0，回填后同宽；校验=定位
 * `"crc":` 令牌（字符串值内引号必被转义，该令牌唯一）→ 置零重算比对。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include "ConfigTypes.h"
#include "ConfigCrc.h"
#include <stdlib.h> /* strtoul（cfgVerifyCrcField；部分 gcc 工具链不经 stdio.h 透传） */

#ifdef __cplusplus
extern "C" {
#endif

/* ===== 流式输出接口（设备=File 适配；native=内存缓冲） ===== */
typedef struct ConfigOut
{
    int (*put)(void *ctx, const char *bytes, size_t n); /* 0=成功 -1=失败 */
    void *ctx;
} ConfigOut;

static int cfgOutStr(ConfigOut *o, const char *s)
{
    return o->put(o->ctx, s, strlen(s));
}
static int cfgOutMem(ConfigOut *o, const char *s, size_t n)
{
    return o->put(o->ctx, s, n);
}
static int cfgOutU32(ConfigOut *o, uint32_t v)
{
    char b[12];
    int n = snprintf(b, sizeof(b), "%lu", (unsigned long)v);
    return o->put(o->ctx, b, (size_t)n);
}
static int cfgOutU16(ConfigOut *o, uint16_t v)
{
    char b[8];
    int n = snprintf(b, sizeof(b), "%u", (unsigned)v);
    return o->put(o->ctx, b, (size_t)n);
}

/* JSON 字符串转义（规范：仅 " 与 \ 加转义；控制字符 \u00XX 小写；斜杠不转义；非 ASCII 原样） */
static int cfgOutJsonStr(ConfigOut *o, const char *s)
{
    if (o->put(o->ctx, "\"", 1) != 0)
        return -1;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
    {
        char tmp[8];
        int n = 0;
        unsigned char c = *p;
        if (c == '"' || c == '\\')
        {
            tmp[0] = '\\';
            tmp[1] = (char)c;
            n = 2;
        }
        else if (c < 0x20)
        {
            n = snprintf(tmp, sizeof(tmp), "\\u%04x", c);
        }
        else
        {
            tmp[0] = (char)c;
            n = 1;
        }
        if (o->put(o->ctx, tmp, (size_t)n) != 0)
            return -1;
    }
    return o->put(o->ctx, "\"", 1);
}

/* ===== 校验 ===== */

/* UTF-8 完整序列 + 禁控制字符（C0/C1）+ 字节上限。合法返回 true */
static bool cfgValidUtf8(const char *s, size_t maxBytes)
{
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
    {
        if (++n > maxBytes)
            return false;
        unsigned char c = *p;
        if (c < 0x20 || c == 0x7F)
            return false; /* C0 控制与 DEL */
        if (c < 0x80)
            continue;
        int cont = (c >= 0xC2 && c <= 0xDF) ? 1 : (c >= 0xE0 && c <= 0xEF) ? 2
                                     : (c >= 0xF0 && c <= 0xF4) ? 3
                                                                : -1;
        if (cont < 0)
            return false; /* 续字节作首字节/超 C4 范围 */
        for (int k = 0; k < cont; k++)
        {
            p++;
            if ((*p & 0xC0) != 0x80)
                return false;
            n++;
        }
    }
    return n <= maxBytes;
}

/* 严格 UTF-8：在 cfgValidUtf8 的形状检查上再拒过长编码、UTF-16 代理区、
 * >U+10FFFF、U+0080..U+009F（C1 控制）。别名表/新 API 专用；不改旧 fmnames 语义。 */
static bool cfgValidUtf8Strict(const char *s, size_t maxBytes)
{
    if (!s)
        return false;
    size_t n = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p)
    {
        unsigned char c = *p;
        if (c < 0x80)
        {
            if (c < 0x20 || c == 0x7F)
                return false;
            p++;
            n++;
        }
        else if (c >= 0xC2 && c <= 0xDF)
        {
            if (!p[1] || (p[1] & 0xC0) != 0x80)
                return false;
            unsigned cp = ((unsigned)(c & 0x1F) << 6) | (unsigned)(p[1] & 0x3F);
            if (cp < 0x80 || (cp >= 0x80 && cp <= 0x9F))
                return false; /* 过长编码/C1 */
            p += 2;
            n += 2;
        }
        else if (c >= 0xE0 && c <= 0xEF)
        {
            if (!p[1] || !p[2] || (p[1] & 0xC0) != 0x80 || (p[2] & 0xC0) != 0x80)
                return false;
            if (c == 0xE0 && p[1] < 0xA0)
                return false; /* 过长编码 */
            if (c == 0xED && p[1] >= 0xA0)
                return false; /* UTF-16 代理区 */
            p += 3;
            n += 3;
        }
        else if (c >= 0xF0 && c <= 0xF4)
        {
            if (!p[1] || !p[2] || !p[3] || (p[1] & 0xC0) != 0x80 ||
                (p[2] & 0xC0) != 0x80 || (p[3] & 0xC0) != 0x80)
                return false;
            if (c == 0xF0 && p[1] < 0x90)
                return false; /* 过长编码 */
            if (c == 0xF4 && p[1] > 0x8F)
                return false; /* > U+10FFFF */
            p += 4;
            n += 4;
        }
        else
            return false;
        if (n > maxBytes)
            return false;
    }
    return n <= maxBytes;
}

/* 台名/分类名：非空、≤maxBytes、合法 UTF-8 无控制字符 */
static bool cfgValidName(const char *s, size_t maxBytes)
{
    return s && s[0] && cfgValidUtf8(s, maxBytes);
}

static bool cfgValidNameStrict(const char *s, size_t maxBytes)
{
    return s && s[0] && cfgValidUtf8Strict(s, maxBytes);
}

/* 预置名专用（§29 F1）：空/NULL=未命名合法（显示走 RDS/表名反查链），非空仍校验。
 * 原 cfgValidName 用于预置域时与 autoscanStore 空名口径相撞 → 存台恒 422（丢台根因） */
static bool cfgValidNameOrEmpty(const char *s, size_t maxBytes)
{
    if (!s || !s[0])
        return true;
    return cfgValidUtf8(s, maxBytes);
}

/* URL：http(s):// 前缀、≤maxBytes、无控制字符与空白 */
static bool cfgValidUrl(const char *s, size_t maxBytes)
{
    if (!s)
        return false;
    size_t n = strlen(s);
    if (n == 0 || n > maxBytes)
        return false;
    bool http = strncmp(s, "http://", 7) == 0;
    bool https = strncmp(s, "https://", 8) == 0;
    if (!http && !https)
        return false;
    for (const char *p = s; *p; p++)
    {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c == 0x7F || c == ' ')
            return false;
    }
    return true;
}

static bool cfgValidStatus(uint8_t st) { return st <= 3; }

/* 频率：界内且对齐步进（步进 0=不检查对齐）。返回 0=合法；1=越界；2=不对齐 */
static int cfgCheckFreq(uint32_t freqKhz, uint32_t minKhz, uint32_t maxKhz, uint32_t stepKhz)
{
    if (freqKhz < minKhz || freqKhz > maxKhz)
        return 1;
    if (stepKhz && (freqKhz - minKhz) % stepKhz)
        return 2;
    return 0;
}

/* 单台对象（含前置逗号可选）；返回写入字节数，-1=失败（reseed 流式复用） */
static long cfgWriteCatObj(ConfigOut *o, const NetStationRec *s, bool leadComma)
{
    long total = 0;
    char b[32];
    if (leadComma && o->put(o->ctx, ",", 1) != 0)
        return -1;
    total += leadComma ? 1 : 0;
    int hl = snprintf(b, sizeof(b), "{\"id\":%u,\"name\":", (unsigned)s->id);
    if (o->put(o->ctx, b, (size_t)hl) != 0)
        return -1;
    total += hl;
    if (cfgOutJsonStr(o, s->name) != 0)
        return -1;
    total += (long)(2 + strlen(s->name));
    if (o->put(o->ctx, ",\"url\":", 7) != 0) /* 7 字节（原 8 误把 NUL 写入流——实测踩坑） */
        return -1;
    total += 7;
    if (cfgOutJsonStr(o, s->url) != 0)
        return -1;
    total += (long)(2 + strlen(s->url));
    int tl = snprintf(b, sizeof(b), ",\"status\":%u}", (unsigned)s->status);
    if (o->put(o->ctx, b, (size_t)tl) != 0)
        return -1;
    total += tl;
    return total;
}

/* ===== 分类数据文件（e<ep>_g<gen>_cat<id>.json 内容）=====
 * 规范：{"schemaVer":1,"id":N,"st":[{"id":N,"name":"..","url":"..","status":N},...]}
 * 流式直写（无整文件缓冲）；返回写入总字节，-1=输出失败/超限。 */
static long cfgWriteCatJson(ConfigOut *o, uint16_t catId, const NetStationRec *st, int n)
{
    long total = 0;
    char head[64];
    int hl = snprintf(head, sizeof(head), "{\"schemaVer\":%u,\"id\":%u,\"st\":[",
                      CFG_SCHEMA_VER, (unsigned)catId);
    if (o->put(o->ctx, head, (size_t)hl) != 0)
        return -1;
    total += hl;
    for (int i = 0; i < n; i++)
    {
        long part = cfgWriteCatObj(o, &st[i], i != 0);
        if (part < 0)
            return -1;
        total += part;
    }
    if (o->put(o->ctx, "]}", 2) != 0)
        return -1;
    total += 2;
    if (total > CFG_CAT_BYTES_MAX)
        return -1; /* 序列化字节双限（复审 P0-1） */
    return total;
}

/* ===== manifest（双槽 mA/mB 内容）=====
 * 规范：{"schemaVer":1,"epoch":E,"gen":G,"crc":DDDDDDDDDD,"cats":[...]}
 * cats 元素：{"id":N,"name":"..","file":"..","len":N,"crc":N}，按 id 升序（调用方保证）。
 * crc 字段 10 位零占位参与计算后回填；返回总长，-1=超限/参数错。 */
typedef struct ConfigManifestCat
{
    uint16_t id;
    const char *name;
    const char *file;
    uint32_t len;
    uint32_t crc;
} ConfigManifestCat;

#define CFG_MANIFEST_CRC_DIGITS 10

/* 内存输出适配（供 cfgOutJsonStr 写入缓冲） */
typedef struct ConfigMemOut
{
    ConfigOut base;
    char *buf;
    size_t cap;
    size_t off;
    int fail;
} ConfigMemOut;

static int cfgMemPut(void *ctx, const char *bytes, size_t n)
{
    ConfigMemOut *m = (ConfigMemOut *)ctx;
    if (m->fail || m->off + n + 1 > m->cap)
    {
        m->fail = 1;
        return -1;
    }
    memcpy(m->buf + m->off, bytes, n);
    m->off += n;
    m->buf[m->off] = 0;
    return 0;
}

static long cfgBuildManifest(char *buf, size_t cap, uint16_t epoch, uint32_t gen,
                             const ConfigManifestCat *cats, int n, size_t *crcDigitsOff)
{
    ConfigMemOut m;
    m.base.put = cfgMemPut;
    m.base.ctx = &m; /* ctx 指向自身：不能放入自身初始化器，两步赋值 */
    m.buf = buf;
    m.cap = cap;
    m.off = 0;
    m.fail = 0;
    char head[64];
    int hl = snprintf(head, sizeof(head), "{\"schemaVer\":%u,\"epoch\":%u,\"gen\":%lu,\"crc\":",
                      CFG_SCHEMA_VER, (unsigned)epoch, (unsigned long)gen);
    if (hl < 0 || cfgMemPut(&m, head, (size_t)hl) != 0)
        return -1;
    *crcDigitsOff = m.off;
    if (cfgMemPut(&m, "0000000000", CFG_MANIFEST_CRC_DIGITS) != 0)
        return -1;
    if (cfgMemPut(&m, ",\"cats\":[", 9) != 0)
        return -1;
    for (int i = 0; i < n; i++)
    {
        char b[96];
        int bl;
        if (i && cfgMemPut(&m, ",", 1) != 0)
            return -1;
        bl = snprintf(b, sizeof(b), "{\"id\":%u,\"name\":", (unsigned)cats[i].id);
        if (cfgMemPut(&m, b, (size_t)bl) != 0)
            return -1;
        if (cfgOutJsonStr(&m.base, cats[i].name) != 0)
            return -1;
        bl = snprintf(b, sizeof(b), ",\"file\":");
        if (cfgMemPut(&m, b, (size_t)bl) != 0)
            return -1;
        if (cfgOutJsonStr(&m.base, cats[i].file) != 0)
            return -1;
        bl = snprintf(b, sizeof(b), ",\"len\":%lu,\"crc\":%lu}",
                      (unsigned long)cats[i].len, (unsigned long)cats[i].crc);
        if (cfgMemPut(&m, b, (size_t)bl) != 0)
            return -1;
    }
    if (cfgMemPut(&m, "]}", 2) != 0)
        return -1;
    return m.fail ? -1 : (long)m.off;
}

/* 回填 crc 数字（等宽 10 位） */
static void cfgManifestBackfillCrc(char *buf, size_t crcDigitsOff, uint32_t crc)
{
    /* 逐字节写（snprintf 会追加 NUL，破坏后续 ",\\"cats\\" 字节——实测踩坑） */
    char digits[CFG_MANIFEST_CRC_DIGITS + 1];
    snprintf(digits, sizeof(digits), "%010lu", (unsigned long)crc);
    for (int i = 0; i < CFG_MANIFEST_CRC_DIGITS; i++)
        buf[crcDigitsOff + (size_t)i] = digits[i];
}

/* manifest CRC 校验：全串搜索唯一令牌 `"crc":`（字符串值内引号必被转义，该 6 字节序列
 * 只可能是真实键）→ 记录存储的 10 位数字 → 原位置置零重算 CRC-32 → 比对。
 * 返回 0=一致；-1=令牌未找到/格式错；1=CRC 不匹配（内容损坏）。
 * 注意：bytes 必须指向可写副本（函数会临时置零后恢复）。 */
static int cfgVerifyCrcField(char *bytes, size_t len, uint32_t *storedOut)
{
    static const char tok[] = "\"crc\":";
    const size_t tokN = 6; /* " c r c " : */
    if (len < tokN + CFG_MANIFEST_CRC_DIGITS)
        return -1;
    const char *foundConst = NULL;
    char *found = NULL;
    for (size_t i = 0; i + tokN <= len; i++)
    {
        if (memcmp(bytes + i, tok, tokN) == 0)
        {
            found = bytes + i + tokN;
            foundConst = found;
            break;
        }
    }
    if (!found)
        return -1;
    (void)foundConst;
    char digits[CFG_MANIFEST_CRC_DIGITS + 1];
    memcpy(digits, found, CFG_MANIFEST_CRC_DIGITS);
    digits[CFG_MANIFEST_CRC_DIGITS] = 0;
    for (int i = 0; i < CFG_MANIFEST_CRC_DIGITS; i++)
        if (digits[i] < '0' || digits[i] > '9')
            return -1;
    if (storedOut)
        *storedOut = (uint32_t)strtoul(digits, NULL, 10);
    memset(found, '0', CFG_MANIFEST_CRC_DIGITS);
    uint32_t calc = configCrc32((const uint8_t *)bytes, len);
    memcpy(found, digits, CFG_MANIFEST_CRC_DIGITS);
    return (calc == *storedOut) ? 0 : 1;
}

/* ===== 预置波段文件（/cfg/radio/bandN.json）=====
 * 规范：{"schemaVer":1,"rev":N,"crc":DDDDDDDDDD,"slots":[{"f":N,"n":".."},...]}
 * 同 manifest 的 10 位零占位回填方案。缓冲需 ≥2KB。 */
static long cfgBuildBandJson(char *buf, size_t cap, uint32_t rev,
                             const RadioPresetSlot *slots, int n, size_t *crcDigitsOff)
{
    ConfigMemOut m;
    m.base.put = cfgMemPut;
    m.base.ctx = &m; /* ctx 指向自身：不能放入自身初始化器，两步赋值 */
    m.buf = buf;
    m.cap = cap;
    m.off = 0;
    m.fail = 0;
    char head[64];
    int hl = snprintf(head, sizeof(head), "{\"schemaVer\":%u,\"rev\":%lu,\"crc\":",
                      CFG_SCHEMA_VER, (unsigned long)rev);
    if (hl < 0 || cfgMemPut(&m, head, (size_t)hl) != 0)
        return -1;
    *crcDigitsOff = m.off;
    if (cfgMemPut(&m, "0000000000", CFG_MANIFEST_CRC_DIGITS) != 0)
        return -1;
    if (cfgMemPut(&m, ",\"slots\":[", 10) != 0)
        return -1;
    for (int i = 0; i < n; i++)
    {
        char b[40];
        int bl = snprintf(b, sizeof(b), "%s{\"f\":%lu,\"n\":", i ? "," : "",
                          (unsigned long)slots[i].freqKhz);
        if (cfgMemPut(&m, b, (size_t)bl) != 0)
            return -1;
        if (cfgOutJsonStr(&m.base, slots[i].name) != 0)
            return -1;
        if (cfgMemPut(&m, "}", 1) != 0)
            return -1;
    }
    if (cfgMemPut(&m, "]}", 2) != 0)
        return -1;
    return m.fail ? -1 : (long)m.off;
}

/* ===== FM 台名表文件（/cfg/radio/fmnames.json；文本导入域）=====
 * 规范：{"schemaVer":1,"rev":N,"crc":DDDDDDDDDD,"names":[{"f":N,"n":".."},...]}
 * 与 manifest/band 同款 10 位零占位回填方案；条目按 f 升序（调用方保证）。 */
typedef struct ConfigFmEntry
{
    uint32_t f;
    const char *n;
} ConfigFmEntry;

static long cfgBuildFmJson(char *buf, size_t cap, uint32_t rev,
                           const ConfigFmEntry *e, int n, size_t *crcOff)
{
    ConfigMemOut m;
    m.base.put = cfgMemPut;
    m.base.ctx = &m;
    m.buf = buf;
    m.cap = cap;
    m.off = 0;
    m.fail = 0;
    char head[64];
    int hl = snprintf(head, sizeof(head), "{\"schemaVer\":%u,\"rev\":%lu,\"crc\":",
                      CFG_SCHEMA_VER, (unsigned long)rev);
    if (hl < 0 || cfgMemPut(&m, head, (size_t)hl) != 0)
        return -1;
    *crcOff = m.off;
    if (cfgMemPut(&m, "0000000000", CFG_MANIFEST_CRC_DIGITS) != 0)
        return -1;
    if (cfgMemPut(&m, ",\"names\":[", 10) != 0)
        return -1;
    for (int i = 0; i < n; i++)
    {
        char b[32];
        if (i && cfgMemPut(&m, ",", 1) != 0)
            return -1;
        int bl = snprintf(b, sizeof(b), "{\"f\":%lu,\"n\":", (unsigned long)e[i].f);
        if (cfgMemPut(&m, b, (size_t)bl) != 0)
            return -1;
        if (cfgOutJsonStr(&m.base, e[i].n) != 0)
            return -1;
        if (cfgMemPut(&m, "}", 1) != 0)
            return -1;
    }
    if (cfgMemPut(&m, "]}", 2) != 0)
        return -1;
    return m.fail ? -1 : (long)m.off;
}
/* ===== 文件名解析（严格全串；八/九轮 P2：溢出安全、未知不静默） =====
 * 形如 e<ep>_g<gen>_cat<id>.json；前导零禁止（除"0"）。解析失败返回 false。 */
static bool cfgParseU32(const char *s, size_t n, uint32_t *out)
{
    if (n == 0 || n > 10)
        return false;
    if (n > 1 && s[0] == '0')
        return false;
    uint32_t v = 0;
    for (size_t i = 0; i < n; i++)
    {
        if (s[i] < '0' || s[i] > '9')
            return false;
        v = v * 10u + (uint32_t)(s[i] - '0'); /* n≤10 时 uint32 不溢出（≤4294967295 截断由长度限制） */
        if (v > 4294967295u)
            return false;
    }
    *out = v;
    return true;
}

static bool cfgParseU16(const char *s, size_t n, uint16_t *out)
{
    uint32_t v;
    if (!cfgParseU32(s, n, &v) || v > 65535u)
        return false;
    *out = (uint16_t)v;
    return true;
}

static bool cfgParseCatFileName(const char *name, uint16_t *ep, uint32_t *gen, uint16_t *id)
{
    size_t L = strlen(name);
    static const char pre[] = "e";
    static const char mid[] = "_g";
    static const char tail[] = "_cat";
    static const char ext[] = ".json";
    /* e<ep>_g<gen>_cat<id>.json */
    if (L < 12 || name[0] != 'e')
        return false;
    const char *g = strstr(name, mid);
    if (!g)
        return false;
    const char *c = strstr(name, tail);
    if (!c || c < g)
        return false;
    const char *x = name + L - 5;
    if (strcmp(x, ext) != 0)
        return false;
    if (!cfgParseU16(name + 1, (size_t)(g - name - 1), ep))
        return false;
    if (!cfgParseU32(g + 2, (size_t)(c - g - 2), gen))
        return false;
    if (!cfgParseU16(c + 4, (size_t)(x - c - 4), id))
        return false;
    /* 禁前导零由 cfgParseU* 保证；额外要求非零段（ep≥1） */
    return *ep >= 1;
}

/* 从任意文件名/Token 中提取 epoch（严格模式 e<ep>_；用于 mA/mB 之外的保护性扫描） */
static bool cfgFileNameEpoch(const char *name, uint16_t *ep)
{
    uint32_t gen;
    uint16_t id;
    return cfgParseCatFileName(name, ep, &gen, &id);
}

#ifdef __cplusplus
}
#endif

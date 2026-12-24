/**
 * @file ConfigTxtParse.h
 * @brief 配置文本（MINI4732-config.txt 交流格式）流式解析器——纯逻辑，native 可测
 *        （docs/设备配置门户方案.md"文本导入导出"节）
 *
 * 忠实移植 tools/gen_net_config.py 的清洗/去重规则（含探查确认的移植易错点）：
 *  - cleanLine：去 U+FEFF、全角逗号→半角、trim（ASCII 空白）；
 *  - stationname：按半角逗号分条（**全角逗号不作分隔**——条目内才归一）；正常条目
 *    ^\d{4,6}\s*=\s*名；异常修正 ^\d{3,4}\s+名（数字与名之间必须是空白非逗号）×100；
 *    频率重复保留首条；无法解析剔除；只取第一处 stationname 行；输出按频率升序；
 *  - CATEGORY 块：CATEGORY_NAME_i = "名"（引号可选，序号不校验按出现顺序配对 START/END；
 *    连续 NAME 后者覆盖前者；无有效站点的分类静默丢弃，有行但全被去重→整类归零并记报告）；
 *  - 站点行：行级全角逗号归一（作分隔，与 stationname 相反）；按第一个逗号切（name 不含
 *    逗号、URL 可含）；# 注释行跳过；两段须非空；
 *  - 去重顺序：类内 (name,url) 精确匹配保留首条 → 跨类全局累积删除与更早分类重复者
 *    （哈希表实现，32bit fnv1a，碰撞概率工程可忽略）；
 *  - status：is_hls（url 小写含 .m3u8/chunklist//playlist/index.m3u）→1 否则 3；
 *  - 设备侧附加规则（超出生成器）：ssid/pass 行解析到但忽略（计数）；单类 >128 台截断；
 *    name>48B/url>160B/非 http(s) 行跳过并报告；FM 表 >120 条截断。
 *
 * 用法：调用方按行切分文本喂 ctxFeedLine()；onCat 回调按序收到每个成活分类；
 * report 回调收到人类可读报告行（导入响应直出）。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <stdarg.h>
#include "ConfigTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CTX_FM_MAX 120            /* FM 台名表条数上限（≈8KB 文件） */
#define CTX_ALIAS_MAX 120          /* 频率别名表条数上限（独立文件，12KB 写门） */
#define CTX_SEEN_HASH_N 512       /* 跨类去重哈希桶（fnv1a 32bit） */

typedef struct CtxFmName
{
    uint32_t freqKhz;
    char name[CFG_NAME_MAX + 1];
} CtxFmName;

typedef struct CtxSummary
{
    int catsOut;    /* 成活分类数 */
    int stations;   /* 成活电台总数 */
    int fmN;        /* FM 台名条数 */
    int wifiIgnored;/* ssid/pass 行数（解析到但忽略） */
    int fmFixed;    /* stationname 异常修正（×100）条数 */
    int fmDropped;  /* stationname 无法解析剔除 */
    int fmDup;      /* stationname 频率重复弃条 */
    int fmTrunc;    /* FM 表超 120 截断条数 */
    int stBadLine;  /* 站点行字段非法（长度/协议/空段）跳过 */
    int stDupInCat; /* 类内重复 */
    int stDupCross; /* 与更早分类重复 */
    int stTrunc;    /* 单类超 128 截断 */
    int catZero;    /* 整类归零（全部行与更早分类重复） */
} CtxSummary;

typedef struct CtxParser
{
    /* 配置（调用方设置） */
    void (*onCat)(void *user, const char *name, const NetStationRec *st, int n);
    void (*report)(void *user, const char *line);
    void *user;
    NetStationRec *st; /* 当前类累积缓冲 [CFG_STN_MAX]，调用方提供 */
    CtxFmName *fm;     /* FM 台名输出 [CTX_FM_MAX]，调用方提供 */
    CtxSummary sum;

    /* 内部状态 */
    int hasFmLine;
    int inBlock, hasName, rawStn, stN, truncRep;
    char curName[CFG_NAME_MAX + 1];
    uint32_t seen[CTX_SEEN_HASH_N];    /* 全局（跨类）已见 */
    int seenN;
    uint32_t curSeen[CTX_SEEN_HASH_N]; /* 本类原始行已见（类内去重按原始行计——先类内后跨类） */
    int curSeenN;
} CtxParser;

/* ---- 工具 ---- */
static void ctxReport(CtxParser *p, const char *fmt, ...)
{
    if (!p->report)
        return;
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    p->report(p->user, buf);
}

/* 去首尾空白（返回切入点），就地压缩连续空白不需要 */
static char *ctxTrim(char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
        s++;
    size_t L = strlen(s);
    while (L && (s[L - 1] == ' ' || s[L - 1] == '\t' || s[L - 1] == '\r' || s[L - 1] == '\n'))
        s[--L] = 0;
    return s;
}

/* 清洗：跳过 U+FEFF 字节序列；全角逗号（EF BC 8C）→ 半角；结果 trim。cap 含 NUL。 */
static void ctxCleanLine(char *dst, size_t cap, const char *src)
{
    size_t o = 0;
    for (size_t i = 0; src[i] && o + 1 < cap;)
    {
        unsigned char c = (unsigned char)src[i];
        if (c == 0xEF && (unsigned char)src[i + 1] == 0xBB && (unsigned char)src[i + 2] == 0xBF)
        {
            i += 3; /* U+FEFF */
            continue;
        }
        if (c == 0xEF && (unsigned char)src[i + 1] == 0xBC && (unsigned char)src[i + 2] == 0x8C)
        {
            dst[o++] = ',';
            i += 3; /* 全角逗号 → 半角 */
            continue;
        }
        dst[o++] = src[i++];
    }
    dst[o] = 0;
    /* trim：直接 memmove 前移 */
    char *t = ctxTrim(dst);
    if (t != dst)
        memmove(dst, t, strlen(t) + 1);
}

/* UTF-8 整字符截断（cap 含 NUL；页面 clipUtf8 同语义，两端逐字节一致——附录 N N-1）：
 * 字节 snprintf 截断会劈开多字节字符，残名被装载层 cfgValidName 判非法 → 槽回退/整目录
 * 重 seed。遇残缺序列按单字节落（防御性，不无限循环）。 */
static void ctxClipUtf8(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src), keep = 0, i = 0;
    if (cap == 0)
        return;
    while (i < n)
    {
        unsigned char c = (unsigned char)src[i];
        size_t w = (c < 0x80) ? 1 : (c < 0xE0) ? 2 : (c < 0xF0) ? 3 : 4;
        if (i + w > n)
            w = 1; /* 残缺序列尾：按单字节收尾 */
        if (keep + w > cap - 1)
            break;
        keep += w;
        i += w;
    }
    memcpy(dst, src, keep);
    dst[keep] = 0;
}

/* fnv1a-32 */
static uint32_t ctxHash(const char *name, const char *url)
{
    uint32_t h = 2166136261u;
    for (const char *s = name; *s; s++)
    {
        h ^= (uint8_t)*s;
        h *= 16777619u;
    }
    h ^= 0;
    h *= 16777619u;
    for (const char *s = url; *s; s++)
    {
        h ^= (uint8_t)*s;
        h *= 16777619u;
    }
    return h ? h : 1;
}

static bool ctxSeenHas(CtxParser *p, uint32_t h)
{
    for (int i = 0; i < p->seenN; i++)
        if (p->seen[i] == h)
            return true;
    return false; /* 线性查（≤几百），够用且无桶冲突语义 */
}

static void ctxSeenAdd(CtxParser *p, uint32_t h)
{
    if (p->seenN < CTX_SEEN_HASH_N)
        p->seen[p->seenN++] = h;
}

static bool ctxSeenHasCur(CtxParser *p, uint32_t h)
{
    for (int i = 0; i < p->curSeenN; i++)
        if (p->curSeen[i] == h)
            return true;
    return false;
}
static void ctxSeenAddCur(CtxParser *p, uint32_t h)
{
    if (p->curSeenN < CTX_SEEN_HASH_N)
        p->curSeen[p->curSeenN++] = h;
}

/* is_hls：url 小写含 .m3u8 / chunklist / /playlist / index.m3u */
static bool ctxIsHls(const char *url)
{
    char lo[CFG_URL_MAX + 1];
    snprintf(lo, sizeof(lo), "%s", url);
    for (char *q = lo; *q; q++)
        *q = (char)tolower((unsigned char)*q);
    return strstr(lo, ".m3u8") || strstr(lo, "chunklist") ||
           strstr(lo, "/playlist") || strstr(lo, "index.m3u");
}

/* FM 表插入（保留首条；容量截断；维持升序——插入排序） */
static void ctxFmInsert(CtxParser *p, uint32_t freq, const char *name)
{
    if (p->sum.fmN >= CTX_FM_MAX)
    {
        p->sum.fmTrunc++;
        if (p->sum.fmTrunc == 1)
            ctxReport(p, "[stationname] 超过 %d 条，后续截断", CTX_FM_MAX);
        return;
    }
    for (int i = 0; i < p->sum.fmN; i++)
    {
        if (p->fm[i].freqKhz == freq)
        {
            p->sum.fmDup++;
            ctxReport(p, "[stationname] 频率重复保留首条：%lu 已='%s'",
                      (unsigned long)freq, p->fm[i].name);
            return;
        }
    }
    int i = p->sum.fmN;
    while (i > 0 && p->fm[i - 1].freqKhz > freq)
    {
        p->fm[i] = p->fm[i - 1];
        i--;
    }
    p->fm[i].freqKhz = freq;
    ctxClipUtf8(p->fm[i].name, sizeof(p->fm[i].name), name);
    p->sum.fmN++;
}

/* stationname 值解析（值已取出；条目按半角逗号分） */
static void ctxParseStationname(CtxParser *p, const char *value)
{
    char entries[4096]; /* 单行值上限（实测样例 ~3KB） */
    snprintf(entries, sizeof(entries), "%s", value);
    char *save = NULL;
    for (char *ent = strtok_r(entries, ",", &save); ent; ent = strtok_r(NULL, ",", &save))
    {
        char clean[CFG_NAME_MAX + 16];
        ctxCleanLine(clean, sizeof(clean), ent); /* 条目内归一（全角逗号不拆分——忠实移植） */
        if (!clean[0])
            continue;
        /* 正常：^\d{4,6}\s*=\s*名 */
        char *d = clean;
        int nd = 0;
        while (isdigit((unsigned char)d[nd]))
            nd++;
        if (nd >= 4 && nd <= 6)
        {
            char *q = d + nd;
            while (*q == ' ' || *q == '\t')
                q++;
            if (*q == '=')
            {
                q++;
                while (*q == ' ' || *q == '\t')
                    q++;
                if (*q)
                {
                    uint32_t f = (uint32_t)strtoul(d, NULL, 10);
                    ctxFmInsert(p, f, q);
                    continue;
                }
            }
        }
        /* 异常修正：^\d{3,4}\s+名（空白分隔，非逗号）→ ×100 */
        if (nd >= 3 && nd <= 4)
        {
            char *q = d + nd;
            if (*q == ' ' || *q == '\t')
            {
                while (*q == ' ' || *q == '\t')
                    q++;
                if (*q)
                {
                    uint32_t f = (uint32_t)strtoul(d, NULL, 10) * 100u;
                    p->sum.fmFixed++;
                    ctxReport(p, "[stationname] 异常行修正：'%s' → %lu='%s'", clean, (unsigned long)f, q);
                    ctxFmInsert(p, f, q);
                    continue;
                }
            }
        }
        p->sum.fmDropped++;
        ctxReport(p, "[stationname] 无法解析，剔除：'%s'", clean);
    }
}

/* 块内站点行 */
static void ctxStationLine(CtxParser *p, const char *rawLine)
{
    char line[CFG_NAME_MAX + CFG_URL_MAX + 8];
    ctxCleanLine(line, sizeof(line), rawLine); /* 行级归一（全角逗号→分隔符） */
    if (!line[0] || line[0] == '#')
        return;
    char *comma = strchr(line, ',');
    if (!comma)
        return;
    *comma = 0;
    char *name = ctxTrim(line);
    char *url = ctxTrim(comma + 1);
    p->rawStn++;
    if (!name[0] || !url[0])
    {
        p->sum.stBadLine++;
        return;
    }
    if (strlen(name) > CFG_NAME_MAX || strlen(url) > CFG_URL_MAX ||
        (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0))
    {
        p->sum.stBadLine++;
        if (p->sum.stBadLine <= 8)
            ctxReport(p, "[站点] 字段非法跳过：'%s'", name);
        return;
    }
    /* 类内去重：按本类原始行哈希（含已被跨类丢弃的行——Python 先类内后跨类，同账） */
    uint32_t h = ctxHash(name, url);
    if (ctxSeenHasCur(p, h))
    {
        p->sum.stDupInCat++;
        return;
    }
    ctxSeenAddCur(p, h);
    /* 跨类去重 */
    if (ctxSeenHas(p, h))
    {
        p->sum.stDupCross++;
        return;
    }
    if (p->stN >= CFG_STN_MAX)
    {
        p->sum.stTrunc++;
        if (!p->truncRep)
        {
            p->truncRep = 1;
            ctxReport(p, "[%s] 超过 %d 台，后续截断", p->curName[0] ? p->curName : "?", CFG_STN_MAX);
        }
        return;
    }
    NetStationRec *r = &p->st[p->stN++];
    memset(r, 0, sizeof(*r));
    r->id = 0; /* id 由 ConfigStore 重排分配 */
    snprintf(r->name, sizeof(r->name), "%s", name);
    snprintf(r->url, sizeof(r->url), "%s", url);
    r->status = ctxIsHls(url) ? 1 : 3;
    ctxSeenAdd(p, h);
}

/* 喂入一行（不含换行符）。前缀判定用头部小拷贝；stationname 长 value 走原始行指针
 * （实测踩坑：整行塞 64B 缓冲会把 3KB 的台名行截断）。 */
static void ctxFeedLine(CtxParser *p, const char *line)
{
    /* 头部 63B 拷贝做前缀判定（ssid/pass/CATEGORY 前缀足够） */
    char head[64];
    snprintf(head, sizeof(head), "%s", line);
    char *t = ctxTrim(head);

    /* ssid/pass 行：解析到但忽略（计数；防密码明文扩散） */
    if (strncmp(t, "ssid", 4) == 0 || strncmp(t, "pass", 4) == 0)
    {
        char c5 = t[4];
        if (c5 == 0 || c5 == ' ' || c5 == '=' || isdigit((unsigned char)c5))
        {
            p->sum.wifiIgnored++;
            return;
        }
    }

    /* stationname 行（只取第一处）：直接在原始行上定位 value（不经小缓冲） */
    if (!p->hasFmLine && strncmp(t, "stationname", 11) == 0)
    {
        const char *q = line;
        while (*q == ' ' || *q == '\t')
            q++;
        if (strncmp(q, "stationname", 11) == 0)
        {
            q += 11;
            while (*q == ' ' || *q == '\t')
                q++;
            if (*q == '=')
            {
                q++;
                while (*q == ' ' || *q == '\t')
                    q++;
                if (*q)
                {
                    p->hasFmLine = 1;
                    ctxParseStationname(p, q);
                    return;
                }
            }
        }
    }

    /* CATEGORY_NAME 行（value 有界，拷贝安全）。
     * 值取自原始行 line 而非 t——head[64] 截断会把 >40B 分类名劈烂（值残缺+引号丢失，
     * stationname 同款教训；附录 N N-1 配套修复）。t 仅做前缀/结构判定。 */
    if (strncmp(t, "CATEGORY_NAME_", 14) == 0)
    {
        const char *q = line;
        while (*q == ' ' || *q == '\t')
            q++;
        if (strncmp(q, "CATEGORY_NAME_", 14) != 0)
            return;
        q += 14;
        while (isdigit((unsigned char)*q))
            q++;
        while (*q == ' ' || *q == '\t')
            q++;
        if (*q != '=')
            return;
        q++;
        char val[CFG_NAME_MAX + 8];
        snprintf(val, sizeof(val), "%s", q);
        char *v = ctxTrim(val);
        size_t L = strlen(v);
        if (L >= 2 && v[0] == '"' && v[L - 1] == '"')
        {
            v[L - 1] = 0;
            v++;
        }
        v = ctxTrim(v);
        if (p->inBlock)
            return; /* 块内出现 NAME 行：忽略（Python 状态机不处理） */
        ctxClipUtf8(p->curName, sizeof(p->curName), v);
        p->hasName = v[0] != 0;
        return;
    }

    /* START / END */
    if (strncmp(t, "CATEGORY_CONTENT_", 17) == 0)
    {
        const char *q = t + 17;
        while (isdigit((unsigned char)*q))
            q++;
        if (strncmp(q, "_START", 6) == 0)
        {
            q += 6;
            while (*q == ' ' || *q == '\t' || *q == '\r')
                q++;
            if (*q == 0)
            {
                if (!p->inBlock)
                {
                    p->inBlock = 1;
                    p->stN = 0;
                    p->rawStn = 0;
                    p->truncRep = 0;
                    p->curSeenN = 0; /* 类内去重按原始行，逐类重置 */
                }
                return;
            }
        }
        if (strncmp(q, "_END", 4) == 0)
        {
            q += 4;
            while (*q == ' ' || *q == '\t' || *q == '\r')
                q++;
            if (*q == 0 && p->inBlock)
            {
                p->inBlock = 0;
                if (p->hasName)
                {
                    if (p->stN > 0)
                    {
                        p->sum.catsOut++;
                        p->sum.stations += p->stN;
                        if (p->onCat)
                            p->onCat(p->user, p->curName, p->st, p->stN);
                    }
                    else if (p->rawStn > 0)
                    {
                        p->sum.catZero++;
                        ctxReport(p, "[%s] 全部行与更早分类重复 → 整类不生成（原 %d 行）",
                                  p->curName, p->rawStn);
                    }
                    /* rawStn==0：空块静默丢弃（Python 同） */
                }
                p->hasName = 0;
                p->curName[0] = 0;
                return;
            }
        }
        return;
    }

    if (p->inBlock)
        ctxStationLine(p, line);
}

static void ctxParserInit(CtxParser *p,
                          void (*onCat)(void *, const char *, const NetStationRec *, int),
                          void (*report)(void *, const char *),
                          void *user,
                          NetStationRec *stBuf, CtxFmName *fmBuf)
{
    memset(p, 0, sizeof(*p));
    p->onCat = onCat;
    p->report = report;
    p->user = user;
    p->st = stBuf;
    p->fm = fmBuf;
}

#ifdef __cplusplus
}
#endif

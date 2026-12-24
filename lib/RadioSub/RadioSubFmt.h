/**
 * @file RadioSubFmt.h
 * @brief 电台订阅「简易 TXT」格式探测与转换（纯逻辑，native 可测）
 *
 * 简易格式（用户 radio.txt）：
 *   #分类名
 *   台名,http://url[,0]
 *
 * 设备导入侧（ConfigStore）只认 CATEGORY_NAME_i / CATEGORY_CONTENT_i_START/END。
 * 本文件把简易格式**旁路转换**成 ConfigStore 文本（不改共享解析器，理由见方案 §2.1）：
 *  - 全局 (name,url) 去重（预去重，规避 CtxParser 512 槽溢出）；
 *  - 单类 >128 台或 >30KB 自动拆片「原名(1)…」，最多 8 类（CFG_CAT_MAX）；
 *  - 名称 ≤48B、URL ≤160B 且必须 http(s)://；三段式 `名,URL,0` 剥离尾部数字字段；
 *  - 探测=三条件合取（无 CATEGORY_NAME_/CATEGORY_CONTENT_ + 有 # 行 + 有 ,http 行），
 *    先剥 UTF-8 BOM，避免误判带 # 注释的 ConfigStore 文本。
 */
#pragma once

#include <ctype.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RSF_CAT_MAX 8
#define RSF_STN_PER_CAT 128
#define RSF_CAT_BYTES 30000 /* 单类 JSON/文本体积预算（CFG_CAT_BYTES_MAX=32KB 留余量） */
#define RSF_NAME_MAX 48
#define RSF_URL_MAX 160
#define RSF_OUT_MAX (256 * 1024)
#define RSF_HASH_N 4096

typedef struct
{
    int cats;
    int stns;
    int dropped; /* 因 8 类/总量截断或非法行丢弃 */
} RsfStat;

static inline bool rsfIsSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/* 全角逗号→半角（与 ConfigTxtParse 清洗语义一致） */
static inline void rsfNormLine(char *s)
{
    for (; *s; s++)
    {
        unsigned char c = (unsigned char)*s;
        if (c == 0xEF && (unsigned char)s[1] == 0xBC && (unsigned char)s[2] == 0x8C)
        {
            *s = ',';
            memmove(s + 1, s + 3, strlen(s + 3) + 1);
        }
    }
}

static inline size_t rsfTrim(const char *s, size_t n, const char **out)
{
    size_t a = 0, b = n;
    while (a < b && rsfIsSpace(s[a])) a++;
    while (b > a && rsfIsSpace(s[b - 1])) b--;
    *out = s + a;
    return b - a;
}

static inline const char *rsfFind(const char *h, size_t hn, const char *needle, size_t nn)
{
    if (!h || !needle || nn == 0 || nn > hn) return NULL;
    for (size_t i = 0; i + nn <= hn; i++)
        if (memcmp(h + i, needle, nn) == 0) return h + i;
    return NULL;
}

/* 三条件合取探测（BOM 已剥） */
static inline bool rsfIsSimpleTxt(const char *t, size_t n)
{
    if (!t || n == 0) return false;
    if (n >= 3 && (unsigned char)t[0] == 0xEF && (unsigned char)t[1] == 0xBB && (unsigned char)t[2] == 0xBF)
    {
        t += 3;
        n -= 3;
    }
    if (rsfFind(t, n, "CATEGORY_NAME_", 14) || rsfFind(t, n, "CATEGORY_CONTENT_", 17))
        return false;
    bool hasCat = false, hasHttp = false;
    size_t i = 0;
    while (i < n)
    {
        size_t j = i;
        while (j < n && t[j] != '\n') j++;
        const char *l;
        size_t ln = rsfTrim(t + i, j - i, &l);
        if (ln && l[0] == '#') hasCat = true;
        if (rsfFind(l, ln, ",http", 5)) hasHttp = true;
        i = j + 1;
    }
    return hasCat && hasHttp;
}

static inline uint32_t rsfHash(const char *name, const char *url)
{
    uint32_t h = 2166136261u;
    for (; *name; name++) { h ^= (unsigned char)*name; h *= 16777619u; }
    h ^= '|';
    h *= 16777619u;
    for (; *url; url++) { h ^= (unsigned char)*url; h *= 16777619u; }
    return h ? h : 1u;
}

/* UTF-8 安全截断到 cap-1 字节 */
static inline void rsfClip(char *s, size_t cap)
{
    size_t n = strlen(s);
    if (n < cap) return;
    n = cap - 1;
    while (n && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    s[n] = 0;
}

static inline void rsfAppend(char *out, size_t cap, size_t *pos, const char *s, size_t n)
{
    if (*pos + n >= cap) return;
    memcpy(out + *pos, s, n);
    *pos += n;
    out[*pos] = 0;
}

/* 简易格式 → ConfigStore 文本。
 * 返回 false：无有效站点/输出溢出。stat 输出类数/台数/丢弃数。 */
static inline bool rsfSimpleToCfg(const char *t, size_t n, char *out, size_t cap, RsfStat *stat)
{
    if (stat) { stat->cats = 0; stat->stns = 0; stat->dropped = 0; }
    if (!t || !out || cap < 64) return false;
    if (n >= 3 && (unsigned char)t[0] == 0xEF && (unsigned char)t[1] == 0xBB && (unsigned char)t[2] == 0xBF)
    {
        t += 3;
        n -= 3;
    }
    uint32_t *seen = (uint32_t *)calloc(RSF_HASH_N, sizeof(uint32_t));
    size_t pos = 0;
    out[0] = 0;
    char base[RSF_NAME_MAX + 1] = {0}; /* 当前分类基名 */
    char curName[RSF_NAME_MAX + 1] = {0};
    int catIdx = -1;   /* 已开出的分类序号（全局，≤8） */
    int part = 0;      /* 当前基名的第几片 */
    int inCat = 0;     /* 当前片是否有站点 */
    int stnInPart = 0;
    int bytesInPart = 0;
    int cats = 0, stns = 0, dropped = 0;
    size_t i = 0;

    while (i < n)
    {
        size_t j = i;
        while (j < n && t[j] != '\n') j++;
        const char *lp;
        size_t ln = rsfTrim(t + i, j - i, &lp);
        i = j + 1;
        if (ln == 0) continue;

        char line[512];
        if (ln >= sizeof(line)) ln = sizeof(line) - 1;
        memcpy(line, lp, ln);
        line[ln] = 0;
        rsfNormLine(line);
        ln = strlen(line);

        if (line[0] == '#')
        {
            /* 关当前片 */
            if (inCat && catIdx >= 0)
            {
                char tail[32];
                int tn = snprintf(tail, sizeof(tail), "CATEGORY_CONTENT_%d_END\n", catIdx);
                rsfAppend(out, cap, &pos, tail, (size_t)tn);
                cats++;
            }
            inCat = 0;
            const char *nm;
            size_t nn = rsfTrim(line + 1, ln - 1, &nm);
            if (nn > RSF_NAME_MAX) nn = RSF_NAME_MAX;
            memcpy(base, nm, nn);
            base[nn] = 0;
            rsfClip(base, sizeof(base));
            part = 0;
            continue;
        }

        /* 站点行：第一个逗号切 name/url */
        char *comma = strchr(line, ',');
        if (!comma) { dropped++; continue; }
        *comma = 0;
        char *nmp = line;
        char *urp = comma + 1;
        /* 剥尾部 ",<数字>" 字段（如 ,0）：取最后一个逗号，尾部纯数字且 ≤4 位 */
        char *lastComma = strrchr(urp, ',');
        if (lastComma)
        {
            const char *tail = lastComma + 1;
            bool digits = *tail != 0;
            for (const char *q = tail; *q; q++) if (!isdigit((unsigned char)*q)) { digits = false; break; }
            if (digits && strlen(tail) <= 4) *lastComma = 0;
        }
        const char *tmp;
        size_t nn = rsfTrim(nmp, strlen(nmp), &tmp);
        char name[RSF_NAME_MAX * 4 + 1];
        if (nn >= sizeof(name)) nn = sizeof(name) - 1;
        memcpy(name, tmp, nn);
        name[nn] = 0;
        rsfClip(name, RSF_NAME_MAX + 1);
        size_t un = rsfTrim(urp, strlen(urp), &tmp);
        char url[RSF_URL_MAX + 1];
        if (un > RSF_URL_MAX) un = RSF_URL_MAX;
        memcpy(url, tmp, un);
        url[un] = 0;
        rsfClip(url, sizeof(url));

        /* 校验 */
        bool ok = name[0] && (strncmp(url, "http://", 7) == 0 || strncmp(url, "https://", 8) == 0) && strlen(url) <= RSF_URL_MAX;
        if (ok && seen)
        {
            uint32_t h = rsfHash(name, url) % RSF_HASH_N;
            for (uint32_t k = 0; k < 64; k++)
            {
                uint32_t idx = (h + k * 31u) % RSF_HASH_N;
                if (seen[idx] == 0) { seen[idx] = rsfHash(name, url); break; }
                if (seen[idx] == rsfHash(name, url)) { ok = false; break; }
            }
        }
        if (!ok) { dropped++; continue; }

        /* 分片判断：需要新片时关闭旧片并开新类 */
        bool needNew = (!inCat) || (stnInPart >= RSF_STN_PER_CAT) || (bytesInPart + (int)(strlen(name) + strlen(url) + 2) > RSF_CAT_BYTES);
        if (needNew)
        {
            if (inCat && catIdx >= 0)
            {
                char tail[32];
                int tn = snprintf(tail, sizeof(tail), "CATEGORY_CONTENT_%d_END\n", catIdx);
                rsfAppend(out, cap, &pos, tail, (size_t)tn);
                cats++;
                inCat = 0;
            }
            if (cats >= RSF_CAT_MAX) { dropped++; continue; } /* 8 类顶满 */
            part++;
            /* 片名：基名(n)，超长时先裁基名 */
            char nm2[RSF_NAME_MAX + 1];
            if (part <= 1)
                snprintf(nm2, sizeof(nm2), "%s", base[0] ? base : "未分类");
            else
            {
                char suf[8];
                snprintf(suf, sizeof(suf), "(%d)", part);
                size_t keep = RSF_NAME_MAX - strlen(suf);
                snprintf(nm2, sizeof(nm2), "%.*s%s", (int)keep, base[0] ? base : "未分类", suf);
            }
            rsfClip(nm2, sizeof(nm2));
            catIdx = cats;
            char head[128];
            int hn = snprintf(head, sizeof(head), "CATEGORY_NAME_%d = \"%s\"\nCATEGORY_CONTENT_%d_START\n", catIdx, nm2, catIdx);
            rsfAppend(out, cap, &pos, head, (size_t)hn);
            inCat = 1;
            stnInPart = 0;
            bytesInPart = 0;
        }
        char rec[RSF_NAME_MAX + RSF_URL_MAX + 8];
        int rn = snprintf(rec, sizeof(rec), "%s,%s\n", name, url);
        if (pos + (size_t)rn >= cap) { free(seen); return false; }
        rsfAppend(out, cap, &pos, rec, (size_t)rn);
        stnInPart++;
        bytesInPart += rn;
        stns++;
    }
    if (inCat && catIdx >= 0)
    {
        char tail[32];
        int tn = snprintf(tail, sizeof(tail), "CATEGORY_CONTENT_%d_END\n", catIdx);
        rsfAppend(out, cap, &pos, tail, (size_t)tn);
        cats++;
    }
    if (seen) free(seen);
    if (stat) { stat->cats = cats; stat->stns = stns; stat->dropped = dropped; }
    return stns > 0;
}

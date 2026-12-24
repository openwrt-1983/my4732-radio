/**
 * @file ConfigScan.h
 * @brief 配置存储流式站点提取器（纯逻辑；docs/设备配置门户方案.md §4）
 *
 * 只解析本设备 ConfigValidate.h 产出的受控格式（对象键序固定 id/name/url/status），
 * 喂入式解析（每次 ≤512B 块读），峰值 RAM <2KB——**绝不整文件进 JsonDocument**
 * （五轮 P1-2）。防御性设计：截断/畸形/超长/未知键一律报错，不猜测。
 *
 * 模式：
 *   CFG_SCAN_PAGE  —— 提取 [startIdx, startIdx+cap) 区间全部台（名称缓存重建/分页 API）
 *   CFG_SCAN_ONE_ID / CFG_SCAN_ONE_IDX —— 提取单台完整记录（播放 URL 现读）
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include "ConfigTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

enum ConfigScanMode
{
    CFG_SCAN_PAGE = 0,
    CFG_SCAN_ONE_ID = 1,
    CFG_SCAN_ONE_IDX = 2
};

typedef struct ConfigScanResult
{
    int found;     /* ONE：0/1 */
    int totalSeen; /* 遍历台总数 */
    bool err;
} ConfigScanResult;

/* 状态机状态 */
enum
{
    CS_SEEK = 0,   /* 找 "st":[ 的 '[' */
    CS_ARR,        /* 数组层：等 '{' 或 ']' */
    CS_KEY_Q,      /* 等键的"开引号"（九轮实现修正：开/闭引号显式分态） */
    CS_KEY,        /* 读键字符串（引号内） */
    CS_COLON,      /* 等 ':' */
    CS_NUM,        /* 数值值累积 */
    CS_STR,        /* 字符串值累积 */
    CS_STR_ESC,    /* 字符串转义下一字节 */
    CS_STR_U,      /* \uXXXX 4 位 hex */
    CS_AFTER,      /* 值后：等 ',' 或 '}' */
    CS_DONE        /* 数组已闭合：忽略尾随字节（防根对象 } 双重 emit） */
};

typedef struct ConfigScan
{
    uint8_t mode;
    int startIdx, cap;
    uint16_t targetId;
    int targetIdx;
    NetStationRec *out; /* PAGE：数组；ONE：单条 */
    int *outN;
    ConfigScanResult res;

    /* 内部状态 */
    uint8_t st;
    int objIdx;
    int field;            /* 0=id 1=name 2=url 3=status */
    bool isKey;           /* CS_STR：正在读键（否则为字符串值） */
    char num[16];
    int numN;
    char str[CFG_URL_MAX + 8];
    int strN;
    uint8_t uN;
    char uHex[4];
    NetStationRec cur;
} ConfigScan;

static void cfgScanInit(ConfigScan *sc, uint8_t mode, int startIdx, int cap,
                        uint16_t targetId, int targetIdx,
                        NetStationRec *out, int *outN)
{
    memset(sc, 0, sizeof(*sc));
    sc->mode = mode;
    sc->startIdx = startIdx;
    sc->cap = cap;
    sc->targetId = targetId;
    sc->targetIdx = targetIdx;
    sc->out = out;
    sc->outN = outN;
    if (outN)
        *outN = 0;
}

static void cfgScanEmit(ConfigScan *sc)
{
    sc->res.totalSeen++;
    if (sc->mode == CFG_SCAN_PAGE)
    {
        if (sc->objIdx >= sc->startIdx && sc->out && *sc->outN < sc->cap)
        {
            sc->out[*sc->outN] = sc->cur;
            (*sc->outN)++;
        }
    }
    else
    {
        bool hit = (sc->mode == CFG_SCAN_ONE_ID) ? (sc->cur.id == sc->targetId)
                                                 : (sc->objIdx == sc->targetIdx);
        if (hit && sc->out)
        {
            *sc->out = sc->cur;
            sc->res.found = 1;
        }
    }
}

static void cfgScanStrPush(ConfigScan *sc, char c)
{
    int cap = (sc->field == 2) ? (int)sizeof(sc->str) : (int)sizeof(sc->cur.name);
    (void)cap;
    if (sc->strN < (int)sizeof(sc->str) - 1)
        sc->str[sc->strN++] = c;
    else
    {
        sc->res.err = true; /* 超长=格式不受控 */
    }
}

static void cfgScanKeyDone(ConfigScan *sc)
{
    sc->str[sc->strN] = 0;
    if (strcmp(sc->str, "id") == 0)
        sc->field = 0;
    else if (strcmp(sc->str, "name") == 0)
        sc->field = 1;
    else if (strcmp(sc->str, "url") == 0)
        sc->field = 2;
    else if (strcmp(sc->str, "status") == 0)
        sc->field = 3;
    else
        sc->res.err = true; /* 未知键：受控格式不允许 */
    sc->strN = 0;
}

static void cfgScanValDone(ConfigScan *sc)
{
    sc->str[sc->strN] = 0;
    if (sc->field == 0)
        sc->cur.id = (uint16_t)strtoul(sc->str, NULL, 10);
    else if (sc->field == 1)
        snprintf(sc->cur.name, sizeof(sc->cur.name), "%s", sc->str);
    else if (sc->field == 2)
        snprintf(sc->cur.url, sizeof(sc->cur.url), "%s", sc->str);
    else
        sc->cur.status = (uint8_t)strtoul(sc->str, NULL, 10);
    sc->strN = 0;
}

/* 喂入解析。返回 1=ONE 目标已提取（可提前结束）；0=继续；-1=格式错 */
static int cfgScanFeed(ConfigScan *sc, const char *b, size_t n)
{
    if (sc->res.err)
        return -1;
    for (size_t i = 0; i < n; i++)
    {
        char c = b[i];
        switch (sc->st)
        {
        case CS_SEEK:
            if (c == '[')
            {
                sc->st = CS_ARR;
                sc->objIdx = -1;
            }
            break;

        case CS_ARR:
            if (c == '{')
            {
                sc->st = CS_KEY_Q;
                sc->objIdx++;
                sc->field = -1;
                sc->strN = 0;
                memset(&sc->cur, 0, sizeof(sc->cur));
            }
            else if (c == ']')
            {
                sc->st = CS_DONE; /* 数组尾：忽略 ]} 尾随字节 */
            }
            else if (c != ',')
            {
                sc->res.err = true;
            }
            break;

        case CS_KEY_Q:
            if (c == '"')
                sc->st = CS_KEY; /* 开引号已消费，进入键内容 */
            else
                sc->res.err = true;
            break;

        case CS_KEY:
            if (c == '"')
            {
                sc->st = CS_COLON;
                cfgScanKeyDone(sc);
            }
            else
            {
                cfgScanStrPush(sc, c);
            }
            break;

        case CS_COLON:
            if (c == ':')
                sc->st = CS_NUM; /* 数值先按数值收；遇引号转字符串（见下） */
            else
                sc->res.err = true;
            sc->strN = 0;
            break;

        case CS_NUM:
            if (c == '"')
            { /* 实为字符串值（name/url） */
                if (sc->strN != 0)
                    sc->res.err = true;
                sc->st = CS_STR;
                sc->strN = 0;
            }
            else if (c == ',' || c == '}')
            {
                if (sc->strN == 0)
                    sc->res.err = true;
                else
                    cfgScanValDone(sc);
                if (c == '}')
                {
                    cfgScanEmit(sc);
                    if (sc->mode != CFG_SCAN_PAGE && sc->res.found)
                        return 1;
                    sc->st = CS_ARR;
                }
                else
                {
                    sc->st = CS_KEY_Q; /* 下一键的开引号需显式消费（实测踩坑） */
                    sc->strN = 0;
                }
            }
            else
            {
                cfgScanStrPush(sc, c);
            }
            break;

        case CS_STR:
            if (c == '"')
            {
                cfgScanValDone(sc);
                sc->st = CS_AFTER;
            }
            else if (c == '\\')
            {
                sc->st = CS_STR_ESC;
            }
            else
            {
                cfgScanStrPush(sc, c);
            }
            break;

        case CS_STR_ESC:
            if (c == 'u')
            {
                sc->st = CS_STR_U;
                sc->uN = 0;
            }
            else
            {
                cfgScanStrPush(sc, c);
                sc->st = CS_STR;
            }
            break;

        case CS_STR_U:
            sc->uHex[sc->uN++] = c;
            if (sc->uN == 4)
            {
                unsigned v = (unsigned)strtoul(sc->uHex, NULL, 16);
                /* 本写入器仅对控制字符用 \u；宽字符（>0x7F）不该出现，出现即格式错 */
                if (v > 0x7F)
                    sc->res.err = true;
                else
                    cfgScanStrPush(sc, (char)v);
                sc->uN = 0;
                sc->st = CS_STR;
            }
            break;

        case CS_AFTER:
            if (c == ',')
                sc->st = CS_KEY_Q;
            else if (c == '}')
            {
                cfgScanEmit(sc);
                if (sc->mode != CFG_SCAN_PAGE && sc->res.found)
                    return 1;
                sc->st = CS_ARR;
            }
            else
                sc->res.err = true;
            break;

        case CS_DONE:
            break; /* 数组已闭合：忽略尾随（根对象 } 等） */

        default:
            sc->res.err = true;
            break;
        }
        if (sc->res.err)
            return -1;
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

/**
 * @file ConfigTypes.h
 * @brief 设备配置存储——共享类型与限额（docs/设备配置门户方案.md §3；纯逻辑无 Arduino 依赖）
 *
 * 上限均为**复审定稿硬限**：分类 ≤8、单类 ≤128 台且单文件序列化 ≤32KB、
 * 台名 ≤48B UTF-8、URL ≤160B 且仅 http/https、预置名 ≤48B、频率按波段表界内；
 * 超限一律拒绝（绝不静默截断）。版本键=(epoch u16, gen u32) 全键贯穿（六轮 P0-1）。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CFG_SCHEMA_VER 1
#define CFG_CAT_MAX 8          /* 分类上限 */
#define CFG_STN_MAX 128        /* 单类站点上限 */
#define CFG_CAT_BYTES_MAX 32768 /* 单类文件序列化字节上限（复审 P0：双限） */
#define CFG_NAME_MAX 48        /* 台名/分类名/预置名 UTF-8 字节上限 */
#define CFG_URL_MAX 160
#define CFG_SLOTS 60           /* 每波段预置槽数（批2 20→60 用户定案；int8 焦点/slot 上限内） */
#define CFG_BAND_MAX 19        /* 存预置的波段数（BAND_ALL=19 不存） */
/* band 文件域上限（批2 扩门：60 槽最坏体≈6.96KB=头 58+60×115B（48B 反斜杠名 JSON 转义翻倍）。
 * 附录 K 余量纪律沿用：写门=CAP-8 消除「恰写入读不回」；读侧 raw=CAP/实读 CAP-1。
 * CFG_SCHEMA_VER 保持 1 硬约束（互审 C-P1-1：bump=旧 band 文件拒读=升级清台）——
 * 兼容性靠「数组短于 CFG_SLOTS 零填充」+ NVS 旧 blob 前缀保留。 */
#define CFG_BAND_JSON_CAP 8192
/* 频率别名表（/radio/freqalias.json）：120 条 × 48B 名，紧凑 JSON 最坏体≈8.2KB；
 * 写缓冲独立扩到 12KB（不能复用 8KB 的 band 门）。 */
#define CFG_ALIAS_MAX 120
#define CFG_ALIAS_JSON_CAP 12288
#if defined(__cplusplus) && __cplusplus >= 201103L
static_assert(CFG_SLOTS <= 255, "CFG_SLOTS 超 uint8 槽号上限（互审 C-P2-2）");
#endif
#define CFG_EPOCH_MAX 65534    /* epoch 上限（u16，禁回绕；耗尽 422 终态） */
#define CFG_EPOCH_SAFE_BASE 128 /* 无任何可信元数据时的安全基（与常见残留 0..127 隔离） */

/* API 结果：code 直接映射 HTTP（0=成功） */
enum ConfigCode
{
    CFG_OK = 0,
    CFG_E_PARAM = 400,
    CFG_E_NOTFOUND = 404,
    CFG_E_CONFLICT = 409,   /* gen/rev 冲突或写忙 */
    CFG_E_TOOLARGE = 413,
    CFG_E_INVALID = 422,    /* 值校验失败（err 带最近合法值提示） */
    CFG_E_RATE = 429,
    CFG_E_READONLY = 503,   /* 存储只读模式 */
    CFG_E_NOSPACE = 507,
    CFG_E_IO = 598          /* 文件系统 IO 失败（内部，页面上归入 503 语义） */
};

typedef struct ConfigResult
{
    bool ok;
    uint16_t code;
    char err[64]; /* 字段路径级原因，页面直显；随调用返回（无共享错误态，六轮 P1-5） */
} ConfigResult;

/* 版本键（网收域；全键 CAS，六轮 P0-1） */
typedef struct ConfigVersion
{
    uint16_t epoch;
    uint32_t gen;
} ConfigVersion;

/* 站点记录（id 全目录唯一，uint16、0 无效） */
typedef struct NetStationRec
{
    uint16_t id;
    char name[CFG_NAME_MAX + 1];
    char url[CFG_URL_MAX + 1];
    uint8_t status; /* 0=ok 1=hls 2=dead 3=untested */
} NetStationRec;

/* 传统预置槽（频率 kHz + 台名；f=0=空槽） */
typedef struct RadioPresetSlot
{
    uint32_t freqKhz;
    char name[CFG_NAME_MAX + 1];
} RadioPresetSlot;

/* 分类条目（索引视图） */
typedef struct NetCatEntry
{
    uint16_t id;
    char name[CFG_NAME_MAX + 1];
    int count;
} NetCatEntry;

#ifdef __cplusplus
}
#endif

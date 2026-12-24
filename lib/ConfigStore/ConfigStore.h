/**
 * @file ConfigStore.h
 * @brief 设备配置存储——公开 API（docs/设备配置门户方案.md §3 v10 定稿）
 *
 * 全局提交互斥：一把锁覆盖"取锁→重校验版本→生成新代文件→提交 manifest 槽→发布→回收"
 * 全过程；读操作同样持锁（互斥强于读者计数方案，实现注释见 .cpp）。所有写以磁盘最新
 * 内容为基线；版本键 (epoch,gen) 全键 CAS。本头无 Arduino 依赖（PC 模拟器 stub 同签名）。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "ConfigTypes.h"
#include "ConfigTxtParse.h" /* CtxFmName/解析器（文本导入域） */

#ifdef __cplusplus
extern "C" {
#endif

/* ===== 生命周期 ===== */
void configStoreInit(void);
bool configStoreMounted(void);   /* FS 可用（false=挂载失败，全部写 503） */
bool configStoreReadonly(void);  /* 只读恢复态（挂载失败/manifest 双废；reseed 可修复） */

/* ===== 网收目录版本（缓存失效比对用；临界区原子读） ===== */
ConfigVersion configNetVersion(void);

/* ===== 传统预置（/cfg/radio/bandN.json 单文件域；单槽粒度写 + 整表 CAS） =====
 * RadioPresetSlot.freqKhz=0 为空槽；name 空/NULL=未命名合法（§29 F1，显示走 RDS/表名
 * 反查链），非空需合法 UTF-8（cfgValidNameOrEmpty）。 */
bool configGetRadioBand(uint8_t band, RadioPresetSlot out[CFG_SLOTS], uint32_t *rev);
ConfigResult configSetRadioSlot(uint8_t band, uint8_t slot, uint32_t freqKhz, const char *name);
ConfigResult configSetRadioBand(uint8_t band, const RadioPresetSlot in[CFG_SLOTS], uint32_t expectedRev);
/* 设备侧"全部删除"写穿（附录 K）：整表清空落盘 + rev+1（门户 CAS 可感知）；只读/未挂载 → CFG_E_READONLY */
ConfigResult configClearRadioBand(uint8_t band);
/* 扩展读：exists=FS 有文件；broken=有文件但读不回（>2048/CRC/schema 坏）——门户据此区分空表与坏数据 */
bool configGetRadioBandEx(uint8_t band, RadioPresetSlot out[CFG_SLOTS], uint32_t *rev,
                          bool *exists, bool *broken);

/* ===== 网收目录（/cfg/net/ manifest 双槽 + e<ep>_g<gen>_cat<id>.json） ===== */

/* 分类索引（≤CFG_CAT_MAX 条；count 由流式扫描统计） */
bool configGetNetIndex(NetCatEntry out[CFG_CAT_MAX], int *count, ConfigVersion *ver);

/* 单类分页读（startIdx 起 ≤cap 条到 out；用于页面分页/名称缓存重建） */
bool configGetNetStationPage(int catId, int startIdx, NetStationRec *out, int cap, int *n);

/* 按稳定 id 读单台（播放 URL 现读路径） */
bool configGetNetStationById(int catId, int stnId, NetStationRec *out);

/* 单台增/改（idxOrNew=-1=尾插）；删；上/下移（dir=-1/+1）。全键 CAS。 */
ConfigResult configSetNetStation(int catId, int idxOrNew, const NetStationRec *in, ConfigVersion base);
ConfigResult configDelNetStation(int catId, int idx, ConfigVersion base);
ConfigResult configMoveNetStation(int catId, int idx, int dir, ConfigVersion base);

/* 分类增（idOut 返回新 id）/改名/删（非空类须 confirm） */
ConfigResult configAddNetCat(const char *name, int *idOut, ConfigVersion base);
ConfigResult configSetNetCatName(int catId, const char *name, ConfigVersion base);
ConfigResult configDelNetCat(int catId, bool confirm, ConfigVersion base);

/* 逐类导入（catId=-1=导入为新类；st 为已校验记录数组；响应带新版本）。
 * 导入台 id 一律重映射为新 id（源 id 仅保序）。 */
ConfigResult configNetImportCat(int catId, const char *name,
                                const NetStationRec *st, int n, ConfigVersion base,
                                int *newCatId, ConfigVersion *newVer);

/* 恢复内置电台目录（流式序列化 source；独立恢复事务，不做 baseGen 重校验） */
typedef struct ConfigNetSource
{
    int (*catCount)(void);
    const char *(*catName)(int catIdx);
    int (*catStationCount)(int catIdx);
    bool (*station)(int catIdx, int stnIdx, NetStationRec *out); /* id 字段忽略，重排分配 */
} ConfigNetSource;
void configStoreSetNetSource(const ConfigNetSource *src); /* netradio_init 注册 */
ConfigResult configNetReseed(void);

/* ===== FM 台名表（/cfg/radio/fmnames.json；文本导入域，整表替换） ===== */
bool configGetFmNames(CtxFmName *out, int cap, int *n, uint32_t *rev);
/* 有效表（附录 T 语义，RC 配置页可见可调）：用户文件存在且非空 → 用户表（builtin=false）；
 * 无文件/空表 → 内置表 RADIO_STATION_NAMES（builtin=true，rev=0）。与 configTxtExport
 * 的兜底口径一致（ConfigStore.cpp 以 fmN==0 回落为准）。 */
bool configGetFmNamesEffective(CtxFmName *out, int cap, int *n, uint32_t *rev, bool *builtin);
ConfigResult configSetFmNames(const CtxFmName *fm, int n);

/* ===== 频率别名表（/cfg/radio/freqalias.json；独立于 fmnames/预置槽） =====
 * 按精确 kHz 升序；显示优先级最高（别名 > 预置名 > RDS > fmnames > 内置）。
 * name="" 删除；同名 no-op。rev 用高水位，恢复 .bak 后不复用已发布版本。 */
bool configGetFreqAliases(CtxFmName *out, int cap, int *n, uint32_t *rev);
uint32_t configFreqAliasSession(void); /* 本启动会话随机标识（页面确认用） */
ConfigResult configMutateFreqAlias(uint32_t khz, const char *name,
                                   uint32_t *outRev, bool *changed);
ConfigResult configClearFreqAliases(uint32_t *outRev);

/* ===== 配置文本导入/导出（MINI4732-config.txt 交流格式） =====
 * 导入=整段替换：网收目录（独立恢复事务，无 baseGen 校验）+ FM 台名表整表替换；
 * ssid/pass 行解析到但忽略（sum.wifiIgnored）；report 回调收人类可读报告行。
 * 导出=流式产出当前目录+台名表同格式文本（emit 分块回调）。 */
enum { CFG_TXT_FM = 0, CFG_TXT_NET = 1, CFG_TXT_ALL = 2 };
ConfigResult configTxtImport(const char *text, size_t len, int scope,
                             void (*report)(void *repCtx, const char *line), void *repCtx);
bool configTxtExport(void (*emit)(void *ctx, const char *chunk, size_t n), void *ctx, int scope);

#ifdef __cplusplus
}
#endif

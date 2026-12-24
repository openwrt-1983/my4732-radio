/**
 * @file RadioSub.h
 * @brief 电台目录 TXT 订阅（docs/三源订阅化方案.md §4）
 *
 * 配置中心填 TXT URL → netSvc own 会话拉取 → configTxtImport(CFG_TXT_NET) 整域导入
 * ConfigStore → netradio_catalog_reload。本地存储=ConfigStore（已有），本模块只存
 * URL/刷新状态（NVS "radiosub"）。空 URL=纯手动模式（门户 NET 编辑器）。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "SubSync.h" /* 阶段/结果码枚举（播放中刷新订阅方案 §4.1） */

#ifdef __cplusplus
extern "C" {
#endif

#define RADIO_SUB_URL_MAX 255
/* 2.25.4：订阅 TXT 上限 48KB→256KB（用户 radio.txt 实测 155KB）。
 * 注意：门户手动导入（WifiProv hTxtSet）已同步提到 128KB；两通道独立常量。 */
#define RADIO_SUB_TXT_MAX (256 * 1024)

/* ===== 数据源模式（IA 重排 2026-11-15：订阅地址 / 本地副本 二选一）===== */
#define RADIO_SUB_MODE_URL 0   /* 订阅地址：URL 定时拉取（既有语义） */
#define RADIO_SUB_MODE_LOCAL 1 /* 本地副本：读 /radio/subs.txt（格式与 URL 拉取逐字一致） */
#define RADIO_SUB_LOCAL_PATH "/radio/subs.txt" /* LittleFS 挂载点相对（实落 /cfg/radio/…） */
#define RADIO_SUB_LOCAL_DIR "/radio"
#define RADIO_SUB_LOCAL_TMP "/radio/.subs.tmp" /* 大文本分块上传临时文件（IA 重排） */

/* 下载进度（单写者=同步任务；读方=LVGL 弹窗轮询） */
typedef struct
{
    uint8_t stage;   /* SUB_STAGE_* */
    int32_t got;     /* 已下载字节（writeToStream 增量） */
    int32_t total;   /* Content-Length；<=0=未知 */
    uint8_t result;  /* SUB_ERR_*（结束后有效） */
    bool cancel;     /* 取消位（write 侧中止下载） */
} RadioSubProgress;

void radioSubInit(void);
bool radioSubGetUrl(char *buf, size_t cap);
/* 校验并保存（空串=清除）；失败写 err（≤errCap）返回 false */
bool radioSubSetUrl(const char *url, char *err, size_t errCap);
/* 数据源模式（IA 重排 2026-11-15）：URL=定时拉取；LOCAL=读 RADIO_SUB_LOCAL_PATH
 * （本地 TXT 格式与 URL 拉取逐字一致）。mode=local 时同步不要求 WiFi/URL。 */
uint8_t radioSubGetMode(void);
void radioSubSetMode(uint8_t mode);
void radioSubRequestRefresh(void); /* 置 pending + 唤醒 netSvc（URL 模式语义） */
void radioSubRequestImportLocal(void); /* 本地模式：置 pending + 唤醒（无 URL 门） */
/* 存为本地副本：强制 URL 拉取一次、原文落盘 RADIO_SUB_LOCAL_PATH、切 mode=local；
 * 目录导入仍走既有转换链（落盘原文与转换分离）。异步：结果经 radioSubInfo 查询。 */
void radioSubSaveUrlToLocal(void);
bool radioSubLocalExists(void); /* 本地副本文件是否存在 */
bool radioSubPending(void);
bool radioSubRefreshing(void);
/* netSvc own 会话调用：拉 TXT→导入。false=失败（旧目录保留） */
bool radioSubSyncOnce(void);
/* 状态：msg 人类可读；cats/stns 上次成功目录规模；lastAt epoch 秒 */
bool radioSubInfo(char *msg, size_t cap, int *cats, int *stns, bool *lastOk, uint32_t *lastAt);

/* ===== 播放中强制刷新（docs/播放中刷新订阅方案.md） ===== */
void radioSubProgressGet(RadioSubProgress *out);
void radioSubCancel(void); /* 置取消位（下载中 write 返 0 中止） */
/* 强制刷新结算：无论成败清 pending + 落 msg（防 netSvc 后台 30s 周期二次刷） */
void radioSubForceSettle(bool ok, const char *msg);

#ifdef __cplusplus
}
#endif

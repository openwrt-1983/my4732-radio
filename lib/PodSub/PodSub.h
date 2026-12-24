/**
 * @file PodSub.h
 * @brief 播客订阅（docs/三源订阅化方案.md §5）：sub.txt(feed URL 清单) → RSS →
 *        主题/节目清单 → LittleFS `/pod/` 固化；供网收「播客」源访问。
 *
 * 清单来源优先级：NVS URL > 门户本地文本 `/pod/subs.txt`。
 * 刷新仅 netSvc own 会话调用（podsub_sync_once）；存储/解析均 PSRAM 临时缓冲。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "SubSync.h" /* 阶段/结果码枚举（播放中刷新订阅方案 §4.1） */

#ifdef __cplusplus
extern "C" {
#endif

#define PODSUB_URL_MAX 255
#define PODSUB_LOCAL_MAX (4 * 1024)
#define PODSUB_LOCAL_PATH "/pod/subs.txt" /* 本地副本文件（IA 重排 2026-11-15） */
/* 预解析清单（2.26.49 B 方案，订阅网站解析下发）：网站解析产出 → RC 页 txt
 * kind=4 上传 → importPrepared 入槽；容量=512KB 字节门（用户拍板） */
#define PODSUB_PREPARED_PATH "/pod/prepared.txt"
#define PODSUB_PREPARED_MAX (512 * 1024)
#define PODSUB_FEED_MAX 16 /* 2.26.17：4→16（用户 13 源 audiobookshelf 只进 4 案——内存账：名称缓存按实际集数 96B/集 ≈56KB PSRAM、槽文件按实际集数写、BSS +3KB；镜像常量 NetSrc.h NRC_POD_FEED_MAX 必须同步） */
#define PODSUB_EP_MAX 512
#define PODSUB_TITLE_MAX 96
#define PODSUB_FEED_TITLE_MAX 64
#define PODSUB_EP_URL_MAX 512

/* 刷新进度（单写者=同步任务；读方=LVGL 弹窗轮询）。got/total=已完成/总 feed 数。 */
typedef struct
{
    uint8_t stage;  /* SUB_STAGE_* */
    int32_t got;
    int32_t total;
    uint8_t result; /* SUB_ERR_* */
} PodSubProgress;

void podsub_init(void);
bool podsub_get_url(char *buf, size_t cap);
bool podsub_set_url(const char *url, char *err, size_t errCap);
bool podsub_get_local(char *buf, size_t cap);          /* 门户本地清单回显 */
bool podsub_set_local(const char *text, char *err, size_t errCap);
/* 数据源模式（IA 重排 2026-11-15；2.26.49 B 方案扩 2）：0=订阅地址 1=本地副本
 * /pod/subs.txt 2=预解析清单 /pod/prepared.txt（网站解析下发，零设备解析）。
 * 显式模式位优先于「URL 非空即走 HTTP」的隐式判定（PodSub.cpp fetchList）。 */
uint8_t podsub_get_mode(void);
void podsub_set_mode(uint8_t mode);
void podsub_save_url_local(void); /* 存为本地副本：URL 拉取→写 /pod/subs.txt→切 local（异步） */
void podsub_request_refresh(void);
bool podsub_pending(void);
uint32_t podsub_req_gen(void); /* 请求代际快照（强制刷新结算 force_settle 传参用） */
bool podsub_refreshing(void);
bool podsub_sync_once(void);
bool podsub_info(char *msg, size_t cap, int *feeds, int *eps, bool *lastOk, uint32_t *lastAt);

/* ===== 播放中强制刷新（docs/播放中刷新订阅方案.md） ===== */
void podsub_progress_get(PodSubProgress *out);
/* 强制预算：totalMs=全程预算（0=恢复默认 540s）；HTTP 超时按比例收紧 */
void podsub_set_forced_budget(uint32_t totalMs);
/* 强制刷新结算：gen=发起时的 podsub_req_gen() 快照，只消费 ≤gen 的请求
 * （运行中新请求不被吞；0=消费全部）；s_refreshing 一律清位 */
void podsub_force_settle(bool ok, const char *msg, uint32_t gen);

int podsub_feed_count(void);
const char *podsub_feed_name(int feed);
int podsub_feed_ep_count(int feed);
/* 名称缓存：选中 feed 时由 NetRadio 任务预加载（≤49KB PSRAM）；返回行指针 */
const char *podsub_ep_name(int feed, int idx);
bool podsub_ep_url(int feed, int idx, char *buf, size_t cap);
bool podsub_preload_feed(int feed);
void podsub_tick(void); /* 2.26.15 名称缓存失配自愈消费点：netSvc 主循环每拍（任务侧 loadAllNames） */
uint32_t podsub_generation(void); /* 刷新换版计数（UI 轮询重绘） */

#ifdef __cplusplus
}
#endif

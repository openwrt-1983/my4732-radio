/* 在线电台目录同步（docs/闹钟SSB与在线电台目录方案.md §3.3）
 * NAS nginx 静态缓存（Radio Browser 定时抓取）→ netSvc 会话 own 归属分支顺带同步
 * → configNetImportCat 同 catId 整类覆盖导入（互审 P1-5：不先删后导）。
 * 目录源（附录 P v3 解耦）：显式 dirurl 优先，空则回落 OTA base（两码事，回落仅为
 * 老部署平滑）；借用态只挂 pending 位下轮再来（P2-9）。 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define RB_SYNC_SLOTS 4 /* 在线类位预算（=cpp 内 RB_MAX_CATS，类位共享 8 的上限防御） */

/* netSvc 会话内调用（须 own 归属 + WiFi 已连）；内部 manifest 比对决定是否拉全量。
 * 返回 true=会话内无待办或同步成功；false=网络/解析失败（ver 不写，下轮重试）。 */
bool rb_sync_once(void);

/* 手动触发（设置页"电台目录"行）：置 pending 位，下个 own 会话强制全量比对 */
void rb_sync_request(void);
bool rb_sync_pending(void);

/* 状态读取（设置页显示）：ver 缓冲（≤23B）、台数、上次同步是否成功 */
bool rb_sync_info(char *verOut, int verCap, int *countOut, bool *lastOkOut);

/* ===== 播放源视图归属（docs/网络收音机播放源与QTFM方案.md §3.2/§9） =====
 * 本地实例读写独立 NVS（不碰 s_open 共享态，多任务安全）。 */
int rb_sync_cat_id(int slot); /* 槽位记录的在线类 id；无/越界=-1（NetRadio 视图过滤用） */
void rb_sync_forget(int catId);    /* 门户删类后清对应槽（防悬挂 id 被 configAddNetCat 复用误判，互审 P1-5） */
void rb_sync_forget_all(void);     /* reseed/文本导入整域重建后全清（重建恒用小 id） */

/* 生效目录源解析（实现在 RbSyncLogic.cpp，native 可测；门户 dirEff 用） */
int rbResolveDirUrl(const char *dirurl, const char *otabase, char *out, size_t cap);

/* ===== 目录源配置（门户 /api/ota/cfg 调用；局部 Preferences，跨任务安全） ===== */
bool rb_get_dir_url(char *buf, size_t cap); /* false=未配置（跟随 OTA）或 NVS 不可开 */
bool rb_set_dir_url(const char *url);       /* OtaUrl 同规则；空串=清除（回跟随模式） */

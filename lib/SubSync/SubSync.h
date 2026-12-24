/**
 * @file SubSync.h
 * @brief 播放中强制刷新订阅：进度/结果模型 + 纯函数（docs/播放中刷新订阅方案.md）
 *
 * 分工：
 *  - 本模块只持「聚合状态」（phase/kind/result/msg）与纯映射函数（native 可测）；
 *  - 字节/阶段进度在 RadioSub/PodSub 各自模块（单写者=同步任务），UI 组合读取；
 *  - 请求/执行/门禁在 main.cpp（netSvc 上下文），UI 只调 subSyncForceRequest 与轮询。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 聚合阶段 */
enum
{
    SUB_PHASE_IDLE = 0,
    SUB_PHASE_PREPARE = 1, /* 已受理：停本地播放/准备联网 */
    SUB_PHASE_RUN = 2,     /* 同步执行中 */
    SUB_PHASE_DONE = 3,    /* 成功 */
    SUB_PHASE_FAIL = 4     /* 失败/取消/超时 */
};

/* 刷新对象 */
enum
{
    SUB_KIND_RADIO = 1,
    SUB_KIND_POD = 2
};

/* 结果码（机器可判：tier2/tier2.5 只认 MEM_TASK） */
enum
{
    SUB_OK = 0,
    SUB_ERR_NO_URL,    /* 未配置订阅地址 */
    SUB_ERR_OTA,       /* 升级进行中 */
    SUB_ERR_ALARM,     /* 响铃中 */
    SUB_ERR_SUPPRESS,  /* AP 窗口期（netSvc 任务被抑制） */
    SUB_ERR_WIFI,      /* 连不上网 */
    SUB_ERR_MEM_TASK,  /* 同步任务建不出（栈梯+兜底后仍失败） */
    SUB_ERR_MEM_PSRAM, /* 下载缓冲分配失败（PSRAM，与栈无关，不触发兜底） */
    SUB_ERR_HTTP,      /* 网络/HTTP 失败 */
    SUB_ERR_PARSE,     /* 目录解析/导入失败 */
    SUB_ERR_TIMEOUT,   /* 总超时 */
    SUB_ERR_CANCEL,    /* 取消/请求作废 */
    SUB_ERR_BUSY,      /* 已在执行/推送窗口等忙态 */
    SUB_ERR_RESTORE    /* 刷新完成但恢复播放失败（结果仍按成功展示，附注） */
};

/* 子阶段（供 UI 文案；电台按字节、播客按 feed 进度） */
enum
{
    SUB_STAGE_CONNECT = 0,
    SUB_STAGE_DOWNLOAD = 1,
    SUB_STAGE_PARSE = 2,
    SUB_STAGE_APPLY = 3
};

typedef struct
{
    uint8_t phase;  /* SUB_PHASE_* */
    uint8_t kind;   /* SUB_KIND_* */
    uint8_t result; /* SUB_ERR_*（DONE 时=SUB_OK） */
    uint8_t attach; /* 1=挂靠既有常规同步（不另起请求；完成由该同步收尾时置 phase） */
    char msg[64];   /* 阶段/结果文案（中文，写序=最后写，读侧按 phase 变更忽略一帧） */
} SubSyncState;

/* ===== 请求/预检（main.cpp 实现；UI 调用） =====
 * subSyncPrecheck：同步预检（OTA/闹铃/AP 窗口/无 URL/已在执行/挂靠）。
 *   返回 SUB_OK=可发起；SUB_ERR_BUSY 且 attach 语义由 request 内部处理。
 *   失败时 msg 写入用户可读原因（≤cap）。 */
uint8_t subSyncPrecheck(uint8_t kind, char *msg, uint32_t cap);
/* 发起强制刷新：返回 SUB_OK=已受理（含挂靠）；否则=失败码（state 已置 FAIL）。 */
uint8_t subSyncForceRequest(uint8_t kind);
/* 取消/超时：置取消位（电台下载立即中止；播客在请求间检查） */
void subSyncForceCancel(void);

/* ===== 数据层判据（输入门 / CastSvc 门 / 熄屏豁免共用） =====
 * true=刷新窗口进行中（PREPARE/RUN）。 */
bool subSyncForceActive(void);
/* 弹窗在场（含完成/失败结果的 2.5s 停留）——输入门在「窗口+停留」全程拦截 */
void subSyncSetUIOpen(bool open);
bool subSyncUIOpen(void);
/* 输入门统一判据 = forceActive || UIOpen */
bool subSyncInputBlocked(void);

/* 读聚合状态（任意上下文安全；单写者=netSvc 任务） */
void subSyncStateGet(SubSyncState *out);

/* 写聚合状态（仅 main.cpp 调；先写 msg 字段再写 phase，降低撕裂可见性） */
void subSyncStateSet(uint8_t phase, uint8_t kind, uint8_t result, const char *msg);
void subSyncStateSetAttach(uint8_t attach);

/* 纯函数：进度百分比（0-100）
 *  - RADIO：total>0 → got/total；total<=0 → 按阶段固定值（连接 5/下载 15/解析 75/应用 90）
 *  - POD  ：total>0 → 15 + 55*got/total（feed 进度）；否则按阶段固定值（连接 5/下载 20/
 *           解析 75/应用 90）
 * 越界 clamp；未知 kind→0。 */
int subSyncStagePct(uint8_t kind, uint8_t stage, int32_t got, int32_t total);

/* 结果码→中文短语（弹窗/日志共用；未知码="失败"） */
const char *subSyncResultText(uint8_t result);

#ifdef __cplusplus
}
#endif

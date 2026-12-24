/**
 * @file WifiProv.h
 * @brief WiFi 扫码配网任务层 API（docs/WiFi配网方案.md §6）
 *
 * 架构对齐 lib/NetRadio / lib/Weather：业务任务（"wprov"）内做全部耗时网络操作
 * （SoftAP/DNS/WebServer/异步扫描/STA 试连），UI 经 wifiProvPoll 轮询快照，
 * 不跨线程调 LVGL/网络。本头不含 Arduino 依赖（PC 模拟器 stub 同签名实现）。
 *
 * 状态机：IDLE --START--> AP_UP --save--> CONN(15s) --连上--> OK_CLOSING(门户保持，10min 无请求/20min 绝对上限收尾——六项优化 §C)
 *         CONN 失败→回 AP_UP(result=FAIL)；AP_UP 累计 5min→TIMEOUT；STOP 随时可发。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum WifiProvPhase
{
    WPROV_IDLE = 0,   /* 会话外 */
    WPROV_AP_UP,      /* 热点已起，等手机连入/在手机上操作（含失败后重选等待） */
    WPROV_CONN,       /* 正在试连手机提交的目标（AP 保持，手机可看失败原因重试） */
    WPROV_OK_CLOSING  /* 已连上，门户保持期超时闸（10min 无请求/20min 绝对上限，六项优化 §C）；s_acked 仅为取证打点后收尾 */
};

enum WifiProvResult
{
    WPROV_RES_NONE = 0,
    WPROV_RES_OK,      /* 连接成功，凭据已写仓 */
    WPROV_RES_FAIL,    /* 试连失败（err 有中文原因；会话仍在，可重试） */
    WPROV_RES_TIMEOUT, /* AP 等待阶段累计 5 分钟无果，自动退出 */
    WPROV_RES_STOP     /* 用户短按退出/页面离开 */
};

/* UI 轮询快照（临界区整块拷出；qrPayload 由 UI 直接喂 lv_qrcode_update） */
typedef struct WifiProvSnap
{
    uint8_t phase;      /* WifiProvPhase */
    uint8_t result;     /* WifiProvResult */
    char apSsid[33];    /* 热点名 My4732Radio-XXXX（开放网络无密码；v3 用户修订：去配对码） */
    char qrPayload[224];/* WIFI:T:nopass;S:..;;（上限覆盖 WPA 分支，见 WifiProvLogic.h） */
    char staSsid[33];   /* CONN/OK 时正在连的目标 */
    char staIp[16];     /* 连上后的 STA IP */
    char err[48];       /* FAIL 中文原因（断连 reason 映射） */
    uint8_t stationNum; /* 已连手机数（0~4） */
} WifiProvSnap;

/* 建队列/互斥（setup 调一次）。附录 Q：任务不再开机常驻——按需创建，会话结束停泊
 * 30s 无 START 请求即自灭回收 16K 栈（BSS 常驻→稳态零占）；队列/互斥仍常驻。 */
void wifiProvInit(void);

/* wifiProvStartRes 结果码 */
enum
{
    WPROV_START_OK = 0,   /* 已受理（或会话已在进行=重复进页） */
    WPROV_START_BUSY = 1, /* 网络被他方占用（owner CAS 拒绝） */
    WPROV_START_NOMEM = 2 /* 任务创建失败/队列满（内部堆资源不足；可重试） */
};

/* 进入配网（带结果码）：owner CAS(NONE→PROV) 成功且任务就绪+START 已入队才返回 OK。
 * 按需创建失败=WPROV_START_NOMEM（UI 明示可重试，不与占用混同——互审 A-P0-1）。 */
int wifiProvStartRes(void);

/* 进入配网（兼容包装）：true=已受理。 */
bool wifiProvStart(void);

/* 退出配网：幂等；任务侧固定顺序收尾（停服务→关 WiFi→释放 owner）。
 * UI 页面销毁（LV_EVENT_DELETE）与用户退出统一走此。 */
void wifiProvStop(void);

/* 快照拷贝（互斥锁内整结构拷出；UI 200~250ms 轮询） */
void wifiProvPoll(WifiProvSnap *out);

/* 配网成功收尾回调（2026-11-02，WiFi 重试管线优化）：在 endSession(RES_OK) 里
 * 释放 owner + 关网之后调用，供 main 侧踢醒 netSvc 立即起一轮会话（对时/心跳/OTA），
 * 否则时间已同步时设备要等 6h 周期才会自动连回来。任务上下文调用，须轻量。 */
typedef void (*WifiProvDoneFn)(void);
void wifiProvSetDoneHook(WifiProvDoneFn fn);

#ifdef __cplusplus
}
#endif

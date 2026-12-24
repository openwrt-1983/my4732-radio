/**
 * @file WifiConn.h
 * @brief 设置页优先连接 + WiFi 链路信息服务（docs/WiFi状态统一与配置交互修复方案.md §2/§3）
 *
 * 两个职责（均为固件侧；sim 由 sim/wifi_prov_stub.cpp 同签名假体顶替）：
 *  1. 「设为优先」触发的一次性优先连接：wifiPrioKick 在 LVGL 上下文内完成
 *     「占用门检查 + owner 收权（WIFI_OWNER_SETTING）+ 置 CONNECTING」，真正的
 *     连接流程在常驻后台任务（静态栈，§7.13.5 纪律）里跑，绝不阻塞 LVGL。
 *  2. 连接信息页数据源：wifiLinkInfo 直读 WiFi.*（调用方为 LVGL 轮询 timer）。
 *
 * 相位契约（互审 P1-3）：phase/ip 快照由互斥锁保护；任务侧先写 IP 后发相位；
 * kick 受理时锁内清旧结果。结果相位保持到下次 kick（页面轮询消费）。
 * 失主规则（互审 P0-2）：结算动作（FAIL 止损断网/owner 归还）仅在 owner 仍为
 * SETTING 时执行；中途被抢只置 FAIL 结束自身，不碰网络与 owner（新 owner 的资产）。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    WIFICONN_IDLE = 0,     /* 从未触发 */
    WIFICONN_CONNECTING,   /* 连接在途 */
    WIFICONN_OK,           /* 上轮成功（IP 见 wifiPrioResultIp）*/
    WIFICONN_FAIL          /* 上轮失败（原因见串口 [wificonn] 日志）*/
} WifiConnPhase;

/* 链路信息快照（连接信息页） */
typedef struct
{
    bool up;               /* STA 已连接 */
    char ssid[33];         /* 当前关联 SSID（未连=""）*/
    char ip[16];           /* 点分 IP（未连="0.0.0.0"）*/
    char mask[16];
    char gw[16];
    char dns1[16];
    char dns2[16];
    int8_t rssi;           /* dBm（未连=0）*/
    uint8_t channel;       /* 未连=0 */
    uint8_t level;         /* 强度档 1~3（-60/-70 三档，同 uiWifiLevelGlobal 口径）；未连/无效=0 */
} WifiLinkInfo;

void wifiLinkInfo(WifiLinkInfo *out);

/* 触发优先连接（对凭据仓 [0]=优先网）。
 * 返回 true=已受理（含在途合并）；false=他方占网（调用方提示「网络被占用」）。
 * 拒收判据：owner!=NONE / OTA 在途 / 推送 STREAMING 会话 / 网收或天气非空闲。
 * 推送仅空闲侦听（无会话）允许换网——终极目标常驻态恒拒会让功能永久不可用。 */
bool wifiPrioKick(void);

WifiConnPhase wifiPrioPhase(void);

/* OK 相位的 IP 字符串（其余相位 ""）*/
void wifiPrioResultIp(char *buf, size_t n);

#ifdef __cplusplus
}
#endif

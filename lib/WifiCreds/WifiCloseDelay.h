/**
 * @file WifiCloseDelay.h
 * @brief 延时关网纯逻辑核（§17.15；docs/半圆波段轮盘方案.md）
 *
 * 语义（互审 P0-1 修订后定稿，三值判定，绝不「条件不满足就清锚」）：
 *   - CLOSE：到期且无人用（wantWifi/borrowed/busyElsewhere 全假、owner 仍归自己或无主）
 *            → 消费锚并执行关断（调用方做 WiFi 拆除）；
 *   - KEEP：未到期，或有人在用 → 锚保持；有人用时 deadline 滑窗重算（等价"窗口从来
 *            没用完"），借位方退位后自然到期——堵「借位期到期清锚 → 他方离页因
 *            owner!=self 不再关 → 永久漏关+owner 长锁」链；
 *   - CANCEL：owner 被他方接管（锚已失去关断责任，他方收尾语义接管）→ 消费锚不关。
 * CANCEL 的显式事件（进页/强制释放）不在此核，调用方直接清锚。
 *
 * uint32 回绕安全：到期判定用 (int32_t)(deadline-now) 差值口径（对齐
 * SleepTimerLogic.h sleep_should_fire）；deadline 恒为 now+WIFI_IDLE_KEEP_MS
 * 生成，配合 tick 周期连续判定前提（netradio 4ms / weather 100ms tick）。
 *
 * 纯函数无 IO 无全局：native 单测见 test/test_wificlosedelay/。
 */
#pragma once
#include <stdint.h>

#include "WifiCreds.h" /* WIFI_IDLE_KEEP_MS */

struct WifiKeep
{
    bool armed;
    uint32_t deadlineMs;
};

struct WifiKeepConds
{
    bool wantWifi;      /* 本模块仍需要网（页活动/播放中/会话内） */
    bool borrowed;      /* 他方借用连接中（g_wifiBorrowed） */
    bool busyElsewhere; /* 外部独占在途（ota_busy 等；升级下载禁腰斩，互审 P0-2） */
    bool ownerMine;     /* owner 归自己或无主（netradio: NETRADIO|NONE；weather: WEATHER） */
};

enum WifiKeepAct : uint8_t
{
    WKA_IDLE = 0, /* 无锚，无事可做 */
    WKA_KEEP,     /* 锚保持（tick 内已完成滑窗重算） */
    WKA_CANCEL,   /* 锚已消费（被他方接管），不关网 */
    WKA_CLOSE     /* 锚已消费，执行关断 */
};

static inline WifiKeepAct wifiKeepTick(WifiKeep &k, uint32_t nowMs, const WifiKeepConds &c)
{
    if (!k.armed)
        return WKA_IDLE;
    if (!c.ownerMine)
    {
        k.armed = false;
        return WKA_CANCEL;
    }
    if (c.wantWifi || c.borrowed || c.busyElsewhere)
    {
        k.deadlineMs = nowMs + WIFI_IDLE_KEEP_MS; /* 滑窗：有人用=窗口重来（P0-1） */
        return WKA_KEEP;
    }
    if ((int32_t)(k.deadlineMs - nowMs) > 0)
        return WKA_KEEP; /* 未到期 */
    k.armed = false;
    return WKA_CLOSE;
}

/* 挂臂：已 armed 则保留原期限（重复 STOP/LEAVE/兜底重发不刷长窗口，互审 P2-2） */
static inline void wifiKeepArm(WifiKeep &k, uint32_t nowMs)
{
    if (k.armed)
        return;
    k.armed = true;
    k.deadlineMs = nowMs + WIFI_IDLE_KEEP_MS;
}

static inline void wifiKeepCancel(WifiKeep &k) { k.armed = false; }

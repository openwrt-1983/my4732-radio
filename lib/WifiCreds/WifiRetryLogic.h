/**
 * @file WifiRetryLogic.h
 * @brief 连接尝试「快速失败」判定（纯逻辑，header-only，native 单测可跑）
 *
 * 背景（2026-11-03 WiFi 重试管线调研）：各连接管线原来无论失败原因，单条凭据都要
 * 等满固定超时（netSvc 12s / 网收·天气 15s）才换下一条。驱动在 AP 不存在或密码错时
 * 1~2s 内就会给出 STA_DISCONNECTED 终态原因（NO_AP_FOUND/AUTH_FAIL 等），继续干等
 * 纯属浪费；三凭据场景下切换一次要 36~51s。
 *
 * 为什么用「事件时间戳」而不是轮询 WiFi.status()：Arduino 的自动重连在每次失败后
 * 会 disconnect()+connect()，状态在 WL_NO_SSID_AVAIL 与 WL_DISCONNECTED 之间快速
 * 翻转（真机实测），任何「状态持续 N 秒」判据都会被翻转清零而永不触发。断开事件里
 * 的 reason 才是稳定证据。
 *
 * hold 取 300ms 而非秒级：能触发本判据的 reason（201/202/203/15/204）已经是「跑完
 * 一次扫描仍连不上」的结论，300ms 只用于吸收同拍重复事件；真机上每条死凭据耗时
 * ≈ 扫描 1.5~2s + 0.3s（原 12s/15s）。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define WR_FAILFAST_HOLD_MS 300u
#define WR_SOFT_WINDOW_MS 5000u /* 软失败连击窗：5s 内连续 2 次才认定（互审 P1-4） */

/* 尝试起点后的「沉降窗」：切网瞬间上一轮的扫描结果可能迟到（真机 T4b 实测迟到事件
 * 落在 begin 后 0.5~0.85s）→ 误判新凭据也失败，反复轮换。沉降窗内到达的终态事件
 * 不采信；真实 201（AP 不在）通常在 begin 后 1.5~4s 才到，1s 窗不会误吞。 */
#define WR_FAILFAST_SETTLE_MS 1000u

/* 终态事件时间戳 → 是否已过 holdMs（terminalMs=0=本轮未观测到终态，不判失败）。
 * 调用方须先确认该时间戳晚于本次尝试开始（防上一轮/他方管线的旧事件）。 */
static inline bool wrFailFastDue(uint32_t terminalMs, uint32_t now, uint32_t holdMs)
{
    if (!terminalMs)
        return false;
    return (uint32_t)(now - terminalMs) >= holdMs;
}

/* 带沉降窗的完整判据：终态事件须落在「尝试起点+settle」之后且已过 holdMs。
 * 回绕安全（int32 差值）。 */
static inline bool wrFailFastDueSince(uint32_t terminalMs, uint32_t attemptStartMs,
                                      uint32_t now, uint32_t settleMs, uint32_t holdMs)
{
    if (!terminalMs)
        return false;
    uint32_t earliest = attemptStartMs + settleMs;
    if ((int32_t)(terminalMs - earliest) < 0)
        return false; /* 沉降窗内的疑似迟到事件：不采信 */
    return (uint32_t)(now - terminalMs) >= holdMs;
}

/* 断开原因是否「短期不可能成功」（数值口径，避免纯逻辑头依赖 esp_wifi_types）。
 * 分两档（2026-11-02 互审 P1-4）：201/202=硬失败（AP 不在/密码错，首次即认）；
 * 203/15/204=软失败（关联/握手超时，弱信号下驱动常自行重试成功，需连续 2 次才认） */
static inline bool wrReasonHard(uint8_t reason)
{
    return reason == 201 || reason == 202; /* NO_AP_FOUND / AUTH_FAIL */
}

static inline bool wrReasonSoft(uint8_t reason)
{
    return reason == 203 || reason == 15 || reason == 204; /* ASSOC_FAIL / 4WAY / HANDSHAKE */
}

static inline bool wrReasonTerminal(uint8_t reason)
{
    return wrReasonHard(reason) || wrReasonSoft(reason);
}

/* 软失败连击推进（纯逻辑，便于单测）：窗内（含边界）累加，窗外重新从 1 计。
 * lastAnyMs=0 表示此前没有终态事件。 */
static inline uint8_t wrSoftStreakNext(uint8_t prev, uint32_t lastAnyMs,
                                       uint32_t now, uint32_t windowMs)
{
    if (lastAnyMs && (uint32_t)(now - lastAnyMs) <= windowMs)
        return (uint8_t)(prev + 1);
    return 1;
}

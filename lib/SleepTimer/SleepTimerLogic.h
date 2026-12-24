/**
 * @file SleepTimerLogic.h
 * @brief 定时休眠纯逻辑（无 Arduino 依赖，native 单测共用）
 *
 * 到点判定：armed 且 now-start ≥ minutes*60000。全用无符号减法，millis 49.7 天
 * 回绕安全（startMs 邻近 2^32 时 now-start 仍为正确经过时长）。
 */
#pragma once
#include <stdint.h>

static inline bool sleep_should_fire(bool armed, uint32_t startMs, uint32_t nowMs, uint16_t minutes)
{
    if (!armed || minutes == 0) return false;
    return (nowMs - startMs) >= (uint32_t)minutes * 60000u;
}

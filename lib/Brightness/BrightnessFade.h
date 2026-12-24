/**
 * @file BrightnessFade.h
 * @brief 背光下调渐变状态机 + tick 决策核（docs/亮度变暗方案.md §11；纯逻辑，native 可测）
 *
 * 契约（互审 P2-4）：占空比一律 0-255；时间用 uint32 差值（回绕安全）；elapsed
 * 先钳位到 [0,dur] 再乘（冻结解冻一步到终点，且防 int32 溢出）；无渐亮路径
 * （唤醒瞬时，D2 拍板），只做下调。
 *
 * tick 判定序（互审 P0-1，§11.2 硬性口径）：①渐变推进 → ②熄屏早退 → ③起渐变
 * 分支——渐灭推进必须先于 s_offState 早退，否则第二拍被掐死在起点（屏恒亮永不
 * 熄屏）。渐变期间不评估 off/dim 阈值（串行化）：渐暗途中到 offSec 则渐暗完成
 * 后下一拍起渐灭。态标志（s_offState/s_dimActive）由调用方在 startOff/startDim
 * 拍置位（D1 拍板=渐变起点置位，渐灭窗口内首拍按熄屏口径只亮屏）。
 */
#pragma once
#include <stdint.h>

/* 渐变时长观感常量（单点可调，不做用户可调；真机 §11.5 实拍后如需调整改这里） */
static constexpr uint32_t BL_DIM_FADE_MS = 800;  /* 渐暗：NORMAL→10% */
static constexpr uint32_t BL_OFF_FADE_MS = 1200; /* 渐灭：→0% */

struct BlTickIo
{
    bool write = false;    /* 本拍需写 PWM（调用方同时镜像 s_curDuty） */
    uint8_t writeDuty = 0;
    bool startDim = false; /* 调用方置 s_dimActive=true + 「[BL] idle -> dim」日志 */
    bool startOff = false; /* 调用方置 s_offState=true + stash + 「[BL] idle -> off」日志 */
    uint8_t dimPct = 0;    /* 渐暗目标百分比（日志用，=min(兜底,上限)，与 v2.23.16 口径一致） */
    bool fadeDone = false; /* 本拍为完成拍（打 [BL] fade done） */
};

struct BlFader
{
    bool on = false;
    uint8_t from = 0, to = 0;
    uint32_t startMs = 0, durMs = 0;
    uint32_t dimFadeMs = BL_DIM_FADE_MS;
    uint32_t offFadeMs = BL_OFF_FADE_MS;

    void start(uint8_t fromDuty, uint8_t toDuty, uint32_t nowMs, uint32_t durationMs)
    {
        from = fromDuty;
        to = toDuty;
        startMs = nowMs;
        durMs = durationMs;
        on = true;
    }

    void cancel() { on = false; } /* ping/apply/init 等瞬时路径调用（§2.1 转移表"取消"列） */

    static uint8_t dutyOfPct(uint8_t pct) { return (uint8_t)((uint32_t)pct * 255u / 100u); }

    /* 每拍决策（纯函数，无 IO）：入参为调用方状态快照；返回本拍动作 */
    BlTickIo tick(uint32_t nowMs, bool offState, bool dimActive, uint32_t idleMs,
                  uint16_t autooffSec, uint16_t dimSec, uint8_t curDuty,
                  uint8_t pct, uint8_t dimPctCap)
    {
        BlTickIo io;
        if (on) /* ① 渐变推进（必须先于熄屏早退，P0-1） */
        {
            uint32_t el = nowMs - startMs;
            if (el > durMs) el = durMs; /* 突刺/冻结解冻：一步到终点（非续渐变） */
            uint8_t duty;
            if (durMs == 0 || from == to)
                duty = to;
            else
                duty = (uint8_t)((int32_t)from + (int32_t)(to - from) * (int32_t)el / (int32_t)durMs);
            io.write = true;
            io.writeDuty = duty;
            if (el >= durMs)
            {
                io.fadeDone = true;
                on = false; /* 完成拍自收；off/dim 阈值判定推迟到下一拍（无观感差异） */
            }
            return io;
        }
        if (offState) return io; /* ② 熄屏早退（既有语义） */
        /* ③ 起渐变（off 优先：双到期同拍只渐灭=「已熄屏变暗无效」） */
        if (autooffSec != 0 && idleMs >= (uint32_t)autooffSec * 1000u)
        {
            start(curDuty, 0, nowMs, offFadeMs);
            io.startOff = true;
            io.write = true;
            io.writeDuty = curDuty; /* 起点写当前占空比（随后各拍推向 0） */
            return io;
        }
        if (dimSec != 0 && !dimActive && idleMs >= (uint32_t)dimSec * 1000u)
        {
            uint8_t base = (pct == 0) ? 60 : pct; /* NVS 失败防御窗兜底（同 v2.23.16 口径） */
            io.dimPct = (base < dimPctCap) ? base : dimPctCap;
            start(curDuty, dutyOfPct(io.dimPct), nowMs, dimFadeMs);
            io.startDim = true;
            io.write = true;
            io.writeDuty = curDuty;
            return io;
        }
        return io;
    }
};

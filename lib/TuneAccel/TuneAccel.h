/**
 * @file TuneAccel.h
 * @brief 手动调谐拨轮加速状态机（纯逻辑：不依赖 Arduino/LVGL，可 native 单测）
 *
 * docs/收音机交互方案v2.md §33：手动搜索模式下连续快速拨动时步进逐级放大
 * （越拨越快），停顿/换向/按压后回落——慢拨与单格精调手感与现状完全一致。
 *
 * 选型=渐进连击（业界 dt 分层否决理由：事件链路带 LVGL 定时器抖动 20-30ms，
 * 与快拨格间隔 16-33ms 同量级无法分层；连击计数只看累计格数+宽松停顿门，
 * 对抖动天然免疫）。dt 仅作停顿判据（150ms 宽门）。
 *
 * 用法：调用方在手动调谐事件到达时 feed(dir, n, now)，返回值=放大后格数
 * （恒 ≥ n，直接替换逐格循环上界）；拨轮按压沿/切搜索模式时 reset()。
 * 静态断言口径：倍率全为 2 的幂 → 频率永远落步进网格，lo 处下拨的
 * 环绕跳顶语义由调用方逐格循环完整保留（§33.2 互审 P1-1）。
 */
#pragma once
#include <stdint.h>

/* ---- 参数（§33.2 档位表，15 格/圈拨轮标定；beta 期可调） ---- */
static constexpr uint32_t TUNE_ACCEL_RESET_MS = 450; /* 停顿门：超过=新一轮。用户口径（2026-10-13 二次拍板）：
    * 停顿 ≤400ms 一律算连续轮转（连击/档位保持，换圈回势/短暂犹豫不打断加速）；
    * ≥500ms 才算"慢慢转"（重置回标准步进）。取 450 分界对两边界各留 50ms
    * 余量（抵消事件链路抖动）。慢拨节奏（用户口径 500ms+/格）每格重置，
    * 精调保护与"停下来恢复标准步进"语义不变 */

class TuneAccel {
public:
    /**
     * @param dir 本事件方向（+1/-1，与 radioDirSign 同口径）
     * @param n   本事件格数（DialEncoder 合并多格，恒 ≥1）
     * @param nowMs 当前时刻（millis 口径，无符号减法回绕安全）
     * @return 放大后格数（= n × 倍率，恒 ≥ n）
     */
    int feed(int dir, int n, uint32_t nowMs);
    /** 显式复位（按压沿/切搜索模式；§33.3 状态归零路径） */
    void reset(void);
    /** 连击格数（诊断/日志用） */
    int conn(void) const { return m_conn; }

private:
    static int multOf(int conn); /* 档位查表：1-5→×1 6-14→×2 15-29→×4 ≥30→×8 */

    uint32_t m_lastMs = 0;
    int m_conn = 0;   /* 连击格数（新轮清零、反转减半、累加 n） */
    int8_t m_dir = 0; /* 上次方向（0=尚无事件，首事件必清零起步） */
};

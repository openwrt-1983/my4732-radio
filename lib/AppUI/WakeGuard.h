/**
 * @file WakeGuard.h
 * @brief 黑屏唤醒吞拍守卫（docs/亮度变暗方案.md §10；纯逻辑头，native 可测）
 *
 * 语义（§10.2 v1.1 互审修订）：熄屏中第一拍输入只唤醒不派发。吞咽双机制：
 *  1. 静默守窗：唤醒后 BL_WAKE_GUARD_MS 内到达的事件吞掉并重臂（窗起点=最后一拍），
 *     覆盖快速手势链（PRESS_DOWN/UP/CLICK 三连、双击对、快速旋转连发）；
 *  2. 按压会话 latch：唤醒拍或守窗期内出现 PRESS_DOWN → 无条件吞到对应 PRESS_UP
 *     （慢按/长按/按住旋转的尾巴全覆盖），PRESS_UP 关闭 latch 并重臂静默窗（吞松手后
 *     250ms 才补发的单击确认沿）；latch 带 3s 上限防编码器满环丢 PRESS_UP 永久悬挂。
 * 合并不变量：相邻事件间隔 ≤300ms 的手势链整体被吞；一次按压会话整体被吞；
 * 会话结束后静默 300ms 内的补发沿被吞。
 *
 * 纯逻辑：时间由调用方传入（AppUI 传 lv_tick_get()，三端同源）；不依赖 Arduino/LVGL。
 */
#pragma once
#include <stdint.h>
#include "DialEncoder.h" /* DialEvent 枚举与手势窗常量（纯头，无 Arduino 依赖） */

/* 静默守窗时长：须 ≥ 单击确认窗（250ms）+ 消抖（20ms），保证松手后补发的 CLICK 落窗内 */
static constexpr uint32_t BL_WAKE_GUARD_MS = 300;
/* 按压会话 latch 上限：防 PRESS_UP 丢失（编码器满环直丢）后永久吞拍；超时 fail-open */
static constexpr uint32_t BL_WAKE_LATCH_CAP_MS = 3000;

static_assert(BL_WAKE_GUARD_MS >= DIAL_DOUBLE_CLICK_MS + DIAL_DEBOUNCE_MS,
              "BL_WAKE_GUARD_MS 须覆盖单击确认窗+消抖，否则松手补发的 CLICK 漏过");

struct WakeGuard
{
    uint32_t quiesceUntil = 0; /* 静默窗截止（0=无窗；窗起点=最后一拍，逐拍重臂） */
    bool pressLatch = false;   /* 按压会话吞咽中（PRESS_DOWN 起、PRESS_UP 止） */
    uint32_t latchDeadline = 0;

    /* 每个事件必调用（记账与判定一体）；woke=本次事件是否从熄屏唤醒（ping 返回值）。
     * 返回 true=吞掉该事件（不派发业务） */
    bool feed(DialEvent ev, uint32_t nowMs, bool woke)
    {
        if (woke)
        {
            quiesceUntil = nowMs + BL_WAKE_GUARD_MS;
            if (ev == DIAL_PRESS_DOWN)
            {
                pressLatch = true;
                latchDeadline = nowMs + BL_WAKE_LATCH_CAP_MS;
            }
            else if (ev == DIAL_PRESS_UP)
                pressLatch = false; /* 屏熄于按压中时松手沿作唤醒拍：闭合防悬挂 */
            return true; /* 唤醒拍本身恒吞 */
        }

        /* latch 超时 fail-open（防悬挂）；q=静默窗是否有效 */
        if (pressLatch && (int32_t)(nowMs - latchDeadline) >= 0)
            pressLatch = false;
        bool q = quiesceUntil != 0 && (int32_t)(nowMs - quiesceUntil) < 0;

        if (ev == DIAL_PRESS_UP && pressLatch)
        {
            /* 松手沿闭合会话：本拍吞掉，重臂静默窗吞松手后补发的单击确认沿 */
            pressLatch = false;
            quiesceUntil = nowMs + BL_WAKE_GUARD_MS;
            return true;
        }
        if (pressLatch)
            return true; /* 会话中其余事件（长按/按住旋转/单击等）无条件吞 */
        if (q)
        {
            quiesceUntil = nowMs + BL_WAKE_GUARD_MS; /* 重臂：窗起点=最后一拍 */
            if (ev == DIAL_PRESS_DOWN)
            {
                /* 守窗内新按下（双击第二击按住等）：整段会话同样吞到松手 */
                pressLatch = true;
                latchDeadline = nowMs + BL_WAKE_LATCH_CAP_MS;
            }
            return true;
        }
        if (quiesceUntil != 0)
            quiesceUntil = 0; /* 静默到期：清窗放行本拍 */
        return false;
    }
};

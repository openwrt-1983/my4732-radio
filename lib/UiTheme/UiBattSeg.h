/**
 * @file UiBattSeg.h
 * @brief 五段电池纯逻辑（段数/段色，零依赖）——主界面标题栏与电池分段方案 §C.1
 *
 * 与 LVGL 完全解耦（native 单测直 include，BatteryLogic.h 模式）；
 * 对象层见 UiBattGauge.h。分段语义（用户 2026-10-20 拍板）：
 * 1 段=红、2 段=黄、3 段及以上=绿；每段 20%；0%/无数据区分见 uiBattSegCount。
 */
#pragma once
#include <stdint.h>

/* 段数：pct<0 → 0（无数据，组件画全空槽）；0% → 1（空电告警也亮 1 段红）；
 * 1-20→1；21-40→2；41-60→3；61-80→4；81-100→5；>100 钳 5。
 * 边界抖动由 battery_pct() 显示链兜底（BATLG_DISP_STEP=2 + 单调锁 + 方向锁），
 * 本层不做二次迟滞（方案 §C.1/互审 P2-8）。 */
static inline uint8_t uiBattSegCount(int pct)
{
    if (pct < 0)
        return 0;
    if (pct > 100)
        pct = 100;
    if (pct <= 20)
        return 1;
    if (pct <= 40)
        return 2;
    if (pct <= 60)
        return 3;
    if (pct <= 80)
        return 4;
    return 5;
}

/* 段色档：0=红（1 段）1=黄（2 段）2=绿（3 段及以上/充电） */
static inline uint8_t uiBattSegColorIdx(uint8_t seg)
{
    return (seg <= 1) ? 0 : (seg == 2) ? 1 : 2;
}

/* 档→RGB565 值（与 UiTheme.h UI_RED/UI_WARN/UI_OK 同源，本头不引 UiTheme 保零依赖） */
static inline uint32_t uiBattSegColorHex(uint8_t colorIdx)
{
    return (colorIdx == 0) ? 0xE05A5Au : (colorIdx == 1) ? 0xE8C820u : 0x00C860u;
}

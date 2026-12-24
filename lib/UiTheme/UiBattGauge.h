/**
 * @file UiBattGauge.h
 * @brief 五段电池显示组件（LVGL 对象层）——主菜单/FM 顶栏/网收顶栏/网收播放页共用
 *
 * 纯逻辑（段数/段色）在 UiBattSeg.h（零 LVGL 依赖，native 单测直 include）。
 * 所有权=调用方持有结构体（UiTopbar 按值嵌入/页面 static），零 malloc，
 * 对象挂 parent 随切页销毁（互审 P1-8）。
 * 几何参数化（方案 §C.1）：顶栏/主菜单 34×16（壳 32 内区 30 段 5×10 缝 1）；
 * 播放页迷你 20×11（壳 18 内区 16 段 3×5 缝 0）。
 */
#pragma once
#include <lvgl.h>
#include "UiBattSeg.h"

typedef struct
{
    lv_obj_t *shell;   /* 外壳：透明底+1px uiHexDim 边框（暗底药丸退役，互审 P1-2） */
    lv_obj_t *cap;     /* 正极帽 */
    lv_obj_t *seg[5];  /* 五段填充（创建顺序：壳→帽→段→bolt，后创建者在上层） */
    lv_obj_t *bolt;    /* 充电闪电磁贴（m10 居中深色，默认隐藏） */
    uint8_t lastSig;   /* 脏检查签名：seg3b+charging+valid+colorIdx2b（互审 P2-2） */
} UiBattGauge;

/* 创建（结构体由调用方持有并传入；w≥20，推荐 34×16 或 20×11） */
void uiBattGaugeInit(UiBattGauge *g, lv_obj_t *parent, int w, int h);

/* 刷新：pct<0 或 valid=false → 全空槽（无数据，主菜单 battery_mv()==0 态）；
 * charging=true → 段数照 pct、段色恒绿+闪电（USB 悬浮时 battery_pct() 恒 100，同形态） */
void uiBattGaugeUpdate(UiBattGauge *g, int pct, bool charging, bool valid);

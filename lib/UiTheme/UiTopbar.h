/**
 * @file UiTopbar.h
 * @brief 顶栏右侧四件（时钟/WiFi/音量/电池）共享构建（P1-5 顶栏合并，方案 §4.2/§5）
 *
 * 背景：RadioUI.cpp 与 NetRadioUI.cpp 各有一份逐对象复刻的顶栏代码（互审实证双份），
 * 本构建统一为单一实现；几何=收音机页像素校准值（网收页原注释自证「对齐 RadioUI 坐标尺寸」）。
 * 左段（波段组/codec·NET 块）页面差异大，仍由各页自建——本构建只收右四件。
 *
 * 句柄生命周期：对象挂 parent（页面 screen），随切页销毁；句柄结构体由页面持有，
 * 更新链（时钟 tick/WiFi 态/音量/电池）沿用各页原逻辑仅换句柄来源。
 */
#pragma once
#include <lvgl.h>
#include "UiBattGauge.h" /* 电池块五段组件（标题栏方案 §C.3） */

typedef struct
{
    lv_obj_t *clock;    /* 时钟块 78×22 @x120,y2（label=child0，Logisoso22 块内居中） */
    lv_obj_t *wifi;     /* WiFi 块 26×22 @x200,y2 */
    lv_obj_t *wifiIcon; /* WiFi 自绘图标 canvas 16×16（v2.23.198 四版；uiWifiIconDraw 刷新） */
    lv_obj_t *wifiNum;  /* WiFi 角标芯片（红!=开未连；默认隐藏） */
    lv_obj_t *volIcon;  /* 音量图标（喇叭） */
    lv_obj_t *volVal;   /* 音量数值（m14） */
    UiBattGauge battGauge; /* 五段电池（标题栏方案 §C.3：按值嵌入零 malloc，填充条/百分比文本退役） */
} UiTopbar;

void uiThemeTopbarRight(lv_obj_t *parent, UiTopbar *tb);

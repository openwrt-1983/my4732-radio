/**
 * @file UiMemOverlay.h
 * @brief 内存余量全局浮层（主界面标题栏与电池分段方案 v1.4 §浮层；用户 2026-10-20 拍板）
 *
 * 挂 lv_layer_top()（LVGL 系统顶层，切页不销毁）左下角常显：半透明黑底圆角窗 +
 * montserrat_10 字（常态 UI_WARN 黄 / 内部 RAM <25K 水位门先例=UI_RED 红）。
 * 1s lv_timer 自刷，值+色联合签名脏检查（set_text 必 invalidate 纪律）。
 * 初始化点：真机 src/main.cpp setup 与 sim/main.cpp 各调一次 uiMemOverlayInit()。
 * 数据源 RadioUiHw 抽象（ARDUINO=heap_caps 实测 / sim=stub 注入 uiSimSetMem）。
 */
#pragma once

/* 幂等；须在 LVGL 初始化完成后调用（等价 uiMemOverlaySetEnabled(true)） */
void uiMemOverlayInit(void);

/* 开关浮窗（2026-11-03 调试信息设置）：幂等；on=创建（未建时），off=销毁
 * （先删 1s timer 再删对象，句柄/签名归零）。创建路径先清 s_sig——关→开若命中旧签名
 * 会跳过首刷，LV_SIZE_CONTENT 窗口变空白黑框。 */
void uiMemOverlaySetEnabled(bool on);

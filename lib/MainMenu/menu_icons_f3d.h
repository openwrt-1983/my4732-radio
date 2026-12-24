/**
 * @file menu_icons_f3d.h
 * @brief 主菜单彩色图标套件（定版 A：Microsoft Fluent Emoji 3D，MIT）
 *
 * 由 tools/gen_menu_icons.py 生成（48×48 RGB565A8，网收项=📻+🛜 合成版），
 * 生成物在 icons/ 目录（勿手改）；样式经设置页「图标风格」行切换
 * （uiMenuIcons 0=字体符号 / 1=本套件），未启用时图标 C 数组仍占 flash（~34KB）。
 */
#pragma once
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 8 个图标：{收藏(心形), 日历天气, 时钟, 收音机, 网络收音机, 音频推送, 设置, 关于本机}
 * （v1.4 时钟独立入口；v1.5 收藏入口；v1.6 收藏第一位+心形；v1.7 +AirPlay 设置前；
 *   音频推送终极形态：AirPlay/DLNA 合并「音频推送」沿用 airplay 件，9→8） */
extern const lv_image_dsc_t *const mmi_set_f3d[9];

#ifdef __cplusplus
}
#endif

/**
 * @file menu_icons.h
 * @brief 主菜单彩色图标套件表（tools/gen_menu_icons.py 生成物，sim 审核期专用；
 *       用户选定一套后迁入 lib/MainMenu/ 并按需精简）
 * 图标源：Fluent Emoji 3D（MIT）/ Twemoji（CC-BY 4.0）/ OpenMoji（CC BY-SA 4.0）
 */
#pragma once
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 每套 9 个图标：{收藏, 日历天气, 时钟, 收音机, 网络收音机, AirPlay, 设置, 关于本机, DLNA} */
extern const lv_image_dsc_t *const mmi_set_f3d[8];
extern const lv_image_dsc_t *const mmi_set_tw[8];
extern const lv_image_dsc_t *const mmi_set_om[8];

#ifdef __cplusplus
}
#endif

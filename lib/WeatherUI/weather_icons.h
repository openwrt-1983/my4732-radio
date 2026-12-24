/**
 * @file weather_icons.h
 * @brief 天气图标查表：WeatherIconCode（lib/Weather 定义）→ lv_image_dsc_t
 *
 * 图标来源 Meteocons（@meteocons/svg-static 0.1.0，MIT；授权见 icons/LICENSE.md），
 * 由 tools/gen_weather_icons.py 从 SVG 生成（生成物勿手改）：44×44 主图 + 16×16 预报小图，
 * RGB565A8，flat 彩色风格。line 风格预览在 tools/weather_icons_src/png/ 备选。
 */
#pragma once
#include "lvgl.h"
#include "Weather.h" /* WeatherIconCode 枚举在任务层（解析器产出） */

#ifdef __cplusplus
extern "C" {
#endif

/* 主图（右区天气面板 44×44） */
const lv_image_dsc_t *weather_icon_44(uint8_t code);

/* 小图（底栏 3 日预报 16×16） */
const lv_image_dsc_t *weather_icon_16(uint8_t code);

#ifdef __cplusplus
}
#endif

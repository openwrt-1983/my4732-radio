/**
 * @file WeatherParse.h
 * @brief 天气 JSON 解析与图标映射（纯函数层，native 可测；方案 §2.2）
 *
 * 硬约束（互审 P1-7）：入参 const char* + 定长结构体出参，仅依赖 ArduinoJson，
 * 不碰 Arduino String/WiFi/HTTP —— 固件与 native 单测共用同一实现。
 * 严格校验（互审 P1-9）：结构不符返回 false 且不写 out；错误分类在调用侧
 * （网络/HTTP/非 JSON 在任务层，字段缺失 WERR_FIELDS 由本层返回码区分）。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "../Weather/Weather.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 解析结果（比 bool 细一档，任务层据此填 WeatherErr） */
enum WeatherParseRc : int
{
    WPARSE_OK = 0,
    WPARSE_BAD_JSON = 1,   /* 非 JSON（HTML 门户页/截断） */
    WPARSE_NO_FIELDS = 2,  /* JSON 但缺必需字段（forecast<1 等） */
    WPARSE_ERR = 3         /* 入参/内部错误 */
};

/* itboy（中国天气网镜像）→ WeatherStatus 数据字段
 * 必需：cityInfo.city、data.wendu、data.forecast[0..]{ymd,week,high,low,type}
 * 可选：shidu、pm25、quality、fx、fl、date+updateTime（对时兜底，方案 §3.4） */
int weather_parse_itboy(const char *json, size_t len, WeatherStatus *out);

/* Open-Meteo → WeatherStatus 数据字段
 * 必需：current.temperature_2m/weather_code、daily.time[0..]/weather_code/max/min */
int weather_parse_openmeteo(const char *json, size_t len, WeatherStatus *out);

/* 中文天气类型（UTF-8，itboy 全集）→ WeatherIconCode；isNight 选日夜变体 */
uint8_t weather_icon_from_type(const char *cnType, bool isNight);

/* WMO weather code → WeatherIconCode；text 出参（可 NULL）为中文短描述 */
uint8_t weather_icon_from_wmo(int code, bool isNight, const char **text);

/* "YYYY-MM-DD" → {y,m,d}；day_of_week：蔡勒公式 0=周日..6=周六（跨模块复用的纯函数） */
bool weather_parse_ymd(const char *ymd, int16_t *y, uint8_t *m, uint8_t *d);
uint8_t weather_day_of_week(int16_t y, uint8_t m, uint8_t d);

#ifdef __cplusplus
}
#endif

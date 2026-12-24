/**
 * @file WeatherRegion.h
 * @brief 天气地区运行时配置——纯逻辑（docs/设备配置门户方案.md 天气标签；无 Arduino 依赖）
 *
 * itboy 城市码运行时可配（NVS 覆盖编译期 WeatherConfig.h 默认值）；
 * openmeteo 保持编译期（仓库无既定 URL 规格 + HTTPS 栈开销，文档注明）。
 * 城市码来源：itboy 城市表（如 101090601=廊坊）；6~12 位数字。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WX_REGION_CODE_MAX 12

/* 城市码合法性：6~12 位纯数字 */
static bool wxRegionValidCode(const char *code)
{
    size_t n = code ? strlen(code) : 0;
    if (n < 6 || n > WX_REGION_CODE_MAX)
        return false;
    for (size_t i = 0; i < n; i++)
        if (code[i] < '0' || code[i] > '9')
            return false;
    return true;
}

/* itboy 拉取 URL 构建：http://t.weather.itboy.net/api/weather/city/{code}。cap 不足返回 false */
static bool wxRegionBuildItboyUrl(const char *code, char *out, size_t cap)
{
    if (!wxRegionValidCode(code) || cap < 64)
        return false;
    int n = snprintf(out, cap, "http://t.weather.itboy.net/api/weather/city/%s", code);
    return n > 0 && (size_t)n < cap;
}

#ifdef __cplusplus
}
#endif

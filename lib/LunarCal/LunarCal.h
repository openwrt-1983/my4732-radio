/**
 * @file LunarCal.h
 * @brief 农历/节气/节日 纯逻辑模块（docs/日历天气方案.md §5，v1b 批次）
 *
 * 数据表 LunarTable.h（生成物）：solarlunar 3.1.0（MIT）1900-2100。
 * 纯 C 无平台依赖 → native 单测对拍锚点（2026 春节/中秋/全年节气等）。
 * 越界防护（互审 P0-2）：年份入口统一 clamp+返回 false/NULL，绝不越界读表。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LUNAR_YEAR_MIN 1900
#define LUNAR_YEAR_MAX 2100

struct LunarDate
{
    int16_t year;  /* 农历年 */
    uint8_t month; /* 1..12 */
    uint8_t day;   /* 1..30 */
    uint8_t leap;  /* 0=平月 1=闰月 */
};

/* 公历 → 农历（有效域 1900-01-31 ~ 2100-12-31；越界返回 false 且不写 out） */
bool lunar_from_solar(int y, uint8_t m, uint8_t d, struct LunarDate *out);

/* 农历文本："八月"（初一省略日期）/"八月十七"/"闰四月初五"；cap 建议 ≥16 字节 */
void lunar_date_text(const struct LunarDate *ld, char *out, size_t cap);

/* 当日节日（公历+农历并集），无则 NULL：元旦/春节/元宵/劳动节/端午/七夕/中秋/重阳/腊八/国庆/除夕 */
const char *lunar_festival(int y, uint8_t m, uint8_t d);

/* 当日节气名（小寒..冬至），无则 NULL */
const char *lunar_term_name(int y, uint8_t m, uint8_t d);

/* 公历月天数；weekday 0=周日..6=周六（月历网格用） */
uint8_t solar_month_days(int y, uint8_t m);
uint8_t lunar_weekday(int y, uint8_t m, uint8_t d);

/* 自 1970-01-01 的天数（civil 算法；跨模块测试对拍基准） */
long lunar_days_from_civil(int y, uint8_t m, uint8_t d);

#ifdef __cplusplus
}
#endif

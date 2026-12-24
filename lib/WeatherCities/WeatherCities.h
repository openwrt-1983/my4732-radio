/**
 * @file WeatherCities.h
 * @brief 天气城市码表查询（中国天气网 9 位码，与 itboy 同构）——纯逻辑，native 可测。
 *        码表内嵌 PROGMEM（lib/WeatherCities/wxcity_table.h，tools/gen_city_table.py 生成），
 *        省市县三级 + UTF-8 子串多段匹配；docs/设备配置门户方案.md 附录 K。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
{
    uint32_t code;
    char label[72]; /* 归一后 label（省 市 县区，去重段），UTF-8 */
} WxCityHit;

/* q 按空白切段（半角空格 / \t / 全角 U+3000；段内去首尾空白）。
 * 有效段 = 含非 ASCII 字节（纯 ASCII/空 q → 返回 0，上层给空结果）。
 * 段字符串写入 buf（长度 ≥ strlen(q)+1），segs 指向 buf 内各段。返回有效段数。 */
int wxcity_split_query(const char *q, char *buf, size_t bufCap, const char *segs[], int maxSegs);

/* 多段 AND 子串搜索（跑在归一 label 上），确定性排序：
 * 精确名优先（任一级名与任一段完全相等）→ 省序 → 记录序；同码去重。
 * 返回写入 out 的条数（≤limit）；*truncated = 命中数超过 limit。 */
int wxcity_search(const char *const *segs, int nSegs, WxCityHit *out, int limit, bool *truncated);

/* 按 9 位城市码精确反查（门户回显当前城市名用；本表码唯一，取首个同码记录）。
 * 命中返回 1 并填 out（label 同 wxcity_search 归一口径），未命中返回 0。 */
int wxcity_by_code(uint32_t code, WxCityHit *out);

#ifdef __cplusplus
}
#endif

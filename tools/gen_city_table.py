#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""天气城市码表生成器（docs/设备配置门户方案.md 附录 K）。

输入：tools/city_table_src/city_3240.csv（GBK，列：站点号,乡镇,县/区,市,省,空气质量城市；
来源 github.com/sundakai/China-Weather-City-Area-code，快照入库，抓取 2026-09-29）。
输出：lib/WeatherCities/wxcity_table.h——三级结构（省/市/县区）PROGMEM 常量表：
  - 名字连续 blob（无 NUL 分隔，offset+len 定界，省/市/县区共用一个 blob）
  - 市记录 {nameOff u16, nameLen u8, provIdx u16}；县区记录 {nameOff u16, nameLen u8, cityIdx u16, code u32}
  - label 归一：相邻两级同名，或下级名包含上级名时，label 去掉重复段
硬门限：blob+索引总字节 >65536 或条数 >6000 时非零退出。
用法：python tools/gen_city_table.py"""
import os
import sys

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "city_table_src", "city_3240.csv")
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "lib", "WeatherCities", "wxcity_table.h")
BLOB_CAP = 65536
ENTRY_CAP = 6000


def norm_label(segs):
    """相邻两级同名，或下级名包含上级名时，去掉重复段。"""
    out = []
    for s in segs:
        if not s:
            continue
        if out and (s == out[-1] or s in out[-1] or out[-1] in s):
            continue
        out.append(s)
    return " ".join(out)


def main():
    raw = open(SRC, "rb").read().decode("gbk", "replace")
    lines = [l for l in raw.splitlines() if l.strip()]
    header = lines[0].split(",")
    assert header[:5] == ["站点号", "乡镇", "县/区", "市", "省"], header[:5]

    provs = []            # 省名（首现顺序）
    prov_idx = {}
    cities = []           # (provIdx, name)
    city_idx = {}         # (provIdx, name) -> idx
    counties = []         # (cityIdx, name, code)

    for ln in lines[1:]:
        cols = ln.split(",")
        if len(cols) < 5:
            continue
        code_s, _, cnty, city, prov = cols[0], cols[1], cols[2].strip(), cols[3].strip(), cols[4].strip()
        code_s = code_s.strip()
        if not code_s.isdigit() or not (6 <= len(code_s) <= 12):
            print("跳过异常行:", ln[:60])
            continue
        code = int(code_s)
        if not prov or not city:
            print("跳过空省/市行:", ln[:60])
            continue
        if prov not in prov_idx:
            prov_idx[prov] = len(provs)
            provs.append(prov)
        pi = prov_idx[prov]
        key = (pi, city)
        if key not in city_idx:
            city_idx[key] = len(cities)
            cities.append((pi, city))
        ci = city_idx[key]
        # 县/区名：空则用乡镇列，再空用"城区"
        cname = cnty or cols[1].strip() or "城区"
        counties.append((ci, cname, code))

    n_p, n_c, n_k = len(provs), len(cities), len(counties)
    if n_k > ENTRY_CAP:
        print("条数超限:", n_k)
        sys.exit(1)

    # 归一 label（生成期只用于校验打印；运行时由三级名拼接+同规则去重）
    seen_label = {}
    for ci, cname, code in counties:
        pi, cname_city = cities[ci]
        lab = norm_label([provs[pi], cname_city, cname])
        seen_label.setdefault(lab, []).append(code)

    # 名字 blob（省/市/县区共用；UTF-8 原样）
    blob = bytearray()
    prov_off = []
    for p in provs:
        b = p.encode("utf-8")
        prov_off.append((len(blob), len(b)))
        blob += b
    city_rec = []
    for pi, cname in cities:
        b = cname.encode("utf-8")
        city_rec.append((len(blob), len(b), pi))
        blob += b
    cnty_rec = []
    for ci, cname, code in counties:
        b = cname.encode("utf-8")
        cnty_rec.append((len(blob), len(b), ci, code))
        blob += b

    total = len(blob) + len(city_rec) * 5 + len(cnty_rec) * 9 + len(prov_off) * 3
    print("省 %d / 市 %d / 县区 %d，blob %dB，总 %dB（门限 %dB）" % (n_p, n_c, n_k, len(blob), total, BLOB_CAP))
    if total > BLOB_CAP:
        print("超过 flash 预算门限")
        sys.exit(1)

    def cbytes(b):
        return ", ".join("0x%02X" % x for x in b) or "0x00"

    out = []
    out.append("""/**
 * @file wxcity_table.h
 * @brief 天气城市码表（中国天气网 9 位码，与 itboy 同构）——由 tools/gen_city_table.py 生成，勿手改。
 * 来源：github.com/sundakai/China-Weather-City-Area-code（快照 tools/city_table_src/，抓取 2026-09-29）。
 * 结构：省/市/县区三级；名字连续 blob（offset+len 定界）；市含父省索引，县区含父市索引+码。
 * 查询与 label 归一规则见 lib/WeatherCities/WeatherCities.cpp。
 */
#pragma once
#if defined(ARDUINO)
#include <pgmspace.h>
#else
/* native 测试替身 */
#ifndef PROGMEM
#define PROGMEM
#endif
#define pgm_read_byte(a) (*(const unsigned char *)(a))
#define pgm_read_u16(a) (*(const unsigned short *)(a))
#define pgm_read_u32(a) (*(const unsigned int *)(a))
#endif

#define WXCITY_PROV_N %du
#define WXCITY_CITY_N %du
#define WXCITY_COUNTY_N %du
""" % (n_p, n_c, n_k))
    out.append("/* 名字 blob（省+市+县区依序拼接，UTF-8）*/")
    out.append("static const unsigned char WXCITY_NAMES_BLOB[] PROGMEM = {")
    for i in range(0, len(blob), 16):
        out.append("    " + cbytes(blob[i:i + 16]) + ",")
    out.append("};\n")
    out.append("typedef struct { uint16_t off; uint8_t len; uint16_t prov; } WxCityCityRec;")
    out.append("typedef struct { uint16_t off; uint8_t len; uint16_t city; uint32_t code; } WxCityCountyRec;\n")
    out.append("/* 省 offset/len（进 blob 顺序）*/")
    out.append("static const uint16_t WXCITY_PROV_OFF[%d][2] PROGMEM = {" % max(n_p, 1))
    for o, l in prov_off:
        out.append("    {%d,%d}," % (o, l))
    out.append("};\n")
    out.append("static const WxCityCityRec WXCITY_CITIES[%d] PROGMEM = {" % max(n_c, 1))
    for o, l, pi in city_rec:
        out.append("    {%d,%d,%d}," % (o, l, pi))
    out.append("};\n")
    out.append("static const WxCityCountyRec WXCITY_COUNTIES[%d] PROGMEM = {" % max(n_k, 1))
    for o, l, ci, code in cnty_rec:
        out.append("    {%d,%d,%d,%luU}," % (o, l, ci, code))
    out.append("};\n")
    open(OUT, "w", encoding="utf-8", newline="\n").write("\n".join(out))
    print("生成:", os.path.normpath(OUT))


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""gen_net_config.py — mini4732 配置文件 → 固件编译期常量（docs/配置文件支持方案.md v2.1）

输入：tools/MINI4732-config.txt（原版配置样本）
输出：
  1. lib/NetRadio/NetConfigData.h   分类电台表（const，仅 NetRadio.cpp include）
  2. lib/Radio/StationNames.h       FM 频率→台名表（升序 + static inline 二分查询）
  3. lib/Weather/WeatherConfig.h    天气接口 URL/provider/NTP 主机（docs/日历天气方案.md §2.1）
  4. 直改 tools/gen_fonts.sh 的 CHARS 字面量（并集追加，不破坏 check_font_chars.py 的字面量正则）
清洗规则（先清洗后去重，顺序强制）：
  - 去 U+FEFF；全角逗号"，"→半角","（仅作分隔归一）；name/url trim
  - stationname 异常行（无"="的"数字 台名"）：数字<87500 视为 kHz 缺零 → ×100（1080→108000）
  - 频率重复保留首条；类内 (name,url) 完全重复去重；cat1 删除与 cat0 完全相同的行
  - 空分类不生成
幂等：可重复运行（对已并入 CHARS 的字自动跳过）。
"""
import io
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "tools", "MINI4732-config.txt")
OUT_NETCFG = os.path.join(ROOT, "lib", "NetRadio", "NetConfigData.h")
OUT_STATION = os.path.join(ROOT, "lib", "Radio", "StationNames.h")
OUT_WEATHER = os.path.join(ROOT, "lib", "Weather", "WeatherConfig.h")
GEN_FONTS = os.path.join(ROOT, "tools", "gen_fonts.sh")

ST_OK, ST_HLS, ST_DEAD, ST_UNTESTED = 0, 1, 2, 3
ST_NAME = {ST_OK: "ok", ST_HLS: "hls", ST_DEAD: "dead", ST_UNTESTED: "untested"}


def clean_line(s):
    s = s.replace("\ufeff", "")
    s = s.replace("\uff0c", ",")  # 全角逗号归一（分隔符）
    return s.strip()


def is_hls(url):
    u = url.lower()
    return ".m3u8" in u or "chunklist" in u or u.endswith(".m3u8") or "/playlist" in u or "index.m3u" in u


def parse_categories(text):
    """返回 [(分类名, [(name,url,status), ...]), ...]，按文件顺序"""
    cats = []
    cur_name = None
    cur_list = None
    in_block = False
    for raw in text.splitlines():
        line = clean_line(raw)
        m = re.match(r'^CATEGORY_NAME_(\d+)\s*=\s*"?(.*?)"?\s*$', line)
        if m:
            cur_name = m.group(2).strip()
            cur_list = []
            in_block = False
            continue
        if re.match(r"^CATEGORY_CONTENT_\d+_START\s*$", line):
            in_block = True
            continue
        if re.match(r"^CATEGORY_CONTENT_\d+_END\s*$", line):
            if cur_name is not None and cur_list:
                cats.append((cur_name, cur_list))
            cur_name, cur_list, in_block = None, None, False
            continue
        if in_block and line and "," in line and not line.startswith("#"):
            name, _, url = line.partition(",")
            name, url = name.strip(), url.strip()
            if name and url:
                st = ST_HLS if is_hls(url) else ST_UNTESTED
                cur_list.append((name, url, st))
    return cats


def dedup_categories(cats, report):
    """类内去重；后续分类删除与已有分类完全相同的 (name,url) 行；空分类丢弃"""
    seen_global = set()  # (name,url) 跨类查重基准（首个出现的分类）
    out = []
    for name, stations in cats:
        seen_local = set()
        kept = []
        dropped = []
        for it in stations:
            key = (it[0], it[1])
            if key in seen_local:
                dropped.append(("类内重复", it))
                continue
            if key in seen_global:
                dropped.append(("与更早分类重复", it))
                continue
            seen_local.add(key)
            seen_global.add(key)
            kept.append(it)
        if kept:
            out.append((name, kept))
            if dropped:
                report.append("[{}] 去除 {} 行：{}".format(name, len(dropped),
                                "; ".join("{}:{}".format(r, n) for r, n in dropped[:8]) +
                                ("..." if len(dropped) > 8 else "")))
        else:
            report.append("[{}] 全部行与更早分类重复 → 整类不生成（原 {} 行）".format(name, len(stations)))
    return out


def parse_stationname(text, report):
    """stationname 行 → 升序 [(freqKhz, 台名)]，去重保留首条"""
    m = re.search(r"^stationname\s*=\s*(.+)$", text, re.M)
    if not m:
        return []
    table = {}
    order = []
    for item in m.group(1).split(","):
        item = clean_line(item)
        if not item:
            continue
        mm = re.match(r"^(\d{4,6})\s*=\s*(.+)$", item)
        if not mm:
            # 异常行：无"="的"数字 台名"（如 1080 廊坊…）→ 缺零修正（用户决策②）
            mm2 = re.match(r"^(\d{3,4})\s+(.+)$", item)
            if mm2 and int(mm2.group(1)) < 87500:
                freq = int(mm2.group(1)) * 100
                report.append("[stationname] 异常行修正：'{}' → {}={}".format(item, freq, mm2.group(2)))
                name = mm2.group(2).strip()
            else:
                report.append("[stationname] 无法解析，剔除：'{}'".format(item))
                continue
        else:
            freq, name = int(mm.group(1)), mm.group(2).strip()
        if freq in table:
            report.append("[stationname] 频率重复保留首条：{} 已='{}'，弃='{}'".format(freq, table[freq], name))
            continue
        table[freq] = name
        order.append(freq)
    return [(f, table[f]) for f in sorted(order)]


def parse_weather_cfg(text, report):
    """weatherurl/weathertype/ntphost 三键 → dict（缺省回退默认值并记录）"""
    cfg = {"weatherurl": "http://t.weather.itboy.net/api/weather/city/101090601",
           "weathertype": "itboy",
           "ntphost": "ntp.aliyun.com"}
    for key in cfg:
        m = re.search(r"^%s\s*=\s*(\S+)$" % key, text, re.M)
        if m:
            cfg[key] = m.group(1).strip().strip('"')
        else:
            report.append("[weather] {} 未配置，用默认 {}".format(key, cfg[key]))
    if cfg["weathertype"] not in ("itboy", "openmeteo"):
        report.append("[weather] weathertype 非法（{}），回退 itboy".format(cfg["weathertype"]))
        cfg["weathertype"] = "itboy"
    if not cfg["weatherurl"].startswith(("http://", "https://")):
        report.append("[weather] weatherurl 非法（{}），回退默认 itboy 廊坊".format(cfg["weatherurl"]))
        cfg["weatherurl"] = "http://t.weather.itboy.net/api/weather/city/101090601"
    return cfg


def gen_weathercfg_h(cfg):
    lines = []
    lines.append("/**")
    lines.append(" * @file WeatherConfig.h")
    lines.append(" * @brief 天气数据源编译期配置（tools/gen_net_config.py 自动生成——勿手改）")
    lines.append(" *")
    lines.append(" * 来源：tools/MINI4732-config.txt 的 weatherurl/weathertype/ntphost 行；")
    lines.append(" * 改接口地址/城市/供应商：改 txt 后重跑生成器并重编（方案 §2.1，v2 设置页时改 NVS 覆盖）。")
    lines.append(" * 默认 itboy=中国天气网镜像（纯 HTTP 无 key），廊坊城市码 101090601。")
    lines.append(" */")
    lines.append("#pragma once")
    lines.append("")
    lines.append("#define WEATHER_URL {}".format(c_str(cfg["weatherurl"])))
    lines.append("#define WEATHER_PROVIDER_{}".format(cfg["weathertype"].upper()))
    lines.append("#define WEATHER_NTP_HOST {}".format(c_str(cfg["ntphost"])))
    lines.append("")
    return "\n".join(lines)


def c_str(s):
    """C 字符串转义（台名/URL 无引号反斜杠，防御性处理）"""
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def gen_netconfig_h(cats):
    lines = []
    lines.append("/**")
    lines.append(" * @file NetConfigData.h")
    lines.append(" * @brief 网络电台分类表（编译期常量，tools/gen_net_config.py 自动生成——勿手改）")
    lines.append(" *")
    lines.append(" * 来源：tools/MINI4732-config.txt；清洗/去重规则见生成器与 docs/配置文件支持方案.md v2.1。")
    lines.append(" * 仅 lib/NetRadio/NetRadio.cpp 应 include 本文件（UI 经 netradio_* 访问器读）。")
    lines.append(" * status：0=ok(直流) 1=hls 2=dead 3=untested（真机实测后人工回填）")
    lines.append(" */")
    lines.append("#pragma once")
    lines.append("")
    lines.append("typedef struct { const char *name; const char *url; uint8_t status; } NetStation;")
    lines.append("typedef struct { const char *name; const NetStation *stations; int count; } NetCategory;")
    lines.append("")
    for ci, (cname, stations) in enumerate(cats):
        lines.append("/* ---- 分类 {}：{}（{} 台）---- */".format(ci, cname, len(stations)))
        lines.append("static const NetStation NET_CAT{}_STATIONS[] = {{".format(ci))
        for name, url, st in stations:
            lines.append("    {{{}, {}, {}}},".format(c_str(name), c_str(url), st))
        lines.append("};")
        lines.append("")
    lines.append("#define NET_CAT_N {}".format(len(cats)))
    lines.append("static const NetCategory NET_CATS[NET_CAT_N] = {")
    for i, (n, st) in enumerate(cats):
        lines.append("    {{{}, NET_CAT{}_STATIONS, {}}},".format(c_str(n), i, len(st)))
    lines.append("};")
    lines.append("")
    return "\n".join(lines)


def gen_stationnames_h(table):
    lines = []
    lines.append("/**")
    lines.append(" * @file StationNames.h")
    lines.append(" * @brief FM 频率→台名映射表（编译期常量，tools/gen_net_config.py 自动生成——勿手改）")
    lines.append(" *")
    lines.append(" * 来源：tools/MINI4732-config.txt stationname 行；升序，二分查找。")
    lines.append(" * 纯头文件无 .cpp（native 测试相对路径 include，同 RadioLogic.h 先例）。")
    lines.append(" * 注意：调用侧对 50kHz 步进频率先向下取整到 100k 再查（表全在 100k 网格）。")
    lines.append(" */")
    lines.append("#pragma once")
    lines.append("#include <stdint.h>")
    lines.append("#include <stddef.h>")
    lines.append("")
    lines.append("typedef struct { uint32_t freqKhz; const char *name; } RadioStationName;")
    lines.append("")
    lines.append("static const RadioStationName RADIO_STATION_NAMES[] = {")
    for f, n in table:
        lines.append("    {{{}, {}}},".format(f, c_str(n)))
    lines.append("};")
    lines.append("")
    lines.append("/* 二分查表；未命中返回 NULL（调用侧回落 RDS/空白） */")
    lines.append("static inline const char *radio_station_name(uint32_t freqKhz)")
    lines.append("{")
    lines.append("    int lo = 0;")
    lines.append("    int hi = (int)(sizeof(RADIO_STATION_NAMES) / sizeof(RADIO_STATION_NAMES[0])) - 1;")
    lines.append("    while (lo <= hi) {")
    lines.append("        int mid = lo + (hi - lo) / 2;")
    lines.append("        uint32_t f = RADIO_STATION_NAMES[mid].freqKhz;")
    lines.append("        if (f == freqKhz) return RADIO_STATION_NAMES[mid].name;")
    lines.append("        if (f < freqKhz) lo = mid + 1; else hi = mid - 1;")
    lines.append("    }")
    lines.append("    return 0;")
    lines.append("}")
    lines.append("")
    return "\n".join(lines)


def update_fonts_chars(chars, report):
    """直改 gen_fonts.sh 的 CHARS 字面量：追加缺失字符（幂等）"""
    s = io.open(GEN_FONTS, encoding="utf-8").read()
    m = re.search(r'CHARS="([^"]*)"', s)
    if not m:
        report.append("[chars] gen_fonts.sh 中未找到 CHARS 字面量，跳过")
        return
    existing = m.group(1)
    add = "".join(c for c in chars if c not in existing)
    if not add:
        report.append("[chars] 无需新增（现有字集已覆盖 {} 项）".format(len(chars)))
        return
    new_line = 'CHARS="{}{}"'.format(existing, add)
    s = s.replace('CHARS="{}"'.format(existing), new_line, 1)
    io.open(GEN_FONTS, "w", encoding="utf-8", newline="\n").write(s)
    report.append("[chars] gen_fonts.sh CHARS 追加 {} 字：{}".format(len(add), add))


def update_first_chars(firsts, report):
    """直改 gen_fonts.sh 的 FIRST_CHARS 字面量（播放页台标 monogram 40px 首字子集）。
    整体替换（去重排序后重写）：台名首字会随盘点/删台增删，追加式更新会残留旧字。"""
    s = io.open(GEN_FONTS, encoding="utf-8").read()
    m = re.search(r'FIRST_CHARS="([^"]*)"', s)
    if not m:
        report.append("[first] gen_fonts.sh 中未找到 FIRST_CHARS 字面量，跳过")
        return
    new_val = "".join(sorted(set(firsts) | set("?")))
    if m.group(1) == new_val:
        report.append("[first] FIRST_CHARS 无变化（{} 项）".format(len(new_val)))
        return
    s = s.replace('FIRST_CHARS="{}"'.format(m.group(1)), 'FIRST_CHARS="{}"'.format(new_val), 1)
    io.open(GEN_FONTS, "w", encoding="utf-8", newline="\n").write(s)
    report.append("[first] gen_fonts.sh FIRST_CHARS 更新为 {} 项：{}".format(len(new_val), new_val))


def main():
    text = io.open(SRC, encoding="utf-8").read()
    report = []

    cats = parse_categories(text)
    cats = dedup_categories(cats, report)
    table = parse_stationname(text, report)
    wcfg = parse_weather_cfg(text, report)

    # 字符集 = 全部台名 + 分类名 + 频率表台名 中的非 ASCII 可见字符（含全角括号）
    chars = set()
    firsts = set()
    for cname, stations in cats:
        chars.update(c for c in cname if ord(c) > 0x7F)
        for name, _, _ in stations:
            chars.update(c for c in name if ord(c) > 0x7F)
            if name:
                firsts.add(name[0])  # 播放页台标首字（monogram 40px 子集）
    for _, n in table:
        chars.update(c for c in n if ord(c) > 0x7F)
        if n:
            firsts.add(n[0])

    io.open(OUT_NETCFG, "w", encoding="utf-8", newline="\n").write(gen_netconfig_h(cats))
    io.open(OUT_STATION, "w", encoding="utf-8", newline="\n").write(gen_stationnames_h(table))
    io.open(OUT_WEATHER, "w", encoding="utf-8", newline="\n").write(gen_weathercfg_h(wcfg))
    update_fonts_chars(sorted(chars), report)
    update_first_chars(firsts, report)

    total = sum(len(st) for _, st in cats)
    print("=== gen_net_config.py ===")
    print("分类：{} 个；电台：{} 行；频率表：{} 条；新增字符：见下".format(
        len(cats), total, len(table)))
    for r in report:
        print(r)
    print("输出：{} / {} / gen_fonts.sh CHARS".format(
        os.path.relpath(OUT_NETCFG, ROOT), os.path.relpath(OUT_STATION, ROOT)))
    return 0


if __name__ == "__main__":
    sys.exit(main())

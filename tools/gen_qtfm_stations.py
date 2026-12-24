#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""QTFM 内置台表生成器：tools/qtfm_curated.json -> lib/NetRadio/QtfmStations.h
（docs/网络收音机播放源与QTFM方案.md §7；v2 起按省分类组织——用户定案 2026-10-02）

- curated.json 台项须先经存活实测 200（签名/裸链任一）——本脚本不联网复核，
  以制备时留痕为准（方案附录 B / 仓库 qtfm_curated.json 的 ver 字段）。
- 字库自检（早期失败）：台名字符 ⊆ cn_24 字符集（GB2312 一级 + gen_fonts.sh CHARS）。
  权威门禁仍是 font 生成后的 tools/check_font_chars.py（QtfmStations.h 在扫描目录内被自动发现）。
- 分类 = prov 字段分组（央广置顶，其余按首现顺序=目录省序）；台表按分类连续存放，
  QTFM_CATS[i] = {名称, 偏移, 台数}，虚拟类 idx 120+i 直接索引（方案 §3.2 v2）。
- 丢弃余量 <60 台报警。QTFM_VER 仅诊断用，不做设备侧比对。
"""
import io
import json
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CURATED = os.path.join(ROOT, "tools", "qtfm_curated.json")
OUT = os.path.join(ROOT, "lib", "NetRadio", "QtfmStations.h")
FONTS_SH = os.path.join(ROOT, "tools", "gen_fonts.sh")
MIN_STATIONS = 60


def cn24_charset():
    """cn_24 字符集 = GB2312 一级（3755）+ CHARS 独有字 + ASCII 可见区"""
    lvl1 = set()
    for qu in range(16, 56):
        for wei in range(1, 95):
            try:
                lvl1.add(bytes([qu + 0xA0, wei + 0xA0]).decode("gb2312"))
            except Exception:
                pass
    text = io.open(FONTS_SH, encoding="utf-8").read()
    m = re.search(r'CHARS="([^"]+)"', text)
    if not m:
        print("[gen_qtfm] gen_fonts.sh 未找到 CHARS")
        sys.exit(2)
    cs = lvl1 | set(m.group(1))
    cs |= set(chr(c) for c in range(32, 127))  # 0x20 起：含空格（字体 --range 0x20-0x7F 同域）
    cs |= set("（）∶：；、，。！？·—～")
    return cs


def cstr(s):
    return s.replace("\\", "\\\\").replace('"', '\\"')  # 直出 UTF-8（源码惯例，check_font_chars 可见）


def main():
    data = json.load(io.open(CURATED, encoding="utf-8"))
    stations = data.get("stations", [])
    ver = str(data.get("ver", "unknown"))
    cs = cn24_charset()

    keep, dropped = [], []
    for st in stations:
        name = st["name"].strip()
        cid = int(st["cid"])
        prov = st.get("prov", "其他").strip() or "其他"
        if not name or cid <= 0 or len(name.encode("utf-8")) > 48:
            dropped.append((name, "空/超限"))
            continue
        if all(c in cs for c in name) and all(c in cs for c in prov):
            keep.append({"name": name, "cid": cid, "prov": prov})
        else:
            bad = "".join(c for c in name + prov if c not in cs)
            dropped.append((name, "字库外字:" + bad))

    print("[gen_qtfm] ver=%s 入库 %d 台, 丢弃 %d 台" % (ver, len(keep), len(dropped)))
    for name, why in dropped:
        print("[gen_qtfm]   丢弃: %s (%s)" % (name, why))
    if len(keep) < MIN_STATIONS:
        print("[gen_qtfm] 低于下限 %d 台，拒绝生成（方案 §7）" % MIN_STATIONS)
        sys.exit(1)

    # 分组：按首现顺序（curated 制备脚本保证分类序=蜻蜓官方 classes 序，资讯台置顶）
    cat_order = []
    for st in keep:
        if st["prov"] not in cat_order:
            cat_order.append(st["prov"])

    cats, grouped = [], []
    for cname in cat_order:
        members = [st for st in keep if st["prov"] == cname]
        cats.append({"name": cname, "off": len(grouped), "cnt": len(members)})
        grouped.extend(members)

    max_cat_stn = max(c["cnt"] for c in cats)
    print("[gen_qtfm] 分类 %d 个，最大分类 %d 台" % (len(cats), max_cat_stn))

    lines = []
    lines.append("/* QTFM 内置台表（自动生成：python tools/gen_qtfm_stations.py，勿手改）\n")
    lines.append(" * 来源 tools/qtfm_curated.json（逐台存活实测 200 + 字库自检，方案 §7/附录 B）。\n")
    lines.append(" * v2 按省分类组织（用户定案 2026-10-02）：虚拟类 idx = NRC_QTFM_CAT + i 直查 QTFM_CATS。\n")
    lines.append(" * QTFM_VER 仅诊断用（串口打印），不做设备侧比对（互审 P2-1）。\n")
    lines.append(" */\n")
    lines.append("#pragma once\n")
    lines.append("#include <stdint.h>\n\n")
    lines.append('#define QTFM_VER "%s"\n' % ver)
    lines.append("#define QTFM_CAT_N %d\n" % len(cats))
    lines.append("#define QTFM_STN_N %d\n" % len(grouped))
    lines.append('#define QTFM_URL_TPL "http://lhttp.qingting.fm/live/%u/64k.mp3"\n\n')
    lines.append("typedef struct\n{\n    const char *name;\n    uint32_t cid;\n} QtfmStn;\n\n")
    lines.append("typedef struct\n{\n    const char *name;\n    uint16_t off; /* QTFM_STATIONS 起始偏移 */\n")
    lines.append("    uint16_t cnt; /* 台数 */\n} QtfmCat;\n\n")
    lines.append("static const QtfmStn QTFM_STATIONS[QTFM_STN_N] = {\n")
    for st in grouped:
        lines.append('    {"%s", %du},\n' % (cstr(st["name"]), st["cid"]))
    lines.append("};\n\n")
    lines.append("static const QtfmCat QTFM_CATS[QTFM_CAT_N] = {\n")
    for c in cats:
        lines.append('    {"%s", %du, %du},\n' % (cstr(c["name"]), c["off"], c["cnt"]))
    lines.append("};\n")

    io.open(OUT, "w", encoding="utf-8", newline="\n").write("".join(lines))
    print("[gen_qtfm] 已写 %s" % os.path.relpath(OUT, ROOT))


if __name__ == "__main__":
    main()

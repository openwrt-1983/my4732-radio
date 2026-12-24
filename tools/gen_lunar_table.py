#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""gen_lunar_table.py — 生成农历/节气数据表（lib/LunarCal/LunarTable.h，生成物勿手改）

数据来源（均已落盘 tools/weather_icons_src/）：
  lunar_info.txt   201 项 0x 编码（1900-2100 农历年信息，位编码见 LunarCal.cpp）
  sl/package/      solarlunar 3.1.0（MIT）npm 包，lTermInfo 每年 30 hex 字符
编码（已对 2026 全年 24 节气解码验证）：
  每年 6 组 × 5 hex → 6 位十进制 = [月1节气日(1位)][月1中气日(2位)][月2节气日(1位)][月2中气日(2位)]
  组 k 覆盖公历月 2k+1 与 2k+2；即 24 节气日按序小寒→冬至，月 = (n+1)/2
重新生成：python tools/gen_lunar_table.py
"""
import os
import re

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
SRC_LUNAR = os.path.join(ROOT, "tools", "weather_icons_src", "lunar_info.txt")
SRC_JS = os.path.join(ROOT, "tools", "weather_icons_src", "sl", "package", "dist", "solarlunar.esm.js")
OUT = os.path.join(ROOT, "lib", "LunarCal", "LunarTable.h")

def main():
    lunar = [v.strip() for v in open(SRC_LUNAR).read().split(",") if v.strip()]
    assert len(lunar) == 201, "lunar_info 条目应为 201，实际 %d" % len(lunar)

    js = open(SRC_JS, encoding="utf-8").read()
    m = re.search(r"lTermInfo\s*[:=]\s*\[([^\]]*)\]", js, re.S)
    terms = re.findall(r"'([0-9a-fA-F]{30})'", m.group(1))
    assert len(terms) == 201, "lTermInfo 条目应为 201，实际 %d" % len(terms)

    lines = []
    lines.append("/**")
    lines.append(" * @file LunarTable.h")
    lines.append(" * @brief 农历/节气数据表（tools/gen_lunar_table.py 自动生成——勿手改）")
    lines.append(" *")
    lines.append(" * 数据源：solarlunar 3.1.0（MIT，registry.npmmirror.com）之 lunarInfo/lTermInfo；")
    lines.append(" * 覆盖 1900-2100。lTermInfo 位编码解码规则见生成器头注释（2026 全年验证）。")
    lines.append(" */")
    lines.append("#pragma once")
    lines.append("#include <stdint.h>")
    lines.append("")
    lines.append("/* 农历年信息（1900-2100）：低 4 位闰月月份(0=无闰)，0x8000>>i 为第 i+1 月大月(30天)，")
    lines.append(" * 0x10000 位闰月大小(1=30天)；详见 LunarCal.cpp lunarYearDays */")
    lines.append("static const uint32_t LUNAR_INFO[201] = {")
    for i in range(0, 201, 8):
        lines.append("    " + ", ".join(lunar[i:i + 8]) + ",")
    lines.append("};")
    lines.append("")
    lines.append("/* 节气日表：每年 15 字节 = 6 组 ×(5 hex→6 位十进制)；组 k 覆盖公历月 2k+1/2k+2 */")
    lines.append("static const char LTERM_HEX[201][31] = {")
    for i in range(0, 201, 4):
        lines.append("    " + ", ".join('"%s"' % t for t in terms[i:i + 4]) + ",")
    lines.append("};")
    lines.append("")
    open(OUT, "w", encoding="utf-8", newline="\n").write("\n".join(lines))
    print("[OK] 生成", OUT, "（lunar %d 项 + lterm %d 年）" % (len(lunar), len(terms)))

if __name__ == "__main__":
    main()

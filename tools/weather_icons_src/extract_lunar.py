# -*- coding: utf-8 -*-
"""从 solarlunar 包提取 lunarInfo 农历数据表（1900-2100）供 LunarCal 生成"""
import re

s = open("sl/package/dist/solarlunar.esm.js", encoding="utf-8").read()
m = re.search(r"lunarInfo\s*[:=]\s*\[([^\]]+)\]", s)
print("找到 lunarInfo:", bool(m))
if m:
    vals = re.findall(r"0x[0-9a-fA-F]+|\d+", m.group(1))
    print("条目数:", len(vals))
    print("首5:", vals[:5], "尾3:", vals[-3:])
    open("lunar_info.txt", "w").write(",".join(vals))
    print("已存 lunar_info.txt")

t = re.search(r"sTermInfo\s*[:=]\s*['\"]([0-9a-f]+)['\"]", s)
print("找到 sTermInfo:", bool(t), len(t.group(1)) if t else 0)
if t:
    open("sterm_info.txt", "w").write(t.group(1))
    print("已存 sterm_info.txt")

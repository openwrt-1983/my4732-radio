# -*- coding: utf-8 -*-
"""列出 u8g2 字体源 BDF，筛选适合时钟的候选。"""
import json
import sys
import urllib.request

url = "https://api.github.com/repos/olikraus/u8g2/contents/tools/font/build"
req = urllib.request.Request(url, headers={"User-Agent": "font-scout"})
d = json.load(urllib.request.urlopen(req))
if isinstance(d, dict):
    print("ERR:", d.get("message"))
    sys.exit(1)
names = [x["name"] for x in d]
print("total entries:", len(names))
bdfs = [n for n in names if n.lower().endswith(".bdf")]
print("bdf files:", len(bdfs))
KEYS = ["logisoso", "freedoom", "nokia", "profont", "cour", "segment", "tenf",
        "dystop", "tivolo", "okay", "mani", "lcd", "sevenseg", "pixel", "osr",
        "m2icon", "tu", "bims", "icu", "fat", "thin", "huge", "salim", "unifont"]
for pat in KEYS:
    hits = [n for n in bdfs if pat in n.lower()]
    if hits:
        print("%-10s -> %s" % (pat, ", ".join(hits[:10])))

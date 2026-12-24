#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""真实屏幕截图 ASCII 渲染（彩色：青=#+白=W+琥珀=Y+橙=O+黄=$+其他亮=.）"""
import sys
from PIL import Image

path = sys.argv[1] if len(sys.argv) > 1 else "tools/screen_color.png"
im = Image.open(path).convert("RGB")
w, h = im.size
px = im.load()
for y in range(0, h, 4):
    row = ""
    for i in range(160):
        x = int(i / 160.0 * w)
        r, g, b = px[x, y]
        if r > 130 and r > g + 30 and r > b + 40:
            c = "Y" if g > 100 else "O"   # 琥珀/橙
        elif r > 160 and g > 130 and b < 110:
            c = "$"                        # 黄 RSSI
        elif g > 110 and b > 130 and r < g + 20:
            c = "#"                        # 青
        elif r > 180 and g > 180 and b > 180:
            c = "W"                        # 白
        elif r > 60 or g > 60 or b > 60:
            c = "."
        elif r > 25 or g > 25 or b > 25:
            c = ","
        else:
            c = " "
        row += c
    print("%3d %s" % (y, row))

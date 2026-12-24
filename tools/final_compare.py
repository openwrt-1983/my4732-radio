#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""最终像素校准：设备真实渲染（screen_final.png）vs 参照图 逐区域对比。
输出：并排图 + 逐元素差异清单（位置/大小/颜色）。"""
import sys
from PIL import Image, ImageDraw

ours = Image.open("tools/screen_final.png").convert("RGB")
ref = Image.open(sys.argv[1]).convert("RGB").resize((320, 170))


def region_stats(im, x0, y0, x1, y1):
    """区域非黑像素数、质心、平均色"""
    px = im.load()
    n = 0
    cx = cy = 0.0
    rs = gs = bs = 0
    for y in range(y0, y1):
        for x in range(x0, x1):
            r, g, b = px[x, y]
            if r > 40 or g > 40 or b > 40:
                n += 1
                cx += x
                cy += y
                rs += r
                gs += g
                bs += b
    if n == 0:
        return 0, (0, 0), (0, 0, 0)
    return n, (int(cx / n), int(cy / n)), (rs // n, gs // n, bs // n)


REGIONS = [
    ("顶栏左(波段块) x0-110", 0, 0, 110, 30),
    ("顶栏中(时钟区) x110-210", 110, 0, 210, 30),
    ("顶栏右(音量RSSI) x210-320", 210, 0, 320, 30),
    ("频率区 x0-230 y30-95", 0, 30, 230, 95),
    ("单位/立体声 x180-240 y30-100", 180, 30, 240, 100),
    ("台名区 x0-240 y95-135", 0, 95, 240, 135),
    ("右信息块 x240-320 y30-135", 240, 30, 320, 135),
    ("刻度尺 y135-170", 0, 135, 320, 170),
]

print("%-28s %-26s %-26s" % ("区域", "参照(数量/质心/色)", "我方(数量/质心/色)"))
print("-" * 84)
for name, x0, y0, x1, y1 in REGIONS:
    rn, rc, rcol = region_stats(ref, x0, y0, x1, y1)
    on, oc, ocol = region_stats(ours, x0, y0, x1, y1)
    print("%-28s %-26s %-26s" % (
        name,
        "%d (%d,%d) %02X%02X%02X" % (rn, rc[0], rc[1], *rcol),
        "%d (%d,%d) %02X%02X%02X" % (on, oc[0], oc[1], *ocol)))

# 并排保存
canvas = Image.new("RGB", (650, 170), (40, 40, 40))
d = ImageDraw.Draw(canvas)
canvas.paste(ref, (0, 0))
canvas.paste(ours, (330, 0))
d.text((2, 2), "REF", fill=(255, 255, 0))
d.text((332, 2), "OURS", fill=(255, 255, 0))
canvas.save("tools/final_compare.png")
print("\nsaved tools/final_compare.png (左=参照 右=设备真实渲染)")

#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""参考效果图程序化测量：色块边界、主色取样（照片有透视，结果按比例映射 320x170）"""
from PIL import Image

REF = r'C:\Users\ieomk\.zcode\cli\image-cache\sess_15ff539a-eaa7-4880-b5bd-c03d69ee6b9b\image-0fdc2208f68ad3fe075e0f7035000066.png'
im = Image.open(REF).convert('RGB')
w, h = im.size
px = im.load()

def is_cyan(c):
    r, g, b = c
    return b > 150 and g > 120 and r < 120

def is_yellow(c):
    r, g, b = c
    return r > 160 and g > 120 and b < 100

def is_orange(c):
    r, g, b = c
    return r > 170 and 60 < g < 160 and b < 80

def is_white(c):
    r, g, b = c
    return r > 190 and g > 190 and b > 190

# 1) 顶栏：逐行统计青色/黄色像素数，找块带 y 范围
print('== 顶栏行扫描（青/黄像素数） ==')
for y in range(0, h // 3, 2):
    nc = sum(1 for x in range(w) if is_cyan(px[x, y]))
    ny = sum(1 for x in range(w) if is_yellow(px[x, y]))
    if nc + ny > 20:
        print(f'y={y} cyan={nc} yellow={ny}')

# 2) 顶栏块带中间行：逐列找青/黄块边界
print('== 顶栏列扫描（取块带中线） ==')
# 由行扫描确定块带后取中线，这里先用 y=35 附近
for yy in (30, 35, 40):
    runs = []
    cur = None
    for x in range(w):
        c = px[x, yy]
        t = 'C' if is_cyan(c) else ('Y' if is_yellow(c) else '.')
        if cur and cur[0] == t:
            cur[2] = x
        else:
            if cur and cur[0] != '.' and cur[2] - cur[1] > 4:
                runs.append(cur)
            cur = [t, x, x]
    if cur and cur[0] != '.' and cur[2] - cur[1] > 4:
        runs.append(cur)
    print(f'y={yy}:', [(t, a, b) for t, a, b in runs])

# 3) 主色取样
print('== 颜色取样 ==')
samples = {
    'FM块青': (95, 35), 'VHF块黄': (45, 35), '时钟块青': (200, 35),
    'SNR标签橙': None, 'RSSI值底': None,
}
print('FM块', px[95, 35], 'VHF块', px[45, 35])

# 4) 右侧信息块：橙色标签单元格 x/y 范围
print('== 信息块橙标签行扫描 ==')
for y in range(h // 4, h, 2):
    no = sum(1 for x in range(w * 2 // 3, w) if is_orange(px[x, y]))
    nc = sum(1 for x in range(w * 2 // 3, w) if is_cyan(px[x, y]))
    if no > 8 or nc > 30:
        print(f'y={y} orange={no} cyan={nc}')

# 5) 频率白色数字 bbox（左 2/3、顶栏以下、刻度以上）
print('== 频率白字 bbox ==')
minx, miny, maxx, maxy = w, h, 0, 0
for y in range(h // 3, h * 4 // 5):
    for x in range(0, w * 2 // 3):
        if is_white(px[x, y]):
            minx, miny = min(minx, x), min(miny, y)
            maxx, maxy = max(maxx, x), max(maxy, y)
print('white bbox:', minx, miny, maxx, maxy, '→ 屏幕比例',
      round(minx / w * 320), round(miny / h * 170), round(maxx / w * 320), round(maxy / h * 170))

# 6) RDS 台名青字 bbox（频率下方）
print('== RDS 青字 bbox ==')
minx, miny, maxx, maxy = w, h, 0, 0
for y in range(h // 2, h * 9 // 10):
    for x in range(0, w * 2 // 3):
        if is_cyan(px[x, y]):
            minx, miny = min(minx, x), min(miny, y)
            maxx, maxy = max(maxx, x), max(maxy, y)
print('rds bbox:', minx, miny, maxx, maxy, '→ 屏幕',
      round(minx / w * 320), round(miny / h * 170), round(maxx / w * 320), round(maxy / h * 170))

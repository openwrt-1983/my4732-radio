#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""第二轮参考图（101.40 FM / 1566 MW / 94.50 FM）程序化测量：
顶栏块分布、电池图标黄填充、SNR/RSSI 值格填充条、BW/STEP 单块、刻度几何"""
from PIL import Image

M = r'C:\Users\ieomk\.zcode\cli\image-cache\sess_15ff539a-eaa7-4880-b5bd-c03d69ee6b9b'
PHOTOS = {
    'FM101.40': M + r'\image-7679cf6cd81fd9546c0d3216bb6af2c3.png',
    'MW1566':   M + r'\image-794ebf147dcb95a56a5efb82d12af92b.png',
    'FM94.50':  M + r'\image-0fdc2208f68ad3fe075e0f7035000066.png',
}

def bright(c, th=200):
    return sum(c) > th

def cyan(c):
    return c[2] > 140 and c[1] > 120 and c[0] < 130

def yellow(c):
    r, g, b = c
    return r > 150 and g > 110 and b < 130 and r >= g - 30

def grayish(c):
    r, g, b = c
    return abs(r - g) < 40 and abs(g - b) < 40 and 90 < r < 210

for name, path in PHOTOS.items():
    im = Image.open(path).convert('RGB')
    w, h = im.size
    px = im.load()
    print('=' * 20, name, w, h)

    # 顶栏块带：找青色/黄色像素最多的行区间
    best_rows = []
    for y in range(0, int(h * 0.30)):
        n = sum(1 for x in range(w) if cyan(px[x, y]) or yellow(px[x, y]))
        best_rows.append((n, y))
    band = [y for n, y in best_rows if n > w * 0.25]
    if band:
        y0, y1 = min(band), max(band)
        ym = (y0 + y1) // 2
        print(f'顶栏块带 y={y0}..{y1} (h={y1-y0+1}) 中线 y={ym}')
        # 列扫描：色块 run（含黑色文字造成的洞，用「亮块或黑字」合并：找相邻亮块的 gap）
        runs = []
        cur = None
        for x in range(w):
            c = px[x, ym]
            lit = cyan(c) or yellow(c) or bright(c, 150)
            if lit:
                if cur is None:
                    cur = [x, x]
                else:
                    # 洞宽 > 8 视为块分隔
                    if x - cur[1] > 8:
                        runs.append(tuple(cur))
                        cur = [x, x]
                    else:
                        cur[1] = x
        if cur:
            runs.append(tuple(cur))
        runs = [r for r in runs if r[1] - r[0] > 8]
        print('顶栏块 x 范围:', runs)
        gaps = [runs[i+1][0] - runs[i][1] for i in range(len(runs)-1)]
        print('块间隙:', gaps)

    # 电池块：顶栏最右块的黄像素范围
    if band:
        ym = (y0 + y1) // 2
        right_x = max(r[1] for r in runs)
        ys = [(x, px[x, ym]) for x in range(runs[-1][0] - 5, min(w, runs[-1][1] + 6))]
        yellows = [x for x, c in ys if yellow(c)]
        print('最右块', runs[-1], '黄像素 x:', (min(yellows), max(yellows)) if yellows else '无')

    # 右侧信息块（x 右侧 1/4）逐行找行带 + 行内配色
    xa = int(w * 0.70)
    rows = []
    inrow = False
    for y in range(int(h * 0.25), int(h * 0.85)):
        n = sum(1 for x in range(xa, w) if cyan(px[x, y]) or yellow(px[x, y]) or bright(px[x, y], 260))
        if n > (w - xa) * 0.30 and not inrow:
            inrow, ry0 = True, y
        elif n <= (w - xa) * 0.30 and inrow:
            inrow = False
            rows.append((ry0, y - 1))
    print('信息块行带:', rows)
    for i, (ry0, ry1) in enumerate(rows[:4]):
        ym = (ry0 + ry1) // 2
        cols = []
        for x in range(xa, w - 2, 3):
            c = px[x, ym]
            tag = 'Y' if yellow(c) else ('C' if cyan(c) else ('G' if grayish(c) else ('W' if bright(c, 200) else '.')))
            cols.append(tag)
        print(f'  行{i} y={ry0}..{ry1}:', ''.join(cols))

    # 刻度区：底部区域逐列 tick 高度（亮像素自底向上的连续高度）
    print('刻度区（自底向上连续亮像素高度，取样间隔 4px）:')
    ys_bottom = None
    for y in range(h - 1, int(h * 0.80), -1):
        n = sum(1 for x in range(0, int(w * 0.8)) if bright(px[x, y], 200) or cyan(px[x, y]))
        if n > 5:
            ys_bottom = y
            break
    print('  最底有刻度像素的行 y =', ys_bottom)
    if ys_bottom:
        heights = {}
        for x in range(5, int(w * 0.8), 2):
            hh = 0
            y = ys_bottom
            while y > 0 and (bright(px[x, y], 200) or cyan(px[x, y])):
                hh += 1
                y -= 1
            if hh > 1:
                heights[x] = hh
        hset = sorted(set(heights.values()))
        print('  刻度高度分布:', hset, ' 样本数', len(heights))

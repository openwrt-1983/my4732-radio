#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""参考图定点取色（避开文字笔画，取块底色）+ 信息块几何定位"""
from PIL import Image

REF = r'C:\Users\ieomk\.zcode\cli\image-cache\sess_15ff539a-eaa7-4880-b5bd-c03d69ee6b9b\image-0fdc2208f68ad3fe075e0f7035000066.png'
im = Image.open(REF).convert('RGB')
w, h = im.size
px = im.load()

def hexs(c):
    return '0x%02X%02X%02X' % c

# 顶栏各块底色取样（多点取众数避开黑字）
def region_mode(x0, y0, x1, y1, pred=None):
    from collections import Counter
    cnt = Counter()
    for y in range(y0, y1):
        for x in range(x0, x1):
            c = px[x, y]
            if pred is None or pred(c):
                cnt[c] += 1
    if not cnt:
        return None
    return cnt.most_common(1)[0][0]

bright = lambda c: sum(c) > 240
print('VHF黄块底:', hexs(region_mode(24, 26, 60, 48, bright)))
print('FM青块底:', hexs(region_mode(84, 26, 118, 48, bright)))
print('时钟块底:', hexs(region_mode(176, 26, 216, 48, bright)))
print('音量块底:', hexs(region_mode(240, 26, 262, 48, bright)))
print('电池块底:', hexs(region_mode(300, 26, 320, 48, bright)))
print('电池块右缘(黄条?):', hexs(px[385, 35]), hexs(px[390, 35]), hexs(px[393, 35]))

# 右侧信息块：四行的 y 范围（在 x 305..395 内找亮色行带）
print('== 信息块行带 ==')
rows = []
inrow = False
for y in range(60, 200):
    nb = sum(1 for x in range(300, 400) if sum(px[x, y]) > 240)
    if nb > 30 and not inrow:
        inrow, y0 = True, y
    elif nb <= 30 and inrow:
        inrow = False
        rows.append((y0, y - 1))
print('行带(y0,y1):', rows)
for i, (y0, y1) in enumerate(rows[:4]):
    ym = (y0 + y1) // 2
    # 从右向左找块左边界
    xs = [x for x in range(280, 410) if sum(px[x, ym]) > 240]
    if xs:
        print(f'行{i} y={y0}..{y1} x={min(xs)}..{max(xs)}',
              '标签底色', hexs(region_mode(min(xs), y0 + 2, min(xs) + 30, y1 - 1, bright)),
              '值底色', hexs(region_mode(max(xs) - 30, y0 + 2, max(xs), y1 - 1)))

# 刻度尺：橙色指针位置与高度
print('== 橙指针 ==')
for y in range(180, 234):
    no = [x for x in range(100, 300) if px[x, y][0] > 180 and 60 < px[x, y][1] < 160 and px[x, y][2] < 90]
    if no:
        print(f'y={y} orange x={min(no)}..{max(no)}')
        break
ys = [y for y in range(150, 234) if px[196, y][0] > 180 and 60 < px[196, y][1] < 160 and px[196, y][2] < 90]
print('指针 x=196 处 y 范围:', min(ys) if ys else '-', max(ys) if ys else '-')

# 菜单态参考图取色（photo2: band 菜单）
REF2 = r'C:\Users\ieomk\.zcode\cli\image-cache\sess_15ff539a-eaa7-4880-b5bd-c03d69ee6b9b\image-29a264b19e81cd6f87d6be0e0d637321.png'
im2 = Image.open(REF2).convert('RGB')
px2 = im2.load()
w2, h2 = im2.size
print('== 菜单参考图 ==', w2, h2)
# 菜单面板在左上区域：取样面板底/选中行底
print('面板底:', hexs(region_mode(60, 80, 140, 100, bright)) if False else hexs(px2[100, 95]))
print('选中行底(VHF行):', hexs(px2[100, 130]), hexs(px2[120, 132]))
print('普通行字区:', hexs(px2[100, 70]))

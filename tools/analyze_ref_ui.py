#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""效果图像素级分析：提取尺寸、主色簇、按行/列的元素密度分布与关键区域采样。
用法：python tools/analyze_ref_ui.py <图片路径> [更多图片...]
"""
import sys
from PIL import Image
from collections import Counter


def region_label(px, w, h, x0, y0, x1, y1):
    """区域主要非背景色簇"""
    c = Counter()
    for y in range(y0, min(y1, h)):
        for x in range(x0, min(x1, w)):
            r, g, b = px[x, y][:3]
            # 忽略近黑背景
            if r < 40 and g < 40 and b < 40:
                continue
            # 量化到 32 级聚类
            c[(r >> 5 << 5, g >> 5 << 5, b >> 5 << 5)] += 1
    return c.most_common(6)


def analyze(path):
    im = Image.open(path).convert("RGB")
    w, h = im.size
    px = im.load()
    print("=" * 70)
    print("文件: %s  尺寸: %dx%d" % (path.split("\\")[-1].split("/")[-1], w, h))

    # 全图主色
    allc = Counter()
    for y in range(0, h, 2):
        for x in range(0, w, 2):
            r, g, b = px[x, y]
            allc[(r >> 4 << 4, g >> 4 << 4, b >> 4 << 4)] += 1
    print("全图主色簇:", [(("#%02X%02X%02X" % c), n) for c, n in allc.most_common(8)])

    # 分区：顶栏 / 频率区 / 中部 / 右侧列 / 底部刻度
    regions = [
        ("顶栏 y0-34", 0, 0, w, 34),
        ("左上 x0-120,y0-34", 0, 0, 120, 34),
        ("右上 x200-320,y0-34", 200, 0, 320, 34),
        ("频率区 x0-240,y34-112", 0, 34, 240, 112),
        ("台名区 y96-140", 0, 96, 240, 140),
        ("右列 x240-320,y34-140", 240, 34, 320, 140),
        ("刻度区 y140-170", 0, 140, 320, 170),
        ("左下菜单区 x0-120,y40-150", 0, 40, 120, 150),
    ]
    for name, x0, y0, x1, y1 in regions:
        cl = region_label(px, w, h, x0, y0, x1, y1)
        print("  %-24s" % name, [(("#%02X%02X%02X" % c), n) for c, n in cl[:4]])

    # 行密度剖面（非背景像素数/行），找元素带
    bands = []
    for y in range(h):
        n = 0
        for x in range(0, w, 3):
            r, g, b = px[x, y]
            if r > 50 or g > 50 or b > 50:
                n += 1
        bands.append(n)
    # 压缩输出：每 10 行一行摘要
    print("行密度(每10行均值, 非背景):")
    for y0 in range(0, h, 10):
        seg = bands[y0:y0 + 10]
        avg = sum(seg) // len(seg)
        bar = "#" * min(avg // 2, 60)
        print("  y%-3d %3d %s" % (y0, avg, bar))

    # 橙色指针定位（R>180 且 G<120 且 B<80）
    ox = [x for y in range(130, h) for x in range(0, w, 2)
          if px[x, y][0] > 180 and px[x, y][1] < 120 and px[x, y][2] < 80]
    if ox:
        print("橙色像素 X 范围: %d~%d (中心≈%d)" % (min(ox), max(ox), (min(ox) + max(ox)) // 2))


if __name__ == "__main__":
    for p in sys.argv[1:]:
        try:
            analyze(p)
        except Exception as ex:
            print("失败:", p, ex)

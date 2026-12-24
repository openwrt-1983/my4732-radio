#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""顶栏/主区 ASCII 渲染：提取模式图标形状与布局结构"""
from PIL import Image

IMGS = [
    ("a(453x253)", "C:/Users/ieomk/.zcode/cli/image-cache/sess_15ff539a-eaa7-4880-b5bd-c03d69ee6b9b/image-02c694fe6633165611ba49cb8903cfa9.png"),
    ("b(413x214)", "C:/Users/ieomk/.zcode/cli/image-cache/sess_15ff539a-eaa7-4880-b5bd-c03d69ee6b9b/image-b46ea850a973023f626d75929a607fed.png"),
    ("c(450x241)", "C:/Users/ieomk/.zcode/cli/image-cache/sess_15ff539a-eaa7-4880-b5bd-c03d69ee6b9b/image-65aa459262221c27a09c08a10a2f2583.png"),
    ("d(377x208)", "C:/Users/ieomk/.zcode/cli/image-cache/sess_15ff539a-eaa7-4880-b5bd-c03d69ee6b9b/image-d0de8ae48be7c133213c52491346c97c.png"),
    ("e(440x238)", "C:/Users/ieomk/.zcode/cli/image-cache/sess_15ff539a-eaa7-4880-b5bd-c03d69ee6b9b/image-29a264b19e81cd6f87d6be0e0d637321.png"),
    ("f(319x173)", "C:/Users/ieomk/.zcode/cli/image-cache/sess_15ff539a-eaa7-4880-b5bd-c03d69ee6b9b/image-97efa8b408aaa696af987fd336d9753a.png"),
]


def cls(r, g, b):
    if r > 50 and r > g + 40 and r > b + 60:
        return "Y"  # 琥珀/黄
    if r > 160 and g > 90 and b < 90:
        return "O"  # 橙（指针）
    if g > 100 and b > 100 and r < g - 30:
        return "#"  # 青
    if g > 60 and b > 140 and r < 80:
        return "B"  # 蓝（扫描带）
    if r > 150 and g > 150 and b > 150:
        return "W"  # 白
    if r > 45 or g > 45 or b > 45:
        return "."  # 暗灰
    return " "


def render(path, y0f, y1f, cols=120, stepf=2):
    im = Image.open(path).convert("RGB")
    w, h = im.size
    px = im.load()
    out = []
    y0, y1 = int(y0f * h), int(y1f * h)
    step = max(1, int(stepf * h / 170.0))
    for y in range(y0, y1, step):
        row = ""
        for i in range(cols):
            x = int(i / float(cols) * w)
            row += cls(*px[x, y][:3])
        out.append("  " + row)
    return out


for name, path in IMGS:
    print("=" * 62)
    print(name)
    print("-- 顶栏 (y 4%~20%) --")
    for line in render(path, 0.04, 0.20):
        print(line)
    print("-- 主区中部 (y 30%~75%, 每4%一行) --")
    im = Image.open(path)
    h = im.size[1]
    rows = render(path, 0.30, 0.76, stepf=8)
    for line in rows:
        print(line)

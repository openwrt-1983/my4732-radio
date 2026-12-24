#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""sim/main.cpp 跑完场景后 frame.raw → PNG（调用方已生成各场景 raw？——不，sim 每次覆盖）
此处改为读取调用方保存的 raw。"""
import sys
from PIL import Image

W, H = 320, 170
src = sys.argv[1]
out = sys.argv[2]
data = open(src, "rb").read()
im = Image.new("RGB", (W, H))
px = im.load()
for y in range(H):
    for x in range(W):
        i = (y * W + x) * 2
        p = data[i] | (data[i + 1] << 8)
        px[x, y] = (((p >> 11) & 0x1F) << 3, ((p >> 5) & 0x3F) << 2, (p & 0x1F) << 3)
im.save(out)
print("saved", out)

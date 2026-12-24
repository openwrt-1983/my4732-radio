#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""frame.raw (RGB565) → PNG
用法：python tools/raw2png.py [输入.raw] [输出.png]
    缺省输入 sim/frame.raw、输出 sim/sim_out.png（v3 修：原 :19 无条件覆盖 out，
    带两参调用会把 PNG 存进 .raw 路径）"""
import sys
from PIL import Image

W, H = 320, 170
args = [a for a in sys.argv[1:]]
raw_path = "sim/frame.raw"
out = "sim/sim_out.png"
if args and args[0].endswith(".raw"):
    raw_path = args.pop(0)
if args and args[-1].endswith(".png"):
    out = args.pop()

data = open(raw_path, "rb").read()
im = Image.new("RGB", (W, H))
px = im.load()
for y in range(H):
    for x in range(W):
        i = (y * W + x) * 2
        p = data[i] | (data[i + 1] << 8)
        px[x, y] = (((p >> 11) & 0x1F) << 3, ((p >> 5) & 0x3F) << 2, (p & 0x1F) << 3)
im.save(out)
print("saved", out)

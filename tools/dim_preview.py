#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""变暗观感预览（docs/亮度变暗方案.md §7.2）

frame.raw (RGB565) 原图与"闲置变暗后"左右拼接对比。背光降到 B'=kB 发生在
线性光域，而码值是 sRGB gamma 编码，等效码值缩放因子 = k^(1/2.2)——
k=10% 时 ≈0.351（直接 ×0.10 等效背光仅 0.1^2.2≈0.6%，偏暗 16 倍，互审 P1-1）。
注意：预览是相对对比参考，绝对观感以真机实拍为准（LED 背光低灰非线性不可复现）。

用法：python tools/dim_preview.py [输入.raw] [输出.png] [背光百分比]
    缺省 sim/frame.raw / sim/shot_dim_compare.png / 10
"""
import sys
from PIL import Image, ImageDraw, ImageFont

W, H = 320, 170
SCALE = 2

raw_path = out = None
pct = 10
rest = []
for a in sys.argv[1:]:
    if a.endswith(".raw"):
        raw_path = a
    elif a.endswith(".png"):
        out = a
    else:
        rest.append(a)
raw_path = raw_path or "sim/frame.raw"
out = out or "sim/shot_dim_compare.png"
if rest:
    pct = int(rest[0])
if not (0 < pct <= 100):
    raise SystemExit("背光百分比须在 1..100")

gamma_k = (pct / 100.0) ** (1.0 / 2.2)  # 线性光域 k → sRGB 码值域缩放因子

data = open(raw_path, "rb").read()
src = Image.new("RGB", (W, H))
px = src.load()
for y in range(H):
    for x in range(W):
        i = (y * W + x) * 2
        p = data[i] | (data[i + 1] << 8)
        px[x, y] = (((p >> 11) & 0x1F) << 3, ((p >> 5) & 0x3F) << 2, (p & 0x1F) << 3)

dim = src.point(lambda c: int(round(c * gamma_k)))

big_w, big_h = W * SCALE, H * SCALE
canvas = Image.new("RGB", (big_w * 2 + 24, big_h + 40), (24, 24, 32))
canvas.paste(src.resize((big_w, big_h), Image.NEAREST), (0, 40))
canvas.paste(dim.resize((big_w, big_h), Image.NEAREST), (big_w + 24, 40))
d = ImageDraw.Draw(canvas)
font = None
for fp in ("C:/Windows/Fonts/msyh.ttc", "C:/Windows/Fonts/simhei.ttf"):
    try:
        font = ImageFont.truetype(fp, 22)
        break
    except Exception:
        continue
if font is None:
    font = ImageFont.load_default()
d.text((8, 8), "当前亮度", fill=(255, 255, 255), font=font)
d.text((big_w + 32, 8), "闲置变暗后（背光 10%）", fill=(255, 179, 0), font=font)
canvas.save(out)
print("saved %s (k=%.3f)" % (out, gamma_k))

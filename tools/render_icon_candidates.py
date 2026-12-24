#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""从 tabler CSS 提取指定图标码点，用 PIL 渲染候选图标对照图（青色，深底）"""
import re
import io
from PIL import Image, ImageDraw, ImageFont

CSS = 'tools/icons/tabler/package/dist/tabler-icons.css'
TTF = 'tools/icons/tabler/package/dist/fonts/tabler-icons.ttf'

css = io.open(CSS, encoding='utf-8').read()
names = ['broadcast', 'radio', 'antenna', 'rss', 'wave-sine', 'stereo', 'music', 'volume']
codes = {}
for m in re.finditer(r'\.ti-([a-z0-9-]+):before\s*\{\s*content:\s*"\\([0-9a-f]+)"', css):
    if m.group(1) in names:
        codes[m.group(1)] = int(m.group(2), 16)
print('码点:', {k: hex(v) for k, v in codes.items()})

SIZE = 34
font = ImageFont.truetype(TTF, SIZE)
# 单图标渲染
tiles = []
for name, cp in codes.items():
    im = Image.new('RGB', (72, 72), (10, 20, 26))
    d = ImageDraw.Draw(im)
    d.text((36, 36), chr(cp), font=font, fill=(0, 216, 240), anchor='mm')
    tiles.append((name, im))

ref = Image.open('tools/r2_stereo2.png').convert('RGB')
ref = ref.resize((ref.width * 72 // ref.height, 72), Image.LANCZOS)

W = ref.width + 12 + sum(t[1].width + 8 for t in tiles)
sheet = Image.new('RGB', (W, 96), (10, 20, 26))
sheet.paste(ref, (0, 12))
x = ref.width + 12
d = ImageDraw.Draw(sheet)
for name, im in tiles:
    sheet.paste(im, (x, 12))
    d.text((x + 2, 84), name[:9], fill=(200, 200, 200))
    x += im.width + 8
sheet = sheet.resize((W * 2, 192), Image.LANCZOS)
sheet.save('tools/icon_candidates.png')
print('saved tools/icon_candidates.png（最左为参考图形）')

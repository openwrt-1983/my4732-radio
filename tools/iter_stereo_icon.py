#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""立体声图标迭代：bootstrap 'broadcast' 字形 + 缩小的中心点；两版布局对比
A: 自然比例（高 20）
B: 横向拉伸到 32x20
"""
from PIL import Image, ImageDraw, ImageFont

WOFF = 'tools/icons/bi/package/font/fonts/bootstrap-icons.woff'
CP = 0xf1d6
SS = 6
TH = 20

font = ImageFont.truetype(WOFF, TH * SS)
im = Image.new('L', (TH * SS * 2, TH * SS * 2), 0)
d = ImageDraw.Draw(im)
d.text((im.width // 2, im.height // 2), chr(CP), font=font, fill=255, anchor='mm')
glyph = im.crop(im.getbbox())
print('glyph', glyph.size, 'aspect', glyph.width / glyph.height)

def build(width):
    flat = glyph.resize((width * SS, TH * SS), Image.LANCZOS).resize((width, TH), Image.LANCZOS)
    # 缩小中心点：清掉中心 9x9（超采样坐标），画小圆点 d=5
    big = glyph.resize((width * SS, TH * SS), Image.LANCZOS)
    cw, ch = big.size
    bx = cw // 2
    by = ch // 2
    d2 = ImageDraw.Draw(big)
    d2.rectangle([bx - 3 * SS, by - 3 * SS, bx + 3 * SS, by + 3 * SS], fill=0)
    r = 2.5 * SS
    d2.ellipse([bx - r, by - r, bx + r, by + r], fill=255)
    return big.resize((width, TH), Image.LANCZOS)

A = build(27)
B = build(32)

ref = Image.open('tools/r2_stereo2.png').convert('RGB').crop((25, 10, 255, 140))
ref = ref.resize((38 * 6, 22 * 6), Image.LANCZOS)

def to_rgb(img):
    bg = Image.new('RGB', img.size, (0, 0, 0))
    cyan = Image.new('RGBA', img.size, (0, 0xD8, 0xF0, 255))
    rgba = Image.composite(cyan, Image.new('RGBA', img.size, (0, 0, 0, 0)), img)
    bg.paste(rgba, (0, 0), rgba)
    return bg.resize((img.width * 6, img.height * 6), Image.NEAREST)

tiles = [ref, to_rgb(A), to_rgb(B)]
W = 8 + sum(t.width + 12 for t in tiles)
H = max(t.height for t in tiles) + 16
sheet = Image.new('RGB', (W, H), (10, 20, 26))
x = 8
for t in tiles:
    sheet.paste(t, (x, 8))
    x += t.width + 12
sheet.save('tools/icons/stereo_iter.png')
A.save('tools/icons/stereo_A.png')
B.save('tools/icons/stereo_B.png')
print('saved tools/icons/stereo_iter.png（左参考 / 中A自然27x20 / 右B拉伸32x20）')

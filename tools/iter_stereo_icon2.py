#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""立体声图标：加描边增粗迭代（C=+0.5px / D=+1px）"""
from PIL import Image, ImageDraw, ImageFont

WOFF = 'tools/icons/bi/package/font/fonts/bootstrap-icons.woff'
CP = 0xf1d6
SS = 6
TH = 20
W = 30

ref = Image.open('tools/r2_stereo2.png').convert('RGB').crop((25, 10, 255, 140))
ref = ref.resize((38 * 6, 22 * 6), Image.LANCZOS)

def build(stroke):
    font = ImageFont.truetype(WOFF, TH * SS)
    im = Image.new('L', (TH * SS * 2, TH * SS * 2), 0)
    d = ImageDraw.Draw(im)
    d.text((im.width // 2, im.height // 2), chr(CP), font=font, fill=255,
           stroke_width=stroke, stroke_fill=255, anchor='mm')
    glyph = im.crop(im.getbbox())
    big = glyph.resize((W * SS, TH * SS), Image.LANCZOS)
    bx, by = big.width // 2, big.height // 2
    d2 = ImageDraw.Draw(big)
    d2.rectangle([bx - 3 * SS, by - 3 * SS, bx + 3 * SS, by + 3 * SS], fill=0)
    r = 2.5 * SS
    d2.ellipse([bx - r, by - r, bx + r, by + r], fill=255)
    return big.resize((W, TH), Image.LANCZOS)

def to_rgb(img):
    cyan = Image.new('RGBA', img.size, (0, 0xD8, 0xF0, 255))
    rgba = Image.composite(cyan, Image.new('RGBA', img.size, (0, 0, 0, 0)), img)
    bg = Image.new('RGB', img.size, (0, 0, 0))
    bg.paste(rgba, (0, 0), rgba)
    return bg.resize((img.width * 6, img.height * 6), Image.NEAREST)

C = build(2)
D = build(4)
tiles = [ref, to_rgb(C), to_rgb(D)]
sheet = Image.new('RGB', (8 + sum(t.width + 12 for t in tiles), max(t.height for t in tiles) + 16), (10, 20, 26))
x = 8
for t in tiles:
    sheet.paste(t, (x, 8))
    x += t.width + 12
sheet.save('tools/icons/stereo_iter2.png')
C.save('tools/icons/stereo_C.png')
D.save('tools/icons/stereo_D.png')
print('saved（左参考 / 中C+0.33px / 右D+0.67px）')

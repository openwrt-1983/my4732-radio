#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""立体声图标生成（定稿 D 版）：bootstrap-icons 'broadcast' 字形
→ 加粗 0.67px + 缩小中心点 → 青色 RGBA PNG（30×20）→ LVGL C 位图（RGB565A8）

图标来源：Bootstrap Icons v1.13.1（MIT License），glyph U+F1D6
重新生成：python tools/make_stereo_icon.py
"""
import subprocess
import sys
from PIL import Image, ImageDraw, ImageFont

WOFF = 'tools/icons/bi/package/font/fonts/bootstrap-icons.woff'
CP = 0xf1d6
SS = 6                 # 超采样
TW, TH = 30, 20        # 目标尺寸（参考图实测约 30×20）
STROKE = 4             # 描边加粗（SS=6 下约 +0.67px）
DOT_R = 2.5            # 中心点半径（参考点比字形自带的小）

OUT_PNG = 'tools/icons/stereo_icon.png'
OUT_DIR = 'lib/RadioUI'

font = ImageFont.truetype(WOFF, TH * SS)
im = Image.new('L', (TH * SS * 2, TH * SS * 2), 0)
d = ImageDraw.Draw(im)
d.text((im.width // 2, im.height // 2), chr(CP), font=font, fill=255,
       stroke_width=STROKE, stroke_fill=255, anchor='mm')
glyph = im.crop(im.getbbox())

big = glyph.resize((TW * SS, TH * SS), Image.LANCZOS)
bx, by = big.width // 2, big.height // 2
d2 = ImageDraw.Draw(big)
d2.rectangle([bx - 3 * SS, by - 3 * SS, bx + 3 * SS, by + 3 * SS], fill=0)  # 清原中心点
r = DOT_R * SS
d2.ellipse([bx - r, by - r, bx + r, by + r], fill=255)                       # 画小圆点
alpha = big.resize((TW, TH), Image.LANCZOS)

rgba = Image.composite(Image.new('RGBA', (TW, TH), (0x00, 0xD8, 0xF0, 255)),
                       Image.new('RGBA', (TW, TH), (0, 0, 0, 0)), alpha)
rgba.save(OUT_PNG)
print('saved', OUT_PNG, rgba.size)

r = subprocess.run([sys.executable, '.pio/libdeps/lilygo-t-display-s3/lvgl/scripts/LVGLImage.py',
                    '--ofmt', 'C', '--cf', 'RGB565A8', '--name', 'stereo_icon',
                    '-o', OUT_DIR, OUT_PNG], capture_output=True, text=True)
print(r.stdout[-300:], r.stderr[-300:])
sys.exit(r.returncode)

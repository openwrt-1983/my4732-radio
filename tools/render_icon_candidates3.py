#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Bootstrap Icons 候选 + material sensors 拉伸版对照（与参考并排）"""
from PIL import Image, ImageDraw, ImageFont

BI = 'tools/icons/bi/package/font/fonts/bootstrap-icons.woff'
MI = 'tools/icons/material/package/iconfont/material-icons.woff'

CANDS = [
    ('bi-broadcast', BI, 0xf1d6),
    ('bi-soundwave', BI, 0xf57c),
    ('bi-wifi', BI, 0xf61c),
    ('bi-rss', BI, 0xf522),
    ('mi-sensors', MI, 0xe51e),
    ('mi-set-input-antenna', MI, 0xe8bf),
]

SIZE = 34
tiles = []
for name, path, cp in CANDS:
    font = ImageFont.truetype(path, SIZE)
    im = Image.new('RGB', (84, 72), (10, 20, 26))
    d = ImageDraw.Draw(im)
    d.text((42, 36), chr(cp), font=font, fill=(0, 216, 240), anchor='mm')
    tiles.append((name, im))

ref = Image.open('tools/r2_stereo2.png').convert('RGB')
ref = ref.resize((ref.width * 72 // ref.height, 72), Image.LANCZOS)

W = 8 + ref.width + 8 + len(tiles) * 92
sheet = Image.new('RGB', (W, 106), (10, 20, 26))
d = ImageDraw.Draw(sheet)
sheet.paste(ref, (8, 8))
d.text((8, 84), 'REF', fill=(255, 200, 60))
x = ref.width + 16
for name, im in tiles:
    sheet.paste(im, (x, 8))
    d.text((x, 84), name, fill=(200, 200, 200))
    x += 92
sheet = sheet.resize((W * 3, 318), Image.LANCZOS)
sheet.save('tools/icon_candidates3.png')
print('saved tools/icon_candidates3.png')

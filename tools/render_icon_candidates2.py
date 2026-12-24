#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Material 图标候选渲染对照（与参考图形并排）"""
from PIL import Image, ImageDraw, ImageFont

WOFF = 'tools/icons/material/package/iconfont/material-icons.woff'
CANDS = {
    'podcasts': 0xf048, 'surround_sound': 0xe049, 'graphic_eq': 0xe1b8,
    'spatial_audio': 0xebeb, 'speaker_group': 0xe32e, 'network_check': 0xe640,
    'cell_tower': 0xebba, 'wifi_tethering': 0xe1e2, 'sensors': 0xe51e,
    'settings_input_antenna': 0xe8bf, 'radio': 0xe03e, 'hearing': 0xe023,
}

SIZE = 34
font = ImageFont.truetype(WOFF, SIZE)
tiles = []
for name, cp in CANDS.items():
    im = Image.new('RGB', (72, 72), (10, 20, 26))
    d = ImageDraw.Draw(im)
    d.text((36, 36), chr(cp), font=font, fill=(0, 216, 240), anchor='mm')
    tiles.append((name, im))

ref = Image.open('tools/r2_stereo2.png').convert('RGB')
ref = ref.resize((ref.width * 72 // ref.height, 72), Image.LANCZOS)

cols = 7
rows = (len(tiles) + cols - 1) // cols + 1
W = 72 * cols + 16
H = 72 * rows + 30
sheet = Image.new('RGB', (W, H), (10, 20, 26))
d = ImageDraw.Draw(sheet)
sheet.paste(ref, (8, 8))
d.text((8, 84), 'REF', fill=(255, 200, 60))
for i, (name, im) in enumerate(tiles):
    x = 8 + ((i + 1) % cols) * 72
    y = 8 + ((i + 1) // cols) * 100
    sheet.paste(im, (x, y))
    d.text((x, y + 76), name[:13], fill=(200, 200, 200))
sheet = sheet.resize((W * 2, H * 2), Image.LANCZOS)
sheet.save('tools/icon_candidates2.png')
print('saved tools/icon_candidates2.png')

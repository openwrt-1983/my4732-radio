#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""第四轮：三张参考图 × 三场景并排对比"""
from PIL import Image, ImageDraw

M = r'C:\Users\ieomk\.zcode\cli\image-cache\sess_15ff539a-eaa7-4880-b5bd-c03d69ee6b9b'
PAIRS = [
    ('FM 立体声态', M + r'\image-0fdc2208f68ad3fe075e0f7035000066.png', 'tools/shot3_normal.png'),
    ('FM 弱信号态', M + r'\image-7679cf6cd81fd9546c0d3216bb6af2c3.png', 'tools/shot3_weak.png'),
    ('MW 波段',     M + r'\image-794ebf147dcb95a56a5efb82d12af92b.png', 'tools/shot3_mw.png'),
]

H = 200
rows = []
for name, ref_path, our_path in PAIRS:
    ref = Image.open(ref_path).convert('RGB')
    ref = ref.resize((int(ref.width * H / ref.height), H), Image.LANCZOS)
    our = Image.open(our_path).convert('RGB')
    our = our.resize((int(our.width * H / our.height), H), Image.NEAREST)
    rows.append((name, ref, our))

W = max(r.width + o.width for _, r, o in rows) + 60
sheet = Image.new('RGB', (W, (H + 34) * len(rows) + 10), (22, 22, 26))
d = ImageDraw.Draw(sheet)
y = 6
for name, ref, our in rows:
    d.text((8, y + 6), name, fill=(255, 200, 60))
    sheet.paste(ref, (8, y + 22))
    sheet.paste(our, (24 + ref.width, y + 22))
    d.text((26 + ref.width, y + 6), 'REF', fill=(255, 200, 60))
    d.text((ref.width + 30, y + 6), 'OURS', fill=(120, 255, 160))
    y += H + 34
sheet.save('tools/compare_round4.png')
print('saved tools/compare_round4.png', sheet.size)

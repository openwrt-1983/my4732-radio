#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""补裁：94.50 立体声图标（频率右侧）、标签文字颜色特写"""
from PIL import Image

M = r'C:\Users\ieomk\.zcode\cli\image-cache\sess_15ff539a-eaa7-4880-b5bd-c03d69ee6b9b'
P9450 = M + r'\image-0fdc2208f68ad3fe075e0f7035000066.png'
P101 = M + r'\image-7679cf6cd81fd9546c0d3216bb6af2c3.png'

def crop2x(src, box, out, scale=3):
    im = Image.open(src).convert('RGB').crop(box)
    im = im.resize((im.width * scale, im.height * scale), Image.LANCZOS)
    im.save(out)
    print(out, im.size)

# 94.50 立体声图标（频率右侧，之前裁偏到信息块了）
crop2x(P9450, (225, 85, 300, 165), 'tools/r2_stereo2.png', 5)
# 94.50 SNR/RSSI 标签文字颜色特写
crop2x(P9450, (300, 60, 400, 125), 'tools/r2_label9450.png', 5)
# 101.40 SNR/RSSI 标签特写
crop2x(P101, (400, 80, 520, 160), 'tools/r2_label101.png', 5)

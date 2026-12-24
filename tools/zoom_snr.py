#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""SNR/RSSI 行极限放大 + 逐点取色（确认标签/数值文字颜色）"""
from PIL import Image

im = Image.open(r'C:\Users\ieomk\.zcode\cli\image-cache\sess_15ff539a-eaa7-4880-b5bd-c03d69ee6b9b\image-7679cf6cd81fd9546c0d3216bb6af2c3.png').convert('RGB')
c = im.crop((405, 82, 560, 160)).resize((155 * 6, 78 * 6), Image.LANCZOS)
c.save('tools/r2_snr_max.png')
px = im.load()
for tag, y in (('SNR 行', 96), ('RSSI 行', 132)):
    print('----', tag, 'y =', y)
    out = []
    for x in range(408, 556, 6):
        out.append('%d:%02X%02X%02X' % (x, *px[x, y]))
    print(' '.join(out))

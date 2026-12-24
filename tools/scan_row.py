#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""信息块行内逐点颜色分布（确认标签格/值格配色）"""
from PIL import Image

im = Image.open(r'C:\Users\ieomk\.zcode\cli\image-cache\sess_15ff539a-eaa7-4880-b5bd-c03d69ee6b9b\image-0fdc2208f68ad3fe075e0f7035000066.png').convert('RGB')
px = im.load()

for label, ym in (('行0(SNR)', 77), ('行1(RSSI)', 107), ('行2(BW)', 137), ('行3(STEP)', 166)):
    print('----', label, f'y={ym}')
    out = []
    for x in range(305, 396, 5):
        out.append(f'{x}:%02X%02X%02X' % px[x, ym])
    print(' '.join(out))

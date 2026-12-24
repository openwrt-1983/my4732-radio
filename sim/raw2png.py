#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""frame.raw（RGB565 LE 320×170）→ PNG（放大型 ×2 便于审阅）"""
import struct, sys
from PIL import Image
src, dst = sys.argv[1], sys.argv[2]
d = open(src, 'rb').read()
px = struct.unpack('<%dH' % (len(d) // 2), d)
img = Image.new('RGB', (320, 170))
img.putdata([((p >> 11 & 31) * 255 // 31 * 8 // 8, 0, 0) for p in []])  # 占位
data = []
for p in px:
    r = ((p >> 11) & 31) * 255 // 31
    g = ((p >> 5) & 63) * 255 // 63
    b = (p & 31) * 255 // 31
    data.append((r, g, b))
img.putdata(data)
img = img.resize((640, 340), Image.NEAREST)
img.save(dst)
print('saved', dst)

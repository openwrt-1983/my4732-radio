# -*- coding: utf-8 -*-
"""RGB565 裸帧 → PNG（sim 出图查看/断言）"""
import sys
from PIL import Image

src, dst = sys.argv[1], sys.argv[2]
W, H = 320, 170
data = open(src, 'rb').read()
assert len(data) >= W * H * 2, len(data)
im = Image.new('RGB', (W, H))
px = im.load()
for y in range(H):
    for x in range(W):
        v = int.from_bytes(data[(y * W + x) * 2:(y * W + x) * 2 + 2], 'little')
        r = (v >> 11) & 0x1F
        g = (v >> 5) & 0x3F
        b = v & 0x1F
        px[x, y] = (r * 255 // 31, g * 255 // 63, b * 255 // 31)
im.save(dst)
print('saved', dst)

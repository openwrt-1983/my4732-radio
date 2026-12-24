#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""刻度贴底核验：检查 frame.raw 最底几行的刻度像素分布"""
from PIL import Image

W, H = 320, 170
data = open('sim/frame.raw', 'rb').read()
im = Image.new('RGB', (W, H))
px = im.load()
for y in range(H):
    for x in range(W):
        i = (y * W + x) * 2
        p = data[i] | (data[i + 1] << 8)
        px[x, y] = (((p >> 11) & 0x1F) << 3, ((p >> 5) & 0x3F) << 2, (p & 0x1F) << 3)

def bright(c):
    return sum(c) > 150

for scene in ('normal', 'fm100'):
    import subprocess
    subprocess.run(['sim/sim.exe', scene, '120'], capture_output=True, cwd='sim')
    data = open('sim/frame.raw', 'rb').read()
    print('----', scene)
    for y in (166, 167, 168, 169):
        n = sum(1 for x in range(W) if bright(px[x, y]))
        xs = [x for x in range(W) if bright(px[x, y])]
        seg = ('首刻度 x=%d 末刻度 x=%d' % (min(xs), max(xs))) if xs else '无'
        print('  行 %d: 亮像素 %d 个, %s' % (y, n, seg))

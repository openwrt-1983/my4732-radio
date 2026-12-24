#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""刻度对齐自查：主刻数字 bbox 中心 vs 刻度线理论 x（误差应 ≤2px）"""
import subprocess
from PIL import Image

W, H = 320, 170

def render(scene):
    subprocess.run(['sim/sim.exe', scene, '120'], capture_output=True, cwd='sim')
    data = open('sim/frame.raw', 'rb').read()
    im = Image.new('RGB', (W, H))
    px = im.load()
    for y in range(H):
        for x in range(W):
            i = (y * W + x) * 2
            p = data[i] | (data[i + 1] << 8)
            px[x, y] = (((p >> 11) & 0x1F) << 3, ((p >> 5) & 0x3F) << 2, (p & 0x1F) << 3)
    return px

def very_bright(c):
    return sum(c) > 420  # 数字为近白

CASES = [
    ('normal', 4000, 97400, [96000, 97000, 98000, 99000]),
    ('sw10',   4000, 10000, [8000, 9000, 10000, 11000, 12000]),
]
for scene, span, freq, majors in CASES:
    px = render(scene)
    left = freq - span // 2
    ys = range(140, 158)  # 刻度数字行带
    print('====', scene)
    ok_all = True
    for f in majors:
        tx = (f - left) * W // span
        if tx < 30 or tx > 290:
            print('  %d: 理论 x=%d 边缘主刻（只画线不画字）SKIP' % (f, tx))
            continue
        xs = [x for x in range(max(0, tx - 30), min(W, tx + 30)) for y in ys if very_bright(px[x, y])]
        if not xs:
            print('  %d: 理论 x=%d 附近未找到数字!' % (f, tx))
            ok_all = False
            continue
        cx = (min(xs) + max(xs)) / 2
        err = cx - tx
        flag = 'OK' if abs(err) <= 2 else '!!偏移'
        if abs(err) > 2:
            ok_all = False
        print('  %d: 理论 x=%d 数字中心=%.1f 误差=%+.1fpx %s' % (f, tx, cx, err, flag))
    print('  对齐结论:', '全部对齐' if ok_all else '存在偏移')

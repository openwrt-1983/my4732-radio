#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""渲染四场景帧并转 PNG（frame.raw RGB565 → PNG，2x 放大）"""
import subprocess
import sys
from PIL import Image

W, H = 320, 170
SCENES = ['normal', 'fm100', 'sw10', 'weak', 'mw', 'menu', 'chg']

def raw2png(raw, out, scale=2):
    data = open(raw, 'rb').read()
    im = Image.new('RGB', (W, H))
    px = im.load()
    for y in range(H):
        for x in range(W):
            i = (y * W + x) * 2
            p = data[i] | (data[i + 1] << 8)
            px[x, y] = (((p >> 11) & 0x1F) << 3, ((p >> 5) & 0x3F) << 2, (p & 0x1F) << 3)
    im.resize((W * scale, H * scale), Image.NEAREST).save(out)

for sc in SCENES:
    r = subprocess.run(['sim/sim.exe', sc, '120'], capture_output=True, cwd='sim')
    out = r.stdout + r.stderr
    if b'frame.raw written' not in out:
        print(sc, 'FAIL:', out[-400:])
        sys.exit(1)
    raw2png('sim/frame.raw', f'tools/shot3_{sc}.png')
    print(sc, 'ok')

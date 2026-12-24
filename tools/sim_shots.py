#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""脱机模拟器：多场景批量出图（normal/menu/list/vol/save/tune90）"""
import os
import subprocess
import sys
from PIL import Image

W, H = 320, 170
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SIM = os.path.join(ROOT, "sim", "sim.exe")

SCENES = sys.argv[1:] if len(sys.argv) > 1 else ["normal", "menu", "list", "vol"]

for scene in SCENES:
    raw = os.path.join(ROOT, "frame.raw")
    if os.path.exists(raw):
        os.remove(raw)
    r = subprocess.run([SIM, scene], capture_output=True, text=True, cwd=ROOT)
    if not os.path.exists(raw):
        print(f"[{scene}] FAIL: {r.stdout}{r.stderr}")
        continue
    data = open(raw, "rb").read()
    im = Image.new("RGB", (W, H))
    px = im.load()
    for y in range(H):
        for x in range(W):
            i = (y * W + x) * 2
            p = data[i] | (data[i + 1] << 8)
            px[x, y] = (((p >> 11) & 0x1F) << 3, ((p >> 5) & 0x3F) << 2, (p & 0x1F) << 3)
    out = os.path.join(ROOT, "sim", f"{scene}.png")
    im.save(out)
    print(f"[{scene}] → {out}")

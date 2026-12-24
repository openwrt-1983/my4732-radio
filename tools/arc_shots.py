#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""半圆波段轮盘出图（docs/半圆波段轮盘方案.md）：跑场景 → RGB565→PNG（2x）+ 序列拼图。

产物（tools/arc_*.png）：
- arc_main      收音机页 FM 焦点稳态（主图）
- arc_roll      连转 3 格后（MW3 焦点）
- arc_roll_r    反转 3 格后（10M 焦点，D4 方向对照）
- arc_net       网收列表页底层 + NET 焦点（跨页）
- arc_off       开→双击关（正反两态）
- arc_open      打开展开序列（帧 1/3/6/10/15 条带）
- arc_seam      跨缝逐帧（帧 20/24/28/32/36/40 条带）
用法：python tools/arc_shots.py   （仓库根运行）
"""
import os
import subprocess
import sys
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SIMDIR = os.path.join(ROOT, "sim")
SIM = os.path.join(SIMDIR, "sim.exe")
OUT = os.path.join(ROOT, "tools")
W, H = 320, 170


def run(scene, frames, out, dumpdir=None):
    args = [SIM, scene, str(frames), out]
    if dumpdir:
        args.append(dumpdir)
    r = subprocess.run(args, capture_output=True, cwd=SIMDIR, timeout=120)
    if r.returncode != 0:
        print("FAIL", scene, r.stderr.decode("utf-8", "replace")[-300:])
        sys.exit(1)


def load(raw, scale=2):
    data = open(os.path.join(SIMDIR, raw), "rb").read()
    im = Image.new("RGB", (W, H))
    px = im.load()
    for y in range(H):
        for x in range(W):
            i = (y * W + x) * 2
            p = data[i] | (data[i + 1] << 8)
            px[x, y] = (((p >> 11) & 0x1F) << 3, ((p >> 5) & 0x3F) << 2, (p & 0x1F) << 3)
    return im.resize((W * scale, H * scale), Image.NEAREST)


def strip(files, crop, out):
    cols = [load(f).crop([c * 2 for c in crop]) for f in files]
    cw, ch = cols[0].size
    canvas = Image.new("RGB", (cw * len(cols) + 4 * (len(cols) - 1), ch), (255, 0, 0))
    for i, c in enumerate(cols):
        canvas.paste(c, (i * (cw + 4), 0))
    canvas.save(os.path.join(OUT, out))
    print(out, "ok")


# 场景出图
run("wheelarc", 60, "arc_main.raw")
run("wheelarc2", 60, "arc_roll.raw")
run("wheelarc2r", 60, "arc_roll_r.raw")
run("netband", 60, "arc_net.raw")       # 网收列表页底层 + 呼出轮盘（跨页）
run("wheelarc10", 60, "arc_live.raw")   # §16 停稳跟切：轮盘保持打开+底层已切 LW（停稳≈帧25）
run("wheelarc10", 20, "arc_live_before.raw")  # 停稳前（20 帧=320ms<400ms 未落地）对照
run("wheelarc5", 60, "arc_netfocus.raw")  # 静置倒计时（§16 重定义：开而不转）
run("wheelarcOff", 60, "arc_off.raw")
dumpdir = os.path.join(SIMDIR, "arc3f", "p")
run("wheelarc3", 60, "arc_seam.raw", dumpdir)

load("arc_main.raw").save(os.path.join(OUT, "arc_main.png"))
load("arc_roll.raw").save(os.path.join(OUT, "arc_roll.png"))
load("arc_roll_r.raw").save(os.path.join(OUT, "arc_roll_r.png"))
load("arc_net.raw").save(os.path.join(OUT, "arc_net.png"))
load("arc_live.raw").save(os.path.join(OUT, "arc_live.png"))
load("arc_live_before.raw").save(os.path.join(OUT, "arc_live_before.png"))
load("arc_netfocus.raw").save(os.path.join(OUT, "arc_netfocus.png"))
load("arc_off.raw").save(os.path.join(OUT, "arc_off.png"))
strip(["arc3f/p_f%05d.raw" % f for f in (1, 3, 6, 10, 15)], (180, 0, 320, 170), "arc_open.png")
strip(["arc3f/p_f%05d.raw" % f for f in (20, 24, 28, 32, 36, 40)], (200, 0, 320, 170), "arc_seam.png")
print("done")

#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ETM 扫频恢复验收出图：批量跑场景 + raw→png（docs/ETM扫频恢复方案.md §4.4/§7）
用法：python tools/etm_shots.py   （在仓库根目录跑）"""
import subprocess, sys, os

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from raw2png import W, H  # noqa
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SIM = os.path.join(ROOT, "sim", "sim.exe")

# (场景, 帧数)——frames=0 用 sim 内置默认表
SCENES = [
    ("menuetm", 0), ("etmscan", 0), ("etmlist", 0), ("etmclear", 0),
    ("etmcancel", 0), ("etmentrybusy", 0), ("etmfail", 0), ("etmwave", 0),
    # 格数回归（v2 修正表）
    ("menu7", 0), ("menun17", 0), ("menun20", 0), ("bgmenu", 0),
    ("bgopen", 0), ("favmenu_on", 0), ("menutoggle", 0),
    ("simplefm", 0), ("sigfall", 0), ("sigfield", 0), ("sigplot", 0),
    ("seekalgo", 0), ("seekauto", 0), ("stdel", 0), ("station2", 0),
]


def raw_to_png(raw_path, png_path):
    data = open(raw_path, "rb").read()
    im = Image.new("RGB", (W, H))
    px = im.load()
    for y in range(H):
        for x in range(W):
            i = (y * W + x) * 2
            p = data[i] | (data[i + 1] << 8)
            px[x, y] = (((p >> 11) & 0x1F) << 3, ((p >> 5) & 0x3F) << 2, (p & 0x1F) << 3)
    im.save(png_path)


def main():
    outdir = os.path.join(ROOT, "sim", "out_etm")
    os.makedirs(outdir, exist_ok=True)
    for scene, frames in SCENES:
        raw = os.path.join(ROOT, "sim", "etm_shots.raw")
        r = subprocess.run([SIM, scene, str(frames) if frames else "0", "etm_shots.raw"],
                           capture_output=True, cwd=os.path.join(ROOT, "sim"))
        if not os.path.isfile(raw):
            print(scene, "FAIL(无输出):", (r.stdout + r.stderr)[-200:])
            continue
        raw_to_png(raw, os.path.join(outdir, scene + ".png"))
        os.remove(raw)
        print(scene, "OK ->", os.path.join("sim", "out_etm", scene + ".png"))


if __name__ == "__main__":
    main()

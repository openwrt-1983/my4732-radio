#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""频谱动画选型：raw 帧序列 → GIF + 代表帧 PNG（sim/spectrum_demo 选型出图）"""
import glob
import os
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "sim", "out_spec")

NAMES = {
    "1": "候选1 径向光环",
    "2": "候选2 山脊线",
    "3": "候选3 霓虹示波器",
    "4": "候选4 粒子喷泉",
    "r": "山脊线 × 播放页整体效果",
}
KICK = {"r": 36}  # specridge 前 20 帧在主页+过渡，跳过


def raw_to_img(path):
    data = np.fromfile(path, dtype="<u2").reshape(170, 320)
    r = (((data >> 11) & 0x1F) << 3).astype("uint8")
    g = (((data >> 5) & 0x3F) << 2).astype("uint8")
    b = ((data & 0x1F) << 3).astype("uint8")
    return Image.fromarray(np.dstack([r, g, b]), "RGB")


def main():
    try:
        font = ImageFont.truetype("C:/Windows/Fonts/msyh.ttc", 16)
    except Exception:
        font = ImageFont.load_default()
    for i in ("1", "2", "3", "4", "r"):
        files = sorted(glob.glob(os.path.join(OUT, "f%s_f*.raw" % i)))[KICK.get(i, 0):]
        if not files:
            print("spec%s: no frames" % i)
            continue
        frames = [raw_to_img(f) for f in files]
        if i == "r":
            # 播放页整体效果：上半身=纯净播放页 outfile（netplay 链跑出的 specr2.raw），
            # 下半身=候选2 纯山脊场景（f2_*）的动画区帧（绕开 specridge dump 链路脏区 bug）
            bg = raw_to_img(os.path.join(OUT, "specr2.raw")).crop((0, 0, 320, 92))
            ridge = [raw_to_img(f).crop((0, 92, 320, 170))
                     for f in sorted(glob.glob(os.path.join(OUT, "f2_f*.raw")))]
            body = ridge
            combo = []
            for b in body:
                im = Image.new("RGB", (320, 170))
                im.paste(bg, (0, 0))
                im.paste(b, (0, 92))
                combo.append(im)
            frames = combo
        # GIF：隔帧采样（60 帧 @70ms ≈ 4.2s 循环）
        sub = frames[::2]
        gif_path = os.path.join(OUT, "spec%s.gif" % i)
        sub[0].save(gif_path, save_all=True, append_images=sub[1:], duration=70,
                    loop=0, optimize=True)
        # 代表帧：取中段（动画形态最丰富）放大 2 倍+标题
        rep = frames[len(frames) * 2 // 3].resize((640, 340), Image.NEAREST)
        d = ImageDraw.Draw(rep)
        d.text((14, 10), NAMES[i], fill=(210, 235, 245), font=font)
        png_path = os.path.join(OUT, "spec%s.png" % i)
        rep.save(png_path)
        print("spec%s: %d frames -> %s (%dKB) + %s" % (
            i, len(frames), os.path.basename(gif_path),
            os.path.getsize(gif_path) // 1024, os.path.basename(png_path)))


if __name__ == "__main__":
    sys.exit(main())

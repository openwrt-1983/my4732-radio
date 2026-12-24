#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""盘心齿轮资产生成（半圆轮盘方案 §13.6）：PIL 4× 超采样画齿 → LVGLImage.py 转 RGB565A8 C 数组
（gen_menu_icons.py 同管线）。产物：
  lib/RadioUI/wheel_gear.c/.h（lv_image_dsc_t wheel_gear，pio LDF 与 sim 显式列表共同编译）
形状：60×60、**9 齿全齿**、琥珀 0xFFB300、中孔透黑（2026-10-10 用户拍板：补回定位短齿、
9 齿——每格 108° 错位 28°、10 格复原周期；8 齿陪直补全会退化为 5 格复原，见方案 §15 D1）。
重新生成：python tools/gen_wheel_gear.py
"""
import math
import os
import subprocess
import sys

from PIL import Image, ImageDraw

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
OUT = os.path.join(ROOT, "lib", "RadioUI")
LVGL_IMG = os.path.join(ROOT, ".pio", "libdeps", "lilygo-t-display-s3", "lvgl", "scripts", "LVGLImage.py")

SIZE = 60
SS = 4                      # 超采样倍率（192×192 → LANCZOS 缩到 48，抗硬锯齿）
AMBER = (255, 179, 0, 255)  # COL_AMBER_HI
TEETH = 9                   # 齿数（周期 40°；每格 108° 错位 28°、10 格复原周期，方案 §15 D1）
R_TIP = 29.0                # 齿顶半径（60 图）
R_ROOT = 22.5               # 齿根半径
R_HOLE = 7.0                # 中孔半径（透黑盘）
TOOTH_FRAC = 0.5            # 齿宽占节距比例


def main():
    sz = SIZE * SS
    im = Image.new("RGBA", (sz, sz), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    c = sz / 2.0
    tip, root = R_TIP * SS, R_ROOT * SS
    step = 360.0 / TEETH
    width = step * TOOTH_FRAC
    flank = 3.0  # 齿沿角度（上升/下降沿）
    pts = []
    for i in range(TEETH):
        a0 = i * step
        r_t = tip
        for r, a in ((root, a0), (r_t, a0 + flank),
                     (r_t, a0 + width), (root, a0 + width + flank)):
            rad = math.radians(a)
            pts.append((c + r * math.cos(rad), c + r * math.sin(rad)))
    d.polygon(pts, fill=AMBER)
    # 中孔透黑（直接写 alpha=0 覆盖）
    d.ellipse([c - R_HOLE * SS, c - R_HOLE * SS, c + R_HOLE * SS, c + R_HOLE * SS],
              fill=(0, 0, 0, 0))
    im = im.resize((SIZE, SIZE), Image.LANCZOS)

    png = os.path.join(OUT, "wheel_gear.png")
    im.save(png)
    r = subprocess.run(
        [sys.executable, LVGL_IMG, "--ofmt", "C", "--cf", "RGB565A8",
         "--name", "wheel_gear", "-o", OUT, png],
        capture_output=True, text=True)
    if r.returncode != 0:
        print("[ERR]", r.stdout[-300:], r.stderr[-300:])
        sys.exit(1)
    # LVGLImage.py 产出 wheel_gear.c；补头文件
    hdr = os.path.join(OUT, "wheel_gear.h")
    with open(hdr, "w", encoding="utf-8") as f:
        f.write("/**\n")
        f.write(" * @file wheel_gear.h\n")
        f.write(" * @brief 盘心齿轮位图（生成物：tools/gen_wheel_gear.py，勿手改）——半圆轮盘 §13.6\n")
        f.write(" */\n")
        f.write("#pragma once\n\n")
        f.write('#include "lvgl.h"\n\n')
        f.write("extern const lv_image_dsc_t wheel_gear;\n")
    print("[OK] lib/RadioUI/wheel_gear.c/.h（9 齿全齿）")


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""盘装饰位图生成（半圆轮盘 §14.2 丝滑化）：PIL 4× 超采样画「左半圆盘 R142（黑 0x101018
只透 5%）+ 盘缘金环（R142 骑缝 2px 琥珀）」→ 320×170 RGB565A8 单张位图
（LVGLImage.py 管线，gen_wheel_gear.py 同款）。产物 lib/RadioUI/wheel_disc.c/.h。
圆心 (320,85) 在画布右缘——屏内所见=左半。轨道弧（R88）按互审实证「被盘完全盖住本就
不可见」**不画**（维持现状观感）。层内原 4 个矢量对象（带/帽/金边/轨道弧）由此 1 图取代。
重新生成：python tools/gen_wheel_disc.py
"""
import os
import subprocess
import sys

from PIL import Image, ImageDraw

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
OUT = os.path.join(ROOT, "lib", "RadioUI")
LVGL_IMG = os.path.join(ROOT, ".pio", "libdeps", "lilygo-t-display-s3", "lvgl", "scripts", "LVGLImage.py")

W, H = 320, 170
SS = 4                       # 超采样
DISC_R = 142
RIM_R = 142                  # 金环中心线（骑缝 141..143）
RIM_W = 1                    # 单侧宽（环=141..143）
DISC_COLOR = (16, 16, 24, 242)   # 0x101018 只透 5%（2026-10-10 用户终裁：还原 5% 状态；快照底/实心盘均被否）
GOLD = (255, 179, 0, 255)        # COL_AMBER_HI


def main():
    w, h = W * SS, H * SS
    cx, cy = 320 * SS, 85 * SS
    disc = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    d = ImageDraw.Draw(disc)
    # 盘（左半，含圆心到外缘整片；圆心在画布右缘外沿，出画布部分自然裁掉）
    d.pieslice([cx - DISC_R * SS, cy - DISC_R * SS, cx + DISC_R * SS, cy + DISC_R * SS],
               90, 270, fill=DISC_COLOR)
    # 金环（外 143 内 141，左半；叠在盘上骑缝）
    ring = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    rd = ImageDraw.Draw(ring)
    rd.pieslice([cx - (RIM_R + RIM_W) * SS, cy - (RIM_R + RIM_W) * SS,
                 cx + (RIM_R + RIM_W) * SS, cy + (RIM_R + RIM_W) * SS], 90, 270, fill=GOLD)
    rd.pieslice([cx - (RIM_R - RIM_W) * SS, cy - (RIM_R - RIM_W) * SS,
                 cx + (RIM_R - RIM_W) * SS, cy + (RIM_R - RIM_W) * SS], 90, 270,
                fill=(0, 0, 0, 0))
    disc.alpha_composite(ring)
    disc = disc.resize((W, H), Image.LANCZOS)

    png = os.path.join(OUT, "wheel_disc.png")
    disc.save(png)
    r = subprocess.run(
        [sys.executable, LVGL_IMG, "--ofmt", "C", "--cf", "RGB565A8",
         "--name", "wheel_disc", "-o", OUT, png],
        capture_output=True, text=True)
    if r.returncode != 0:
        print("[ERR]", r.stdout[-300:], r.stderr[-300:])
        sys.exit(1)
    hdr = os.path.join(OUT, "wheel_disc.h")
    with open(hdr, "w", encoding="utf-8") as f:
        f.write("/**\n")
        f.write(" * @file wheel_disc.h\n")
        f.write(" * @brief 盘装饰位图（生成物：tools/gen_wheel_disc.py，勿手改）——半圆轮盘 §14.2\n")
        f.write(" */\n")
        f.write("#pragma once\n\n")
        f.write('#include "lvgl.h"\n\n')
        f.write('#ifdef __cplusplus\nextern "C" {\n#endif\n\n')
        f.write("extern const lv_image_dsc_t wheel_disc;\n\n")
        f.write('#ifdef __cplusplus\n}\n#endif\n')
    print("[OK] lib/RadioUI/wheel_disc.c/.h（盘 R142 + 金环 R142 骑缝 2px，320×170）")


if __name__ == "__main__":
    main()

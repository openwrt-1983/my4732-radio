#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""AirPlay 主菜单图标源生成（三风格）：圆角屏幕 + 底部三角（AirPlay 经典符号）

产物（tools/menu_icons_src/<src>/airplay.png，gen_menu_icons.py 的输入口径）：
  fluent_3d/airplay.png  256px 立体渐变风（定版套件）
  twemoji/airplay.png     72px 扁平风
  openmoji/airplay.png   618px 线条风（白底黑描边）
AirPlay 符号无现成 emoji 源，自绘几何（屏幕矩形占上部、三角叠于下缘中央）。
重跑：python tools/make_airplay_icon.py
"""
import math
import os

from PIL import Image, ImageDraw

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
SRC = os.path.join(ROOT, "tools", "menu_icons_src")


def airplay_canvas(size):
    """几何口径（比例坐标，画布 size）：屏幕矩形 x∈[8,88]% y∈[10,64]% 圆角 14%；
    三角底边 y=82% 顶点 y=52%，x∈[32,68]%，叠于屏幕下缘（同色一体）。"""
    im = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    return im, ImageDraw.Draw(im)


def draw_f3d(size=256):
    """Fluent 3D 风：蓝灰立体渐变屏幕 + 白色渐变三角 + 顶部高光。"""
    im, d = airplay_canvas(size)
    x0, y0, x1, y1 = [int(size * v) for v in (0.08, 0.10, 0.92, 0.64)]
    rad = int(size * 0.14)
    # 纵向渐变屏幕（上亮下暗蓝灰）
    screen = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    sd = ImageDraw.Draw(screen)
    top, bot = (126, 152, 182), (74, 98, 128)
    for y in range(y0, y1 + 1):
        t = (y - y0) / max(1, y1 - y0)
        c = tuple(int(top[i] + (bot[i] - top[i]) * t) for i in range(3)) + (255,)
        sd.rectangle([x0, y, x1, y], fill=c)
    mask = Image.new("L", (size, size), 0)
    ImageDraw.Draw(mask).rounded_rectangle([x0, y0, x1, y1], rad, fill=255)
    im.paste(screen, (0, 0), mask)
    # 边缘描一圈更深蓝（立体感）
    d.rounded_rectangle([x0, y0, x1, y1], rad, outline=(52, 72, 98, 255), width=max(2, size // 64))
    # 顶部内高光（半透明白横带）
    hl = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    hd = ImageDraw.Draw(hl)
    hd.rounded_rectangle([x0 + rad // 3, y0 + rad // 3, x1 - rad // 3, y0 + rad // 2], rad // 2,
                         fill=(255, 255, 255, 90))
    im = Image.alpha_composite(im, hl)
    d = ImageDraw.Draw(im)
    # 三角（白，带轻微垂直渐变）：底边叠进屏幕下缘，制造"投出"层次
    tx0, tx1 = int(size * 0.32), int(size * 0.68)
    ty0, ty1 = int(size * 0.46), int(size * 0.86)  # 顶点 y / 底边 y
    tri = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    td = ImageDraw.Draw(tri)
    steps = ty1 - ty0
    for i in range(steps):
        y = ty0 + i
        t = i / max(1, steps)
        half = int((tx1 - tx0) / 2 * t)
        cx = (tx0 + tx1) // 2
        c = tuple(int(255 - 30 * t) for _ in range(3)) + (255,)
        td.rectangle([cx - half, y, cx + half, y + 1], fill=c)
    im = Image.alpha_composite(im, tri)
    d = ImageDraw.Draw(im)
    # 三角描边（与屏幕同深色，压住交界）
    d.polygon([(tx0, ty1), ((tx0 + tx1) // 2, ty0), (tx1, ty1)],
              outline=(52, 72, 98, 255), width=max(2, size // 80))
    return im


def draw_twemoji(size=72):
    """Twemoji 扁平风：#99AAB5 灰蓝屏幕 + #CCD6DD 浅灰内域 + 白三角。"""
    im, d = airplay_canvas(size)
    x0, y0, x1, y1 = [int(size * v) for v in (0.08, 0.10, 0.92, 0.64)]
    rad = int(size * 0.14)
    d.rounded_rectangle([x0, y0, x1, y1], rad, fill=(153, 170, 181, 255))  # #99AAB5
    d.rounded_rectangle([x0 + size * 0.055, y0 + size * 0.055, x1 - size * 0.055, y1 - size * 0.055],
                        rad // 2, fill=(204, 214, 221, 255))  # #CCD6DD
    tx0, tx1 = int(size * 0.32), int(size * 0.68)
    ty0, ty1 = int(size * 0.42), int(size * 0.88)
    d.polygon([(tx0, ty1), ((tx0 + tx1) // 2, ty0), (tx1, ty1)], fill=(255, 255, 255, 255))
    d.polygon([(tx0, ty1), ((tx0 + tx1) // 2, ty0), (tx1, ty1)],
              outline=(153, 170, 181, 255), width=max(1, size // 36))
    return im


def draw_openmoji(size=618):
    """OpenMoji 线条风：透明底黑描边（线宽 ~5.5% 边长），内部留白。"""
    im, d = airplay_canvas(size)
    w = int(size * 0.055)
    x0, y0, x1, y1 = [int(size * v) for v in (0.08, 0.10, 0.92, 0.64)]
    rad = int(size * 0.14)
    d.rounded_rectangle([x0, y0, x1, y1], rad, outline=(0, 0, 0, 255), width=w)
    tx0, tx1 = int(size * 0.32), int(size * 0.68)
    ty0, ty1 = int(size * 0.42), int(size * 0.88)
    d.polygon([(tx0, ty1), ((tx0 + tx1) // 2, ty0), (tx1, ty1)],
              outline=(0, 0, 0, 255), width=w, fill=(255, 255, 255, 255))
    return im


def main():
    outs = [
        ("fluent_3d", draw_f3d(256)),
        ("twemoji", draw_twemoji(72)),
        ("openmoji", draw_openmoji(618)),
    ]
    for sub, im in outs:
        p = os.path.join(SRC, sub, "airplay.png")
        im.save(p)
        print("[OK]", p, im.size)


if __name__ == "__main__":
    main()

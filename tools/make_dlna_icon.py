#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""DLNA 主菜单图标源生成（三风格）：音箱机身 + 顶部下行箭头（推送到达，通用意象，
不使用 DLNA 商标图形——docs/DLNA音频渲染器方案.md §5.6）

产物（tools/menu_icons_src/<src>/dlna.png，gen_menu_icons.py 的输入口径）：
  fluent_3d/dlna.png  256px 立体渐变风（定版套件）
  twemoji/dlna.png     72px 扁平风
  openmoji/dlna.png   618px 线条风（白底黑描边）
重跑：python tools/make_dlna_icon.py
"""
import os

from PIL import Image, ImageDraw

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
SRC = os.path.join(ROOT, "tools", "menu_icons_src")


def dlna_canvas(size):
    """几何口径（比例坐标）：机身圆角矩形 x∈[12,88]% y∈[34,90]% 圆角 14%；
    下行箭头杆 x=50% y∈[6,44]%，箭头头部底边 y=56% 半宽 16%。"""
    im = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    return im, ImageDraw.Draw(im)


def body_rect(size):
    return [int(size * v) for v in (0.12, 0.34, 0.88, 0.90)]


def draw_arrow(d, size, top_rgb, bot_rgb, outline=None):
    """下行箭头（杆+实心三角头），带轻微垂直渐变；坐标同 dlna_canvas 注释。"""
    cx = size // 2
    rod_w = max(2, size // 18)
    y_top, y_bot = int(size * 0.06), int(size * 0.40)
    steps = max(1, y_bot - y_top)
    for i in range(steps):
        t = i / steps
        c = tuple(int(top_rgb[k] + (bot_rgb[k] - top_rgb[k]) * t) for k in range(3)) + (255,)
        d.rectangle([cx - rod_w // 2, y_top + i, cx + rod_w // 2, y_top + i + 1], fill=c)
    hx0, hx1 = int(size * 0.34), int(size * 0.66)
    hy = int(size * 0.56)
    d.polygon([(hx0, hy - int(size * 0.10)), (cx, hy), (hx1, hy - int(size * 0.10))],
              fill=bot_rgb + (255,))
    if outline:
        d.line([(cx, y_top), (cx, hy - int(size * 0.10))], fill=outline, width=rod_w)
        d.line([(hx0, hy - int(size * 0.10)), (cx, hy)], fill=outline, width=rod_w)
        d.line([(cx, hy), (hx1, hy - int(size * 0.10))], fill=outline, width=rod_w)


def draw_f3d(size=256):
    """Fluent 3D 风：蓝灰立体渐变机身 + 白渐变下行箭头 + 高光（对齐 make_airplay_icon 语汇）。"""
    im, d = dlna_canvas(size)
    x0, y0, x1, y1 = body_rect(size)
    rad = int(size * 0.14)
    # 纵向渐变机身（同 AirPlay 屏幕色）
    body = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    bd = ImageDraw.Draw(body)
    top, bot = (126, 152, 182), (74, 98, 128)
    for y in range(y0, y1 + 1):
        t = (y - y0) / max(1, y1 - y0)
        c = tuple(int(top[k] + (bot[k] - top[k]) * t) for k in range(3)) + (255,)
        bd.rectangle([x0, y, x1, y], fill=c)
    mask = Image.new("L", (size, size), 0)
    ImageDraw.Draw(mask).rounded_rectangle([x0, y0, x1, y1], rad, fill=255)
    im.paste(body, (0, 0), mask)
    d = ImageDraw.Draw(im)
    d.rounded_rectangle([x0, y0, x1, y1], rad, outline=(52, 72, 98, 255), width=max(2, size // 64))
    # 顶部内高光
    hl = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    hd = ImageDraw.Draw(hl)
    hd.rounded_rectangle([x0 + rad // 3, y0 + rad // 3, x1 - rad // 3, y0 + rad // 2], rad // 2,
                         fill=(255, 255, 255, 90))
    im = Image.alpha_composite(im, hl)
    d = ImageDraw.Draw(im)
    # 喇叭网纹（机身上部两枚浅色圆点，左右对称）
    for fx in (0.32, 0.68):
        r = int(size * 0.055)
        px, py = int(size * fx), int(size * 0.52)
        d.ellipse([px - r, py - r, px + r, py + r], outline=(196, 208, 222, 255),
                  width=max(2, size // 80))
    # 下行箭头叠于机身上缘（白渐变 + 深描边压交界）
    draw_arrow(d, size, (255, 255, 255), (222, 230, 238), outline=(52, 72, 98, 255))
    return im


def draw_twemoji(size=72):
    """Twemoji 扁平风：#99AAB5 机身 + 白箭头。"""
    im, d = dlna_canvas(size)
    x0, y0, x1, y1 = body_rect(size)
    rad = int(size * 0.14)
    d.rounded_rectangle([x0, y0, x1, y1], rad, fill=(153, 170, 181, 255))
    d.rounded_rectangle([x0 + size * 0.05, y0 + size * 0.05, x1 - size * 0.05, y1 - size * 0.05],
                        rad // 2, fill=(204, 214, 221, 255))
    for fx in (0.32, 0.68):
        r = int(size * 0.055)
        px, py = int(size * fx), int(size * 0.55)
        d.ellipse([px - r, py - r, px + r, py + r], fill=(153, 170, 181, 255))
    draw_arrow(d, size, (255, 255, 255), (255, 255, 255), outline=(153, 170, 181, 255))
    return im


def draw_openmoji(size=618):
    """OpenMoji 线条风：透明底黑描边机身（内部留白）+ 黑箭头。"""
    im, d = dlna_canvas(size)
    w = int(size * 0.055)
    x0, y0, x1, y1 = body_rect(size)
    rad = int(size * 0.14)
    d.rounded_rectangle([x0, y0, x1, y1], rad, outline=(0, 0, 0, 255), width=w)
    for fx in (0.32, 0.68):
        r = int(size * 0.055)
        px, py = int(size * fx), int(size * 0.60)
        d.ellipse([px - r, py - r, px + r, py + r], outline=(0, 0, 0, 255), width=w)
    draw_arrow(d, size, (0, 0, 0), (0, 0, 0), outline=None)
    return im


def main():
    outs = [
        ("fluent_3d", draw_f3d(256)),
        ("twemoji", draw_twemoji(72)),
        ("openmoji", draw_openmoji(618)),
    ]
    for sub, im in outs:
        p = os.path.join(SRC, sub, "dlna.png")
        im.save(p)
        print("[OK]", p, im.size)


if __name__ == "__main__":
    main()

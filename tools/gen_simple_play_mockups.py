#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""§31 简约播放页四候选版式 mockup（320×170，2x 出图；PIL 原型，用项目色板）

色板=RadioUiPriv.h：黑底/主青/淡青白/暗青/琥珀。频率大字以 sans-bold 示意
（实施时可沿用现有 7segment 数码字体或经典自绘段码）。
"""
from PIL import Image, ImageDraw, ImageFont

W, H = 320, 170
BG = (0, 0, 0)
CYAN = (0, 216, 240)        # 0x00D8F0
CYAN_HI = (200, 239, 239)   # 0xC8EFEF
CYAN_DIM = (10, 96, 112)    # 0x0A6070
AMBER = (232, 200, 32)      # 0xE8C820
SEG = (255, 255, 255)

F = lambda s: ImageFont.truetype("C:/Windows/Fonts/simhei.ttf", s)


def base():
    im = Image.new("RGB", (W, H), BG)
    return im, ImageDraw.Draw(im)


def text(d, x, y, s, font, fill, anchor="la"):
    d.text((x, y), s, font=font, fill=fill, anchor=anchor)


def pill(d, cx, cy, w, h, label, font, fg, border):
    d.rounded_rectangle([cx - w // 2, cy - h // 2, cx + w // 2, cy + h // 2],
                        radius=h // 2, outline=border, width=1)
    bb = d.textbbox((0, 0), label, font=font)
    text(d, cx - (bb[2] - bb[0]) // 2, cy - (bb[3] - bb[1]) // 2 - bb[1], label, font, fg)


def freq_hero(d, cx, cy, s="97.40", size=86, unit="MHZ"):
    f = ImageFont.truetype("C:/Windows/Fonts/arialbd.ttf", size)
    bb = d.textbbox((0, 0), s, font=f)
    w = bb[2] - bb[0]
    d.text((cx - w // 2 - bb[0], cy - (bb[3] - bb[1]) // 2 - bb[1]), s, font=f, fill=SEG)
    fu = F(16)
    d.text((cx + w // 2 + 6, cy + 18), unit, font=fu, fill=CYAN)


# ---------- A 经典数调机风（德生式信息面板） ----------
def variant_a():
    im, d = base()
    # 顶栏：模式块 + 频道名
    d.rectangle([6, 8, 46, 28], outline=CYAN_DIM, width=1)
    text(d, 26, 18, "FM", F(14), CYAN, "mm")
    text(d, 56, 18, "自动搜索", F(14), CYAN, "lm")
    text(d, 314, 18, "音乐之声", F(15), CYAN_HI, "rm")
    d.line([6, 34, 314, 34], fill=CYAN_DIM, width=1)
    # 中央频率
    freq_hero(d, 160, 84, "97.40", 84)
    # 底部参数带（步进 | 带宽）
    d.line([6, 138, 314, 138], fill=CYAN_DIM, width=1)
    text(d, 100, 154, "步进 10k", F(16), CYAN_HI, "mm")
    text(d, 160, 148, "|", F(14), CYAN_DIM, "mm")
    text(d, 220, 154, "带宽 AUTO", F(16), CYAN_HI, "mm")
    return im


# ---------- B 现代极简风（app hero + 胶囊） ----------
def variant_b():
    im, d = base()
    freq_hero(d, 160, 66, "97.40", 92)
    text(d, 160, 116, "音乐之声", F(18), CYAN, "mm")
    pill(d, 72, 146, 108, 26, "自动搜索", F(14), CYAN_HI, CYAN_DIM)
    pill(d, 160, 146, 44, 26, "10k", F(14), CYAN_HI, CYAN_DIM)
    pill(d, 248, 146, 72, 26, "AUTO", F(14), CYAN_HI, CYAN_DIM)
    return im


# ---------- C 仪器面板风（左频率区 + 右参数列） ----------
def variant_c():
    im, d = base()
    d.line([218, 8, 218, 162], fill=CYAN_DIM, width=1)
    # 左区：模式小字 + 频率 + 频道名
    text(d, 14, 14, "FM · 自动搜索", F(14), CYAN, "lm")
    f = ImageFont.truetype("C:/Windows/Fonts/arialbd.ttf", 80)
    d.text((16, 44), "97.40", font=f, fill=SEG)
    d.text((16 + 5 * 47, 108), "MHZ", font=F(16), fill=CYAN)
    text(d, 16, 140, "音乐之声", F(18), CYAN, "lm")
    # 右区：标签-值三行
    rows = [("模式", "自动搜索"), ("步进", "10k"), ("带宽", "AUTO")]
    for i, (k, v) in enumerate(rows):
        y = 18 + i * 50
        text(d, 230, y, k, F(13), CYAN_DIM, "lm")
        text(d, 230, y + 18, v, F(17), CYAN_HI, "lm")
        if i < 2:
            d.line([230, y + 44, 310, y + 44], fill=(26, 36, 44), width=1)
    return im


# ---------- D 床头聚焦风（极中之极） ----------
def variant_d():
    im, d = base()
    freq_hero(d, 160, 74, "97.40", 104)
    text(d, 160, 128, "音乐之声", F(16), CYAN, "mm")
    text(d, 160, 154, "自动搜索  ·  10k  ·  AUTO", F(13), CYAN_DIM, "mm")
    return im


if __name__ == "__main__":
    for name, fn in [("A", variant_a), ("B", variant_b), ("C", variant_c), ("D", variant_d)]:
        im = fn()
        im.resize((W * 2, H * 2), Image.NEAREST).save("tools/simple_play_%s.png" % name)
        print("simple_play_%s.png ok" % name)

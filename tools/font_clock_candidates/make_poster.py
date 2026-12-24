# -*- coding: utf-8 -*-
"""合成两张选型总图（供对话正文直接贴图）：
1. zc_topbar_all.png —— 7 行顶栏 6x 大条（现状 + 6 新档）
2. zc_full_all.png   —— 7 档整屏 2x 网格（4 列 × 2 行）
"""
import os
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
SHOTS = os.path.join(HERE, "shots")
SHOTS2 = os.path.join(HERE, "shots2")

TIERS = [
    ("0_current",        SHOTS,  "0 现状 Bahnschrift16（数字高11px）", (255, 255, 255)),
    ("L20_logisoso20",   SHOTS2, "L1 Logisoso 20px（数字高15px）", (120, 255, 140)),
    ("L22_logisoso22",   SHOTS2, "L2 Logisoso 22px（数字高17px）推荐", (120, 255, 140)),
    ("L24_logisoso24",   SHOTS2, "L3 Logisoso 24px 冒号3px（数字高18px）", (120, 255, 140)),
    ("D24_dystopia24",   SHOTS2, "D1 Dystopia 24px（数字高16px）", (140, 190, 255)),
    ("D28_dystopia28",   SHOTS2, "D2 Dystopia 28px 冒号4px（数字高18px）", (140, 190, 255)),
    ("S22_sonicmania22", SHOTS2, "S1 Sonic Mania 22px 拉齐（数字高14px）", (255, 210, 120)),
]

fnt = ImageFont.truetype("C:/Windows/Fonts/msyhbd.ttc", 22)
fnt_small = ImageFont.truetype("C:/Windows/Fonts/msyh.ttc", 18)

# ---------- 图1：顶栏大条 ----------
SC = 6
BW, BH = 94, 26
LBL_W = 560
GAP = 16
cols = [LBL_W, BW * SC + 8, BW * SC + 8]
W1 = sum(cols) + 32
H1 = GAP + len(TIERS) * (BH * SC + GAP + 26)
im1 = Image.new("RGB", (W1, H1), (18, 20, 24))
d1 = ImageDraw.Draw(im1)
d1.text((LBL_W + 10, 4), "FM 顶栏 6x", font=fnt_small, fill=(255, 210, 60))
d1.text((LBL_W + BW * SC + 42, 4), "网收顶栏 6x", font=fnt_small, fill=(255, 210, 60))
y = GAP + 26
for tier, sd, label, color in TIERS:
    d1.text((12, y + BH * SC // 2 - 14), label, font=fnt, fill=color)
    for k, (tag, cap) in enumerate([("fm", ""), ("net", "")]):
        src = Image.open(os.path.join(sd, "%s_%s.png" % (tier, tag))).crop((112, 0, 206, 26))
        big = src.resize((BW * SC, BH * SC), Image.NEAREST)
        x = LBL_W + k * (BW * SC + 24)
        im1.paste(big, (x, y))
    y += BH * SC + GAP
p1 = os.path.join(HERE, "zc_topbar_all.png")
im1.save(p1, optimize=True)
print(p1, im1.size, "%.0fKB" % (os.path.getsize(p1) / 1024))

# ---------- 图2：整屏网格 2x ----------
FW, FH = 320 * 2, 170 * 2
LBLH = 34
colw = FW + 24
W2 = colw * 4 + 32
rows2 = (len(TIERS) + 3) // 4
H2 = 12 + rows2 * (FH + LBLH + 18)
im2 = Image.new("RGB", (W2, H2), (18, 20, 24))
d2 = ImageDraw.Draw(im2)
for i, (tier, sd, label, color) in enumerate(TIERS):
    r, c = divmod(i, 4)
    x = 16 + c * colw
    y = 12 + r * (FH + LBLH + 18)
    d2.text((x, y), label, font=fnt_small, fill=color)
    for k, tag in enumerate(["fm", "net"]):
        src = Image.open(os.path.join(sd, "%s_%s.png" % (tier, tag)))
        im2.paste(src, (x + k * (FW + 24), y + LBLH))
p2 = os.path.join(HERE, "zc_full_all.png")
im2.save(p2, optimize=True)
print(p2, im2.size, "%.0fKB" % (os.path.getsize(p2) / 1024))

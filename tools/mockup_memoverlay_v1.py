# -*- coding: utf-8 -*-
"""主菜单顶带微调 + 内存全局浮层 选型稿（PIL，不动代码）——用户 2026-10-20 需求①②
顶带修正（唯一案）：电池下移1px(y3..19)+右距7px；chips 加高16 与电池同域；资源栏移除。
浮层三位置候选：右上(y2..16,盖顶栏) / 右下(y150..164) / 左下。半透明黑底+m10 黄字，低水位红。
"""
from PIL import Image, ImageDraw, ImageFont

BG = (0x10, 0x10, 0x18)
PANEL = (0x1A, 0x1E, 0x26)
FG = (0xFF, 0xFF, 0xFF)
FG2 = (0xD0, 0xD6, 0xDC)
DIM = (0x88, 0x88, 0xA0)
BRAND = (0xFF, 0xB3, 0x00)
BRANDDIM = (0x7A, 0x5A, 0x16)
DATA = (0x00, 0xD8, 0xF0)
DATADIM = (0x0A, 0x60, 0x70)
OK = (0x00, 0xC8, 0x60)
WARN = (0xE8, 0xC8, 0x20)
RED = (0xE0, 0x5A, 0x5A)
BLK = (0x10, 0x10, 0x18)

F_CN = ImageFont.truetype(r"C:\Windows\Fonts\msyh.ttc", 12)
F_CN10 = ImageFont.truetype(r"C:\Windows\Fonts\msyh.ttc", 10)
F_TITLE = ImageFont.truetype(r"C:\Windows\Fonts\msyh.ttc", 13)
F_MONO = ImageFont.truetype(r"C:\Windows\Fonts\consola.ttf", 12)
F_MONO10 = ImageFont.truetype(r"C:\Windows\Fonts\consola.ttf", 10)
F_MONOB = ImageFont.truetype(r"C:\Windows\Fonts\consolab.ttf", 30)

def seg_color(n): return RED if n <= 1 else (WARN if n == 2 else OK)

def draw_batt5(d, x, y, seg, charging=False):
    """34×16 主菜单规格：壳 32×16+帽 2×7；段 5×10 缝 1 x=2,8,14,20,26"""
    d.rounded_rectangle([x, y, x + 31, y + 15], radius=3, outline=DIM, width=1)
    d.rounded_rectangle([x + 32, y + 5, x + 33, y + 11], radius=1, fill=DIM)
    c = OK if charging else seg_color(seg)
    for i in range(5):
        sx = x + 2 + i * 6
        if i < seg:
            d.rectangle([sx, y + 3, sx + 4, y + 12], fill=c)

def draw_wifi(d, cx, cy, color, level=3):
    d.ellipse([cx - 1.5, cy + 2, cx + 1.5, cy + 5], fill=color)
    for i, r in enumerate([3.5, 6.5, 9.5]):
        if level > i:
            d.arc([cx - r, cy - r, cx + r, cy + r], start=225, end=315, fill=color, width=2)

def draw_bolt(d, x, y, col=WARN):
    pts = [(x + 5, y), (x + 1, y + 7), (x + 4, y + 7), (x + 1, y + 13),
           (x + 8, y + 4), (x + 5, y + 4), (x + 8, y)]
    d.polygon(pts, fill=col)

def chip16(d, x, text, state):
    """chip 高16（与电池同域 y3..19）"""
    tw = d.textlength(text, font=F_MONO10)
    w = int(tw) + 8
    if state == 'off':
        oc = tc = DIM; opa = 0.35
    elif state == 'listen':
        oc = DIM; tc = FG2; opa = 1.0
    else:
        oc = tc = OK; opa = 1.0
    ec = tuple(int(c * opa + 0x10 * (1 - opa)) for c in oc)
    d.rounded_rectangle([x, 3, x + w - 1, 18], radius=5, outline=ec, width=1)
    d.text((x + 4, 4), text, font=F_MONO10, fill=tc if opa > 0.5 else tuple(int(c*0.4+0x10*0.6) for c in tc))
    return w

def menu_bg(d):
    d.rectangle([0, 0, 319, 169], fill=BG)
    d.rounded_rectangle([-14, 26, 62, 138], radius=10, outline=BRANDDIM, width=1)
    d.rounded_rectangle([258, 26, 334, 138], radius=10, outline=BRANDDIM, width=1)
    d.text((10, 74), "时钟", font=F_CN, fill=FG2)
    d.text((278, 74), "网络", font=F_CN, fill=FG2)
    d.rounded_rectangle([96, 30, 224, 142], radius=10, outline=BRAND, width=2)
    d.rounded_rectangle([136, 48, 184, 96], radius=8, fill=BRANDDIM)
    d.text((160, 108), "收音机", font=F_CN, fill=FG, anchor="mm")

def strip_new(d, chips=("on", "on", "listen", "on"), batt_seg=4):
    """新顶带：chips 高16 y3..19；电池下移1px y3..19 右距7px(x279..313)；无资源栏"""
    xs = [4, 28, 58, 96]
    for t, st, x in zip(("FM", "NET", "DLNA", "AIR"), chips, xs):
        chip16(d, x, t, st)
    wx = 262
    draw_wifi(d, wx, 12, FG, 3)
    d.rounded_rectangle([wx + 6, 2, wx + 13, 9], radius=2, fill=DATA)
    d.text((wx + 9, 5), "3", font=F_MONO10, fill=BLK, anchor="mm")
    draw_batt5(d, 279, 3, batt_seg)

def overlay(d, pos, mem="I:96K E:3.0M", low=False):
    """内存浮层：半透明黑底圆角2 + m10 黄/红字。pos=rb/lb/rt"""
    tw = d.textlength(mem, font=F_MONO10)
    w, h = int(tw) + 8, 14
    if pos == 'rb': x, y = 316 - w, 152
    elif pos == 'lb': x, y = 4, 152
    else: x, y = 316 - w, 2
    d.rounded_rectangle([x, y, x + w - 1, y + h - 1], radius=2, fill=(0, 0, 0))
    # 半透明感：PIL RGB 无 alpha，用暗底近似 OPA_60
    col = RED if low else WARN
    d.text((x + 4, y + 2), mem, font=F_MONO10, fill=col)

def fm_page(d):
    d.rectangle([0, 0, 319, 169], fill=BG)
    d.rounded_rectangle([2, 2, 45, 23], radius=3, fill=WARN)
    d.text((24, 13), "FM", font=F_CN, fill=BLK, anchor="mm")
    d.rounded_rectangle([48, 2, 85, 23], radius=3, fill=DATA)
    d.text((66, 13), "WBFM", font=F_CN10, fill=BLK, anchor="mm")
    d.rounded_rectangle([88, 2, 117, 23], radius=3, fill=PANEL, outline=BRANDDIM, width=1)
    d.text((102, 13), "ST", font=F_MONO10, fill=BRAND, anchor="mm")
    d.rounded_rectangle([120, 2, 197, 23], radius=3, fill=DATA)
    d.text((128, 13), "12:34:56", font=F_MONO, fill=BLK, anchor="lm")
    d.rounded_rectangle([200, 2, 225, 23], radius=3, fill=DATA)
    draw_wifi(d, 210, 12, BLK, 3)
    d.rounded_rectangle([215, 3, 222, 10], radius=1, fill=DATA)
    d.text((218, 6), "3", font=F_MONO10, fill=BLK, anchor="mm")
    d.rounded_rectangle([228, 2, 267, 23], radius=3, fill=DATA)
    d.text((234, 13), "♪ 21", font=F_CN10, fill=BLK, anchor="lm")
    d.rounded_rectangle([270, 2, 317, 23], radius=3, outline=DIM, width=1)
    for i in range(5):
        sx = 272 + i * 9
        if i < 4:
            d.rectangle([sx, 5, sx + 7, 19], fill=OK)
    d.rounded_rectangle([318, 8, 319, 15], radius=1, fill=DIM)
    d.text((160, 88), "97.40", font=F_MONOB, fill=FG, anchor="mm")
    d.text((250, 88), "MHZ", font=F_MONO, fill=DIM, anchor="lm")
    for i in range(0, 320, 8):
        h = 6 if (i // 8) % 5 else 12
        d.line([i, 162, i, 162 - h], fill=DIM, width=1)
    d.line([166, 168, 166, 152], fill=BRAND, width=2)
    d.text((10, 132), "保定燕赵之声 News:", font=F_CN10, fill=DATA)

def netplay_page(d):
    d.rectangle([0, 0, 319, 169], fill=BG)
    d.text((80, 26), "中国之声", font=F_CN, fill=FG)
    d.rounded_rectangle([288, 28, 305, 38], radius=2, outline=DIM, width=1)
    d.rectangle([306, 31, 307, 35], fill=DIM)
    for i in range(5):
        if i < 4:
            d.rectangle([290 + i * 3, 30, 291 + i * 3, 36], fill=OK)
    d.text((160, 66), "♪ Now Playing", font=F_CN, fill=FG2, anchor="mm")
    import math
    for i in range(24):
        x = 40 + i * 10
        h = 10 + abs(math.sin(i * 0.7)) * 34
        d.rectangle([x, 140 - h, x + 6, 140], fill=DATA if i % 3 else BRAND)
    d.text((160, 158), "00:42:17", font=F_MONO, fill=DIM, anchor="mm")
    d.text((262, 47), "[1/96]", font=F_MONO10, fill=DIM, anchor="rm")

CELL_W, CELL_H, BAR_H = 320, 170, 26

def cell(title, painter):
    img = Image.new("RGB", (CELL_W, CELL_H), BG)
    d = ImageDraw.Draw(img)
    painter(d)
    out = Image.new("RGB", (CELL_W, CELL_H + BAR_H), (24, 24, 30))
    db = ImageDraw.Draw(out)
    db.text((6, 5), title, font=F_TITLE, fill=(255, 216, 144))
    out.paste(img, (0, BAR_H))
    return out

cells = [
    ("① 主菜单·顶带修正(唯一案)：chips高16同域/电池下移1px右距7px/资源栏移除 + 内存浮层·右下(推荐)",
     lambda d: (menu_bg(d), strip_new(d), overlay(d, 'rb'))),
    ("② 主菜单·内存浮层·左下对照",
     lambda d: (menu_bg(d), strip_new(d), overlay(d, 'lb'))),
    ("③ FM页·浮层右下(半透明盖刻度尺右端)；低水位红示例 I:19K",
     lambda d: (fm_page(d), overlay(d, 'rb', "I:19K E:3.0M", low=True))),
    ("④ FM页·浮层左下对照(盖刻度尺左端)",
     lambda d: (fm_page(d), overlay(d, 'lb'))),
    ("⑤ 网收播放页·浮层右下(盖FFT右下角)",
     lambda d: (netplay_page(d), overlay(d, 'rb'))),
    ("⑥ 主菜单·浮层右上对照(盖顶带chips——不推荐)",
     lambda d: (menu_bg(d), strip_new(d), overlay(d, 'rt'))),
]

COLS = 2
grid = Image.new("RGB", (CELL_W * COLS, (CELL_H + BAR_H) * 3), (0, 0, 0))
for i, (t, p) in enumerate(cells):
    grid.paste(cell(t, p), ((i % COLS) * CELL_W, (i // COLS) * (CELL_H + BAR_H)))
grid = grid.resize((grid.width * 2, grid.height * 2), Image.NEAREST)
grid.save("sim/memoverlay_mockups.png")
print("saved sim/memoverlay_mockups.png", grid.size)

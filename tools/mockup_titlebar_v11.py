# -*- coding: utf-8 -*-
"""主界面标题栏与电池分段方案 v1.1 效果图（PIL 选型稿，不动真实代码）
六格 320x170 mockup -> 2x NEAREST 拼图 sim/titlebar_mockups.png
几何/配色严格按 docs/主界面标题栏与电池分段方案.md C.1/C.2 与 UiTheme.h 玄金皮肤。
"""
from PIL import Image, ImageDraw, ImageFont

# 玄金皮肤（UiTheme.h kSkins[0]）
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
BLK_TXT = (0x10, 0x10, 0x18)

F_CN = ImageFont.truetype(r"C:\Windows\Fonts\msyh.ttc", 12)
F_CN_S = ImageFont.truetype(r"C:\Windows\Fonts\msyh.ttc", 10)
F_TITLE = ImageFont.truetype(r"C:\Windows\Fonts\msyh.ttc", 13)
F_MONO = ImageFont.truetype(r"C:\Windows\Fonts\consola.ttf", 12)
F_MONO_B = ImageFont.truetype(r"C:\Windows\Fonts\consolab.ttf", 30)
F_MONO10 = ImageFont.truetype(r"C:\Windows\Fonts\consola.ttf", 10)

def seg_color(n):
    return RED if n <= 1 else (WARN if n == 2 else OK)

def draw_batt5(d, x, y, seg, charging=False, shell_w=31, h=16):
    """五段电池 34x16（顶栏/主菜单规格）：外壳 31x16 + 帽 2x7；段 4x10 缝1 x=3,8,13,18,23"""
    d.rounded_rectangle([x, y, x + shell_w - 1, y + h - 1], radius=3, outline=DIM, width=1)
    d.rounded_rectangle([x + shell_w, y + 5, x + shell_w + 1, y + 11], radius=1, fill=DIM)
    c = OK if charging else seg_color(seg)
    for i in range(5):
        sx = x + 3 + i * 5
        if i < seg:
            d.rectangle([sx, y + 3, sx + 3, y + h - 4], fill=c)
    if charging:
        draw_bolt(d, x + shell_w - 8, y + h - 9)

def draw_bolt(d, x, y):
    """闪电 7x9"""
    pts = [(x + 4, y), (x + 1, y + 5), (x + 3, y + 5), (x + 1, y + 9),
           (x + 6, y + 3), (x + 4, y + 3), (x + 6, y)]
    d.polygon(pts, fill=OK)

def draw_wifi(d, cx, cy, color, level=3):
    """LV_SYMBOL_WIFI 近似：点 + 三条上扇圆弧（level 控制弧数）；cy=弧心，总高 ~15px"""
    d.ellipse([cx - 1.5, cy + 2, cx + 1.5, cy + 5], fill=color)
    for i, r in enumerate([3.5, 6.5, 9.5]):
        if level > i:
            d.arc([cx - r, cy - r, cx + r, cy + r], start=225, end=315, fill=color, width=2)

def chip(d, x, y, text, state, w=None):
    """后台 chip 高14：state= 'off'隐藏 / 'dim'灰显 / 'listen'侦听暗亮 / 'on'亮绿"""
    f = F_MONO10
    tw = d.textlength(text, font=f)
    w = w or int(tw) + 8
    if state == 'off':
        return w
    if state == 'dim':
        oc, tc, fill = DIM, DIM, None
    elif state == 'listen':
        oc, tc, fill = DIM, FG2, None
    else:  # on
        oc, tc, fill = OK, OK, None
    d.rounded_rectangle([x, y, x + w - 1, y + 13], radius=4, outline=oc, width=1,
                        fill=fill if fill else (0, 0, 0, 0))
    d.text((x + 4, y + 1), text, font=f, fill=tc)
    return w

def menu_bg(d):
    """主菜单底：轮盘卡示意（中心卡+左右侧翼，y域 26..142，顶带 y2..18 独立）"""
    d.rectangle([0, 0, 319, 169], fill=BG)
    # 左右翼卡（非焦点 y=26，示意）
    d.rounded_rectangle([-14, 26, 62, 138], radius=10, outline=BRANDDIM, width=1)
    d.rounded_rectangle([258, 26, 334, 138], radius=10, outline=BRANDDIM, width=1)
    d.text((10, 74), "时钟", font=F_CN, fill=FG2)
    d.text((278, 74), "网络", font=F_CN, fill=FG2)
    # 中心聚焦卡 y30..142
    d.rounded_rectangle([96, 30, 224, 142], radius=10, outline=BRAND, width=2)
    d.rounded_rectangle([136, 48, 184, 96], radius=8, fill=BRANDDIM)
    d.text((160, 108), "收音机", font=F_CN, fill=FG, anchor="mm")

def topstrip(d, chips, mem, wifi_state, wifi_lvl, batt_seg, batt_chg=False):
    """顶带 y=2..18（方案 C.2）：chips=[('FM','on'),...] 固定槽位 x=4/28/58/94"""
    xs = [4, 28, 58, 94]
    for (t, st), x in zip(chips, xs):
        chip(d, x, 3, t, st)
    if mem:
        d.text((132, 4), mem, font=F_MONO, fill=DIM)
    # WiFi 中心 x262（右缘 -58）；关/未连=完整图标变色；电池右缘 -8 → x278..312
    wx = 262
    if wifi_state == 'off':
        draw_wifi(d, wx, 12, DIM, 3)         # 关闭=完整图标暗灰（无角标）
    elif wifi_state == 'disc':
        draw_wifi(d, wx, 12, DATADIM, 3)     # 已开未连=完整图标暗青
    else:
        draw_wifi(d, wx, 12, FG, wifi_lvl)
        if wifi_lvl > 0:
            d.rounded_rectangle([wx + 6, 2, wx + 13, 9], radius=2, fill=DATA)
            d.text((wx + 9, 5), str(wifi_lvl), font=F_MONO10, fill=BLK_TXT, anchor="mm")
    draw_batt5(d, 278, 2, batt_seg, batt_chg)

def panel(title):
    img = Image.new("RGB", (320, 170), BG)
    d = ImageDraw.Draw(img)
    bar = Image.new("RGB", (320, 24), (24, 24, 30))
    db = ImageDraw.Draw(bar)
    db.text((6, 4), title, font=F_TITLE, fill=(0xFF, 0xD8, 0x90))
    return img, d, bar

def batt_block_topbar(d, seg, charging=False):
    """FM/网收页顶栏电池块 48x22@270,2：透明底 + 五段表 34x16 居中（C.3）"""
    draw_batt5(d, 270 + 7, 2 + 3, seg, charging)

def fm_page(d, seg, charging=False):
    d.rectangle([0, 0, 319, 169], fill=BG)
    # 左段：FM 黄块 44x22 + WBFM 青块 38x22 + 模式块 30x22（现状几何）
    d.rounded_rectangle([2, 2, 45, 23], radius=3, fill=WARN)
    d.text((24, 13), "FM", font=F_CN, fill=BLK_TXT, anchor="mm")
    d.rounded_rectangle([48, 2, 85, 23], radius=3, fill=DATA)
    d.text((66, 13), "WBFM", font=F_CN_S, fill=BLK_TXT, anchor="mm")
    d.rounded_rectangle([88, 2, 117, 23], radius=3, fill=PANEL, outline=BRANDDIM, width=1)
    d.text((102, 13), "ST", font=F_MONO10, fill=BRAND, anchor="mm")
    # 右四件
    d.rounded_rectangle([120, 2, 197, 23], radius=3, fill=DATA)
    d.text((128, 13), "12:34:56", font=F_MONO, fill=BLK_TXT, anchor="lm")
    d.rounded_rectangle([200, 2, 225, 23], radius=3, fill=DATA)
    draw_wifi(d, 209, 13, BLK_TXT, 3)
    d.rounded_rectangle([215, 3, 222, 10], radius=1, fill=DATA)
    d.text((218, 6), "3", font=F_MONO10, fill=BLK_TXT, anchor="mm")
    d.rounded_rectangle([228, 2, 267, 23], radius=3, fill=DATA)
    d.text((234, 13), "♪ 21", font=F_CN_S, fill=BLK_TXT, anchor="lm")
    batt_block_topbar(d, seg, charging)
    # 主体示意：频率大字 + 刻度
    d.text((160, 88), "100.0", font=F_MONO_B, fill=FG, anchor="mm")
    d.text((250, 88), "MHZ", font=F_MONO, fill=DIM, anchor="lm")
    for i in range(0, 320, 8):
        h = 6 if (i // 8) % 5 else 12
        d.line([i, 150, i, 150 - h], fill=DIM, width=1)
    d.line([160, 156, 160, 140], fill=BRAND, width=2)

def netplay_page(d, seg, charging=False):
    d.rectangle([0, 0, 319, 169], fill=BG)
    # 台名行 y20 + 右上迷你电量 20x11 @288,28
    d.text((80, 26), "Classic Radio 轻音频道", font=F_CN, fill=FG)
    # 迷你五段 20x11（C.4：外壳 17x11 + 帽 2x5，段 2x5 缝 0 x=2,4,6,8,10）
    bx, by = 288, 28
    d.rounded_rectangle([bx, by, bx + 16, by + 10], radius=2, outline=DIM, width=1)
    d.rectangle([bx + 17, by + 3, bx + 18, by + 7], fill=DIM)
    c = OK if charging else seg_color(seg)
    for i in range(5):
        if i < seg:
            d.rectangle([bx + 2 + i * 2, by + 2, bx + 3 + i * 2, by + 8], fill=c)
    if charging:
        draw_bolt(d, bx + 8, by + 2)
    # 主体示意：歌名 + FFT 柱
    d.text((160, 66), "♪ Midnight City  (icy 歌名跑马灯)", font=F_CN, fill=FG2, anchor="mm")
    import math
    for i in range(24):
        x = 40 + i * 10
        h = 10 + abs(math.sin(i * 0.7)) * 34
        d.rectangle([x, 140 - h, x + 6, 140], fill=DATA if i % 3 else BRAND)
    d.text((160, 158), "00:42:17", font=F_MONO, fill=DIM, anchor="mm")

CELL_W, CELL_H, BAR_H = 320, 170, 24
COLS, ROWS = 2, 3

def cell(idx, title, painter):
    img, d, bar = panel(title)
    painter(d)
    out = Image.new("RGB", (CELL_W, CELL_H + BAR_H))
    out.paste(bar, (0, 0))
    out.paste(img, (0, BAR_H))
    return out

# ① 裸元素+隐藏式（D1a+D2a，D5b 两档色）：FM/NET 播放亮绿，DLNA/AIR 侦听暗亮
p1 = lambda d: (menu_bg(d), topstrip(d,
    [('FM', 'on'), ('NET', 'on'), ('DLNA', 'listen'), ('AIR', 'listen')],
    "I:96K E:3.0M", 'on', 3, 4))
# ② 低状态：仅 FM 亮，其余隐藏（固定槽位空置）；WiFi 关灰；电池 1 段红
p2 = lambda d: (menu_bg(d), topstrip(d,
    [('FM', 'on'), ('NET', 'off'), ('DLNA', 'off'), ('AIR', 'off')],
    "I:88K E:2.9M", 'off', 0, 1))
# ③ 彩块风格（D1b）：同①但元素带块底
def p3(d):
    menu_bg(d)
    # chips 带底
    st = [('FM', OK), ('NET', OK), ('DLNA', None), ('AIR', None)]
    xs = [4, 28, 58, 94]
    for (t, c), x in zip(st, xs):
        if c:
            d.rounded_rectangle([x, 3, x + d.textlength(t, font=F_MONO10) + 7, 16], radius=4, fill=c)
            d.text((x + 4, 4), t, font=F_MONO10, fill=BLK_TXT)
        else:
            d.rounded_rectangle([x, 3, x + d.textlength(t, font=F_MONO10) + 7, 16], radius=4, fill=PANEL, outline=DIM)
            d.text((x + 4, 4), t, font=F_MONO10, fill=FG2)
    d.rounded_rectangle([128, 2, 224, 18], radius=3, fill=PANEL)
    d.text((133, 4), "I:96K E:3.0M", font=F_MONO, fill=FG2)
    d.rounded_rectangle([238, 2, 266, 18], radius=3, fill=DATA)
    draw_wifi(d, 249, 12, BLK_TXT, 3)
    d.rounded_rectangle([257, 2, 264, 9], radius=2, fill=DATA)
    d.text((260, 5), "3", font=F_MONO10, fill=BLK_TXT, anchor="mm")
    draw_batt5(d, 278, 2, 4)
# ④ 灰显常驻对照（D2b）：NET/DLNA/AIR 灰显可见，WiFi 未连暗青，电池 2 段黄
p4 = lambda d: (menu_bg(d), topstrip(d,
    [('FM', 'dim'), ('NET', 'dim'), ('DLNA', 'listen'), ('AIR', 'dim')],
    "I:91K E:3.0M", 'disc', 0, 2))
# ⑤ FM 页顶栏五段电池
p5 = lambda d: fm_page(d, 3)
# ⑥ 网收播放页迷你五段（充电态）
p6 = lambda d: netplay_page(d, 4, charging=True)

titles = ["① 主菜单·裸元素·隐藏式（推荐 D1a+D2a+D5b）",
          "② 低状态：仅FM亮/WiFi关灰/1格红（D2a）",
          "③ 主菜单·彩块风格（D1b 与播放页统一）",
          "④ 灰显常驻对照（D2b）+WiFi未连暗青+2格黄",
          "⑤ FM/网收列表页顶栏：五段电池去百分比",
          "⑥ 网收播放页：迷你五段电量（充电态）"]
painters = [p1, p2, p3, p4, p5, p6]

grid = Image.new("RGB", (CELL_W * COLS, (CELL_H + BAR_H) * ROWS), (0, 0, 0))
for i, (t, p) in enumerate(zip(titles, painters)):
    c = cell(i, t, p)
    grid.paste(c, ((i % COLS) * CELL_W, (i // COLS) * (CELL_H + BAR_H)))
grid = grid.resize((grid.width * 2, grid.height * 2), Image.NEAREST)
grid.save("sim/titlebar_mockups.png")
print("saved sim/titlebar_mockups.png", grid.size)

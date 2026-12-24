#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""RadioUI 离屏渲染自检：严格按 RadioUI.cpp 的布局参数渲染 320×170 模拟画面，
与参照图并排输出，供像素级比对（在烧录前抓出布局/颜色/坐标偏差）。
用法：python tools/render_ui_preview.py [参照图路径]
"""
import sys
from PIL import Image, ImageDraw, ImageFont

# ==== RadioUI.cpp 色板（原样） ====
CYAN = (0x20, 0xC0, 0xE0)
CYAN_HI = (0xA0, 0xE0, 0xE0)
CYAN_DIM = (0x0A, 0x60, 0x70)
AMBER = (0xC0, 0xA0, 0x40)
ORANGE = (0xE8, 0x60, 0x20)
RSSI_Y = (0xE0, 0xC0, 0x50)
FG = (0xD0, 0xD0, 0xD0)
PANEL = (0x20, 0x28, 0x30)
BLACK = (0, 0, 0)

HEI = "C:/Windows/Fonts/simhei.ttf"
f14 = ImageFont.truetype(HEI, 14)
f10 = ImageFont.truetype(HEI, 10)
f22 = ImageFont.truetype(HEI, 22)

# ==== 七段码参数（RadioUI.cpp 原样） ====
SEG_W, SEG_H, SEG_T, SEG_GAP = 32, 64, 7, 4
SEG_TABLE = [0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F]


def seg_digit(d, x, y, ch=CYAN_HI):
    """斜切段（45° 端角，DSEG 风格近似）"""
    seg = SEG_TABLE[d]
    hh = SEG_H // 2
    inner = SEG_T // 2 + 1
    out = []
    # 横段：梯形
    def hseg(x0, y0, w):
        t = SEG_T
        pts_l = [(x0, y0), (x0 + t // 2, y0), (x0, y0 + t - 1)]           # 左斜角
        poly = [(x0 + t // 2, y0), (x0 + w - t // 2, y0),
                (x0 + w, y0 + t // 2), (x0 + w - t // 2, y0 + t),
                (x0 + t // 2, y0 + t), (x0, y0 + t // 2)]
        out.append((poly, ch))
    def vseg(x0, y0, h):
        t = SEG_T
        poly = [(x0, y0 + t // 2), (x0 + t // 2, y0),
                (x0 + t - 1, y0 + t // 2), (x0 + t - 1, y0 + h - t // 2),
                (x0 + t // 2, y0 + h), (x0, y0 + h - t // 2)]
        out.append((poly, ch))
    if seg & 0x01: hseg(x + inner, y, SEG_W - inner * 2)
    if seg & 0x40: hseg(x + inner, y + hh - SEG_T // 2, SEG_W - inner * 2)
    if seg & 0x08: hseg(x + inner, y + SEG_H - SEG_T, SEG_W - inner * 2)
    if seg & 0x20: vseg(x, y + inner, hh - inner + SEG_T // 2)
    if seg & 0x10: vseg(x, y + hh + SEG_T // 2 - 1, hh - inner + SEG_T // 2)
    if seg & 0x02: vseg(x + SEG_W - SEG_T, y + inner, hh - inner + SEG_T // 2)
    if seg & 0x04: vseg(x + SEG_W - SEG_T, y + hh + SEG_T // 2 - 1, hh - inner + SEG_T // 2)
    return out


def render(freq="94.50", band="FM", band_dim="VHF", station="保定燕赵之声",
           stereo=True, rssi=47, snr=31, step=10, vol=21, clock=None):
    im = Image.new("RGB", (320, 170), BLACK)
    dr = ImageDraw.Draw(im)

    # 顶栏：波段组双标签（bandGrp: 48×24 @ (6,4) 与 (57,4)）
    dr.rectangle([6, 4, 54, 28], outline=CYAN_DIM)
    dr.text((6 + 24 - 12, 8), band_dim, font=f14, fill=CYAN)
    dr.rectangle([57, 4, 105, 28], fill=CYAN)
    dr.text((57 + 24 - 11, 8), band, font=f14, fill=BLACK)

    # 模式图标（自绘燕尾旗 24×22 @ (110,4)）
    dr.rectangle([112, 4, 114, 25], fill=AMBER)              # 旗杆
    dr.polygon([(116, 5), (116, 15), (130, 10)], fill=AMBER)  # 旗面
    dr.polygon([(130, 10), (125, 8), (125, 12)], fill=BLACK)  # 燕尾缺口

    # 时钟（RDS CT 无效→隐藏；有→TOP_MID+10）
    if clock:
        dr.text((160 - 28, 8), clock, font=f14, fill=CYAN)

    # 音量（图标@RIGHT-66 + 数字@RIGHT-46）
    dr.text((254, 8), "VV", font=f14, fill=CYAN)   # 喇叭图标近似
    dr.text((274, 8), str(vol), font=f14, fill=CYAN)
    # 橙色分隔条 ×2（RIGHT-26 与 RIGHT-108）
    dr.rectangle([292, 6, 293, 21], fill=ORANGE)
    dr.rectangle([210, 6, 211, 21], fill=ORANGE)
    # RSSI 黄字（RIGHT-6）
    t = str(rssi)
    tw = dr.textlength(t, font=f14)
    dr.text((314 - tw, 8), t, font=f14, fill=RSSI_Y)

    # 频率：自绘七段码（斜切段） @ (10,32)
    x = 10
    for c in freq:
        if c.isdigit():
            for poly, ch in seg_digit(int(c), x, 32):
                dr.polygon(poly, fill=ch)
            x += SEG_W + SEG_GAP
        elif c == ".":
            dr.rectangle([x, 32+SEG_H-SEG_T, x+SEG_T, 32+SEG_H], fill=CYAN_HI)
            x += SEG_T + SEG_GAP
    freq_w = x - SEG_GAP - 10
    # 单位（动态跟随右下）
    dr.text((10 + freq_w + 4, 32 + SEG_H - 14), "MHZ", font=f14, fill=CYAN)

    # 立体声双弧 + 中点（(226,50)(214,50) r10、点(226,58)）
    if stereo:
        dr.arc([214, 50, 234, 70], 110, 250, fill=CYAN, width=2)
        dr.arc([202, 50, 222, 70], 290, 70, fill=CYAN, width=2)
        dr.ellipse([224, 56, 228, 60], fill=CYAN)

    # 台名（font_cn_24 @ (14,102) CYAN_HI）
    if station:
        dr.text((14, 102), station, font=f22, fill=CYAN_HI)

    # 右侧信息块（容器 70×100 @ RIGHT-6,y34；行 66×22 @ y=34+i*25）
    for i, (lbl, val) in enumerate([("SNR", str(snr)), ("RSS", str(rssi)),
                                    ("BW", "AUT"), ("STEP", "%uk" % step)]):
        y0 = 34 + i * 25
        dr.rounded_rectangle([244, y0, 310, y0 + 22], 4, fill=PANEL)
        dr.text((248, y0 + 4), lbl, font=f10, fill=AMBER)
        vw = dr.textlength(val, font=f10)
        dr.text((306 - vw, y0 + 4), val, font=f10, fill=CYAN_HI)

    # 刻度尺（320×28 @ 底部：数字10px@y143；大刻度 y157-168；小刻度 y157-162；橙指针+三角）
    ytop = 142
    major = 1000
    for f in range(91000, 98000, 1000):  # 91~97 示例窗口
        xx = int((f - 91000) / 6000.0 * 320)
        if xx < 0 or xx > 319:
            continue
        lbl = "%d.%d" % (f // 1000, f % 1000 // 100)
        lw = dr.textlength(lbl, font=f10)
        dr.text((xx - lw / 2, ytop + 1), lbl, font=f10, fill=CYAN)
        dr.rectangle([xx, ytop + 15, xx + 1, ytop + 26], fill=CYAN_HI)
        for k in (1, 2):
            mx = xx - int(k * (1000 / 3) / 6000.0 * 320)
            dr.rectangle([mx, ytop + 15, mx, ytop + 20], fill=CYAN_DIM)
    # 橙指针
    dr.rectangle([159, ytop + 12, 160, 169], fill=ORANGE)
    dr.polygon([(157, ytop + 4), (163, ytop + 4), (160, ytop + 11)], fill=ORANGE)
    return im


def render_menu_open(base):
    """叠加菜单打开态（按 RadioUI.cpp 参数：面板 100x162@(8,4)，9 行 17px 间距）"""
    dr = ImageDraw.Draw(base)
    dr.rounded_rectangle([8, 4, 108, 166], 6, fill=PANEL, outline=FG)
    items = ["向上扫描", "向下扫描", "波段选择", "存入预置",
             "读取预置", "音量", "步进", "静音", "返回主页"]
    for i, it in enumerate(items):
        y0 = 8 + i * 17
        sel = (i == 2)
        if sel:
            dr.rounded_rectangle([12, y0, 104, y0 + 16], 2, fill=CYAN)
        dr.text((16, y0), it, font=f14, fill=BLACK if sel else FG)
    return base


def render_list_open(base):
    """叠加电台列表面板（104x132@RIGHT-6,y30；标题+5 行 22px）"""
    dr = ImageDraw.Draw(base)
    dr.rounded_rectangle([210, 30, 314, 162], 6, fill=PANEL, outline=CYAN)
    dr.text((232, 32), "电台列表", font=f14, fill=CYAN)
    for i in range(5):
        y0 = 48 + i * 22
        sel = (i == 1)
        dr.rounded_rectangle([214, y0, 310, y0 + 20], 3,
                             fill=CYAN if sel else PANEL)
        dr.text((218, y0 + 2), "P%d  94.50" % (i + 1), font=f10,
                fill=BLACK if sel else FG)
    return base


def render_vol_open(base, vol=30, center=False):
    """叠加音量弹窗（116x64；菜单/列表打开时居中，否则左下）"""
    dr = ImageDraw.Draw(base)
    if center:
        x0, y0 = 102, 53
    else:
        x0, y0 = 10, 106
    dr.rounded_rectangle([x0, y0, x0 + 116, y0 + 64], 6, fill=CYAN)
    dr.text((x0 + 6, y0 + 4), "音量", font=f14, fill=(0, 48, 64))
    tw = dr.textlength(str(vol), font=f22)
    dr.text((x0 + 110 - tw, y0 + 6), str(vol), font=f22, fill=BLACK)
    barw = int(100 * vol / 63)
    dr.rounded_rectangle([x0 + 8, y0 + 54, x0 + 8 + barw, y0 + 60], 3, fill=(0, 80, 104))
    return base


if __name__ == "__main__":
    ours = render()
    ours.save("tools/preview_ours.png")
    # 三态验证：菜单开（音量弹窗居中）、列表开、纯音量弹窗（左下）
    m = render_menu_open(render(clock=None, stereo=False, station=None))
    render_vol_open(m, 30, center=True)
    m.save("tools/preview_menu.png")
    l = render_list_open(render(clock=None, stereo=False, station=None))
    l.save("tools/preview_list.png")
    v = render_vol_open(render(clock=None, stereo=False, station=None), 30, center=False)
    v.save("tools/preview_vol.png")
    print("saved: preview_ours / preview_menu / preview_list / preview_vol")
    ref_path = None
    for a in sys.argv[1:]:
        ref_path = a
    if ref_path:
        ref = Image.open(ref_path).convert("RGB").resize((320, 170))
        canvas = Image.new("RGB", (650, 170), (40, 40, 40))
        canvas.paste(ref, (0, 0))
        canvas.paste(ours, (330, 0))
        canvas.save("tools/preview_compare.png")
        print("saved: tools/preview_compare.png (左=参照,右=我方)")

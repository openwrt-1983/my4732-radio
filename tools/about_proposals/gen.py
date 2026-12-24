# -*- coding: utf-8 -*-
"""关于页重设计三方案效果图（用户选型用，2026-10-19）

布局按真机 320×170 原生绘制后 2x 放大；每方案两帧（滚动上/下位）并排。
字体=simhei 24/14（对应固件 cn_24/cn_14 视觉）；色板=玄金 kSkins[0] 实值。
二维码=真码（v3-M，29×29 模块），实现期直接把矩阵嵌固件。
"""
import os
import qrcode
from PIL import Image, ImageDraw, ImageFont

W, H = 320, 170
OUT = os.path.dirname(os.path.abspath(__file__))
F24 = ImageFont.truetype("C:/Windows/Fonts/simhei.ttf", 24)
F14 = ImageFont.truetype("C:/Windows/Fonts/simhei.ttf", 14)

BG, PANEL, PANELHI = (0x10, 0x10, 0x18), (0x1A, 0x1E, 0x26), (0x2A, 0x2F, 0x34)
FG, FG2, DIM = (0xFF, 0xFF, 0xFF), (0xD0, 0xD6, 0xDC), (0x88, 0x88, 0xA0)
BRAND, BRANDDIM, DATA = (0xFF, 0xB3, 0x00), (0x7A, 0x5A, 0x16), (0x00, 0xD8, 0xF0)

URL = "http://ieomkg.myds.me:20001/p/my4732radio"
VER = "v2.23.70"


def qr_img(px):
    """真二维码（v3-M），白底黑模块，总边长=px"""
    q = qrcode.QRCode(error_correction=qrcode.constants.ERROR_CORRECT_M, box_size=3, border=2)
    q.add_data(URL)
    q.make(fit=True)
    im = q.make_image(fill_color="black", back_color="white").convert("RGB")
    return im.resize((px, px), Image.NEAREST)


def frame(title=True, ver=True):
    im = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(im)
    if title:
        d.text((12, 5), "关于本机", font=F24, fill=FG)
        if ver:
            tw = d.textlength(VER, font=F14)
            d.text((W - 12 - tw, 10), VER, font=F14, fill=DIM)
        d.rectangle([0, 33, W, 34], fill=BRANDDIM)
    return im, d


def vscroll(d, frac, y0=34, y1=H):
    """右缘滚动条：frac=0 顶/1 底"""
    track_h = y1 - y0
    d.rectangle([314, y0, 316, y1 - 1], fill=PANELHI)
    th = max(18, track_h // 3)
    ty = y0 + int((track_h - th) * frac)
    d.rectangle([314, ty, 316, ty + th - 1], fill=BRAND)


def txt_w(d, s, f):
    return d.textlength(s, font=f)


# ───────── 方案 A：信息流（单栏滚动，QR 在底部） ─────────
def variant_a():
    # 帧1（顶部）
    im, d = frame()
    y = 44
    d.text((14, y), "固件开发", font=F14, fill=DIM); d.text((76, y), "Bright Heart", font=F14, fill=FG); y += 20
    d.text((14, y), "硬件开源", font=F14, fill=DIM); d.text((76, y), "原版 嘉立创-你别失望", font=F14, fill=FG2); y += 19
    d.text((76, y), "二合一 嘉立创-abcdef2022", font=F14, fill=FG2); y += 24
    d.text((14, y), "仅供学习交流，请勿用于商业用途", font=F14, fill=FG2); y += 22
    d.text((14, y), "项目主页", font=F14, fill=DIM); y += 18
    d.text((14, y), URL, font=F14, fill=DATA)
    vscroll(d, 0.0)
    f1 = im
    # 帧2（滚到底：二维码）
    im, d = frame()
    q = qr_img(100)
    im.paste(q, ((W - 100) // 2, 42))
    s = "扫码访问项目主页"
    d.text(((W - txt_w(d, s, F14)) // 2, 148), s, font=F14, fill=DIM)
    vscroll(d, 1.0)
    return f1, im


# ───────── 方案 B：二维码常驻左栏（右栏文字滚动） ─────────
def variant_b():
    # 帧1：右栏=署名
    im, d = frame()
    d.rounded_rectangle([10, 42, 130, 160], radius=6, fill=PANEL)
    q = qr_img(98)
    im.paste(q, (11 + (120 - 98) // 2, 43))
    s = "扫码访问"
    d.text((10 + (120 - txt_w(d, s, F14)) // 2, 144), s, font=F14, fill=DIM)
    x, y = 140, 44
    d.text((x, y), "固件开发", font=F14, fill=DIM); d.text((x, y + 18), "Bright Heart", font=F14, fill=FG); y += 42
    d.text((x, y), "硬件开源", font=F14, fill=DIM); y += 18
    d.text((x, y), "原版 嘉立创-你别失望", font=F14, fill=FG2); y += 19
    d.text((x, y), "二合一", font=F14, fill=FG2); d.text((x + 50, y), "嘉立创-abcdef2022", font=F14, fill=FG2)
    vscroll(d, 0.0)
    f1 = im
    # 帧2：右栏=声明+主页（URL 折两行）
    im, d = frame()
    d.rounded_rectangle([10, 42, 130, 160], radius=6, fill=PANEL)
    q = qr_img(98)
    im.paste(q, (11 + (120 - 98) // 2, 43))
    s = "扫码访问"
    d.text((10 + (120 - txt_w(d, s, F14)) // 2, 144), s, font=F14, fill=DIM)
    x, y = 140, 44
    d.text((x, y), "仅供学习交流", font=F14, fill=FG2); y += 19
    d.text((x, y), "请勿用于商业用途", font=F14, fill=FG2); y += 26
    d.text((x, y), "项目主页", font=F14, fill=DIM); y += 18
    d.text((x, y), "http://ieomkg.myds.me", font=F14, fill=DATA); y += 18
    d.text((x, y), ":20001/p/my4732radio", font=F14, fill=DATA)
    vscroll(d, 1.0)
    return f1, im


# ───────── 方案 C：卡片翻页（拨轮逐卡，右缘页点） ─────────
def dots(d, cur, n=3, y0=52):
    for i in range(n):
        c = BRAND if i == cur else PANELHI
        d.ellipse([304, y0 + i * 16, 310, y0 + i * 16 + 6], fill=c)


def variant_c():
    # 帧1：卡1 署名
    im, d = frame()
    d.rounded_rectangle([8, 42, 296, 160], radius=8, fill=PANEL)
    d.rectangle([8, 54, 11, 148], fill=BRAND)
    d.text((22, 48), "署名", font=F14, fill=BRAND)
    d.text((22, 72), "固件开发  Bright Heart", font=F14, fill=FG)
    d.text((22, 96), "硬件开源", font=F14, fill=DIM)
    d.text((22, 114), "原版 嘉立创-你别失望", font=F14, fill=FG2)
    d.text((22, 132), "二合一 嘉立创-abcdef2022", font=F14, fill=FG2)
    dots(d, 0)
    f1 = im
    # 帧2：卡3 项目主页（QR 大图）
    im, d = frame()
    d.rounded_rectangle([8, 42, 296, 160], radius=8, fill=PANEL)
    d.rectangle([8, 54, 11, 148], fill=BRAND)
    d.text((22, 48), "项目主页", font=F14, fill=BRAND)
    q = qr_img(86)
    im.paste(q, (26, 68))
    d.text((126, 74), "扫码访问", font=F14, fill=FG)
    d.text((126, 94), "项目主页", font=F14, fill=FG)
    d.text((126, 120), "http://ieomkg.", font=F14, fill=DATA)
    d.text((126, 138), "myds.me:20001", font=F14, fill=DATA)
    dots(d, 2)
    return f1, im


def compose(name, pair):
    f1, f2 = [im.resize((W * 2, H * 2), Image.NEAREST) for im in pair]
    gap = 16
    canvas = Image.new("RGB", (W * 4 + gap, H * 2 + 8), (5, 5, 8))
    canvas.paste(f1, (0, 4))
    canvas.paste(f2, (W * 2 + gap, 4))
    p = os.path.join(OUT, f"about_{name}.png")
    canvas.save(p)
    print("saved", p)


if __name__ == "__main__":
    compose("A_stream", variant_a())
    compose("B_split", variant_b())
    compose("C_cards", variant_c())

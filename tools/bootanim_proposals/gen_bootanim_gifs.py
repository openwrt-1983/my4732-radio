# -*- coding: utf-8 -*-
"""
启动动画方案 GIF 生成器（仅用于方案选型预览，不参与固件构建）

六个贴合收音机主题的方案，按真机 320×170 横屏、现有 BootAnim 配色渲染：
  A 调谐升级版：现有刻度尺扫动骨架 + RSSI 电平柱 + 台位黄标
  B 电子管度盘：复古收音机圆形调谐度盘，灯丝点亮辉光 + 指针摆动回摆
  C 电波涟漪：广播发射意象，同心圆电波扩散后收缩定格成环形 LOGO
  D 频谱扫描：呼应网收 FFT 频谱，24 柱生长 + 扫描线扫过留黄标
  E DIN 数字滚轮：大号 DIN(Bahnschrift) 数字老虎机式滚动定格 98.0
  F 拨轮拟物：硬件拨轮旋转调谐，齿纹滚动减速停稳

2x 超采样抗锯齿；25fps（40ms/帧），总时长与现装机一致 2400ms。
输出：本目录 6 个 GIF + contact_sheet.png 总览 + preview/ 抽样帧。
"""
import math
import os
import random
from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

S = 2                    # 超采样倍率
W, H = 320, 170          # 真机逻辑分辨率
FW, FH = W * S, H * S
FPS_MS = 40              # 25fps
TOTAL_MS = 2440          # 覆盖 2400ms 时间轴 + 定格尾帧

BG = (13, 15, 22)        # 0x0D0F16 与 BootAnim 一致
AMBER = (255, 179, 0)    # 0xFFB300
AMBER_DIM = (122, 90, 22)
RED = (255, 82, 82)      # 0xFF5252
WHITE = (255, 255, 255)
HINT = (136, 136, 160)   # 0x8888A0
YELLOW = (255, 214, 64)

FONT_DIN = "C:/Windows/Fonts/bahnschrift.ttf"   # 项目 §26 定稿 DIN 字体
FONT_CN = "C:/Windows/Fonts/msyh.ttc"

_font_cache = {}
def din(size, bold=False):
    key = ("din", size, bold)
    if key not in _font_cache:
        f = ImageFont.truetype(FONT_DIN, size * S)
        if bold:
            try:
                f.set_variation_by_name("Bold")
            except Exception:
                pass
        _font_cache[key] = f
    return _font_cache[key]

def cn(size):
    key = ("cn", size)
    if key not in _font_cache:
        _font_cache[key] = ImageFont.truetype(FONT_CN, size * S)
    return _font_cache[key]

def clamp01(x):
    return max(0.0, min(1.0, x))

def seg(t, a, b):
    """t 在 [a,b] 段内的线性进度 0~1"""
    return clamp01((t - a) / (b - a))

def ease_in_out(p):
    return 0.5 - 0.5 * math.cos(math.pi * clamp01(p))

def ease_out(p):
    p = clamp01(p)
    return 1 - (1 - p) ** 3

def h2(a, b):
    """确定性伪随机 0~1（逐帧抖动用，保证 GIF 每次生成一致）"""
    n = math.sin(a * 127.1 + b * 311.7) * 43758.5453
    return n - math.floor(n)

def mul_alpha(color, k):
    """颜色向黑底调暗 = 模拟透明度叠加"""
    return tuple(int(c * clamp01(k)) for c in color)

def add_glow(img, draw_fn, radius, gain=1.0):
    """把 draw_fn 画的亮元素模糊成辉光叠回（screen 混合）"""
    glow = Image.new("RGB", img.size, (0, 0, 0))
    draw_fn(ImageDraw.Draw(glow), gain)
    glow = glow.filter(ImageFilter.GaussianBlur(radius * S))
    return ImageChops.screen(img, glow)

def fade_from_black(img, k):
    """开机背光渐亮：k=0 全黑 → 1 原图"""
    return Image.blend(Image.new("RGB", img.size, (0, 0, 0)), img, clamp01(k))

def new_frame():
    return Image.new("RGB", (FW, FH), BG)

def text_c(d, xy, s, font, color, anchor="mm"):
    d.text((xy[0] * S, xy[1] * S), s, font=font, fill=color, anchor=anchor)

def px(v):
    return v * S

# ====================================================================
# 方案 A：调谐升级版（现有刻度尺骨架 + RSSI 电平柱 + 台位黄标）
# ====================================================================
STA_A = [924, 980, 1046]   # 黄标台位（0.1MHz），定格 980=98.0

def freq_at(t):
    """刻度尺扫动频率联动（与现装机时间轴一致）"""
    if t < 80:
        f = 875.0
    elif t < 1080:
        f = 875 + (1080 - 875) * ease_in_out(seg(t, 80, 1080))
    elif t < 1180:
        f = 1080.0
    elif t < 1580:
        f = 1080 + (980 - 1080) * ease_out(seg(t, 1180, 1580))
    else:
        f = 980.0
    return f

def frame_A(t):
    img = new_frame()
    d = ImageDraw.Draw(img)
    f = freq_at(t)
    ox = 160 - (f - 850) * 2.4   # 刻度尺容器原点（逻辑坐标）

    # 刻度尺：RULER_Y=88 高52，主刻度每5MHz带数字
    for m in range(850, 1101, 10):
        major = (m % 50 == 0)
        x = ox + (m - 850) * 2.4
        if x < -8 or x > W + 8:
            continue
        tick_h = 30 if major else 14
        col = HINT if major else AMBER_DIM
        d.line([(px(x), px(140)), (px(x), px(140 - tick_h))], fill=col, width=S)
        if major:
            text_c(d, (x, 97), "%d" % (m // 10), din(11), HINT)

    # 台位黄标：扫动中接近时点亮，定格后 98.0 常亮
    settled = t >= 1580
    for st in STA_A:
        x = ox + (st - 850) * 2.4
        if x < -4 or x > W + 4:
            continue
        on = (abs(f - st) < 10) if not settled else (st == 980)
        if on:
            k = 1.0 if settled else 0.9
            d.ellipse([px(x - 2.5), px(103), px(x + 2.5), px(108)], fill=mul_alpha(YELLOW, k))

    def glow_A(gd, gain):
        for st in STA_A:
            x = ox + (st - 850) * 2.4
            on = (abs(f - st) < 10) if not settled else (st == 980)
            if on and -4 < x < W + 4:
                gd.ellipse([px(x - 2.5), px(103), px(x + 2.5), px(108)], fill=mul_alpha(YELLOW, 0.9 * gain))
    img = add_glow(img, glow_A, 3)
    d = ImageDraw.Draw(img)

    # 红指针：固定屏心 + 顶部小三角
    d.rectangle([px(158.5), px(90), px(161.5), px(146)], fill=RED)
    d.polygon([(px(157), px(86)), (px(163), px(86)), (px(160), px(92))], fill=RED)

    # RSSI 电平柱：指针右侧 4 根（扫动乱跳 → 定格近满）
    for i in range(4):
        if t < 200:
            hgt = 2
        elif settled:
            hgt = (18, 21, 16, 19)[i]
        else:
            hgt = 5 + 15 * h2(int(t / 70), i)
        x0 = 170 + i * 5
        d.rectangle([px(x0), px(140 - hgt), px(x0 + 3), px(140)], fill=AMBER)

    # 频率大字（随扫动联动）
    text_c(d, (160, 50), "%.1f" % (f / 10), din(28, True), WHITE)

    # LOGO 从右滑入（定格后）
    p = seg(t, 1650, 2050)
    if p > 0:
        text_c(d, (330 - (330 - 84) * ease_out(p), 22), "My4732Radio", din(20, True), AMBER)

    # 底部小字
    k = seg(t, 1800, 2200)
    if k > 0:
        text_c(d, (160, 156), "SI4732 · FM / MW / SW RECEIVER", din(10), mul_alpha(HINT, k))

    return fade_from_black(img.resize((W, H), Image.LANCZOS), seg(t, 0, 350) * 1.2)

# ====================================================================
# 方案 B：电子管度盘（复古圆形调谐度盘 + 灯丝点亮辉光）
# ====================================================================
CX_B, CY_B, R_B = 160, 74, 54

def pointer_angle(t):
    """指针数学角度：200°(左下) → -20°(右下) 扫动，回摆定格 90°(正上)"""
    if t < 500:
        return 200.0
    if t < 1600:
        return 200 + (-20 - 200) * ease_in_out(seg(t, 500, 1600))
    if t < 2000:
        return -20 + (90 - (-20)) * ease_out(seg(t, 1600, 2000))
    return 90.0

def frame_B(t):
    img = new_frame()

    # 电子管点亮辉光（0-500 从核心扩散，之后呼吸）
    lit = seg(t, 0, 500)
    breath = 0.62 + 0.38 * math.sin(2 * math.pi * t / 1800.0)
    strength = lit * breath
    if strength > 0.02:
        def glow_b(gd, gain):
            gd.ellipse([px(CX_B - R_B), px(CY_B - R_B), px(CX_B + R_B), px(CY_B + R_B)],
                       fill=mul_alpha(AMBER, 0.30 * strength * gain))
        img = add_glow(img, glow_b, 10)
    d = ImageDraw.Draw(img)

    # 玻璃外框环 + 弧形刻度（度盘 300ms 后随点亮淡入）
    dial_k = seg(t, 300, 800)
    if dial_k > 0:
        ring = mul_alpha(HINT, 0.8 * dial_k)
        d.ellipse([px(CX_B - R_B - 2), px(CY_B - R_B - 2), px(CX_B + R_B + 2), px(CY_B + R_B + 2)],
                  outline=ring, width=S)
        for i in range(45):
            a = math.radians(200 - i * (220 / 44.0))
            major = (i % 5 == 0)
            ln = 9 if major else 5
            r1, r2 = R_B - 2, R_B - 2 - ln
            col = mul_alpha(HINT, dial_k) if major else mul_alpha(AMBER_DIM, dial_k)
            d.line([(px(CX_B + r1 * math.cos(a)), px(CY_B - r1 * math.sin(a))),
                    (px(CX_B + r2 * math.cos(a)), px(CY_B - r2 * math.sin(a)))], fill=col, width=S)
        # 弧端频率小字
        aL = math.radians(200)
        aR = math.radians(-20)
        text_c(d, (CX_B + (R_B - 22) * math.cos(aL), CY_B - (R_B - 22) * math.sin(aL) - 8),
               "87.5", din(9), mul_alpha(HINT, dial_k))
        text_c(d, (CX_B + (R_B - 22) * math.cos(aR), CY_B - (R_B - 22) * math.sin(aR) - 8),
               "108", din(9), mul_alpha(HINT, dial_k))

    # 红色游针
    a = math.radians(pointer_angle(t))
    x1, y1 = CX_B + 6 * math.cos(a), CY_B - 6 * math.sin(a)
    x2, y2 = CX_B + (R_B - 12) * math.cos(a), CY_B - (R_B - 12) * math.sin(a)
    d.line([(px(x1), px(y1)), (px(x2), px(y2))], fill=RED, width=3 * S)

    # 中心铆钉 + 定格频率数字
    d.ellipse([px(CX_B - 3), px(CY_B - 3), px(CX_B + 3), px(CY_B + 3)], fill=HINT)
    k = seg(t, 1620, 1900)
    if k > 0:
        text_c(d, (CX_B, CY_B + 30), "98.0", din(24, True), mul_alpha(WHITE, k))

    # 度盘下方 LOGO
    k2 = seg(t, 2050, 2350)
    if k2 > 0:
        text_c(d, (160, 150), "My4732Radio", din(17, True), mul_alpha(AMBER, k2))
        text_c(d, (160, 164), "VINTAGE TUNING · MODERN DSP", din(8), mul_alpha(HINT, k2))

    return fade_from_black(img.resize((W, H), Image.LANCZOS), seg(t, 0, 300) * 1.5)

# ====================================================================
# 方案 C：电波涟漪（广播发射意象 → 收缩定格成环形 LOGO）
# ====================================================================
CX_C, CY_C = 160, 70
RIPPLE_T0 = [300, 650, 1000, 1350]      # 各圈发出时刻
DOTS_C = []                              # 电波扫过的"电台"闪点 (角度°, 半径, 携带圈序)
random.seed(4732)
for _i in range(9):
    DOTS_C.append((random.uniform(0, 360), random.uniform(28, 118), _i % 4))

def frame_C(t):
    img = new_frame()
    d = ImageDraw.Draw(img)

    # 中心电源红点
    pr = 2.5 + 1.5 * seg(t, 0, 300)
    d.ellipse([px(CX_C - pr), px(CY_C - pr), px(CX_C + pr), px(CY_C + pr)], fill=RED)

    # 同心圆电波
    for si in RIPPLE_T0:
        if t < si:
            continue
        r = (t - si) * 0.13
        if r > 140:
            continue
        alpha = (1 - r / 140.0)
        d.ellipse([px(CX_C - r), px(CY_C - r), px(CX_C + r), px(CY_C + r)],
                  outline=mul_alpha(AMBER, 0.85 * alpha), width=S)

    # 电波扫过的电台闪点（亮 500ms 渐隐；定格收缩开始后不再画，防残影）
    if t < 1500:
        for ang, rr, si in DOTS_C:
            t_hit = RIPPLE_T0[si] + rr / 0.13
            if t < t_hit or t > t_hit + 500:
                continue
            k = 1 - seg(t, t_hit + 200, t_hit + 500)
            a = math.radians(ang)
            x, y = CX_C + rr * math.cos(a), CY_C - rr * math.sin(a)
            d.rectangle([px(x - 1.5), px(y - 1.5), px(x + 1.5), px(y + 1.5)], fill=mul_alpha(YELLOW, k))

    # 收缩定格成环形 LOGO
    if t >= 1500:
        p = ease_out(seg(t, 1500, 1900))
        ring_r = 80 - (80 - 15) * p
        d.ellipse([px(CX_C - ring_r), px(CY_C - ring_r), px(CX_C + ring_r), px(CY_C + ring_r)],
                  outline=AMBER, width=3 * S)

    def glow_ring(gd, gain):
        if t >= 1900:
            gd.ellipse([px(CX_C - 15), px(CY_C - 15), px(CX_C + 15), px(CY_C + 15)],
                       outline=mul_alpha(AMBER, 0.8 * gain), width=3 * S)
    if t >= 1900:
        img = add_glow(img, glow_ring, 4)
        d = ImageDraw.Draw(img)
        d.ellipse([px(CX_C - 15), px(CY_C - 15), px(CX_C + 15), px(CY_C + 15)], outline=AMBER, width=3 * S)

    # LOGO 与频率
    k1 = seg(t, 1950, 2250)
    if k1 > 0:
        text_c(d, (CX_C, CY_C + 38), "My4732Radio", din(18, True), mul_alpha(AMBER, k1))
    k2 = seg(t, 2100, 2400)
    if k2 > 0:
        text_c(d, (CX_C, CY_C + 58), "98.0 MHz · ON AIR", din(11), mul_alpha(HINT, k2))

    return img.resize((W, H), Image.LANCZOS)

# ====================================================================
# 方案 D：频谱扫描（24 柱 FFT 生长 + 黄标柱）
# 构图：黄金分割基准累计上台 7%（5%+2%）——标题中心 65→54，峰值柱顶 105→94
# 柱底 141 保持底边留白带，固件版本号常驻右上角；扫频红线已按要求移除
# ====================================================================
NBAR = 24
BX0, BW, BGAP = 42, 6, 4          # 柱起点/宽/间隙（逻辑 px）
FW_VERSION = "v2.21.1"                      # 与 include/FwVersion.h 固件版本真源一致
LIFT = 11                                   # 累计上台量（5%+2% ≈ 7%）
BAR_BASE = 152 - LIFT                       # 141：柱底（底边留白 29px）
PEAK_TOP = round(H * 0.618) - LIFT          # 94：峰值柱顶（下黄金线上台）
PEAK_H = BAR_BASE - PEAK_TOP                # 47：峰值柱高
TITLE_Y = round(H * 0.382) - LIFT           # 54：主标题中心（上黄金线上台）
BBASE = []
random.seed(2026)
for _i in range(NBAR):
    env = math.exp(-(((_i - 11.5) / 7.0) ** 2))       # 钟形包络
    BBASE.append(max(5, PEAK_H * env * random.uniform(0.75, 1.12)))

def bar_height(i, t, scanned_all):
    t0 = 150 + i * 45
    if t < t0:
        return 0.0
    grown = BBASE[i] * seg(t, t0, t0 + 120)
    jitter = 0.82 + 0.36 * h2(int(t / 80), i)
    return min(PEAK_H, grown * jitter) if not scanned_all else grown

def frame_D(t):
    img = new_frame()
    d = ImageDraw.Draw(img)

    # 虚拟扫过位置：不再画红线，仅驱动柱顶黄标依次点亮
    scan_x = None
    if 800 <= t <= 1800:
        scan_x = BX0 - 6 + (BX0 + NBAR * 10 - BX0 + 4) * seg(t, 800, 1800)
    scanned_all = t > 1800

    for i in range(NBAR):
        x0 = BX0 + i * 10
        hgt = bar_height(i, t, scanned_all)
        if hgt <= 0:
            continue
        scanned = scanned_all or (scan_x is not None and scan_x > x0 + BW)
        col = AMBER
        top_col = YELLOW if scanned else None
        d.rectangle([px(x0), px(BAR_BASE - hgt), px(x0 + BW), px(BAR_BASE)], fill=col)
        if top_col:
            d.rectangle([px(x0), px(BAR_BASE - hgt), px(x0 + BW), px(BAR_BASE - hgt + 3)], fill=top_col)

    # 标题组：主标题中心在上黄金分割线上台 5% 处（57）
    k = seg(t, 1900, 2200)
    if k > 0:
        text_c(d, (160, TITLE_Y), "My4732Radio", din(20, True), mul_alpha(WHITE, k))
        text_c(d, (160, TITLE_Y + 20), "98.0 MHz · FM", din(11), mul_alpha(HINT, k))

    # 固件版本号：右上角常驻（背光渐亮后即淡入，开机全程可见）
    kv = seg(t, 400, 900)
    if kv > 0:
        text_c(d, (314, 12), FW_VERSION, din(9), mul_alpha(HINT, 0.9 * kv), anchor="rm")

    return fade_from_black(img.resize((W, H), Image.LANCZOS), seg(t, 0, 250) * 1.5)

# ====================================================================
# 方案 E：DIN 数字滚轮（老虎机式滚动定格 98.0）
# ====================================================================
SLOW_E = [(1450, 1073), (1540, 892), (1650, 1015), (1780, 941), (1930, 986), (2050, 977), (2140, 980)]

def freq_e(t):
    """乱数快滚 → 逐级减速 → 定格 98.0"""
    if t < 200:
        return None
    if t < 1450:
        return 875 + int(h2(int(t / 55), 7) * 205)
    val = SLOW_E[0][1]
    for tt, v in SLOW_E:
        if t < tt:
            break
        val = v
    return val

def frame_E(t):
    img = new_frame()
    d = ImageDraw.Draw(img)

    f = freq_e(t)
    if f is not None:
        settled = t >= 2140
        col = AMBER if settled else WHITE
        text_c(d, (160, 62), "%d.%d" % (f // 10, f % 10), din(56, True), col)
        # 定格白闪（只在定格瞬间触发）
        if 2140 <= t < 2220:
            flash = (1 - seg(t, 2140, 2220)) * 0.20
            if flash > 0.01:
                img = Image.blend(img, Image.new("RGB", img.size, (255, 255, 255)), flash)
                d = ImageDraw.Draw(img)
        # 定格后下划线展开
        p = ease_out(seg(t, 2200, 2380)) if settled else 0
        if p > 0:
            wln = 180 * p
            d.rectangle([px(160 - wln / 2), px(104), px(160 + wln / 2), px(106)], fill=AMBER)
        # 右上电平格
        if settled:
            for i in range(3):
                if t >= 2200 + i * 90:
                    d.rectangle([px(284 + i * 10), px(12), px(284 + i * 10 + 7), px(20)], fill=AMBER)

    # 打字机 LOGO（2440ms 内必须打完 11 字）
    if t >= 2160:
        nch = min(11, int((t - 2160) / 24) + 1)
        s = "My4732Radio"[:nch]
        text_c(d, (160, 126), s, din(15), WHITE, anchor="mm")

    k = seg(t, 2280, 2420)
    if k > 0:
        text_c(d, (160, 152), "SI4732 DSP RECEIVER", din(9), mul_alpha(HINT, k))

    return img.resize((W, H), Image.LANCZOS)

# ====================================================================
# 方案 F：拨轮拟物（硬件拨轮旋转调谐）
# ====================================================================
CX_F, CY_F, R_F = 160, 74, 48
NTOOTH = 26

def dial_angle(t):
    if t < 400:
        return 0.0
    if t < 1650:
        return 1440 * ease_out(seg(t, 400, 1650))
    return 1440.0

def frame_F(t):
    img = new_frame()
    d = ImageDraw.Draw(img)

    vis = seg(t, 0, 350)
    phi = dial_angle(t)
    f = 90.0 + 8.0 * (phi / 1440.0)
    settled = t >= 1650

    # 停稳辉光脉冲
    if settled:
        pulse = math.sin(math.pi * seg(t, 1650, 2000))
        if pulse > 0.03:
            def glow_f(gd, gain):
                rr = R_F + 5 + 6 * pulse
                gd.ellipse([px(CX_F - rr), px(CY_F - rr), px(CX_F + rr), px(CY_F + rr)],
                           outline=mul_alpha(AMBER, 0.5 * pulse * gain), width=2 * S)
            img = add_glow(img, glow_f, 6)
            d = ImageDraw.Draw(img)

    # 外圈齿纹（随 phi 旋转）
    col_k = vis
    for i in range(NTOOTH):
        a = math.radians(phi + i * 360.0 / NTOOTH)
        x1, y1 = CX_F + R_F * math.cos(a), CY_F - R_F * math.sin(a)
        x2, y2 = CX_F + (R_F + 5) * math.cos(a), CY_F - (R_F + 5) * math.sin(a)
        d.line([(px(x1), px(y1)), (px(x2), px(y2))], fill=mul_alpha(HINT, col_k), width=S)
    # 轮体：主环 + 内环
    d.ellipse([px(CX_F - R_F), px(CY_F - R_F), px(CX_F + R_F), px(CY_F + R_F)],
              outline=mul_alpha((200, 200, 215), col_k), width=2 * S)
    d.ellipse([px(CX_F - R_F + 7), px(CY_F - R_F + 7), px(CX_F + R_F - 7), px(CY_F + R_F - 7)],
              outline=mul_alpha(AMBER_DIM, col_k), width=S)
    # 左上固定高光弧（玻璃反光，齿动它不动）
    d.arc([px(CX_F - R_F + 3), px(CY_F - R_F + 3), px(CX_F + R_F - 3), px(CY_F + R_F - 3)],
          200, 250, fill=mul_alpha(WHITE, 0.30 * col_k), width=2 * S)

    # 中心频率数字（拨轮调谐联动，定格变琥珀）
    text_c(d, (CX_F, CY_F), "%.1f" % f, din(24, True), AMBER if settled else mul_alpha(WHITE, vis))

    # 下方 LOGO
    k = seg(t, 2000, 2350)
    if k > 0:
        text_c(d, (160, 146), "My4732Radio", din(16, True), mul_alpha(AMBER, k))
        text_c(d, (160, 162), "TURN TO TUNE", din(8), mul_alpha(HINT, k))

    return img.resize((W, H), Image.LANCZOS)

# ====================================================================
# 主流程：出 GIF + 总览拼图 + 抽样帧
# ====================================================================
def render(fn, key, fname):
    frames = []
    n = TOTAL_MS // FPS_MS + 1
    for i in range(n):
        frames.append(fn(i * FPS_MS))
    out = os.path.join(HERE, "%s_%s.gif" % (key.lower(), fname))
    frames[0].save(out, save_all=True, append_images=frames[1:], duration=FPS_MS,
                   loop=0, optimize=True)
    print("  %s  (%d 帧, %.0f KB)" % (os.path.basename(out), len(frames), os.path.getsize(out) / 1024))
    return frames, out

HERE = os.path.dirname(os.path.abspath(__file__))
os.makedirs(os.path.join(HERE, "preview"), exist_ok=True)

SCHEMES = [
    ("A", "调谐升级版", frame_A, "在现装机刻度尺扫动骨架上加 RSSI 电平柱与台位黄标"),
    ("B", "电子管度盘", frame_B, "复古收音机圆形调谐度盘，灯丝点亮辉光+指针摆动回摆"),
    ("C", "电波涟漪",   frame_C, "广播发射意象：同心圆电波扩散，收缩定格成环形 LOGO"),
    ("D", "频谱扫描",   frame_D, "呼应网收 FFT：24 柱频谱生长，扫描线扫过留黄标"),
    ("E", "DIN数字滚轮", frame_E, "DIN 大数字老虎机式滚动，白闪定格 98.0+打字机 LOGO"),
    ("F", "拨轮拟物",   frame_F, "硬件拨轮旋转调谐，齿纹滚动减速停稳+辉光脉冲"),
]

if __name__ == "__main__":
    print("生成启动动画方案 GIF：")
    results = {}
    for key, cname, fn, _desc in SCHEMES:
        frames, out = render(fn, key, {"A": "tune", "B": "tube", "C": "ripple",
                                       "D": "spectrum", "E": "dinroll", "F": "dialwheel"}[key])
        results[key] = (frames, out)
        # 抽样帧供快速检查
        for tt in (400, 1000, 1600, 2300):
            frames[tt // FPS_MS].save(os.path.join(HERE, "preview", "%s_t%04d.png" % (key, tt)))

    # 总览拼图：6 方案 × 4 关键帧
    ts = (400, 1000, 1600, 2300)
    pad, label_h = 6, 26
    sheet = Image.new("RGB", (pad + (W + pad) * 4, pad + (H + label_h + pad) * 6), (30, 32, 40))
    sd = ImageDraw.Draw(sheet)
    for row, (key, cname, _fn, _d) in enumerate(SCHEMES):
        frames, _out = results[key]
        y0 = pad + row * (H + label_h + pad)
        sd.text((pad + 4, y0 + 4), "方案 %s · %s" % (key, cname), font=cn(13), fill=AMBER)
        for col, tt in enumerate(ts):
            x0 = pad + col * (W + pad)
            sheet.paste(frames[tt // FPS_MS], (x0, y0 + label_h))
    sheet.save(os.path.join(HERE, "contact_sheet.png"))
    print("contact_sheet.png 总览已生成")

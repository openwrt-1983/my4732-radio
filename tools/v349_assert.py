#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""§34.9/§35 像素断言 + 出图（frame.raw RGB565 → PNG 2x）
断言口径：
  v349sw    MW 档窗（400k）SW4 近下界：带左缘 x∈[75,85]、缘外左全背景、带内非背景
  v349_tunetop  VHF 108 贴界：带右缘 x∈[196,208]、缘外右全背景、右端帽竖线 y∈[139,168]
  v349all   ALL 波段极低频：带左缘 x∈[8,16]、缘外左全背景、带缘近旁无端帽竖线（D2）
  v349_normal   FM 中部：带全宽（x=5/x=315 均非背景）+ 三角在带外 y∈[133,138] 橙色
  v349_top2(.b) hold 帧序列关键帧拼条 + 三角出带（f30 指针=109.0 带外）
"""
import sys
from PIL import Image

W, H = 320, 170
FAIL = []


def load(path):
    data = open(path, 'rb').read()
    im = Image.new('RGB', (W, H))
    px = im.load()
    for y in range(H):
        for x in range(W):
            i = (y * W + x) * 2
            p = data[i] | (data[i + 1] << 8)
            px[x, y] = (((p >> 11) & 0x1F) << 3, ((p >> 5) & 0x3F) << 2, (p & 0x1F) << 3)
    return im


def dist(a, b):
    return abs(a[0] - b[0]) + abs(a[1] - b[1]) + abs(a[2] - b[2])


def check(name, cond, msg):
    tag = 'PASS' if cond else 'FAIL'
    print(f"[{tag}] {name}: {msg}")
    if not cond:
        FAIL.append(name)


def row(px, y):
    return [px[x, y] for x in range(W)]


def first_edge_from(rowpx, y, x0, x1, bg, thr=60, step=1):
    rng = range(x0, x1, step) if step > 0 else range(x0, x1, step)
    for x in rng:
        if dist(rowpx[x, y], bg) > thr:
            return x
    return None


def is_orange(c):
    return c[0] > 180 and c[1] < 140 and c[2] < 90


def save_png(im, raw_path, scale=2):
    out = raw_path.replace('.raw', '.png')
    im.resize((W * scale, H * scale), Image.NEAREST).save(out)
    print(f"  -> {out}")


# ---- v349sw：MW 档窗 SW4 近下界 ----
im = load('sim/v349sw.raw')
px = im.load()
bg = px[0, 155]
edge = first_edge_from(px, 155, 0, 200, bg)
check('v349sw 左缘', edge is not None and 75 <= edge <= 85, f"带左缘 x={edge} 期望 75..85")
check('v349sw 缘外空白', all(dist(px[x, 155], bg) < 30 for x in range(0, max(edge - 3, 1))),
      f"x<={edge}-3 全背景（bg={bg}）")
check('v349sw 带内非背景', dist(px[160, 155], bg) > 60, f"带内(160,155)={px[160,155]}")
save_png(im, 'sim/v349sw.raw')

# ---- v349_tunetop：VHF 108 贴界（右缘收窄+端帽+三角带外）----
im = load('sim/v349_tunetop.raw')
px = im.load()
bg = px[319, 155]
edge = first_edge_from(px, 155, 319, 0, bg, step=-1)
check('v349top 右缘', edge is not None and 196 <= edge <= 208, f"带右缘 x={edge} 期望 196..208")
check('v349top 缘外空白', all(dist(px[x, 155], bg) < 30 for x in range(min(edge + 3, 318), 319)),
      f"x>={edge}+3 全背景")
check('v349top 带内非背景', dist(px[100, 155], bg) > 60, f"带内(100,155)={px[100,155]}")
# 右端帽竖线：x∈[edge-4,edge+4] 存在一列 y=139..168 大半程亮线（dataHi）
cap = None
for x in range(max(edge - 4, 0), min(edge + 5, 319)):
    lit = sum(1 for y in range(139, 169) if dist(px[x, y], bg) > 100)
    if lit >= 28:
        cap = x
        break
check('v349top 端帽竖线', cap is not None, f"端帽列 x={cap}（顶 139=bandTop，非对象顶 133）")
check('v349top 端帽不越带顶', dist(px[cap, 136], bg) < 60 if cap else False,
      f"端帽列 y=136（带顶上方）应为背景/无端帽={px[cap, 136] if cap else '-'}")
# 三角带外（效果 1 指针恒中心 160）：y 133..138 橙色存在、y 141..145 中心无三角残留
tri = [y for y in range(131, 140) if any(is_orange(px[x, y]) for x in range(152, 169))]
check('v349top 三角带外', len(tri) >= 4, f"橙色三角行 y={tri}（期望 133..138 区）")
save_png(im, 'sim/v349_tunetop.raw')

# ---- v349all：ALL 波段左界无帽 ----
im = load('sim/v349all.raw')
px = im.load()
bg = px[0, 155]
edge = first_edge_from(px, 155, 0, 60, bg)
check('v349all 左缘', edge is not None and 8 <= edge <= 16, f"带左缘 x={edge} 期望 8..16")
check('v349all 缘外空白', all(dist(px[x, 155], bg) < 30 for x in range(0, max(edge - 3, 1))),
      "x<=缘-3 全背景")
# D2：左帽不画——带缘右邻 12px 内无比带色更亮的全高竖线（带矩形本身整列为带色，
# 须以带色为基准比亮，端帽 dataHi 全亮 vs 带 30%；base 取非网格列避开刻度/标签）
base = px[edge + 25, 160]
capL = None
for x in range(edge, edge + 13):
    lit = sum(1 for y in range(139, 169) if dist(px[x, y], base) > 80)
    if lit >= 28:
        capL = x
        break
check('v349all 左帽不画', capL is None, f"带缘近旁亮竖线列 x={capL}（应无，D2；base={base}）")
save_png(im, 'sim/v349all.raw')

# ---- v349_normal：FM 中部全宽带 + 三角带外 ----
im = load('sim/v349_normal.raw')
px = im.load()
bg = px[5, 133]  # 对象顶行左端=页面背景（带外）
check('v349normal 全宽带', dist(px[5, 155], bg) > 60 and dist(px[315, 155], bg) > 60,
      f"x=5:{px[5, 155]} x=315:{px[315, 155]} 均应为带色（bg={bg}）")
tri = [y for y in range(131, 140) if any(is_orange(px[x, y]) for x in range(152, 169))]
check('v349normal 三角带外', len(tri) >= 4, f"三角橙色行 y={tri}")
save_png(im, 'sim/v349_normal.raw')

# ---- v349_top2：hold 帧序列关键帧拼条（§34.8 回归+三角出带）----
KEYS = [30, 40, 60, 75, 92, 99]
strip = Image.new('RGB', (W * len(KEYS), H))
labels = []
for i, f in enumerate(KEYS):
    im = load(f'sim/v349_hold/p_f{f:05d}.raw')
    strip.paste(im, (W * i, 0))
    labels.append(f'f{f}')
strip.save('sim/v349_hold_strip.png')
print(f"  -> sim/v349_hold_strip.png（{'+'.join(labels)}）")
im = load('sim/v349_hold/p_f00030.raw')
px = im.load()
# f30：hold 顶满 109.0——效果 1 指针恒中 160、带左缘 x≈120（bandR=108500 被顶出：
# 窗 107000..111000 → capR 映射 x=120）；三角仍在 y 133..138 且指针立于带缘外
tri = [y for y in range(131, 140) if any(is_orange(px[x, y]) for x in range(152, 169))]
check('v349top2 三角带外', len(tri) >= 4, f"f30 三角行 y={tri}（hold 顶满态）")

# ---- 其余回归图转 PNG ----
for r in ('v349_tunemid', 'v349_mw', 'v349_firstframe', 'v349_fx2', 'v349_top2b', 'v349sw'):
    pass  # 已转/下面统一
for r in ('v349_tunemid', 'v349_mw', 'v349_firstframe', 'v349_fx2', 'v349_top2b'):
    save_png(load(f'sim/{r}.raw'), f'sim/{r}.raw')

print()
if FAIL:
    print("FAILED:", FAIL)
    sys.exit(1)
print("ALL PASS")

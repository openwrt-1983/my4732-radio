#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""泛灰判定：对比实拍图中"屏幕外区域"（边框/机身）与"屏幕内容区"的颜色。
若两者同为蓝灰 → 相机白平衡/环境光问题（屏幕实际纯黑）；仅屏幕区蓝灰 → 屏幕问题。
"""
from PIL import Image

# 最近的实拍图（含边框）
IMGS = [
    ("实拍A", "C:/Users/ieomk/.zcode/cli/image-cache/sess_15ff539a-eaa7-4880-b5bd-c03d69ee6b9b/image-50d82909eca3de7fd7fb3afef7f26949.png"),
    ("实拍B", "C:/Users/ieomk/.zcode/cli/image-cache/sess_15ff539a-eaa7-4880-b5bd-c03d69ee6b9b/image-6189cc70f4ac488eb0e83c5a58dc0b55.png"),
]

for name, path in IMGS:
    im = Image.open(path).convert("RGB")
    w, h = im.size
    px = im.load()
    print("=" * 56)
    print("%s %dx%d" % (name, w, h))
    # 估算屏幕内容区：按 320:170 比例最大化居中
    ar = 320 / 170.0
    if w / h > ar:
        sh = h; sw = int(h * ar)
    else:
        sw = w; sh = int(w / ar)
    x0, y0 = (w - sw) // 2, (h - sh) // 2
    print("屏幕内容区估算: (%d,%d)-(%d,%d)" % (x0, y0, x0 + sw, y0 + sh))

    def avg(x0_, y0_, x1_, y1_):
        rs = gs = bs = n = 0
        for y in range(y0_, y1_, 2):
            for x in range(x0_, x1_, 2):
                r, g, b = px[x, y]
                rs += r; gs += g; bs += b; n += 1
        return rs // n, gs // n, bs // n

    # 屏幕区四角（内容区最角落 12px，最可能是纯黑背景）
    corners_in = [
        avg(x0 + 2, y0 + 2, x0 + 14, y0 + 14),
        avg(x0 + sw - 14, y0 + 2, x0 + sw - 2, y0 + 14),
        avg(x0 + 2, y0 + sh - 14, x0 + 14, y0 + sh - 2),
        avg(x0 + sw - 14, y0 + sh - 14, x0 + sw - 2, y0 + sh - 2),
    ]
    print("屏幕内容四角均值:", ["#%02X%02X%02X" % c for c in corners_in])
    # 屏幕外区域（照片边缘条带，取不含内容区的边）
    out_left = avg(0, 0, max(2, x0 - 4), h) if x0 > 6 else None
    out_top = avg(0, 0, w, max(2, y0 - 4)) if y0 > 6 else None
    outs = [o for o in (out_left, out_top) if o]
    print("屏幕外区域均值:", ["#%02X%02X%02X" % c for c in outs] if outs else "(照片基本铺满屏幕，无边框可采)")
    if outs:
        ol = sum(c[0] for c in outs) // len(outs)
        il = sum(c[0] for c in corners_in) // len(corners_in)
        print("屏幕外亮度=%d 内容四角亮度=%d → %s" % (
            ol, il,
            "外≈内：泛蓝为相机/环境光（屏幕实际近黑）" if abs(ol - il) < 12
            else "外≠内：需进一步判断"))

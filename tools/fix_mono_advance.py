# -*- coding: utf-8 -*-
"""§26：font_mono_*.c 数字 advance 拉齐（Bahnschrift/DIN 的 1 窄，位图不动、占位对齐=真定宽）。
用法：python tools/fix_mono_advance.py [文件...]；缺省处理 src/font_mono_14.c/16.c"""
import io, re, sys

files = sys.argv[1:] or ["src/font_mono_14.c", "src/font_mono_16.c"]
for fn in files:
    s = io.open(fn, encoding="utf-8").read()
    idxs = [m for m in re.finditer(r"\.adv_w = (\d+)", s)]
    if len(idxs) < 27:
        print(fn, "SKIP (glyphs < 27)")
        continue
    # id 0=reserved，id1..=0x20..；数字 0-9=id16..25，冒号=id26（range 0x20-0x3A）
    advs = [int(m.group(1)) for m in idxs]
    span = advs[16:27]
    mx = max(span)
    out, last = [], 0
    for k, m in enumerate(idxs):
        out.append(s[last:m.start()])
        val = advs[k]
        if 16 <= k <= 26 and val != mx:
            out.append(".adv_w = %d" % mx)
        else:
            out.append(m.group(0))
        last = m.end()
    out.append(s[last:])
    io.open(fn, "w", encoding="utf-8").write("".join(out))
    print(fn, "advances", span, "->", mx)

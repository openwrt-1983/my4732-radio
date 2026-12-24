# -*- coding: utf-8 -*-
"""验证 u8g2 系 TTF 数字 0-9 advance 等宽性 + 探大字号极限。"""
import io
import os
import re
import subprocess

HERE = os.path.dirname(os.path.abspath(__file__))
FONTCONV = os.path.join(HERE, "..", "fontconv", "node_modules", "lv_font_conv", "lv_font_conv.js")

# (字体, [探针字号], 数字等宽判定的容差 1/16px)
CHECKS = [
    ("Logisoso.ttf", [20, 22, 24], 12),
    ("maniac.ttf", [20], 12),
    ("NokiaLargeBold.ttf", [22], 12),
    ("nokiafc22.ttf", [15, 16], 12),
    ("SonicMania.ttf", [20, 22], 12),
    ("Dystopia.ttf", [20, 22, 24], 12),
    ("TenFatGuys.ttf", [16], 12),
]


def probe(path, sz):
    probe_c = os.path.join(HERE, "_probe.c")
    r = subprocess.run(["node", FONTCONV, "--font", os.path.join(HERE, path),
                        "--size", str(sz), "--bpp", "4", "--format", "lvgl",
                        "--no-compress", "--range", "0x30-0x3A", "-o", probe_c],
                       capture_output=True, text=True)
    if r.returncode != 0:
        return None
    s = io.open(probe_c, encoding="utf-8").read()
    gt = s.index("lv_font_fmt_txt_glyph_dsc_t")
    advs = [int(m.group(1)) for m in re.finditer(r"\.adv_w = (\d+)", s[gt:])]
    bhs = [int(m.group(1)) for m in re.finditer(r"\.box_h = (\d+)", s[gt:])]
    lh = re.search(r"\.line_height = (\d+)", s).group(1)
    return advs, bhs, int(lh)  # id0 reserved, id1..10 = 0-9, id11 = ':'

for f, sizes, tol in CHECKS:
    for sz in sizes:
        r = probe(f, sz)
        if not r:
            print("%-20s size=%2d 转换失败" % (f, sz))
            continue
        advs, bhs, lh = r
        digs = advs[1:11]
        mn, mx = min(digs), max(digs)
        spread = mx - mn
        fixadd = 0 if spread == 0 else (mx - mn) * 6 / 16.0  # 拉齐到 max 的宽度增量
        colon = advs[11] / 16.0
        total_eq = (6 * mx + 2 * advs[11]) / 16.0  # 数字全拉齐到 max 后
        ok = "OK " if total_eq <= 73 else "OVER"
        print("%s %-20s size=%2d 数字adv范围=%.2f~%.2f(散差%d/16px) 拉齐后总宽=%.1fpx 数字高=%d 行高=%d"
              % (ok, f, sz, mn / 16.0, mx / 16.0, spread, total_eq, max(bhs), lh))

# -*- coding: utf-8 -*-
"""顶栏时钟候选字体批量生成（效果图选型用）。

背景：用户反馈顶栏时间字太小（数字位图仅 8×11px），要求换等宽字体、块 78×22 不变。
本脚本对候选字体逐个调 lv_font_conv（range 收窄=空格+数字+冒号），可选冒号 advance
收窄手术（时间串里冒号固定不跳，无需与数字等宽，收窄可腾出宽度给更大字号），
并断言「00:00:00」总宽 ≤ 73px（现状水平极限：Bahnschrift 16px 总宽即 73px）。

用法：python tools/font_clock_candidates/gen_candidates.py
输出：cand/<名>.c + 度量报告 stdout。
"""
import io
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
FONTCONV = os.path.join(ROOT, "tools", "fontconv", "node_modules", "lv_font_conv", "lv_font_conv.js")
OUTDIR = os.path.join(HERE, "cand")

# (候选名, 字体文件, 字号, 冒号advance目标px——None=保持纯等宽)
CANDIDATES = [
    ("A_mplus18",       "MPLUS1Code.ttf",    18, None),
    ("B_mplus20_col",   "MPLUS1Code.ttf",    20, 5.0),
    ("C_ubuntu20_col",  "UbuntuMono.ttf",    20, 5.0),
    ("D_ubuntu18",      "UbuntuMono.ttf",    18, None),
    ("E_inconsolata18", "Inconsolata.ttf",   18, None),
    ("F_sharetech17",   "ShareTechMono.ttf", 17, 4.0),
]

MAX_TOTAL = 73  # 8字符总宽上限（现状 Bahnschrift 16px 总宽即 73px，x=8 起溢出块 3px 的容忍值）


def gen_one(name, font, size, colon_px, out_c):
    """生成单个候选：lv_font_conv → 读度量 → 冒号手术 → 断言总宽。"""
    cmd = ["node", FONTCONV, "--font", os.path.join(HERE, font),
           "--size", str(size), "--bpp", "4", "--format", "lvgl", "--no-compress",
           "--range", "0x20,0x30-0x3A", "-o", out_c]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        print("FAIL conv", font, size, r.stderr[-500:])
        return False
    s = io.open(out_c, encoding="utf-8").read()

    # range 0x20,0x30-0x3A：id0=reserved, id1=空格, id2..11=0-9, id12=冒号
    glyph_tab = s.index("lv_font_fmt_txt_glyph_dsc_t")
    idxs = list(re.finditer(r"\.adv_w = (\d+)", s[glyph_tab:]))
    advs = [int(m.group(1)) for m in idxs]
    if len(advs) != 13:
        print("FAIL %s glyphs != 13: %d" % (name, len(advs)))
        return False
    digit_adv = advs[2]   # '0'（等宽字体 0-9 全同）
    colon_adv = advs[12]  # ':'

    if colon_px is not None:
        # 冒号手术：adv_w 单位 = 1/16 px，只改 glyph 表内冒号那条
        target = round(colon_px * 16)
        m = idxs[12]
        abs_pos = glyph_tab + m.start()
        s = s[:abs_pos] + ".adv_w = %d" % target + s[abs_pos + (m.end() - m.start()):]
        colon_adv = target
        io.open(out_c, "w", encoding="utf-8").write(s)

    total_px = (6 * digit_adv + 2 * colon_adv) / 16.0
    lh = re.search(r"\.line_height = (\d+)", s).group(1)
    box_hs = [int(m.group(1)) for m in re.finditer(r"\.box_h = (\d+)", s[glyph_tab:])]
    bh = max(box_hs)  # 数字 bbox 高（空格 0，冒号 ~8，最大恒为数字）

    ok = "OK " if total_px <= MAX_TOTAL else "OVER"
    print("%s %-16s size=%2d digit_adv=%.2fpx colon_adv=%.2fpx total=%.2fpx (上限%d) bbox_h=%d line_height=%s"
          % (ok, name, size, digit_adv / 16.0, colon_adv / 16.0, total_px, MAX_TOTAL, bh, lh))
    return total_px <= MAX_TOTAL


def main():
    os.makedirs(OUTDIR, exist_ok=True)
    allok = True
    for name, font, size, colon_px in CANDIDATES:
        if not gen_one(name, font, size, colon_px, os.path.join(OUTDIR, "font_%s.c" % name)):
            allok = False
    print("done ->", OUTDIR, "ALL_OK" if allok else "HAS_OVER")
    sys.exit(0 if allok else 2)


if __name__ == "__main__":
    main()

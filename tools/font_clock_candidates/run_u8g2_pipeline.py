# -*- coding: utf-8 -*-
"""u8g2 系候选（Logisoso/Dystopia/SonicMania）出图流水线。

lv_font_conv 不吃 BDF（实测），且 u8g2 点阵体能塞进 78px 的数字高上限 11~12px
（profont22 冒号收窄到极限仍超宽），故取 u8g2 字体家族的 TTF 源走矢量转换：
Logisoso/Dystopia 天生「数字等宽+冒号窄」，正是时钟显示的理想形态
（u8g2_font_logisosoXX_tn 单片机时钟同源字形）。

流程：生成各档 C 文件（含数字拉齐/冒号收窄手术）→ 逐档覆盖 font_mono_16 →
重编 sim → FM+网收出图 → 还原。
"""
import io
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
FONTCONV = os.path.join(ROOT, "tools", "fontconv", "node_modules", "lv_font_conv", "lv_font_conv.js")
CAND = os.path.join(HERE, "cand2")
SHOTS = os.path.join(HERE, "shots2")
MONO16 = os.path.join(ROOT, "src", "font_mono_16.c")

# (档名, 字体, 字号, 数字拉齐bool, 冒号advance目标px or None)
TIERS = [
    ("L20_logisoso20", "Logisoso.ttf",   20, False, None),
    ("L22_logisoso22", "Logisoso.ttf",   22, False, None),
    ("L24_logisoso24", "Logisoso.ttf",   24, False, 3.0),
    ("D24_dystopia24", "Dystopia.ttf",   24, False, None),
    ("D28_dystopia28", "Dystopia.ttf",   28, False, 4.0),
    ("S22_sonicmania22", "SonicMania.ttf", 22, True, None),
]

SCENES = [("fm", "normal"), ("net", "net")]
MAX_TOTAL = 73.0


def gen_one(name, font, size, align, colon_px, out_c):
    r = subprocess.run(["node", FONTCONV, "--font", os.path.join(HERE, font),
                        "--size", str(size), "--bpp", "4", "--format", "lvgl",
                        "--no-compress", "--range", "0x20,0x30-0x3A", "-o", out_c],
                       capture_output=True, text=True)
    if r.returncode != 0:
        print("FAIL conv", name, r.stderr[-400:])
        return False
    s = io.open(out_c, encoding="utf-8").read()
    gt = s.index("lv_font_fmt_txt_glyph_dsc_t")
    idxs = list(re.finditer(r"\.adv_w = (\d+)", s[gt:]))
    advs = [int(m.group(1)) for m in idxs]
    if len(advs) != 13:
        print("FAIL %s glyphs != 13" % name)
        return False

    def set_adv(i, val):
        nonlocal s
        m = idxs[i]
        pos = gt + m.start()
        s = s[:pos] + ".adv_w = %d" % val + s[pos + (m.end() - m.start()):]

    digit_max = max(advs[2:12])
    if align:
        for i in range(2, 12):
            if advs[i] != digit_max:
                set_adv(i, digit_max)
    if colon_px is not None:
        set_adv(12, round(colon_px * 16))

    if align or colon_px is not None:
        io.open(out_c, "w", encoding="utf-8").write(s)
    total = (6 * digit_max + 2 * (round(colon_px * 16) if colon_px is not None else advs[12])) / 16.0
    bh = max(int(m.group(1)) for m in re.finditer(r"\.box_h = (\d+)", s[gt:]))
    ok = "OK " if total <= MAX_TOTAL else "OVER"
    print("%s %-18s total=%.1fpx bbox_h=%d" % (ok, name, total, bh))
    return total <= MAX_TOTAL


def install(tier):
    if tier is None:
        subprocess.run(["git", "checkout", "--", "src/font_mono_16.c"], cwd=ROOT)
        return
    src = io.open(os.path.join(CAND, "font_%s.c" % tier), encoding="utf-8").read()
    src = src.replace("font_%s" % tier, "font_mono_16").replace(tier.upper(), "FONT_MONO_16")
    io.open(MONO16, "w", encoding="utf-8").write(src)


def run(cmd, cwd=None, check_out=None):
    r = subprocess.run(cmd, capture_output=True, cwd=cwd)
    out = (r.stdout or b"") + (r.stderr or b"")
    if r.returncode != 0 or (check_out and check_out not in out):
        print("FAIL:", " ".join(map(str, cmd)), "\n", out.decode("utf-8", "replace")[-1200:])
        sys.exit(1)
    return out


def main():
    only = set(sys.argv[1:])  # 可选：只跑指定档名前缀
    os.makedirs(CAND, exist_ok=True)
    os.makedirs(SHOTS, exist_ok=True)
    tiers = []
    for tier, font, size, align, colon_px in TIERS:
        if only and not any(tier.startswith(o) for o in only):
            continue
        if not gen_one(tier, font, size, align, colon_px, os.path.join(CAND, "font_%s.c" % tier)):
            sys.exit(2)
        tiers.append(tier)
    from PIL import Image
    W, H = 320, 170
    try:
        for tier in tiers:
            print("[tier]", tier)
            install(tier)
            run([sys.executable, os.path.join(ROOT, "tools", "build_sim.py")], cwd=ROOT,
                check_out=b"build OK")
            for tag, scene in SCENES:
                run([os.path.join(ROOT, "sim", "sim.exe"), scene, "120"],
                    cwd=os.path.join(ROOT, "sim"), check_out=b"frame.raw written")
                data = open(os.path.join(ROOT, "sim", "frame.raw"), "rb").read()
                im = Image.new("RGB", (W, H))
                px = im.load()
                for y in range(H):
                    for x in range(W):
                        i = (y * W + x) * 2
                        p = data[i] | (data[i + 1] << 8)
                        px[x, y] = (((p >> 11) & 0x1F) << 3, ((p >> 5) & 0x3F) << 2, (p & 0x1F) << 3)
                im.resize((W * 2, H * 2), Image.NEAREST).save(
                    os.path.join(SHOTS, "%s_%s.png" % (tier, tag)))
    finally:
        install(None)
    print("done ->", SHOTS)


if __name__ == "__main__":
    main()

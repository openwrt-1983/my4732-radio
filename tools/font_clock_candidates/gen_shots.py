# -*- coding: utf-8 -*-
"""顶栏时钟候选字体效果图流水线（选型用，跑完自动还原 font_mono_16.c）。

流程：每档候选（含 0=现状对照）→ 标识符改名覆盖 src/font_mono_16.c →
重编 sim（tools/build_sim.py）→ sim.exe 出 FM(normal)+网收(net) 两场景 →
转 PNG 整屏 + 裁顶栏时钟块放大 → 全部跑完后拼「顶栏对比总图」。

用法：python tools/font_clock_candidates/gen_shots.py
输出：tools/font_clock_candidates/shots/<档>_{fm,net}.png + 对比图 clock_candidates.png
"""
import io
import os
import re
import shutil
import subprocess
import sys
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
CAND = os.path.join(HERE, "cand")
SHOTS = os.path.join(HERE, "shots")
MONO16 = os.path.join(ROOT, "src", "font_mono_16.c")
W, H = 320, 170

# (档名, 标签)
TIERS = [
    ("0_current",      "0 现状 Bahnschrift16（数字高11px）"),
    ("A_mplus18",      "A M PLUS 1 Code 18px 等宽（数字高14px）"),
    ("B_mplus20_col",  "B M PLUS 1 Code 20px 冒号收窄（数字高15px）"),
    ("C_ubuntu20_col", "C Ubuntu Mono 20px 冒号收窄（数字高13px）"),
    ("D_ubuntu18",     "D Ubuntu Mono 18px 等宽（数字高12px）"),
    ("E_inconsolata18", "E Inconsolata 18px 等宽（数字高12px）"),
    ("F_sharetech17",  "F Share Tech Mono 17px 冒号收窄（数字高13px）"),
]

SCENES = [("fm", "normal"), ("net", "net")]


def run(cmd, cwd=None, check_out=None):
    r = subprocess.run(cmd, capture_output=True, cwd=cwd)
    out = (r.stdout or b"") + (r.stderr or b"")
    if r.returncode != 0 or (check_out and check_out not in out):
        print("FAIL:", " ".join(cmd), "\n", out.decode("utf-8", "replace")[-1500:])
        sys.exit(1)
    return out


def raw2img(path):
    data = open(path, "rb").read()
    im = Image.new("RGB", (W, H))
    px = im.load()
    for y in range(H):
        for x in range(W):
            i = (y * W + x) * 2
            p = data[i] | (data[i + 1] << 8)
            px[x, y] = (((p >> 11) & 0x1F) << 3, ((p >> 5) & 0x3F) << 2, (p & 0x1F) << 3)
    return im


def install_tier(tier):
    """把候选 C 文件标识符改名成 font_mono_16 并覆盖 src。tier=None 即还原现状。"""
    if tier is None:
        run(["git", "checkout", "--", "src/font_mono_16.c"], cwd=ROOT)
        return
    src = io.open(os.path.join(CAND, "font_%s.c" % tier), encoding="utf-8").read()
    macro = tier.upper()
    src = src.replace("font_%s" % tier, "font_mono_16").replace(macro, "FONT_MONO_16")
    io.open(MONO16, "w", encoding="utf-8").write(src)


def main():
    os.makedirs(SHOTS, exist_ok=True)
    bars = []  # (标签, 顶栏裁剪图)
    fulls = []
    try:
        for tier, label in TIERS:
            print("[tier] %s" % label)
            install_tier(None if tier.startswith("0_") else tier)
            run([sys.executable, os.path.join(ROOT, "tools", "build_sim.py")], cwd=ROOT,
                check_out=b"build OK")
            for tag, scene in SCENES:
                run([os.path.join(ROOT, "sim", "sim.exe"), scene, "120"], cwd=os.path.join(ROOT, "sim"),
                    check_out=b"frame.raw written")
                im = raw2img(os.path.join(ROOT, "sim", "frame.raw"))
                im.resize((W * 2, H * 2), Image.NEAREST).save(
                    os.path.join(SHOTS, "%s_%s.png" % (tier, tag)))
                fulls.append((tier, tag, im))
            # 顶栏条：时钟块 x120..198 y2..24，左右各放宽 6px 上下取满
            bars.append((label, fulls[-2][2].crop((112, 0, 206, 26)),
                         fulls[-1][2].crop((112, 0, 206, 26))))
    finally:
        install_tier(None)  # 无论成败还原 src/font_mono_16.c

    # 拼对比图：每档一行（标签 + FM顶栏条 + 分隔 + 网收顶栏条），6x 放大
    BW, BH = 94, 26   # 顶栏裁剪尺寸
    SC = 6
    LBL_W = 480
    GAP = 14
    row_h = BH * SC + GAP
    canvas = Image.new("RGB", (LBL_W + (BW * SC + 40) * 2, row_h * len(bars) + GAP), (24, 26, 30))
    draw = ImageDraw.Draw(canvas)
    try:
        fnt = ImageFont.truetype("C:/Windows/Fonts/simhei.ttf", 20)
    except OSError:
        fnt = ImageFont.load_default()
    for i, (label, bar_fm, bar_net) in enumerate(bars):
        y = GAP + i * row_h
        draw.text((8, y + row_h // 2 - 14), label, fill=(220, 220, 220), font=fnt)
        big = bar_fm.resize((BW * SC, BH * SC), Image.NEAREST)
        canvas.paste(big, (LBL_W, y))
        draw.text((LBL_W + 6, y + 2), "FM", fill=(255, 200, 60), font=fnt)
        x2 = LBL_W + BW * SC + 40
        big2 = bar_net.resize((BW * SC, BH * SC), Image.NEAREST)
        canvas.paste(big2, (x2, y))
        draw.text((x2 + 6, y + 2), "网收", fill=(255, 200, 60), font=fnt)
    out = os.path.join(SHOTS, "clock_candidates.png")
    canvas.save(out)
    print("对比图 ->", out)


if __name__ == "__main__":
    main()

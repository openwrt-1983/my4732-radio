# -*- coding: utf-8 -*-
"""落地效果图：L2 Logisoso22 + 电池修复 后的 FM/网收场景 vs 现状对照。

用法：
  python make_final_shots.py --old   # 旧几何取证轮（git stash 电池修复后调用，只出满电现状图）
  python make_final_shots.py         # 完整流程：三场景出图 + 三张对比图

输出 tools/font_clock_candidates/：
  zc_final_topbar.png  —— 现状/落地 × FM/网收 顶栏 6x 大条
  zc_final_batt.png    —— 电池满电特写 8x（旧/新几何对照）
  zc_final_full.png    —— 落地后两页整屏 2x
"""
import os
import subprocess
import sys
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
SHOTS = os.path.join(HERE, "shots")   # 0_current = 现状对照（第一轮出图）
OUTDIR = HERE
W, H = 320, 170

fnt = ImageFont.truetype("C:/Windows/Fonts/msyhbd.ttc", 22)
fnt_s = ImageFont.truetype("C:/Windows/Fonts/msyh.ttc", 18)


def shoot(scene, out_png):
    r = subprocess.run([os.path.join(ROOT, "sim", "sim.exe"), scene, "120"],
                       capture_output=True, cwd=os.path.join(ROOT, "sim"))
    out = r.stdout + r.stderr
    if b"frame.raw written" not in out:
        print("FAIL", scene, out[-300:])
        sys.exit(1)
    data = open(os.path.join(ROOT, "sim", "frame.raw"), "rb").read()
    im = Image.new("RGB", (W, H))
    px = im.load()
    for y in range(H):
        for x in range(W):
            i = (y * W + x) * 2
            p = data[i] | (data[i + 1] << 8)
            px[x, y] = (((p >> 11) & 0x1F) << 3, ((p >> 5) & 0x3F) << 2, (p & 0x1F) << 3)
    im.resize((W * 2, H * 2), Image.NEAREST).save(out_png)
    return im


def main():
    if "--old" in sys.argv:
        shoot("batfull", os.path.join(OUTDIR, "old_batfull.png"))
        print("old_batfull done")
        return

    shoot("normal", os.path.join(OUTDIR, "final_fm.png"))
    shoot("net", os.path.join(OUTDIR, "final_net.png"))
    shoot("batfull", os.path.join(OUTDIR, "final_batfull.png"))
    # 统一 2x 坐标系：对比裁剪一律用落盘的 2x PNG（与现状对照图同尺度）
    im_fm = Image.open(os.path.join(OUTDIR, "final_fm.png"))
    im_net = Image.open(os.path.join(OUTDIR, "final_net.png"))
    im_bat = Image.open(os.path.join(OUTDIR, "final_batfull.png"))
    old_fm = Image.open(os.path.join(SHOTS, "0_current_fm.png"))
    old_net = Image.open(os.path.join(SHOTS, "0_current_net.png"))

    # ---- 顶栏大条对比：2 行（现状/落地）× 2 列（FM/网收）----
    # 源图均为 2x（640×340）；裁顶栏时钟段 1x 坐标 (112,0,206,26) → 2x=(224,0,412,52)，
    # 再 3x 放大显示（564×156，与第一轮 6x 观感一致）
    SC, BW, BH = 3, 188, 52
    CROP = (224, 0, 412, 52)
    LBL = 460
    GAP = 14
    W1 = LBL + (BW * SC + 30) * 2 + 16
    H1 = GAP * 2 + 2 * (BH * SC + GAP + 30)
    c1 = Image.new("RGB", (W1, H1), (18, 20, 24))
    d1 = ImageDraw.Draw(c1)
    d1.text((LBL + 8, 4), "FM 顶栏 6x", font=fnt_s, fill=(255, 210, 60))
    d1.text((LBL + BW * SC + 38, 4), "网收顶栏 6x", font=fnt_s, fill=(255, 210, 60))
    rows = [("现状（Bahnschrift16·数字高11）", old_fm, old_net, (255, 255, 255)),
            ("落地（Logisoso22·数字高17）", im_fm, im_net, (120, 255, 140))]
    y = GAP + 26
    for label, a, b, col in rows:
        d1.text((10, y + BH * SC // 2 - 14), label, font=fnt, fill=col)
        for k, src in enumerate([a, b]):
            big = src.crop(CROP).resize((BW * SC, BH * SC), Image.NEAREST)
            c1.paste(big, (LBL + k * (BW * SC + 30), y))
        y += BH * SC + GAP + 30
    p1 = os.path.join(OUTDIR, "zc_final_topbar.png")
    c1.save(p1, optimize=True)
    print(p1, c1.size)

    # ---- 电池满电特写 8x：两行=旧几何 vs 新几何（同为 batfull 满电场景）----
    BX0, BY0, BX1, BY1 = 532, 0, 640, 52
    SCB = 8
    W2 = (BX1 - BX0) * SCB + 24
    H2 = 20 + 2 * ((BY1 - BY0) * SCB + 34)
    c2 = Image.new("RGB", (W2, H2), (18, 20, 24))
    d2 = ImageDraw.Draw(c2)
    y = 14
    for label, path, col in [("现状：满电最右绿柱压边框（旧几何）",
                              os.path.join(OUTDIR, "old_batfull.png"), (255, 255, 255)),
                             ("落地：段组居中·左右各留 1px 间隔（新几何）",
                              os.path.join(OUTDIR, "final_batfull.png"), (120, 255, 140))]:
        d2.text((10, y), label, font=fnt_s, fill=col)
        big = Image.open(path).crop((BX0, BY0, BX1, BY1)).resize(
            ((BX1 - BX0) * SCB, (BY1 - BY0) * SCB), Image.NEAREST)
        c2.paste(big, (12, y + 26))
        y += (BY1 - BY0) * SCB + 34
    p2 = os.path.join(OUTDIR, "zc_final_batt.png")
    c2.save(p2, optimize=True)
    print(p2, c2.size)

    # ---- 落地后整屏对比 ----
    W3 = 640 * 2 + 48
    H3 = 20 + 340 + 40
    c3 = Image.new("RGB", (W3, H3), (18, 20, 24))
    d3 = ImageDraw.Draw(c3)
    d3.text((10, 2), "落地后 FM（左）/ 网收（右）整屏 2x", font=fnt_s, fill=(220, 220, 220))
    c3.paste(im_fm, (16, 24))
    c3.paste(im_net, (672, 24))
    p3 = os.path.join(OUTDIR, "zc_final_full.png")
    c3.save(p3, optimize=True)
    print(p3, c3.size)


if __name__ == "__main__":
    main()

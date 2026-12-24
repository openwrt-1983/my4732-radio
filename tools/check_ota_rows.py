#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""固件升级页文案对齐断言（docs/OTA与心跳上报方案.md 附录 H.5，互审 P2-3/P2-6 入库）。

跑 sim.exe 出帧，对 raw RGB565 做墨迹（亮像素）几何断言：
  1. MODE/CHAN/RB 三行 label 区右边界 < LABEL_MAX_X —— label 恒 4 字名（防"值双显"漏改，
     若把值串写回 label，rbTxt 21B 会伸到 x≈180）；
  2. MODE/CHAN/RB 三行 hint 区有墨迹 —— 右列=当前值（操作提醒已删仍须有值）；
  3. setotacheck 帧行 1 hint 区有墨迹 —— "检查中…"态可出图（互审 P2-2）；
  4. bigfont_otaset 滚动帧（焦点 4）：RB 行 label 区右边界 < 大字档阈值 + 行 4 可见 ——
     大字档 4 行窗口滚动后 RB 行可见且「电台目录」不溢出（互审 P1-3/P2-1）。

行几何（标准档）：LIST_Y0=38、step=26、rowH=24、vis=5；行对象 x 12..308，label x=22 起，
hint 右对齐至 ≈298。大字档：step=32、rowH=30、vis=4，label 用 cn_24（24px/字）。
用法：python tools/check_ota_rows.py   （自行调 build_sim.py 编译 + sim.exe 出帧）
"""
import os
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SIM = os.path.join(ROOT, "sim", "sim.exe")
W, H = 320, 170

# 墨迹判定：**对比度**口径（皮肤可换，暗/亮主题底色都可能是 G=96 级——绝对亮度阈值
# 在亮色主题下把背景全判成墨迹，H.5 首跑假阳性实证）。区域内 G 通道众数=背景，
# 偏离 ≥ DEV_G 视为文本墨迹。
INK_DEV = 0x18


def grab(scene, frames, tag):
    out = os.path.join(ROOT, "sim", "obj", "chk_%s.raw" % tag)
    r = subprocess.run([SIM, scene, str(frames), out], capture_output=True, text=True, cwd=ROOT)
    if not os.path.isfile(out) or os.path.getsize(out) != W * H * 2:
        sys.exit("[chk] %s 出帧失败 rc=%s size=%s" % (tag, r.returncode,
                 os.path.getsize(out) if os.path.isfile(out) else 0))
    data = open(out, "rb").read()
    return struct.unpack(">%dH" % (W * H), data)


def ink_bbox(px, x0, y0, x1, y1):
    """区域内墨迹外接框（右边界 + 像素数）；无墨迹返回 None。
    背景取区域 G 众数（行底色），墨迹=显著偏离（文字/抗锯齿）。"""
    from collections import Counter
    gs = []
    for y in range(y0, y1):
        base = y * W
        for x in range(x0, x1):
            gs.append((px[base + x] >> 5) & 0x3F)
    bg = Counter(gs).most_common(1)[0][0]
    n = 0
    rx = -1
    for y in range(y0, y1):
        base = y * W
        for x in range(x0, x1):
            g = (px[base + x] >> 5) & 0x3F
            if abs(g - bg) >= INK_DEV:
                n += 1
                if x > rx:
                    rx = x
    return (rx, n) if n else None


def row_y(i, big=False):
    step, y0 = (32, 38) if big else (26, 38)
    return y0 + i * step, y0 + i * step + (30 if big else 24)


def main():
    fails = []

    # ── 帧A：setota 默认态（标准档 5 行窗） ──
    a = grab("setota", 40, "std")
    # label 区 x 22..140（4×14px 名最长到 78；140 之内必含，超出=有额外值墨迹）
    for row, name in ((1, "MODE"), (2, "CHAN"), (3, "RB")):
        y0, y1 = row_y(row)
        bb = ink_bbox(a, 22, y0, 140, y1)
        if bb is None:
            fails.append("std 行%d(%s) label 区无墨迹" % (row, name))
        elif bb[0] >= 100:
            # 「电台目录」4 字 14px = 22+56=78；100 为宽容上限。rbTxt 值串漏改会到 ~180。
            fails.append("std 行%d(%s) label 右边界 %d ≥100（疑值串写回 label，值双显）"
                         % (row, name, bb[0]))
    # hint 区（x 150..302）须有值墨迹
    for row, name in ((0, "CHECK"), (1, "MODE"), (2, "CHAN"), (3, "RB")):
        y0, y1 = row_y(row)
        bb = ink_bbox(a, 150, y0, 302, y1)
        if bb is None:
            fails.append("std 行%d(%s) hint 区无墨迹（右列值缺失）" % (row, name))

    # ── 帧B：setotacheck 检查中态（互审 P2-2） ──
    b = grab("setotacheck", 40, "chk")
    y0, y1 = row_y(0)
    if ink_bbox(b, 150, y0, 302, y1) is None:
        fails.append("chk 行0(CHECK) hint 区无墨迹（缺「检查中…」）")

    # ── 帧C：bigfont_otaset（焦点 3=RB，大字档 4 行窗 → RB 在窗口底行 r=3；
    #     2026-10-27 需求4 删版本行后行号整体 -1，编舞 4 格→3 格） ──
    c = grab("bigfont_otaset", 70, "big")
    # 窗口起点=0（5 行 vis=4 焦点 3 不滚），RB 行(3)落窗口内 r=3：y=38+3*32..+30
    y0, y1 = 38 + 3 * 32, 38 + 3 * 32 + 30
    # x 上界 140：大字档 4 字 label 止于 ≈118；再宽会切进右列 hint 值文本（右对齐左缘≈193）
    bb = ink_bbox(c, 22, y0, 140, y1)
    if bb is None:
        fails.append("big 行4(RB) 不可见（滚动编舞/窗口失效）")
    elif bb[0] >= 140:
        # 大字档 cn_24 4 字 = 22+96=118；140 宽容上限。值串双显会远超。
        fails.append("big 行4(RB) label 右边界 %d ≥140（大字档溢出/值双显）" % bb[0])

    for f in fails:
        print("[chk] FAIL", f)
    print("[chk] %s（%d 断言）" % ("PASS" if not fails else "FAIL", 9))
    sys.exit(0 if not fails else 1)


if __name__ == "__main__":
    main()

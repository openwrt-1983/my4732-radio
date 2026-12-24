#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""中文字体 bitmap 体积预算断言（附录 I 护栏；gen_fonts.sh 生成后自动调用）

背景：lv_conf.h LV_FONT_FMT_TXT_LARGE 必须保持 0（=1 与 lv_font_conv 1.5.3 数据布局
不兼容，渲染全空，sim 实证）。该模式下单字体 bitmap 位域上限 1MB——**越界是静默
错位（渲染乱码），不是编译错**。cn_24 已实测 958KB(94%)，缺字并入前必须机械化拦截。

规则：font_cn_14/24/40 任一 glyph_bitmap > 1MB×98% 即失败退出（退出码 1），
并列出体积与可加余量；同时在 >90% 时打印告警（不阻断）。

用法：python tools/check_font_budget.py
"""
import io
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONTS = ["font_cn_16.c", "font_cn_22.c", "font_cn_40.c"]
LIMIT_BYTES = 1024 * 1024  # LV_FONT_FMT_TXT_LARGE=0 位域上限（1MB）
FAIL_RATIO = 0.98          # 复查线：≥98% 拒生成（留 2% ≈ 20KB 快照波动余量）
WARN_RATIO = 0.90          # 告警线


def bitmap_bytes(path):
    """统计 glyph_bitmap[] = { ... } 的 0xNN 组数（=字节数；单字节每组）"""
    s = io.open(path, encoding="utf-8").read()
    m = re.search(r"glyph_bitmap\[\]\s*=\s*\{(.*?)\n\};", s, re.S)
    if not m:
        return None  # 无 bitmap 段（空集字体），跳过
    return len(re.findall(r"0x[0-9a-fA-F]{1,2}", m.group(1)))


def main():
    bad = False
    for name in FONTS:
        path = os.path.join(ROOT, "src", name)
        if not os.path.isfile(path):
            print("[font-budget] 缺文件 %s（先跑 gen_fonts.sh）" % name)
            return 2
        n = bitmap_bytes(path)
        if n is None:
            continue
        ratio = n / LIMIT_BYTES
        tag = "OK" if ratio < WARN_RATIO else ("WARN" if ratio < FAIL_RATIO else "FAIL")
        print("[font-budget] %s bitmap=%dB (%.1f%%, %s)" % (name, n, ratio * 100, tag))
        if ratio >= FAIL_RATIO:
            bad = True
            print("[font-budget]   超过 98%% 红线：追加任何汉字都可能位域溢出**静默错位**（非编译错）。")
            print("[font-budget]   处置：清掉 gen_fonts.sh CHARS 中的低频字（或评估 lv_font_conv 压缩方案）。")
        elif ratio >= WARN_RATIO:
            print("[font-budget]   逼近红线（余量 %dB ≈ %d 个 24px 汉字）——加字前先知会。"
                  % (LIMIT_BYTES - n, (LIMIT_BYTES - n) // 288))
    if bad:
        print("[font-budget] 失败：先清低频字再生成（见上）")
        return 1
    return 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.exit(main())

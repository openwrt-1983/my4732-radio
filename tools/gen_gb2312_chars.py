#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""生成 GB2312 一级汉字（3755 字）并更新 gen_fonts.sh 的 COMMON_CHARS 字面量。

走码表解码（bytes.decode('gb2312') + try/except 跳过空码位），禁止区间算术直推
Unicode——实测 0xD7FA~0xD7FE 共 5 个码位解码失败（互审 D.1 P1）。
产出仅喂 font_cn_14（流媒体标题等任意网络文本）；cn_24/40 保持精选窄集。
注意：cn_14 扩后 ~470KB，逼近 LV_FONT_FMT_TXT_LARGE=0 的单字体 1MB bitmap 上限，
禁止再往 14px 无脑加字（GB2312 二级会静默越界错位）。
"""
import io
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONTS_SH = os.path.join(ROOT, "tools", "gen_fonts.sh")


def gb2312_level1():
    chars = []
    for hi in range(0xB0, 0xD8):        # 一级区：0xB0A1 ~ 0xD7FE
        for lo in range(0xA1, 0xFF):
            try:
                chars.append(bytes([hi, lo]).decode("gb2312"))
            except UnicodeDecodeError:
                pass                      # 空码位（实测 5 个，全在 0xD7FA~FE）
    return chars


def main():
    chars = gb2312_level1()
    assert len(chars) == 3755, "GB2312 一级应恰 3755 字，实际 %d" % len(chars)
    new_val = "".join(chars)

    s = io.open(FONTS_SH, encoding="utf-8").read()
    m = re.search(r'COMMON_CHARS="([^"]*)"', s)
    if not m:
        print("[gb2312] gen_fonts.sh 中未找到 COMMON_CHARS 字面量，请先手工加入占位行")
        return 1
    if m.group(1) == new_val:
        print("[gb2312] COMMON_CHARS 已是最新（3755 字），无需更新")
        return 0
    s = s.replace('COMMON_CHARS="%s"' % m.group(1), 'COMMON_CHARS="%s"' % new_val, 1)
    io.open(FONTS_SH, "w", encoding="utf-8", newline="\n").write(s)
    print("[gb2312] COMMON_CHARS 更新为 3755 字（码表解码生成）")
    return 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.exit(main())

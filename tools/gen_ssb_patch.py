#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""从 PU2CLR SI4735 库的 patch_full.h 提取 SSB patch 字节数组，生成 lib/Radio/ssb_patch.c/.h。

数据来源：Vadim Afonkin 的 amrx_6_0_1_ssbrx_patch_full_0x9D29.csg（库文件 SI4735.cpp:2708-2711
注明禁商用，个人设备自用合规）。库升级后重跑本脚本即可同步（.pio/libdeps 固定 #2.1.8）。

用法：python tools/gen_ssb_patch.py
输出：lib/Radio/ssb_patch.c + lib/Radio/ssb_patch.h（flash const，不占 RAM）
"""
import io
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, ".pio", "libdeps", "lilygo-t-display-s3",
                   "PU2CLR SI4735", "src", "patch_full.h")
OUT_C = os.path.join(ROOT, "lib", "Radio", "ssb_patch.c")
OUT_H = os.path.join(ROOT, "lib", "Radio", "ssb_patch.h")


def main():
    text = io.open(SRC, encoding="utf-8", errors="replace").read()
    m = re.search(r"ssb_patch_content\s*\[\s*\]\s*=\s*\{(.*?)\};", text, re.S)
    if not m:
        sys.exit("FAIL: patch_full.h 中未找到 ssb_patch_content 数组")
    data = [int(x, 16) for x in re.findall(r"0[xX][0-9a-fA-F]{1,2}", m.group(1))]
    if not (8000 < len(data) < 20000):
        sys.exit("FAIL: 字节数异常: %d" % len(data))

    with io.open(OUT_C, "w", encoding="utf-8", newline="\n") as f:
        f.write('/* SSB patch 二进制（由 tools/gen_ssb_patch.py 自动生成，勿手改）\n'
                ' * 来源: PU2CLR SI4735 v2.1.8 patch_full.h = amrx_6_0_1_ssbrx_patch_full_0x9D29.csg\n'
                ' * 上游数据: Vadim Afonkin（库声明禁商用，个人设备自用合规）\n'
                ' * 载入: PU2CLR loadPatch() —— patch 存芯片 RAM，每次 AM 域重上电后须重载\n'
                ' *       （docs/闹钟SSB与在线电台目录方案.md §1.2） */\n'
                '#include "ssb_patch.h"\n\n'
                '#include <pgmspace.h>\n\n'
                'const uint8_t ssb_patch_content[%d] PROGMEM = {\n' % len(data))
        for i in range(0, len(data), 12):
            row = data[i:i + 12]
            f.write("    " + ", ".join("0x%02X" % b for b in row) + ",\n")
        f.write("};\n")

    with io.open(OUT_H, "w", encoding="utf-8", newline="\n") as f:
        f.write('/* SSB patch 数据声明（生成文件，勿手改；来源见 ssb_patch.c 头注释） */\n'
                '#pragma once\n#include <stdint.h>\n#include <pgmspace.h>\n\n'
                'extern const uint8_t ssb_patch_content[%d];\n' % len(data))

    print("OK: %d bytes -> %s" % (len(data), OUT_C))


if __name__ == "__main__":
    main()

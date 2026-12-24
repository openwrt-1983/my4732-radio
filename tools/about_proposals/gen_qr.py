# -*- coding: utf-8 -*-
"""生成关于页二维码 A8 位图资产（方案 B，2026-10-19 用户定稿）

URL 不变则矩阵恒定——v3-M 29×29 模块，3px/模块=87px，两侧 5px 静区=97×97。
输出 src/qr_about.c（A8：模块黑=alpha255，白=alpha0；LVGL recolor 成黑画在白卡上）。
"""
import os
import qrcode

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
URL = "http://ieomkg.myds.me:20001/p/my4732radio"
PX, MOD = 97, 3
QUIET = (PX - 29 * MOD) // 2  # 5

q = qrcode.QRCode(error_correction=qrcode.constants.ERROR_CORRECT_M, border=0)
q.add_data(URL)
q.make(fit=True)
assert q.version == 3 and len(q.modules) == 29, "QR 版本漂移：URL 变更须重新生成并核 scannable"

rows = []
for y in range(PX):
    row = []
    for x in range(PX):
        mx, my = (x - QUIET) // MOD, (y - QUIET) // MOD
        dark = 0 <= mx < 29 and 0 <= my < 29 and q.modules[my][mx]
        row.append(255 if dark else 0)
    rows.append(row)

with open(os.path.join(ROOT, "src", "qr_about.c"), "w", encoding="utf-8", newline="\n") as f:
    f.write("/* 关于页二维码（docs 由 tools/about_proposals/gen_qr.py 生成，勿手改）\n"
            " * URL=%s v3-M 29×29，3px/模块+5px 静区=97×97，A8（黑模块 alpha255）。\n"
            " * URL 变更须重跑生成脚本（版本断言防漂移）。 */\n"
            '#include "lvgl.h"\n\n'
            "static const uint8_t qr_about_map[%d] = {\n" % (URL, PX * PX))
    for y, row in enumerate(rows):
        f.write("    " + ",".join(str(v) for v in row) + "," + ("\n" if y % 4 == 3 else ""))
    f.write("\n};\n\n"
            "const lv_image_dsc_t qr_about = {\n"
            "    .header = {.w = %d, .h = %d, .cf = LV_COLOR_FORMAT_A8},\n"
            "    .data_size = %d,\n"
            "    .data = qr_about_map,\n"
            "};\n" % (PX, PX, PX * PX))
print("written src/qr_about.c", PX * PX, "bytes map")

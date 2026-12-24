#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""主菜单彩色图标生成：公共 emoji 图标源 → 48×48 → LVGLImage.py 转 RGB565A8 C 数组

源（tools/menu_icons_src/<src>/<item>.png，jsDelivr 下载）：
  fluent_3d  Microsoft Fluent Emoji 3D  256px（MIT License）
  twemoji    jdecked/twemoji 15.1.0     72px （CC-BY 4.0）
  openmoji   OpenMoji color            618px（CC BY-SA 4.0）
产物（sim 审核用，不进真机构建；选定后再迁入 lib/MainMenu/）：
  sim/menu_icons/mmi_<set>_<item>.c   图标描述符（set: f3d/tw/om）
  sim/menu_icons/mmi_<set>_table.c    每套 6 图标指针表 mmi_set_<set>[5]
  sim/menu_icons/menu_icons.h         表声明
  tools/menu_icons_src/png48/         48×48 中间 PNG（预览）
重新生成：python tools/gen_menu_icons.py
"""
import os
import subprocess
import sys

from PIL import Image

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
SRC = os.path.join(ROOT, "tools", "menu_icons_src")
PNG48 = os.path.join(SRC, "png48")
OUT = os.path.join(ROOT, "sim", "menu_icons")
LVGL_IMG = os.path.join(ROOT, ".pio", "libdeps", "lilygo-t-display-s3", "lvgl", "scripts", "LVGLImage.py")

ITEMS = ["heart", "weather", "clock", "radio", "netradio", "airplay", "settings", "about"]  # v1.6：收藏第一位+心形；v1.7：+AirPlay（源=make_airplay_icon.py 自绘）；音频推送终极形态：AirPlay/DLNA 两卡合并「音频推送」沿用 airplay 件（9→8，dlna 件退役）
# 套件：目录名 → 简称（用于符号名）。
# f3d（定版 A）已迁 lib/MainMenu/icons/ 真机构建，此处只维护 sim 审核备用套件，
# 重跑本脚本不再产出 f3d（防与 lib 侧符号重复链接）
SETS = [("twemoji", "tw"), ("openmoji", "om")]
SIZE = 48  # 与 montserrat_48 字体符号同尺寸：scale 256=100% 显示 48px，几何零改动


def main():
    os.makedirs(PNG48, exist_ok=True)
    os.makedirs(OUT, exist_ok=True)
    for src_dir, set_name in SETS:
        symbols = []
        for item in ITEMS:
            # netradio 优先用合成版 netradio_web.png（📻+🛜，make_netradio_web 产物；
            # 删掉该文件即回退原 🌐 图标）
            png = os.path.join(SRC, src_dir, item + ".png")
            web = os.path.join(SRC, src_dir, "netradio_web.png")
            if item == "netradio" and os.path.isfile(web):
                png = web
            if not os.path.isfile(png):
                print("[ERR] 缺源", png)
                sys.exit(1)
            im = Image.open(png).convert("RGBA")
            # 内容贴边缩放（保留完整图标），再补透明 pad 到方形（源本身方形，双保险）
            im.thumbnail((SIZE, SIZE), Image.LANCZOS)
            canvas = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
            canvas.paste(im, ((SIZE - im.width) // 2, (SIZE - im.height) // 2))
            sym = "mmi_%s_%s" % (set_name, item)
            mid = os.path.join(PNG48, sym + ".png")
            canvas.save(mid)
            r = subprocess.run(
                [sys.executable, LVGL_IMG, "--ofmt", "C", "--cf", "RGB565A8",
                 "--name", sym, "-o", OUT, mid],
                capture_output=True, text=True)
            if r.returncode != 0:
                print("[ERR]", sym, r.stdout[-300:], r.stderr[-300:])
                sys.exit(1)
            symbols.append(sym)
        # 每套指针表（MainMenu 经 mmi_set_<set>[5] 引用；真机选定后只需迁对应 5 个 .c + 表）
        ext = {"f3d": "", "tw": "", "om": ""}  # noqa
        table = os.path.join(OUT, "mmi_%s_table.c" % set_name)
        with open(table, "w", encoding="utf-8") as f:
            f.write("/* 生成物：tools/gen_menu_icons.py（勿手改）——主菜单彩色图标 %s 套件表 */\n" % set_name)
            f.write('#include "lvgl.h"\n\n')
            for sym in symbols:
                f.write("extern const lv_image_dsc_t %s;\n" % sym)
            f.write("\nconst lv_image_dsc_t *const mmi_set_%s[8] = {%s};\n" %
                    (set_name, ", ".join("&" + s for s in symbols)))
        print("[OK] 套件 %s：%d 个图标 + 表" % (set_name, len(symbols)))
    # 头文件（声明全部套件表；sim 审核专用）
    hdr = os.path.join(OUT, "menu_icons.h")
    with open(hdr, "w", encoding="utf-8") as f:
        f.write("/**\n * @file menu_icons.h\n")
        f.write(" * @brief 主菜单彩色图标套件表（tools/gen_menu_icons.py 生成物，sim 审核期专用；\n")
        f.write(" *       用户选定一套后迁入 lib/MainMenu/ 并按需精简）\n")
        f.write(" * 图标源：Fluent Emoji 3D（MIT）/ Twemoji（CC-BY 4.0）/ OpenMoji（CC BY-SA 4.0）\n */\n")
        f.write('#pragma once\n#include "lvgl.h"\n\n')
        f.write("#ifdef __cplusplus\nextern \"C\" {\n#endif\n\n")
        f.write("/* 每套 8 个图标：{收藏, 日历天气, 时钟, 收音机, 网络收音机, 音频推送, 设置, 关于本机} */\n")
        # f3d 定义在 lib/MainMenu/icons/（定版真机源），声明保留供 sim 宿主 ic 系场景引用
        f.write("extern const lv_image_dsc_t *const mmi_set_f3d[8];\n")
        for _, set_name in SETS:
            f.write("extern const lv_image_dsc_t *const mmi_set_%s[8];\n" % set_name)
        f.write("\n#ifdef __cplusplus\n}\n#endif\n")
    print("[OK] 头文件 →", hdr)


if __name__ == "__main__":
    main()

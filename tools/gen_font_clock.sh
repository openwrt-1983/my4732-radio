#!/bin/bash
# 主菜单顶带时钟字体（Logisoso 21px 定宽数字；2026-11-03 主菜单时钟方案）
#
# 为什么单独一个脚本：gen_fonts.sh 全量会重跑 cn_14(2.7MB)/cn_24(6.6MB) 中文字体，
# 只为新增 13 个字形不值得；本脚本只生成 font_strip_clock.c，gen_fonts.sh 末尾会调用，
# 全量重生成时也不会漏。生成物首部 Opts 注释即权威命令记录（与 font_mono_16.c 同例）。
#
# 度量（2026-11-03 实测，--size 21）：line_height=15、base_line=1、数字盒高 14
# （'3'=15/ofs_y=-1）、数字 adv=151/16≈9.44px、冒号 87/16≈5.44px；
# "00:00:00" 与 "--:--:--" 总宽均 1080/16=67.5px，适配主菜单 16px 顶带。
set -e
OUT="E:/Work/Z-NAS-Drive/1-Develop/D-HardWare/My4732Radio/src"
FONTCONV="$(dirname "$0")/fontconv/node_modules/lv_font_conv/lv_font_conv.js"
node "$FONTCONV" --font "$(dirname "$0")/fonts_src/Logisoso.ttf" --size 21 --bpp 4 \
    --format lvgl --no-compress --range 0x20,0x2D,0x30-0x3A -o "$OUT/font_strip_clock.c"
echo "font generated: font_strip_clock.c"

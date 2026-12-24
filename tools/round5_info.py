#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""第五轮：信息块字体收回 14 / 块宽回 68（只动 makeMeterRow/makePlainRow 的 l/v 行）"""
import io

p = 'lib/RadioUI/RadioUI.cpp'
s = io.open(p, encoding='utf-8').read()
pairs = [
    ('lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);', 'lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);'),
    ('lv_obj_set_style_text_font(v, &lv_font_montserrat_16, 0);', 'lv_obj_set_style_text_font(v, &lv_font_montserrat_14, 0);'),
    ('    lv_obj_set_size(row, 72, 18);\n    lv_obj_set_pos(row, 0, y);\n    lv_obj_set_style_bg_color(row, lv_color_hex(COL_VALBG), 0);',
     '    lv_obj_set_size(row, 68, 18);\n    lv_obj_set_pos(row, 0, y);\n    lv_obj_set_style_bg_color(row, lv_color_hex(COL_VALBG), 0);'),
    ('    lv_obj_set_size(row, 72, 18);\n    lv_obj_set_pos(row, 0, y);\n    lv_obj_set_style_bg_color(row, lv_color_hex(COL_CYAN), 0);',
     '    lv_obj_set_size(row, 68, 18);\n    lv_obj_set_pos(row, 0, y);\n    lv_obj_set_style_bg_color(row, lv_color_hex(COL_CYAN), 0);'),
    ('lv_obj_set_size(infoPanel, 72, 90);', 'lv_obj_set_size(infoPanel, 68, 90);'),
    ('int w = (int)((int32_t)72 * st.rssi / RSSI_MAX);', 'int w = (int)((int32_t)68 * st.rssi / RSSI_MAX);'),
    ('int w = (int)((int32_t)72 * st.snr / SNR_MAX);', 'int w = (int)((int32_t)68 * st.snr / SNR_MAX);'),
    ('if (w > 72) w = 72;', 'if (w > 68) w = 68;'),
]
for old, new in pairs:
    assert old in s, repr(old[:60])
    s = s.replace(old, new)
io.open(p, 'w', encoding='utf-8', newline='\n').write(s)
print('ok')

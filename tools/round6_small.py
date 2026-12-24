#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""第五轮+ 批量小改：
1) 四行信息块字体 montserrat_14 → font_cn_14（窄字体，用户拍板）
2) 顶栏 6 块高 26→22（电池填充同步；旗杆 y+22→y+20）"""
import io

p = 'lib/RadioUI/RadioUI.cpp'
s = io.open(p, encoding='utf-8').read()
pairs = [
    # --- 信息块窄字体（makeMeterRow/makePlainRow 的 l/v 变量行，共 4 处） ---
    ('lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);', 'lv_obj_set_style_text_font(l, &font_cn_14, 0);'),
    ('lv_obj_set_style_text_font(v, &lv_font_montserrat_14, 0);', 'lv_obj_set_style_text_font(v, &font_cn_14, 0);'),
    # --- 顶栏高度 26→22 ---
    ('lv_obj_set_size(bandGrp[i], i == 0 ? 44 : 38, 26);', 'lv_obj_set_size(bandGrp[i], i == 0 ? 44 : 38, 22);'),
    ('lv_obj_set_size(modeIconObj, 30, 26);', 'lv_obj_set_size(modeIconObj, 30, 22);'),
    ('lv_obj_set_size(clockBlk, 88, 26);', 'lv_obj_set_size(clockBlk, 88, 22);'),
    ('lv_obj_set_size(volBlk, 58, 26);', 'lv_obj_set_size(volBlk, 58, 22);'),
    ('lv_obj_set_size(battBlk, 48, 26);', 'lv_obj_set_size(battBlk, 48, 22);'),
    ('lv_obj_set_size(battFill, 0, 26);', 'lv_obj_set_size(battFill, 0, 22);'),
    # --- 燕尾旗旗杆适配 22 高块（y2=y+21，杆到 y+20） ---
    ('lv_area_t pole = {x + 4, y + 1, x + 6, y + 22};', 'lv_area_t pole = {x + 4, y + 1, x + 6, y + 20};'),
]
for old, new in pairs:
    n = s.count(old)
    assert n > 0, repr(old[:60])
    s = s.replace(old, new)
    print('%d x %s' % (n, old[:52]))
io.open(p, 'w', encoding='utf-8', newline='\n').write(s)
print('ok')

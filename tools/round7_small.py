#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""第七轮批量修改：
2) 刻度数字区半宽 22→28（SW 五位数不换行）
3) SW 波段标签 MW|SW → SW|AM
4) 模式图标水平居中（放大镜 +4、燕尾旗 +2）"""
import io

p = 'lib/RadioUI/RadioUI.cpp'
s = io.open(p, encoding='utf-8').read()
pairs = [
    # 2) 刻度数字区加宽
    ('            lv_area_t ta = {x - 22, baseY - TICK_MAJOR_H - 17, x + 22, baseY - TICK_MAJOR_H};',
     '            lv_area_t ta = {x - 28, baseY - TICK_MAJOR_H - 17, x + 28, baseY - TICK_MAJOR_H}; /* 半宽 28：SW 五位数 "16000" 不换行 */'),
    # 3) SW 波段标签（第 2 块是调制方式位，只有 FM/AM）
    ('        else { g0 = "MW"; g1 = "SW"; }', '        else { g0 = "SW"; g1 = "AM"; } /* 第七轮：SW 波段=SW|AM（第 2 块为调制方式位） */'),
    # 4) 放大镜 +4 水平居中（bbox 19px 居中于 30px 块）
    ('        lv_area_t ring = {x + 2, y + 2, x + 15, y + 15};',
     '        lv_area_t ring = {x + 6, y + 2, x + 19, y + 15};'),
    ('        lv_area_t hr = {x + 5, y + 5, x + 12, y + 12};',
     '        lv_area_t hr = {x + 9, y + 5, x + 16, y + 12};'),
    ('        ld.p1.x = x + 14; ld.p1.y = y + 14;\n        ld.p2.x = x + 20; ld.p2.y = y + 20;',
     '        ld.p1.x = x + 18; ld.p1.y = y + 14;\n        ld.p2.x = x + 24; ld.p2.y = y + 20;'),
    # 4) 燕尾旗 +2 水平居中（bbox 18px）
    ('        lv_area_t pole = {x + 4, y + 1, x + 6, y + 20};',
     '        lv_area_t pole = {x + 6, y + 1, x + 8, y + 20};'),
    ('        lv_point_precise_t v1 = {x + 8, y + 2}, v2 = {x + 8, y + 12}, v3 = {x + 21, y + 7};',
     '        lv_point_precise_t v1 = {x + 10, y + 2}, v2 = {x + 10, y + 12}, v3 = {x + 23, y + 7};'),
    ('        lv_point_precise_t n1 = {x + 21, y + 7}, n2 = {x + 16, y + 5}, n3 = {x + 16, y + 9};',
     '        lv_point_precise_t n1 = {x + 23, y + 7}, n2 = {x + 18, y + 5}, n3 = {x + 18, y + 9};'),
]
for old, new in pairs:
    assert s.count(old) == 1, repr(old[:60])
    s = s.replace(old, new)
io.open(p, 'w', encoding='utf-8', newline='\n').write(s)
print('ok')

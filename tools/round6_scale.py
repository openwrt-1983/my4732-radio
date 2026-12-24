#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""刻度贴底修复：LVGL 线段半开区间，p2 多画 1px；对象加高 1px 兜裁剪"""
import io

p = 'lib/RadioUI/RadioUI.cpp'
s = io.open(p, encoding='utf-8').read()
pairs = [
    ('        ld.p2.x = x; ld.p2.y = baseY;',
     '        ld.p2.x = x; ld.p2.y = baseY + 1; /* LVGL 线段半开区间：多画 1px 才贴最底行 */'),
    ('    ld.p2.x = px0; ld.p2.y = baseY;',
     '    ld.p2.x = px0; ld.p2.y = baseY + 1; /* 同上：指针贴底 */'),
    ('    lv_obj_set_size(scaleObj, 320, 30);',
     '    lv_obj_set_size(scaleObj, 320, 31); /* +1px：兜住贴底线段的裁剪范围 */'),
]
for old, new in pairs:
    assert s.count(old) == 1, repr(old)
    s = s.replace(old, new)
io.open(p, 'w', encoding='utf-8', newline='\n').write(s)
print('ok')

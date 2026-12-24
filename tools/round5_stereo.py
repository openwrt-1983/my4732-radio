#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""第五轮：立体声改纯图标——删 STEREO 文字、图标靠上 4px、与 MHZ/KHZ 共存"""
import io

p = 'lib/RadioUI/RadioUI.cpp'
s = io.open(p, encoding='utf-8').read()
pairs = [
    # 1) 声明删除
    ('static lv_obj_t *stereoTxt;       /* STEREO 文字（图标下方） */\n', ''),
    # 2) 频率刷新处的定位：图标靠上（原文字 y=80 上方，现再上移 4px）
    ('''        /* 立体声：图标与文字紧跟数字右侧（参考图 MHZ 同位；文字宽约 52px） */
        lv_obj_set_pos(stereoTxt, ux, FREQ_Y + SEG_H - 20);
        lv_obj_set_pos(stereoIconObj, ux + 11, FREQ_Y + SEG_H - 42);''',
     '''        /* 立体声：纯图标紧跟数字右侧、单位上方（靠上 4px，与 MHZ/KHZ 共存） */
        lv_obj_set_pos(stereoIconObj, ux + 2, FREQ_Y + SEG_H - 48);'''),
    # 3) 刷新：单位恒显示（与立体声共存），只切图标
    ('''        /* 立体声=位图图标+STEREO 文字；非立体声=显示 MHZ/KHZ 单位（参考图行为） */
        if (stereo) lv_obj_clear_flag(stereoIconObj, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(stereoIconObj, LV_OBJ_FLAG_HIDDEN);
        if (stereo) lv_obj_clear_flag(stereoTxt, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(stereoTxt, LV_OBJ_FLAG_HIDDEN);
        if (stereo) lv_obj_add_flag(freqUnitLbl, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_clear_flag(freqUnitLbl, LV_OBJ_FLAG_HIDDEN);''',
     '''        /* 立体声=显示位图图标；MHZ/KHZ 单位恒显示（用户指定共存） */
        if (stereo) lv_obj_clear_flag(stereoIconObj, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(stereoIconObj, LV_OBJ_FLAG_HIDDEN);'''),
    # 4) 创建段：删文字，图标初始位与刷新一致
    ('''    /* 立体声：位图图标（bootstrap-icons broadcast 30×20，橙色转位图）+ STEREO 文字 */
    stereoIconObj = lv_image_create(scr);
    lv_image_set_src(stereoIconObj, &stereo_icon);
    lv_obj_set_pos(stereoIconObj, 176, 56);
    lv_obj_add_flag(stereoIconObj, LV_OBJ_FLAG_HIDDEN);
    stereoTxt = lv_label_create(scr);
    lv_obj_set_style_text_font(stereoTxt, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(stereoTxt, lv_color_hex(COL_CYAN_HI), 0); /* 参考图白青 */
    lv_obj_set_pos(stereoTxt, 179, 80); /* 紧跟数字右侧（刷新时动态跟随） */
    lv_label_set_text(stereoTxt, "STEREO");
    lv_obj_add_flag(stereoTxt, LV_OBJ_FLAG_HIDDEN);''',
     '''    /* 立体声：位图图标（bootstrap-icons broadcast 30×20），无文字，单位上方 */
    stereoIconObj = lv_image_create(scr);
    lv_image_set_src(stereoIconObj, &stereo_icon);
    lv_obj_set_pos(stereoIconObj, 181, 52);
    lv_obj_add_flag(stereoIconObj, LV_OBJ_FLAG_HIDDEN);'''),
]
for old, new in pairs:
    assert old in s, repr(old[:70])
    s = s.replace(old, new)
io.open(p, 'w', encoding='utf-8', newline='\n').write(s)
print('ok')

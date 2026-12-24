/**
 * @file UiBattGauge.cpp
 * @brief 五段电池显示组件实现——对象拼装（壳/帽/五段/闪电，绝对定位兄弟排布，
 *        NetRadioPlayUI 迷你电量同款手法规避 LVGL border 平移坑；方案 §C.1）
 */
#include "UiBattGauge.h"
#include "UiTheme.h"

LV_FONT_DECLARE(lv_font_montserrat_10);
LV_FONT_DECLARE(lv_font_montserrat_14);

void uiBattGaugeInit(UiBattGauge *g, lv_obj_t *parent, int w, int h)
{
    const int shellW = w - 2;               /* 右侧 2px 让位正极帽 */
    const int gap = (w >= 30) ? 1 : 0;      /* 顶栏规格段间 1px 缝；迷你无缝连续条 */
    const int innerW = shellW - 2;          /* 壳内区（1px 边框内缩） */
    const int segW = (innerW - 4 * gap) / 5;
    const int segH = h - 6;                 /* 上下各 3（边框 1+留白 2） */
    const int segY = (h - segH) / 2;
    const int capH = h / 2;
    /* 段组在内区水平居中（2026-10-24 用户反馈：满电时段组与边框间要左右各 1px 间隔
     * 才平衡；旧版固定 x=2 起步右缘压壳边框。公式按内区余量对称取整：顶栏 w=50 规格＝
     * 内区 46 放间隔1+5×8+4缝+间隔1；主菜单 34×16 与迷你 20×11 规格算出的起点与
     * 旧版一致，零回归） */
    const int segX0 = 1 + (innerW - (5 * segW + 4 * gap) + 1) / 2;

    g->lastSig = 0xFF;

    g->shell = lv_obj_create(parent);
    lv_obj_set_size(g->shell, shellW, h);
    lv_obj_set_pos(g->shell, 0, 0);
    lv_obj_set_style_bg_opa(g->shell, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_color(g->shell, lv_color_hex(uiHexDim()), 0);
    lv_obj_set_style_border_width(g->shell, 1, 0);
    lv_obj_set_style_radius(g->shell, 3, 0);
    lv_obj_set_style_pad_all(g->shell, 0, 0);
    lv_obj_clear_flag(g->shell, LV_OBJ_FLAG_SCROLLABLE);

    g->cap = lv_obj_create(parent);
    lv_obj_set_size(g->cap, 2, capH);
    lv_obj_set_pos(g->cap, shellW, (h - capH) / 2);
    lv_obj_set_style_bg_color(g->cap, lv_color_hex(uiHexDim()), 0);
    lv_obj_set_style_bg_opa(g->cap, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(g->cap, 1, 0);
    lv_obj_set_style_border_width(g->cap, 0, 0);
    lv_obj_set_style_pad_all(g->cap, 0, 0);
    lv_obj_clear_flag(g->cap, LV_OBJ_FLAG_SCROLLABLE);

    for (int i = 0; i < 5; i++)
    {
        g->seg[i] = lv_obj_create(parent);
        lv_obj_set_size(g->seg[i], segW, segH);
        lv_obj_set_pos(g->seg[i], segX0 + i * (segW + gap), segY); /* 段组内区居中起步 */
        lv_obj_set_style_bg_opa(g->seg[i], LV_OPA_TRANSP, 0); /* 空段=透明（只露壳与分隔） */
        lv_obj_set_style_radius(g->seg[i], 1, 0);
        lv_obj_set_style_border_width(g->seg[i], 0, 0);
        lv_obj_set_style_pad_all(g->seg[i], 0, 0);
        lv_obj_clear_flag(g->seg[i], LV_OBJ_FLAG_SCROLLABLE);
    }

    /* 充电闪电：parent 居中（lv_obj_center 对 CONTENT 尺寸 label 恒准，免手算 offset——
     * 顶栏错位同源教训：绝对 offset 只适配单一规格）。用户 2026-10-20 反馈：加大+黄色
     * （m14，色 UI_WARN）；迷你规格（h<16）保持 m10 防溢出。charging 时显示 */
    g->bolt = lv_label_create(parent);
    lv_obj_set_style_text_font(g->bolt, (h >= 16) ? &lv_font_montserrat_14 : &lv_font_montserrat_10, 0);
    lv_obj_set_style_text_color(g->bolt, lv_color_hex(UI_WARN), 0);
    lv_label_set_text(g->bolt, LV_SYMBOL_CHARGE);
    lv_obj_center(g->bolt);
    lv_obj_add_flag(g->bolt, LV_OBJ_FLAG_HIDDEN);
}

void uiBattGaugeUpdate(UiBattGauge *g, int pct, bool charging, bool valid)
{
    const uint8_t seg = (valid && pct >= 0) ? uiBattSegCount(pct) : 0;
    uint8_t colorIdx = uiBattSegColorIdx(seg);
    if (charging)
        colorIdx = 2; /* 充电/USB 悬浮恒绿 */
    const uint8_t sig = (uint8_t)(seg | ((uint8_t)charging << 3) | ((uint8_t)valid << 4) | (colorIdx << 5));
    if (sig == g->lastSig)
        return; /* 值不变不碰对象（label/样式 set 必 invalidate，互审 P2-10 同源纪律） */
    g->lastSig = sig;

    /* 段色经恒定层访问器取色（LCD 肤单色化；与 uiBattSegColorHex 同值域，2026-10-26） */
    const uint32_t col = (colorIdx == 0) ? uiConstRed() : (colorIdx == 1) ? uiConstWarn() : uiConstOk();
    for (int i = 0; i < 5; i++)
    {
        if (valid && i < seg)
        {
            lv_obj_set_style_bg_color(g->seg[i], lv_color_hex(col), 0);
            lv_obj_set_style_bg_opa(g->seg[i], LV_OPA_COVER, 0);
        }
        else
        {
            lv_obj_set_style_bg_opa(g->seg[i], LV_OPA_TRANSP, 0);
        }
    }
    if (charging)
        lv_obj_remove_flag(g->bolt, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(g->bolt, LV_OBJ_FLAG_HIDDEN);
}

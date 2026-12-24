/**
 * @file UiTopbar.cpp
 * @brief 顶栏右侧四件共享构建实现（P1-5；代码自 RadioUI.cpp 校准版原样收拢，几何零变化）
 * 颜色全部走 UiTheme 访问器/恒定层；块上黑字=UI_PANEL_TEXT（P1 退役区，规则 1a 落地时随 uiHexBg() 反转）。
 */
#include "UiTopbar.h"
#include "UiTheme.h"

LV_FONT_DECLARE(font_mono_16);

static lv_obj_t *topbar_blk(lv_obj_t *parent, int w, int x)
{
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_set_size(b, w, 22);
    lv_obj_set_pos(b, x, 2);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(b, 3, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    return b;
}

static lv_obj_t *topbar_lbl(lv_obj_t *parent, const lv_font_t *f, lv_align_t align, int x, int y)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(uiHexBg()) /* 规则1a:彩块字色=bg 槽 */, 0);
    lv_obj_align(l, align, x, y);
    return l;
}

void uiThemeTopbarRight(lv_obj_t *parent, UiTopbar *tb)
{
    /* 时钟（v2.14 NTP 规则常显；Logisoso22 总宽 70.8px——2026-10-24 用户反馈改块内
     * 水平居中：左对齐 x=8 时右缘 78.8 贴边溢出，居中后左右各 ~3.6px 平衡） */
    tb->clock = topbar_blk(parent, 78, 120);
    lv_obj_set_style_bg_color(tb->clock, lv_color_hex(uiHexData()), 0);
    lv_obj_t *clockLbl = topbar_lbl(tb->clock, &font_mono_16, LV_ALIGN_CENTER, 0, 0);
    lv_label_set_text(clockLbl, "00:00:00");

    /* WiFi 块（v2.3：青底图标+右上角微型角标；四态由页面刷新。
     * v2.23.198 四版：自绘 16x16 掩膜图标 canvas（初始=关态斜杠形），零字体依赖 */
    tb->wifi = topbar_blk(parent, 26, 200);
    lv_obj_set_style_bg_color(tb->wifi, lv_color_hex(uiHexData()), 0);
    tb->wifiIcon = uiWifiIconCreate(tb->wifi, 5, 3); /* 16x16 居中于 26x22 块 */
    tb->wifiNum = lv_label_create(tb->wifi);
    lv_obj_set_style_text_font(tb->wifiNum, &lv_font_montserrat_10, 0);
    lv_obj_set_style_text_color(tb->wifiNum, lv_color_hex(uiHexBg()) /* 规则1a:彩块字色=bg 槽 */, 0);
    lv_obj_set_style_bg_color(tb->wifiNum, lv_color_hex(uiHexData()), 0); /* 青底小芯片自分层（互审 P1） */
    lv_obj_set_style_bg_opa(tb->wifiNum, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(tb->wifiNum, 1, 0);
    lv_obj_set_style_pad_hor(tb->wifiNum, 1, 0);
    lv_obj_align(tb->wifiNum, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_label_set_text(tb->wifiNum, "");
    lv_obj_add_flag(tb->wifiNum, LV_OBJ_FLAG_HIDDEN);

    /* 音量块（58→40 腾 WiFi 位，数值 montserrat_14 互审实测 38.7≤40） */
    lv_obj_t *volBlk = topbar_blk(parent, 40, 228);
    lv_obj_set_style_bg_color(volBlk, lv_color_hex(uiHexData()), 0);
    tb->volIcon = topbar_lbl(volBlk, &lv_font_montserrat_16, LV_ALIGN_LEFT_MID, 2, 0);
    lv_label_set_text(tb->volIcon, LV_SYMBOL_VOLUME_MAX);
    tb->volVal = topbar_lbl(volBlk, &lv_font_montserrat_14, LV_ALIGN_RIGHT_MID, -2, 0);
    lv_label_set_text(tb->volVal, "0");

    /* 电池块 48×22（右四件布局零迁移）；互审 P1-2：brandDim 暗底药丸退役改透明。
     * 五段表撑满块（用户 2026-10-20 反馈：高度须与其他标签块一致、宽度占满位）。
     * 【2026-10-24 二次迭代】用户反馈满电时左右要有 1px 间隔（视觉平衡，非贴壁）：
     * 组件按 w=50 绘制→壳 48（内区 46=间隔1+5×8+4×1缝+间隔1 恰好铺满）、段 8 粗不变、
     * 正极帽 2×11 越出块右缘 1px 落屏 318..319（LVGL 子对象溢出绘制，battBlk 已
     * clear SCROLLABLE 无裁剪；屏幕 320 宽内）。块宽/位置仍 48@270 零迁移 */
    lv_obj_t *battBlk = topbar_blk(parent, 48, 270);
    lv_obj_set_style_bg_opa(battBlk, LV_OPA_TRANSP, 0);
    uiBattGaugeInit(&tb->battGauge, battBlk, 50, 22);
}

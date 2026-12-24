/**
 * @file WdPlaySkin.cpp
 * @brief 播放覆盖层六皮肤渲染（320x170；docs/播放界面六皮肤方案.md §2 规格逐条落地）
 *
 * 字体纪律（互审 A-5）：中文曲名固定 cn_24（simhei 24，与参考图一致，不随大字档变化——
 * 固定排版页）；小字中文 cn_14；ASCII 时码/集数 montserrat 10/14/24。
 * 任意角度线用 lv_line（唱针/转轮辐条）；无 transform 依赖。
 * 动画（m4 黑胶中心标签旋转/m5 转轮）本批静态，动画面为定稿批挂账（方案 §4）。
 */
#include "../UiFont/UiFont.h" /* uiFontSmall：密排豁免页恒 14 */
#include "WdPlaySkin.h"
#include "../NetRadio/NetRadio.h"   /* netradio_get_spectrum（m3/m5/m6 频谱/VU 数据源） */
#include "../UiTheme/UiTheme.h"     /* uiHexBg/Fg/Brand… 主题取色（§13.1 用户要求：跟随系统主题） */
#include "../UiTheme/UiBattGauge.h" /* 系统统一电池组件（用户要求：不自绘轮子） */
#include "../RadioUI/RadioUiHw.h"   /* uiBatteryPct/Charging/Valid 薄包装 */

#include <string.h>
#include <stdio.h>

LV_FONT_DECLARE(font_cn_16)
LV_FONT_DECLARE(font_cn_22)

#define SCR_W 320
#define SCR_H 170

/* ---------------- 调色板（方案 §2；m7 运行时主题取色，见 WDPS_IPOD 分支） ---------------- */
typedef struct
{
    uint32_t bg, fg, dim, accent, accent2, track, panel, panelFg;
} WdPal;

static const WdPal kPal[WDPS_COUNT] = {
    /* m1 银白 */ {0xE8EAEE, 0x1C1E24, 0x787E8A, 0x3478D0, 0x3478D0, 0xC6CAD2, 0xD6DAE0, 0x3C4048},
    /* m2 霓虹 */ {0x06070C, 0xEBF0FF, 0x78C8DC, 0x00E5FF, 0xFF2D95, 0x1E2232, 0x06070C, 0xEBF0FF},
    /* m3 频谱 */ {0x05060A, 0xE4EAFF, 0x5A6E82, 0x00E5FF, 0xFF2D95, 0x181C2C, 0x05060A, 0xE4EAFF},
    /* m4 黑胶 */ {0x16120E, 0xF0E8D6, 0x968A76, 0xE8B04B, 0xB43C32, 0x3A3228, 0x16120E, 0xF0E8D6},
    /* m5 磁带 */ {0x281E16, 0xD9C7A3, 0xBEA882, 0xFFAA3C, 0x5AC85A, 0x5A4A38, 0xD9C7A3, 0x3A2E20},
    /* m6 杂志 */ {0xF5F1E8, 0x111113, 0x787670, 0x111113, 0x787670, 0xC8C4BA, 0x111113, 0xF5F1E8},
    /* m7 iPod  */ {0, 0, 0, 0, 0, 0, 0, 0}, /* 全部运行时取 uiHex*（跟随系统主题） */
};

/* 频谱/VU 柱几何（柱底 y + 最大高） */
typedef struct
{
    int baseY, maxH;
} WdSpecGeo;
static const WdSpecGeo kSpecGeo[WDPS_COUNT] = {
    {0, 0}, {0, 0}, {106, 64}, {0, 0}, {116, 22}, {76, 46}, {156, 32},
};

/* ---------------- 静态句柄 ---------------- */
typedef struct
{
    lv_obj_t *topLbl;     /* 顶栏集名（m1/m6） */
    lv_obj_t *topMid;     /* 顶栏中段（m7 VOL） */
    lv_obj_t *title;      /* 曲名（cn_24 LONG_DOT） */
    lv_obj_t *subA;       /* 副行/顶栏（cn_14 或 cn_24） */
    lv_obj_t *subB;       /* ASCII 副行（音量/格式） */
    lv_obj_t *count;      /* 集数（montserrat 10） */
    lv_obj_t *count2;     /* 圆内/大字号集数 */
    lv_obj_t *state;      /* 状态文案（cn_14） */
    lv_obj_t *timeCur;    /* 当前时码 */
    lv_obj_t *timeDur;    /* 全长 */
    lv_obj_t *progFill, *progKnob, *progTrack;
    lv_obj_t *btnIcon;    /* 中央钮内图标 */
    lv_obj_t *playIcon;   /* m7 顶栏播放/暂停图标 */
    lv_obj_t *coverTitle; /* m7 封面书名（目录名派生，2026-11-11 去硬编码） */
    lv_obj_t *coverSub;   /* m7 封面集数（共 N 集） */
    UiBattGauge batt;     /* m7 系统统一电池组件（UiBattGauge） */
    lv_obj_t *spec[24];
    lv_obj_t *cap[24];    /* m7 峰值帽 */
    uint8_t specN;
    int progX, progY, progW, progH;
    uint8_t skin;
    bool built;
} WdSkinH;

static WdSkinH h;

static inline lv_color_t C(uint32_t rgb) { return lv_color_hex(rgb); }

/* ---------------- 构件 ---------------- */
static lv_obj_t *mk_rect(lv_obj_t *p, int x, int y, int w, int h, uint32_t bg, int radius)
{
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, C(bg), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, radius, 0);
    return o;
}

static lv_obj_t *mk_circle(lv_obj_t *p, int cx, int cy, int r, uint32_t bg, uint32_t border, int bw)
{
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, 2 * r, 2 * r);
    lv_obj_set_pos(o, cx - r, cy - r);
    lv_obj_set_style_bg_color(o, C(bg), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
    if (bw > 0)
    {
        lv_obj_set_style_border_width(o, bw, 0);
        lv_obj_set_style_border_color(o, C(border), 0);
        lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
    }
    return o;
}

static lv_obj_t *mk_ring(lv_obj_t *p, int cx, int cy, int r, int w, uint32_t color)
{
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, 2 * r, 2 * r);
    lv_obj_set_pos(o, cx - r, cy - r);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(o, w, 0);
    lv_obj_set_style_border_color(o, C(color), 0);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
    return o;
}

static lv_obj_t *mk_label(lv_obj_t *p, const lv_font_t *f, uint32_t color, const char *txt)
{
    lv_obj_t *o = lv_label_create(p);
    if (f)
        lv_obj_set_style_text_font(o, f, 0);
    lv_obj_set_style_text_color(o, C(color), 0);
    lv_label_set_text(o, txt);
    return o;
}

/* 单行限宽限高截断（LONG_DOT 行盒教训：宽度+行高都要给） */
static lv_obj_t *mk_label_dot(lv_obj_t *p, const lv_font_t *f, uint32_t color, const char *txt, int w)
{
    lv_obj_t *o = mk_label(p, f, color, txt);
    lv_obj_set_size(o, w, lv_font_get_line_height(f));
    lv_label_set_long_mode(o, LV_LABEL_LONG_DOT);
    return o;
}

static void set_txt(lv_obj_t *o, const char *s)
{
    if (!o || !s)
        return;
    const char *cur = lv_label_get_text(o);
    if (!cur || strcmp(cur, s) != 0)
        lv_label_set_text(o, s);
}

static void mk_progress(lv_obj_t *p, int x, int y, int w, int hh, uint32_t track, uint32_t accent)
{
    h.progX = x;
    h.progY = y;
    h.progW = w;
    h.progH = hh;
    h.progTrack = mk_rect(p, x, y, w, hh, track, hh / 2 + 1);
    h.progFill = mk_rect(p, x, y, 1, hh, accent, hh / 2 + 1);
    h.progKnob = mk_circle(p, x, y + hh / 2, hh / 2 + 2, accent, accent, 0);
}

static void mk_controls(lv_obj_t *p, int x0, int cy, uint32_t mainC, uint32_t navC, uint32_t fgC)
{
    lv_obj_t *prev = mk_label(p, &lv_font_montserrat_14, navC, LV_SYMBOL_PREV);
    lv_obj_set_pos(prev, x0 + 2, cy - 8);
    lv_obj_t *btn = mk_circle(p, x0 + 52, cy, 15, mainC, mainC, 0);
    h.btnIcon = mk_label(btn, &lv_font_montserrat_14, fgC, LV_SYMBOL_PAUSE); /* 圆钮子对象居中 */
    lv_obj_center(h.btnIcon);
    lv_obj_t *next = mk_label(p, &lv_font_montserrat_14, navC, LV_SYMBOL_NEXT);
    lv_obj_set_pos(next, x0 + 90, cy - 8);
}

/* 任意角度线（坐标在 22x22 局部空间，供转轮辐条共用） */
static lv_point_precise_t s_ph[] = {{1, 11}, {21, 11}};
static lv_point_precise_t s_pv[] = {{11, 1}, {11, 21}};
static lv_point_precise_t s_pd1[] = {{4, 4}, {18, 18}};
static lv_point_precise_t s_pd2[] = {{18, 4}, {4, 18}};
static lv_point_precise_t s_arm[] = {{0, 0}, {-22, 34}};

static lv_obj_t *mk_line(lv_obj_t *p, lv_point_precise_t *pts, int n, int x, int y, int width, uint32_t color)
{
    lv_obj_t *o = lv_line_create(p);
    lv_obj_remove_style_all(o);
    lv_line_set_points(o, pts, n);
    lv_obj_set_style_line_width(o, width, 0);
    lv_obj_set_style_line_color(o, C(color), 0);
    lv_obj_set_style_line_rounded(o, true, 0);
    lv_obj_set_pos(o, x, y);
    return o;
}

static const char *state_txt(uint8_t st)
{
    switch (st)
    {
    case WDPST_CONNECTING: return "连接中...";
    case WDPST_PAUSED:     return "已暂停";
    case WDPST_RECONNECT:  return "重连中...";
    case WDPST_FAILED:     return "播放失败";
    default:               return "播放中";
    }
}

static void fmt_time(char *buf, size_t cap, uint32_t sec, uint32_t dur)
{
    if (dur == 0 && sec == 0)
    {
        snprintf(buf, cap, "--:--");
        return;
    }
    if (sec >= 3600)
        snprintf(buf, cap, "%lu:%02lu:%02lu", (unsigned long)(sec / 3600),
                 (unsigned long)(sec % 3600 / 60), (unsigned long)(sec % 60));
    else
        snprintf(buf, cap, "%lu:%02lu", (unsigned long)(sec / 60), (unsigned long)(sec % 60));
}

/* 左侧信息列（m1/m2/m4 共用）：drawCircle=false 时跳过圆封面（m4 自绘黑胶） */
static void build_info_column(lv_obj_t *p, const WdPal *pal, bool neon, int ccx, int ccy, int cr,
                              bool drawCircle)
{
    if (drawCircle)
    {
        if (neon)
        {
            mk_ring(p, ccx, ccy, cr + 6, 1, 0x005064);
            mk_ring(p, ccx, ccy, cr + 3, 1, 0x0096B4);
            mk_circle(p, ccx, ccy, cr, 0x0A0C16, pal->accent, 2);
            mk_ring(p, ccx, ccy, cr - 5, 1, 0x006478);
        }
        else
        {
            for (int k = 6; k >= 1; k--)
                mk_ring(p, ccx, ccy, cr + 2 + k, 1, pal->track);
            mk_circle(p, ccx, ccy, cr, 0xF4F6FA, 0xAAB0BC, 2);
        }
    }
    h.title = mk_label_dot(p, &font_cn_22, pal->fg, "", 184);
    lv_obj_set_pos(h.title, 124, 24);
    h.subA = mk_label_dot(p, uiFontSmall(), pal->dim, "", 116);
    lv_obj_set_pos(h.subA, 124, 54);
    h.subB = mk_label(p, &lv_font_montserrat_10, pal->dim, "");
    lv_obj_align(h.subB, LV_ALIGN_TOP_RIGHT, -12, 57);
    mk_controls(p, 124, 96, pal->accent, pal->dim, neon ? 0x06070C : 0xE8EAEE);
    mk_progress(p, 124, 128, 184, 4, pal->track, pal->accent);
    h.timeCur = mk_label(p, &lv_font_montserrat_10, pal->dim, "0:00");
    lv_obj_set_pos(h.timeCur, 124, 138);
    h.timeDur = mk_label(p, &lv_font_montserrat_10, pal->dim, "--:--");
    lv_obj_align(h.timeDur, LV_ALIGN_TOP_RIGHT, -12, 138);
}

void wdps_build(lv_obj_t *parent, uint8_t skin)
{
    if (skin >= WDPS_COUNT)
        skin = WDPS_SILVER;
    memset(&h, 0, sizeof(h));
    h.skin = skin;
    h.built = true;
    const WdPal *pal = &kPal[skin];
    lv_obj_t *p = parent;

    mk_rect(p, 0, 0, SCR_W, SCR_H, pal->bg, 0); /* 全屏不透明（用户拍板） */

    switch (skin)
    {
    case WDPS_SILVER:
    {
        mk_rect(p, 0, 0, SCR_W, 18, pal->panel, 0);
        h.topLbl = mk_label_dot(p, uiFontSmall(), pal->panelFg, "", 190); /* 顶栏=集名 */
        lv_obj_set_pos(h.topLbl, 8, 1); /* 原笔误写成 subA（彼时 NULL，LV_CHECK 静默吞） */
        h.count = mk_label(p, &lv_font_montserrat_10, pal->panelFg, "0/0");
        lv_obj_align(h.count, LV_ALIGN_TOP_RIGHT, -10, 4);
        build_info_column(p, pal, false, 62, 94, 46, true);
        /* 圆内集数（大字 ASCII） */
        h.count2 = mk_label(p, &lv_font_montserrat_24, pal->dim, "");
        lv_obj_set_width(h.count2, 92);
        lv_obj_set_style_text_align(h.count2, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(h.count2, 62 - 46, 82);
        h.state = mk_label(p, uiFontSmall(), pal->dim, "");
        lv_obj_set_pos(h.state, 124, 72); /* 副行下方状态提示（银白信息密） */
        break;
    }
    case WDPS_NEON_MODERN:
    {
        build_info_column(p, pal, true, 62, 94, 46, true);
        h.count2 = mk_label(p, &lv_font_montserrat_48, pal->accent, "");
        lv_obj_set_width(h.count2, 92);
        lv_obj_set_style_text_align(h.count2, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(h.count2, 62 - 46, 66);
        h.state = mk_label(p, uiFontSmall(), pal->dim, "");
        lv_obj_set_pos(h.state, 124, 72);
        break;
    }
    case WDPS_NEON_SPECTRUM:
    {
        h.title = mk_label_dot(p, &font_cn_22, pal->fg, "", 236);
        lv_obj_set_pos(h.title, 10, 6);
        h.count = mk_label(p, &lv_font_montserrat_10, pal->accent, "");
        lv_obj_align(h.count, LV_ALIGN_TOP_RIGHT, -8, 12);
        h.timeCur = mk_label(p, &lv_font_montserrat_24, pal->accent, "--:--");
        lv_obj_set_pos(h.timeCur, 10, 38);
        h.timeDur = mk_label(p, &lv_font_montserrat_14, pal->accent2, "--:--");
        lv_obj_set_pos(h.timeDur, 10, 74);
        h.subA = mk_label_dot(p, uiFontSmall(), 0x6EA0AF, "", 110); /* 状态行 */
        lv_obj_set_pos(h.subA, 10, 100);
        h.specN = 16;
        for (int i = 0; i < 16; i++)
        {
            int bw = 8;
            h.spec[i] = mk_rect(p, 128 + i * 11, 42, bw, 64, pal->accent, 4);
            /* 渐变近似：阶段着色（青→紫→品红，三段） */
            uint32_t cols[3] = {0x00E5FF, 0x8A7CFF, 0xFF2D95};
            lv_obj_set_style_bg_color(h.spec[i], C(cols[i < 6 ? 0 : (i < 11 ? 1 : 2)]), 0);
        }
        mk_progress(p, 10, 128, 300, 2, pal->track, pal->accent);
        h.subB = mk_label(p, &lv_font_montserrat_10, pal->dim, "");
        lv_obj_align(h.subB, LV_ALIGN_TOP_RIGHT, -8, 138);
        break;
    }
    case WDPS_VINYL:
    {
        mk_circle(p, 64, 94, 48, 0x0E0C0A, 0, 0);
        for (int k = 0; k < 5; k++)
            mk_ring(p, 64, 94, 43 - k * 8, 1, 0x342E26);
        mk_circle(p, 64, 94, 15, 0xB43C32, 0, 0);
        mk_circle(p, 64, 94, 3, 0x16120E, 0, 0);
        mk_line(p, s_arm, 2, 110, 48, 3, 0xBEBEC4); /* 唱针 */
        mk_circle(p, 88, 82, 6, 0x787880, 0, 0);
        build_info_column(p, pal, false, 64, 94, 48, false); /* 黑胶自绘，跳过白圆封面 */
        h.state = mk_label(p, uiFontSmall(), pal->dim, "");
        lv_obj_set_pos(h.state, 124, 72);
        break;
    }
    case WDPS_TAPE:
    {
        mk_rect(p, 10, 12, 186, 114, 0xD9C7A3, 10);      /* 磁带盒 */
        mk_rect(p, 26, 28, 154, 42, 0x1E1A14, 6);        /* 窗口 */
        for (int wnd = 0; wnd < 2; wnd++)
        {
            int wx0 = wnd ? 148 : 58;
            mk_circle(p, wx0, 49, 14, 0x3C342A, 0x8C7C60, 2);
            lv_obj_t *c = mk_rect(p, wx0 - 11, 49 - 11, 22, 22, 0x3C342A, 0);
            lv_obj_set_style_bg_opa(c, LV_OPA_TRANSP, 0);
            mk_line(c, s_ph, 2, 0, 0, 1, 0x968660);
            mk_line(c, s_pv, 2, 0, 0, 1, 0x968660);
            mk_line(c, s_pd1, 2, 0, 0, 1, 0x968660);
            mk_line(c, s_pd2, 2, 0, 0, 1, 0x968660);
            mk_circle(p, wx0, 49, 4, 0xD9C7A3, 0, 0);
        }
        mk_rect(p, 72, 48, 62, 3, 0x827058, 1);          /* 卷带 */
        h.title = mk_label_dot(p, uiFontSmall(), 0x3A2E20, "", 173);
        lv_obj_set_pos(h.title, 23, 74);
        h.timeCur = mk_label(p, &lv_font_montserrat_24, pal->accent, "--:--");
        lv_obj_set_pos(h.timeCur, 212, 24);
        h.timeDur = mk_label(p, &lv_font_montserrat_14, 0xFFD278, "--:--");
        lv_obj_set_pos(h.timeDur, 212, 62);
        h.specN = 6;
        for (int i = 0; i < 6; i++)
        {
            h.spec[i] = mk_rect(p, 212 + i * 15, 94, 11, 22, i < 3 ? 0x5AC85A : 0xE6C83C, 1);
        }
        h.count = mk_label(p, &lv_font_montserrat_10, pal->dim, "");
        lv_obj_set_pos(h.count, 212, 120);
        h.state = mk_label_dot(p, uiFontSmall(), pal->dim, "", 180);
        lv_obj_set_pos(h.state, 10, 126);
        mk_progress(p, 10, 146, 186, 2, 0x5A4A38, pal->accent);
        break;
    }
    case WDPS_MAGAZINE:
    {
        mk_rect(p, 0, 0, SCR_W, 18, 0x111113, 0);
        h.topLbl = mk_label_dot(p, uiFontSmall(), 0xF5F1E8, "", 200); /* 顶栏=集名 */
        lv_obj_set_pos(h.topLbl, 8, 1); /* 原笔误写成 subA（彼时 NULL，LV_CHECK 静默吞） */
        h.count = mk_label(p, &lv_font_montserrat_10, 0xF5F1E8, "");
        lv_obj_align(h.count, LV_ALIGN_TOP_RIGHT, -10, 4);
        h.title = mk_label_dot(p, &font_cn_22, pal->fg, "", 240);
        lv_obj_set_pos(h.title, 14, 26);
        h.state = mk_label_dot(p, uiFontSmall(), pal->dim, "", 250);
        lv_obj_set_pos(h.state, 14, 56);
        mk_rect(p, 14, 82, 286, 1, 0x111113, 0);
        h.specN = 7;
        for (int i = 0; i < 7; i++)
            h.spec[i] = mk_rect(p, 268 + i * 6, 30, 4, 46, i < 4 ? 0x111113 : 0x787670, 1);
        mk_progress(p, 14, 118, 292, 2, 0xC8C4BA, 0x111113);
        h.timeCur = mk_label(p, &lv_font_montserrat_10, pal->fg, "0:00");
        lv_obj_set_pos(h.timeCur, 14, 126);
        h.timeDur = mk_label(p, &lv_font_montserrat_10, pal->fg, "--:--");
        lv_obj_align(h.timeDur, LV_ALIGN_TOP_RIGHT, -14, 126);
        h.subB = mk_label_dot(p, uiFontSmall(), pal->dim, "", 220);
        lv_obj_set_pos(h.subB, 14, 146);
        break;
    }
    case WDPS_IPOD:
    {
        /* m7 iPod Classic 复刻（用户定稿 C2）+ 主题化（2026-11-01 用户要求）：
         * 全部颜色取 uiHex*（跟随系统主题，LCD 肤 uiMonoMap 单色化）；电池=系统
         * 统一 UiBattGauge 组件（不自绘轮子）。布局：顶栏 ▶/VOL/电池 + 封面 +
         * 右列三行 + 胶囊进度(-剩余) + 24 柱主题灰阶 FFT+峰值帽（柱底 156 留白 14） */
        uint32_t bgT = uiHexBg(), fgT = uiHexFg(), dimT = uiHexFg2();
        uint32_t brandT = uiHexBrand(), trackT = uiHexBrandDim();
        uint32_t panelT = uiHexPanel(), panelHiT = uiHexPanelHi();
        mk_rect(p, 0, 0, SCR_W, SCR_H, bgT, 0); /* 主题底色（kPal[m7] 已清零，通用底不可用） */
        h.playIcon = mk_label(p, &lv_font_montserrat_14, fgT, LV_SYMBOL_PLAY);
        lv_obj_set_pos(h.playIcon, 10, 3);
        h.topMid = mk_label(p, &lv_font_montserrat_10, dimT, "");
        lv_obj_align(h.topMid, LV_ALIGN_TOP_MID, 0, 5);
        /* 电池：系统统一 UiBattGauge（20x11 迷你规格 @右上；NetRadioPlayUI 同款），
         * 段色走 uiConst* 自动随肤单色化 */
        lv_obj_t *batBox = mk_rect(p, SCR_W - 34, 3, 22, 13, bgT, 0);
        uiBattGaugeInit(&h.batt, batBox, 20, 11);
        lv_obj_center(h.batt.shell);
        /* 封面 76x76 @16,26（panel 渐变+书名） */
        lv_obj_t *cv = mk_rect(p, 16, 26, 76, 76, panelT, 0);
        lv_obj_set_style_bg_grad_color(cv, C(panelHiT), 0);
        lv_obj_set_style_bg_grad_dir(cv, LV_GRAD_DIR_VER, 0);
        lv_obj_set_style_border_width(cv, 1, 0);
        lv_obj_set_style_border_color(cv, C(trackT), 0);
        /* 2026-11-11 用户报「封面固定显示三体/全集1」：书名/集数改数据驱动
         * （书名列=目录名派生；集数=播放队列可播总数），建空白标签由 refresh 填。 */
        h.coverTitle = mk_label_dot(p, &font_cn_22, fgT, "", 68);
        lv_obj_set_pos(h.coverTitle, 20, 50);
        lv_obj_set_style_text_align(h.coverTitle, LV_TEXT_ALIGN_CENTER, 0);
        h.coverSub = mk_label_dot(p, uiFontSmall(), dimT, "", 68);
        lv_obj_set_pos(h.coverSub, 20, 80);
        lv_obj_set_style_text_align(h.coverSub, LV_TEXT_ALIGN_CENTER, 0);
        /* 右列 */
        h.title = mk_label_dot(p, &font_cn_22, fgT, "", 184);
        lv_obj_set_pos(h.title, 124, 28);
        h.subA = mk_label_dot(p, uiFontSmall(), dimT, "", 184);
        lv_obj_set_pos(h.subA, 124, 54);
        h.subB = mk_label_dot(p, uiFontSmall(), dimT, "", 184);
        lv_obj_set_pos(h.subB, 124, 74);
        /* 胶囊进度 @124,94 h6；时间左右 @104（填充=品牌强调色） */
        mk_progress(p, 124, 94, 184, 6, trackT, brandT);
        h.timeCur = mk_label(p, &lv_font_montserrat_10, fgT, "0:00");
        lv_obj_set_pos(h.timeCur, 124, 106);
        h.timeDur = mk_label(p, &lv_font_montserrat_10, fgT, "");
        lv_obj_align(h.timeDur, LV_ALIGN_TOP_RIGHT, -12, 106);
        /* FFT 24 柱 + 峰值帽（底 156，max 32）：主题单色化灰阶（dim→fg 斜坡，
         * 过 uiMonoMap 落当前肤 LCD 单色化） */
        h.specN = 24;
        for (int i = 0; i < 24; i++)
        {
            int g = 70 + 110 * i / 23;
            uint32_t col = uiMonoMap(((uint32_t)g << 16) | ((uint32_t)g << 8) | g);
            h.spec[i] = mk_rect(p, 16 + i * 12, 156 - 8, 6, 8, col, 2);
            h.cap[i] = mk_rect(p, 16 + i * 12, 156 - 8 - 5, 6, 2, uiMonoMap(0x000000), 1);
        }
        break;
    }
    default:
        break;
    }
}

static void refresh_progress(const WdPlayData *d)
{
    if (!h.progFill || !h.progTrack)
        return;
    int fill = 0;
    if (d->durSec > 0)
    {
        fill = (int)((uint64_t)h.progW * d->playSec / d->durSec);
        if (fill > h.progW)
            fill = h.progW;
        if (fill < 1 && d->playSec > 0)
            fill = 1;
    }
    lv_obj_set_width(h.progFill, fill < 1 ? 1 : fill);
    if (h.progKnob)
        lv_obj_set_pos(h.progKnob, h.progX + fill - (h.progH / 2 + 2), h.progY + h.progH / 2 - (h.progH / 2 + 2));
}

static void refresh_spec(uint8_t state); /* 前置声明（wdps_refresh 内调用，定义见后） */

/* 目录名 → 封面书名（2026-11-11）：去掉全部书名号《》与「全集…」后缀，按
 * UTF-8 字节边界截断（绝不劈汉字）。例：「《三体》全集1」→「三体」。
 * 注意不能只剥首尾书名号——「《三体》全集1」的 》 在中间。 */
static void cover_title_from_dir(const char *dir, char *out, size_t cap)
{
    if (!out || cap == 0)
        return;
    const char *s = dir ? dir : "";
    size_t len = strlen(s);
    char tmp[160];
    size_t o = 0;
    for (size_t i = 0; i < len;)
    {
        unsigned char c = (unsigned char)s[i];
        size_t cl = (c >= 0xF0) ? 4 : (c >= 0xE0) ? 3 : (c >= 0xC0) ? 2 : 1;
        if (i + cl > len)
            cl = len - i;
        /* 《=E3 80 8A / 》=E3 80 8B：装饰符号，封面不显示 */
        if (cl == 3 && s[i + 1] && s[i + 2] && (unsigned char)s[i + 1] == 0x80 &&
            ((unsigned char)s[i + 2] == 0x8A || (unsigned char)s[i + 2] == 0x8B))
        {
            i += 3;
            continue;
        }
        if (o + cl >= sizeof(tmp))
            break;
        memcpy(tmp + o, s + i, cl);
        o += cl;
        i += cl;
    }
    /* 在「全集」处截断（E5 85 A8 E9 9B 86）——仅当其后是行尾或数字：
     * 「《三体》全集1」→「三体」；「全集往事」这种书名保持原样。 */
    for (size_t i = 0; i + 6 <= o; ++i)
    {
        if ((unsigned char)tmp[i] == 0xE5 && (unsigned char)tmp[i + 1] == 0x85 &&
            (unsigned char)tmp[i + 2] == 0xA8 && (unsigned char)tmp[i + 3] == 0xE9 &&
            (unsigned char)tmp[i + 4] == 0x9B && (unsigned char)tmp[i + 5] == 0x86)
        {
            size_t j = i + 6;
            while (j < o && tmp[j] == ' ')
                ++j;
            if (j >= o || (tmp[j] >= '0' && tmp[j] <= '9'))
            {
                o = i;
                break;
            }
            /* 不是「全集N/全集」后缀 → 继续找下一个 */
        }
    }
    while (o && tmp[o - 1] == ' ')
        --o;
    if (!o)
    {
        snprintf(out, cap, "%s", "--");
        return;
    }
    size_t keep = o;
    if (keep > cap - 1)
    {
        keep = cap - 1;
        while (keep && ((unsigned char)tmp[keep] & 0xC0) == 0x80)
            --keep;
    }
    memcpy(out, tmp, keep);
    out[keep] = 0;
}

void wdps_refresh(uint8_t skin, const WdPlayData *d)
{
    if (!h.built || !d)
        return;
    (void)skin;
    char buf[48];

    set_txt(h.title, d->title);
    if (h.topLbl)
        set_txt(h.topLbl, d->subA);
    if (h.subA)
        set_txt(h.subA, d->subA);
    if (h.subB && d->subB)
        set_txt(h.subB, d->subB);
    if (h.state)
    {
        if (h.skin == WDPS_MAGAZINE)
            snprintf(buf, sizeof(buf), "%d 集 · %s", d->total, state_txt(d->state));
        else
            snprintf(buf, sizeof(buf), "%s", state_txt(d->state));
        set_txt(h.state, buf);
    }
    if (h.count)
    {
        switch (h.skin)
        {
        case WDPS_MAGAZINE: snprintf(buf, sizeof(buf), "NO.%02d", d->cur + 1); break;
        case WDPS_NEON_SPECTRUM: snprintf(buf, sizeof(buf), LV_SYMBOL_PLAY " %d/%d", d->cur + 1, d->total); break;
        default: snprintf(buf, sizeof(buf), "%d/%d", d->cur + 1, d->total); break;
        }
        set_txt(h.count, buf);
    }
    if (h.count2)
    {
        snprintf(buf, sizeof(buf), "%d", d->cur + 1);
        set_txt(h.count2, buf);
    }

    char t1[16], t2[16];
    fmt_time(t1, sizeof(t1), d->playSec, d->durSec);
    if (h.skin == WDPS_IPOD && d->durSec > 0)
    {
        /* iPod 标志：剩余时间带负号（-m:ss） */
        uint32_t rem = (d->playSec < d->durSec) ? (d->durSec - d->playSec) : 0;
        char rbuf[12];
        fmt_time(rbuf, sizeof(rbuf), rem, d->durSec);
        snprintf(t2, sizeof(t2), "-%s", rbuf);
    }
    else
        fmt_time(t2, sizeof(t2), d->durSec, d->durSec);
    set_txt(h.timeCur, t1);
    set_txt(h.timeDur, (h.skin == WDPS_IPOD) ? t2 : (d->durSec ? t2 : "--:--"));

    /* m7：顶栏 VOL + 副行 B「第 N 集 · WMA 128k」（码率来自 NetRadioStatus） */
    if (h.skin == WDPS_IPOD)
    {
        if (h.topMid)
        {
            snprintf(buf, sizeof(buf), "VOL %u", (unsigned)d->vol);
            set_txt(h.topMid, buf);
        }
        /* 封面书名/集数跟随当前目录与队列（原「三体/全集 1」硬编码） */
        if (h.coverTitle)
        {
            char bt[160];
            cover_title_from_dir(d->subA, bt, sizeof(bt));
            set_txt(h.coverTitle, bt);
        }
        if (h.coverSub)
        {
            if (d->total > 1)
                snprintf(buf, sizeof(buf), "共 %d 集", d->total);
            else if (d->total == 1)
                snprintf(buf, sizeof(buf), "单集");
            else
                snprintf(buf, sizeof(buf), "--");
            set_txt(h.coverSub, buf);
        }
        if (h.subB)
        {
            if (d->codec && d->codec[0] && d->bitrateKbps)
                snprintf(buf, sizeof(buf), "第 %d 集 · %s %uk", d->cur + 1, d->codec,
                         (unsigned)d->bitrateKbps);
            else if (d->codec && d->codec[0])
                snprintf(buf, sizeof(buf), "第 %d 集 · %s", d->cur + 1, d->codec);
            else
                snprintf(buf, sizeof(buf), "第 %d 集", d->cur + 1);
            set_txt(h.subB, buf);
        }
        if (h.playIcon)
            lv_label_set_text(h.playIcon, d->state == WDPST_PAUSED ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    }
    else if (h.subB && d->subB)
        set_txt(h.subB, d->subB); /* 其余皮肤副行 B=VOL/格式（数据层给） */

    /* 中央钮：暂停态→播放三角（互审 E-2 状态指示） */
    if (h.btnIcon)
        lv_label_set_text(h.btnIcon, d->state == WDPST_PAUSED ? LV_SYMBOL_PLAY : LV_SYMBOL_PAUSE);

    /* 频谱/VU（底对齐；max 高取皮肤常量，防自我缩水） */
    refresh_spec(d->state);
    refresh_progress(d);

    /* m7 电池（系统统一组件；内脏签名脏检查零开销） */
    if (h.skin == WDPS_IPOD && h.batt.shell)
        uiBattGaugeUpdate(&h.batt, uiBatteryPct(),
                          uiBatteryCharging() || uiBatteryOnUsb(), uiBatteryValid());
}

/* 频谱/VU 柱刷新（state 供暂停/失败门控）——30ms 快刷 timer 也只调本函数 */
static void refresh_spec(uint8_t state)
{
    if (!h.specN)
        return;
    uint8_t bands[24] = {0};
    netradio_get_spectrum(bands, 24);
    const WdSpecGeo *g = &kSpecGeo[h.skin];
    for (int i = 0; i < h.specN; i++)
    {
        int v = bands[i * 24 / h.specN];
        int hh = 2 + (g->maxH - 2) * v / 255;
        if (state == WDPST_PAUSED || state == WDPST_FAILED)
            hh = g->maxH / 3 + (i % 3); /* 静止态半高（互审 A-1 门控） */
        lv_obj_set_height(h.spec[i], hh);
        lv_obj_set_y(h.spec[i], g->baseY - hh);
        if (h.cap[i]) /* m7 峰值帽：柱顶上方 5px 随动 */
            lv_obj_set_y(h.cap[i], g->baseY - hh - 5);
    }
}

void wdps_refresh_spectrum(uint8_t state)
{
    if (!h.built)
        return;
    refresh_spec(state);
}

void wdps_preview_name(uint8_t skin, const char *name)
{
    (void)skin;
    set_txt(h.title, name);
}

void wdps_destroy(void)
{
    memset(&h, 0, sizeof(h));
    h.built = false;
}

bool wdps_active(uint8_t skin)
{
    return h.built && h.skin == skin;
}

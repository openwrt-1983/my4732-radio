/**
 * @file UiMemOverlay.cpp
 * @brief 内存余量全局浮层实现（lib/UiTheme；用户 2026-10-20 拍板左下角方案）
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "UiMemOverlay.h"
#include "UiTheme.h"
#include "RadioUiHw.h"
#include <stdio.h> /* snprintf */
#ifdef ARDUINO
#include <Arduino.h>
#define MEMOVL_LOG(...) LOG_PRINTF(__VA_ARGS__)
#else
#define MEMOVL_LOG(...) ((void)0)
#endif

LV_FONT_DECLARE(lv_font_montserrat_10);

static lv_obj_t *s_win;
static lv_obj_t *s_lbl;
static lv_timer_t *s_timer;
static uint32_t s_sig = 0; /* 字符串+色联合签名（0=未刷） */

#define MEMOVERLAY_LOW_INT_K 25u /* 内部 RAM 低水位（CastService.cpp:518 先例同源） */

static void mem_overlay_timer_cb(lv_timer_t *t)
{
    (void)t;
    uint32_t ik = uiMemInternalK();
    uint32_t ek = uiMemPsramK();
    char buf[16];
    if (ek >= 1024)
        snprintf(buf, sizeof(buf), "I:%luK E:%lu.%luM", (unsigned long)ik,
                 (unsigned long)(ek / 1024), (unsigned long)((ek % 1024) * 10 / 1024));
    else
        snprintf(buf, sizeof(buf), "I:%luK E:%luK", (unsigned long)ik, (unsigned long)ek);
    uint32_t col = (ik < MEMOVERLAY_LOW_INT_K) ? UI_RED : UI_WARN;
    uint32_t sig = col * 1000003u;
    for (const char *q = buf; *q; q++)
        sig = sig * 31u + (uint8_t)*q;
    if (sig == s_sig)
        return;
    s_sig = sig;
    lv_label_set_text(s_lbl, buf);
    lv_obj_set_style_text_color(s_lbl, lv_color_hex(col), 0);
}

static void mem_overlay_destroy(void)
{
    if (s_timer)
    {
        lv_timer_del(s_timer); /* 先删 timer：防回调在对象销毁后访问野指针 */
        s_timer = NULL;
    }
    if (s_win)
    {
        lv_obj_delete(s_win);
        s_win = NULL;
    }
    s_lbl = NULL;
    s_sig = 0; /* 关→开必须清零：否则签名命中旧值跳过首刷（互审 P1-3 空白黑框） */
}

void uiMemOverlaySetEnabled(bool on)
{
    if (!on)
    {
        if (s_win)
            MEMOVL_LOG("[MEMOVL] off\n");
        mem_overlay_destroy();
        return;
    }
    if (s_win)
        return; /* 幂等 */
    s_sig = 0; /* 新建窗必须首刷（mem_overlay_timer_cb 的脏检查） */
    s_win = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_win, LV_SIZE_CONTENT, 14);
    lv_obj_align(s_win, LV_ALIGN_BOTTOM_LEFT, 4, -4); /* 左下角（用户 2026-10-20 拍板，效果图确认案） */
    lv_obj_set_style_bg_color(s_win, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_win, LV_OPA_50, 0); /* 半透明黑底（效果图选型案） */
    lv_obj_set_style_radius(s_win, 2, 0);
    lv_obj_set_style_border_width(s_win, 0, 0);
    lv_obj_set_style_pad_left(s_win, 4, 0);
    lv_obj_set_style_pad_right(s_win, 4, 0);
    lv_obj_set_style_pad_ver(s_win, 0, 0);
    lv_obj_clear_flag(s_win, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_win, LV_SCROLLBAR_MODE_OFF);

    s_lbl = lv_label_create(s_win);
    lv_obj_set_style_text_font(s_lbl, &lv_font_montserrat_10, 0);
    lv_obj_set_style_text_color(s_lbl, lv_color_hex(UI_WARN), 0);
    lv_label_set_text(s_lbl, "");

    s_timer = lv_timer_create(mem_overlay_timer_cb, 1000, NULL);
    mem_overlay_timer_cb(NULL); /* 首刷（否则首帧空窗 1s） */
    MEMOVL_LOG("[MEMOVL] on I=%luK E=%luK\n", (unsigned long)uiMemInternalK(),
               (unsigned long)uiMemPsramK());
}

void uiMemOverlayInit(void)
{
    uiMemOverlaySetEnabled(true); /* 兼容旧调用点：强制开 */
}

/**
 * @file SubSyncUI.cpp
 * @brief 订阅强制刷新进度弹窗实现（docs/播放中刷新订阅方案.md §4.5）
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "SubSyncUI.h"
#include "SubSync.h"
#include "RadioSub.h"
#include "PodSub.h"
#include "AppUI.h"
#include "UiFont.h"
#include "UiTheme.h"

#include <lvgl.h>
#include <cstdio>
#ifndef SIM_BUILD
#include <Arduino.h>
#define SUBSYNC_LOG(...) LOG_PRINTF(__VA_ARGS__)
#else
#define SUBSYNC_LOG(...) do {} while (0)
#endif

LV_FONT_DECLARE(font_cn_16);
LV_FONT_DECLARE(font_cn_22);

namespace
{
constexpr uint32_t kPollMs = 150;
constexpr uint32_t kResultHoldMs = 2500;
constexpr int kOverlayW = 320;
constexpr int kOverlayH = 170;

lv_obj_t *s_overlay = nullptr;
lv_obj_t *s_title = nullptr;
lv_obj_t *s_stage = nullptr;
lv_obj_t *s_pct = nullptr;
lv_obj_t *s_bar = nullptr;
lv_obj_t *s_hint = nullptr;
lv_timer_t *s_timer = nullptr;

uint8_t s_kind = SUB_KIND_RADIO;
void (*s_onDone)(bool ok) = nullptr;
const AppPage *s_fromPage = nullptr;
bool s_resultShown = false;
uint32_t s_doneAtMs = 0;
uint32_t s_startMs = 0;
bool s_timeoutShown = false;

void destroyUi(void)
{
    if (s_timer)
    {
        lv_timer_del(s_timer);
        s_timer = nullptr;
    }
    if (s_overlay)
    {
        lv_obj_t *o = s_overlay;
        s_overlay = nullptr; /* 先清指针：LV_EVENT_DELETE 回调重入安全 */
        lv_obj_del(o);
    }
    s_title = s_stage = s_pct = s_bar = s_hint = nullptr;
    s_resultShown = false;
    s_timeoutShown = false;
    s_onDone = nullptr;
    s_fromPage = nullptr;
    subSyncSetUIOpen(false);
}

void overlayDeleteCb(lv_event_t *e)
{
    (void)e;
    /* 外部删除（页面整体销毁/图层清理）：只复位指针与窗口标志 */
    if (s_timer)
    {
        lv_timer_del(s_timer);
        s_timer = nullptr;
    }
    s_overlay = nullptr;
    s_title = s_stage = s_pct = s_bar = s_hint = nullptr;
    s_resultShown = false;
    s_timeoutShown = false;
    s_onDone = nullptr;
    s_fromPage = nullptr;
    subSyncSetUIOpen(false);
}

const char *stageText(char *buf, size_t cap)
{
    if (s_kind == SUB_KIND_RADIO)
    {
        RadioSubProgress p;
        radioSubProgressGet(&p);
        switch (p.stage)
        {
        case SUB_STAGE_CONNECT:
            snprintf(buf, cap, "%s", "连接服务器");
            break;
        case SUB_STAGE_DOWNLOAD:
            if (p.total > 0)
                snprintf(buf, cap, "下载中 %d/%d KB", (int)(p.got / 1024), (int)(p.total / 1024));
            else
                snprintf(buf, cap, "下载中 %d KB", (int)(p.got / 1024));
            break;
        case SUB_STAGE_PARSE:
            snprintf(buf, cap, "%s", "解析目录");
            break;
        case SUB_STAGE_APPLY:
            snprintf(buf, cap, "%s", "应用目录");
            break;
        default:
            snprintf(buf, cap, "%s", "刷新中");
            break;
        }
        return buf;
    }
    PodSubProgress p;
    podsub_progress_get(&p);
    switch (p.stage)
    {
    case SUB_STAGE_CONNECT:
        snprintf(buf, cap, "%s", "连接服务器");
        break;
    case SUB_STAGE_DOWNLOAD:
        /* 2.26.40：feed 循环阶段（stage 复用 DOWNLOAD、total=feed 数、got=已完成）
         * 显示「刷新 n/N」——原「下载目录 n/N」对逐 feed 拉取语义不准（用户要求
         * 按订阅条数展示进度） */
        if (p.total > 0)
            snprintf(buf, cap, "刷新订阅 %d/%d", (int)p.got, (int)p.total);
        else
            snprintf(buf, cap, "%s", "下载目录");
        break;
    case SUB_STAGE_PARSE:
        snprintf(buf, cap, "%s", "解析目录");
        break;
    case SUB_STAGE_APPLY:
        snprintf(buf, cap, "%s", "应用目录");
        break;
    default:
        snprintf(buf, cap, "%s", "刷新中");
        break;
    }
    return buf;
}

int progressPct(void)
{
    if (s_kind == SUB_KIND_RADIO)
    {
        RadioSubProgress p;
        radioSubProgressGet(&p);
        return subSyncStagePct(SUB_KIND_RADIO, p.stage, p.got, p.total);
    }
    PodSubProgress p;
    podsub_progress_get(&p);
    return subSyncStagePct(SUB_KIND_POD, p.stage, p.got, p.total);
}

void pollCb(lv_timer_t *t)
{
    (void)t;
    if (!s_overlay)
        return;
    if (s_timeoutShown)
    {
        if (lv_tick_get() - s_doneAtMs >= kResultHoldMs)
            destroyUi();
        return;
    }
    SubSyncState st;
    subSyncStateGet(&st);

    /* UI 侧看门狗（240s）：协调器异常/挂靠同步迟迟不结算时，输入门不能永久锁死 */
    if ((st.phase == SUB_PHASE_PREPARE || st.phase == SUB_PHASE_RUN) &&
        lv_tick_get() - s_startMs >= 240000)
    {
        s_timeoutShown = true;
        s_doneAtMs = lv_tick_get();
        subSyncForceCancel();
        lv_label_set_text(s_stage, "刷新超时");
        lv_obj_set_style_text_color(s_stage, lv_color_hex(UI_RED), 0);
        lv_label_set_text(s_hint, "刷新失败");
        lv_label_set_text(s_pct, "--");
        lv_bar_set_value(s_bar, 0, LV_ANIM_OFF);
        return;
    }

    if (st.phase == SUB_PHASE_PREPARE)
    {
        lv_label_set_text(s_stage, "准备刷新");
        lv_label_set_text(s_pct, "0%");
        lv_bar_set_value(s_bar, 0, LV_ANIM_OFF);
        return;
    }
    if (st.phase == SUB_PHASE_RUN)
    {
        char buf[48];
        lv_label_set_text(s_stage, stageText(buf, sizeof(buf)));
        int pct = progressPct();
        lv_bar_set_value(s_bar, pct, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_pct, "%d%%", pct);
        return;
    }
    if (st.phase == SUB_PHASE_DONE || st.phase == SUB_PHASE_FAIL)
    {
        if (!s_resultShown)
        {
            s_resultShown = true;
            s_doneAtMs = lv_tick_get();
            bool ok = (st.phase == SUB_PHASE_DONE);
            lv_label_set_text(s_stage, st.msg[0] ? st.msg : subSyncResultText(st.result));
            lv_obj_set_style_text_color(s_stage, lv_color_hex(ok ? uiHexFg() : UI_RED), 0);
            lv_label_set_text(s_hint, ok ? "刷新完成" : "刷新失败");
            lv_label_set_text(s_pct, ok ? "100%" : "--");
            lv_bar_set_value(s_bar, ok ? 100 : 0, LV_ANIM_OFF);
            if (s_onDone && app_ui_current_page() == s_fromPage)
                s_onDone(ok); /* 结果反馈回调：只刷数据/当前页，不碰已删页面对象 */
            s_onDone = nullptr;
        }
        if (lv_tick_get() - s_doneAtMs >= kResultHoldMs)
            destroyUi();
        return;
    }
    /* IDLE（外部取消/异常）：直接收场 */
    destroyUi();
}

void buildUi(void)
{
    s_overlay = lv_obj_create(lv_layer_top());
    lv_obj_set_size(s_overlay, kOverlayW, kOverlayH);
    lv_obj_set_pos(s_overlay, 0, 0);
    lv_obj_remove_flag(s_overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_overlay, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_bg_opa(s_overlay, LV_OPA_TRANSP, 0); /* 项目惯例：layer 透明（NetSrcPicker 同款；输入门在 AppUI 中央） */
    lv_obj_clear_flag(s_overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_border_width(s_overlay, 0, 0);
    lv_obj_set_style_radius(s_overlay, 0, 0);
    lv_obj_set_style_pad_all(s_overlay, 0, 0);
    lv_obj_add_event_cb(s_overlay, overlayDeleteCb, LV_EVENT_DELETE, nullptr);

    lv_obj_t *card = lv_obj_create(s_overlay);
    lv_obj_set_size(card, 264, 112);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, 0);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(card, lv_color_hex(uiHexPanel()), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(uiHexBrand()), 0);
    lv_obj_set_style_radius(card, 8, 0);
    lv_obj_set_style_pad_all(card, 0, 0);

    s_title = lv_label_create(card);
    lv_obj_set_style_text_font(s_title, uiFontBody(), 0);
    lv_obj_set_style_text_color(s_title, lv_color_hex(uiHexBrand()), 0);
    lv_label_set_text(s_title, s_kind == SUB_KIND_RADIO ? "刷新电台订阅" : "刷新播客订阅");
    lv_obj_set_pos(s_title, 10, 6);

    s_stage = lv_label_create(card);
    lv_obj_set_style_text_font(s_stage, uiFontSmall(), 0);
    lv_obj_set_style_text_color(s_stage, lv_color_hex(uiHexFg()), 0);
    lv_label_set_long_mode(s_stage, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_width(s_stage, 180);
    lv_label_set_text(s_stage, "准备刷新");
    lv_obj_set_pos(s_stage, 12, 34);

    s_pct = lv_label_create(card);
    lv_obj_set_style_text_font(s_pct, uiFontSmall(), 0);
    lv_obj_set_style_text_color(s_pct, lv_color_hex(uiHexFg2()), 0);
    lv_label_set_text(s_pct, "0%");
    lv_obj_align(s_pct, LV_ALIGN_TOP_RIGHT, -12, 34);

    s_bar = lv_bar_create(card);
    lv_obj_set_size(s_bar, 240, 10);
    lv_obj_set_pos(s_bar, 12, 58);
    lv_bar_set_range(s_bar, 0, 100);
    lv_bar_set_value(s_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(uiHexPanelHi()), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(uiHexBrand()), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_bar, 4, LV_PART_MAIN);
    lv_obj_set_style_radius(s_bar, 4, LV_PART_INDICATOR);

    s_hint = lv_label_create(card);
    lv_obj_set_style_text_font(s_hint, uiFontSmall(), 0);
    lv_obj_set_style_text_color(s_hint, lv_color_hex(uiHexDim()), 0);
    lv_label_set_text(s_hint, "刷新期间暂停播放，完成后恢复");
    lv_obj_set_pos(s_hint, 12, 80);
}

} // namespace

bool subSyncUI_start(uint8_t kind, void (*onDone)(bool ok))
{
    if (s_overlay)
        return false; /* 已有弹窗（输入门已拦，理论不可达） */
    SubSyncState st;
    subSyncStateGet(&st);
    if (st.phase == SUB_PHASE_PREPARE || st.phase == SUB_PHASE_RUN)
        return false;

    s_kind = (kind == SUB_KIND_POD) ? SUB_KIND_POD : SUB_KIND_RADIO;
    s_fromPage = app_ui_current_page();
    s_onDone = onDone;
    s_resultShown = false;
    s_timeoutShown = false;
    s_startMs = lv_tick_get();

    uint8_t rc = subSyncForceRequest(s_kind); /* 立即预检/受理（失败时 state=FAIL+msg） */
    buildUi();
    subSyncSetUIOpen(true);
    s_timer = lv_timer_create(pollCb, kPollMs, nullptr);
    pollCb(nullptr); /* 首帧即刷新（避免 150ms 空窗） */
    SUBSYNC_LOG("[subsync-ui] start kind=%u rc=%u\n", (unsigned)s_kind, (unsigned)rc);
    return rc == SUB_OK;
}

bool subSyncUI_isOpen(void) { return s_overlay != nullptr; }

/**
 * @file CastUI.cpp
 * @brief 音频推送统一播放页实现（音频推送终极形态方案.md §4.3/§5/§13；AirPlayUI/DlnaUI 合并）
 *
 * 版式骨架=DLNA 页 152~154 定稿资产平移（黑胶盘+高光弧+方案 D 文字列），按
 * cast_arb_owner() 分流协议内容。
 * 二轮修订（§13，2026-10-20 用户八项反馈）：顶栏=双协议胶囊（灰=关/绿=开）取代
 * 「音频推送」标题；待连接态右列居中（引导文案+设备信号名 cn_24 大字落视觉中心，
 * §13.3）；未连接态单击不再控制协议（2026-10-20 需求①：仅轻提示「未连接播放源」，
 * 协议开关唯一入口=设备参数）；拒推轻提示「资源不足，无法播放」（需求②）；
 * 双协议启不来时引导/信号名让位「资源不足，无法启用」（需求③）；副标题走马灯不折行（§13.5）；光盘动画真播
 * 判据 AirPlay=STREAMING&&timingPlaying（暂停停转，§13.6）；诊断判空+取证锚
 * （§13.7）；AirPlay 设备名带 MAC 后缀统一口径 cast_ap_device_name（§13.4）。
 * 设备参数组两行独立开关是唯一真源。「进页即 setEnabled(true)」自愈行为已废弃。
 */
#include "LogGate.h" /* 2.26.13 global log gate */
#include "CastUI.h"
#include "UiFont.h"  /* 16px 标准档/恒小号访问器（2026-11-03 字号方案） */
#include "HwKeys.h"   /* 按键上下文（CTX_*，docs/物理按键与全场景绑定方案.md） */
#include "CastService.h"
#include "AirPlay.h"
#include "Dlna.h"
#include "UiTheme.h"
#include <lvgl.h>
#include <stdio.h>
#include <string.h>
#include "NetRadio.h" /* NetRadioStatus/playSeconds + netradio_cmd_volume/pause_set（桩在 radio_stub） */
#ifndef SIM_BUILD
#include <WiFi.h>
#include <esp_timer.h> /* recvStage 灯塔 ageUs（诊断带 STALL） */
#endif

LV_FONT_DECLARE(font_cn_16);
LV_FONT_DECLARE(font_cn_22);

/* ===== 配色（跟随主题色源；带/进度用固定暗色——DlnaUI 定稿口径原样平移） ===== */
#define CP_FG    uiHexFg()
#define CP_DIM   uiHexDim()
#define CP_BRAND uiHexBrand()
#define CP_PANEL uiHexPanelHi()
/* 私有色板（2026-10-26 LCD 单色肤统调）：状态色走恒定层访问器、结构件走 uiMonoMap——
 * 经典肤原值不变，LCD 肤落同族墨/亮阶（docs/老式液晶主题方案.md） */
#define CP_GREEN uiConstOk()
#define CP_RED   uiConstRed()
#define CP_BAND  uiMonoMap(0x0B0D13)
#define CP_TRACK uiMonoMap(0x2C3442)

static lv_obj_t *s_scr = NULL;
static lv_obj_t *s_statusLbl = NULL;  /* 右上状态（正在播放/待连接/…） */
static lv_obj_t *s_pillProto = NULL;  /* 顶栏协议胶囊（§7.24：只显示当前启用协议；关=隐藏） */
static uint8_t s_pillSig = 0xFF;      /* 胶囊签名（0=关 1=AP 2=DL；0xFF=未刷/页重建） */
/* §7.25 AirPlay 进度插值：iPhone 元数据 1~2s 一次，500ms UI 拍在事件间平滑推进 */
static uint32_t s_apPosBase = 0, s_apPosTick = 0;
static int32_t s_apPosRaw = -1;
static bool s_apWasPlaying = false;
static uint8_t s_posProto = 0xFF;
static lv_obj_t *s_titleLbl = NULL;   /* 曲名（循环滚） */
static lv_obj_t *s_subLbl = NULL;     /* 艺术家 · 专辑 / 引导副行 */
static lv_obj_t *s_devLbl = NULL;     /* 设备信号名（非会话态显示） */
static lv_obj_t *s_progTrack = NULL;
static lv_obj_t *s_progFill = NULL;
static lv_obj_t *s_timeCur = NULL;
static lv_obj_t *s_timeTot = NULL;
static lv_timer_t *s_stTimer = NULL;
static const AppPage *s_returnPage = NULL; /* 接入前页（长按返回；create 时旧页指针） */

static lv_obj_t *s_emptyLbl = NULL;   /* 全关提示（两行；仅 CIV_NONE 显示） */
/* idle 视图沿记忆（0xFF=非 idle：会话态/首帧前）。文件作用域+create 复位——函数内
 * static 跨页实例不重置→重入时视图未变=castIdleApply 整段跳过=右列全空（互审代码
 * 轮 P0-1：旧版设备名在 create 即写只丢行组，居中版连引导/提示全在 apply 里写） */
static uint8_t s_lastIdleRaw = 0xFF;
/* （2026-10-20 需求①退役：全关防呆/单击总开关已废——未连接态单击仅轻提示，
 * 协议开关唯一入口=设备参数页；页内短按语义只剩会话态暂停/续播） */

#define CP_VIN_DIA  96
#define CP_VIN_X    16
#define CP_VIN_Y    45
#define CP_TX       134
#define CP_TW       166
#define CP_DISC_BG  uiMonoMap(0x222832)
#define CP_DISC_LN  uiMonoMap(0x303848)
#define CP_GROOVE   uiMonoMap(0x212631)
#define CP_HOLE     uiMonoMap(0x0E1118)

static const char *castDeviceName(void); /* 前置（定义在后；idle 视图先于它） */
/* 待连接视图（§7.24 三声源：最多一种协议启用，BOTH 仅作防御分支保留） */
enum CastIdleView : uint8_t { CIV_BOTH = 0, CIV_AP_ONLY, CIV_DL_ONLY, CIV_NONE };
static CastIdleView castIdleViewOf(void)
{
    CastPushProto p = cast_push_proto_get();
    if (p == CAST_PUSH_AIRPLAY) return CIV_AP_ONLY;
    if (p == CAST_PUSH_DLNA) return CIV_DL_ONLY;
    return CIV_NONE;
}

/* §13.3 右列居中几何（右列 x=134..300 宽 166，唱片区 y=45..141 高 96，中心 93；
 * cn_24 实测行高 25、cn_14 行高 17——设备名行中心 92.5 落视觉中心） */
#define IDLE_GUIDE_Y (CP_VIN_Y + 9)   /* 引导行（y=54，名称上方 26px） */
#define IDLE_DEV_Y   (CP_VIN_Y + 35)  /* 设备名行（y=80，中心 92.5） */
#define IDLE_EMPTY_Y (CP_VIN_Y + 31)  /* 全关两行提示（y=76，块中心 93） */

/* idle 元素整组隐藏（进会话态时调用；幂等） */
static void castIdleHideAll(void)
{
    if (s_emptyLbl) lv_obj_add_flag(s_emptyLbl, LV_OBJ_FLAG_HIDDEN);
}

/* 四态一次设齐：引导+设备名（居中版式）/全关提示（§13.3；v1.2 行组已删——
 * 协议开关态由顶栏胶囊表达 §13.1）。
 * blocked（2026-10-20 需求③）：协议已启用但水位门拒=起不来——引导文案与设备
 * 信号名让位「资源不足，无法启用」（单行 dim；不显示手机 App 推送/信号名） */
static void castIdleApply(CastIdleView v, bool blocked)
{
    if (s_emptyLbl)
    {
        if (v == CIV_NONE)
            lv_obj_remove_flag(s_emptyLbl, LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_add_flag(s_emptyLbl, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_subLbl)
    {
        if (v == CIV_NONE)
            lv_obj_add_flag(s_subLbl, LV_OBJ_FLAG_HIDDEN);
        else
        {
            if (blocked)
                lv_label_set_text(s_subLbl, "资源不足，无法启用");
            else
            {
                /* 引导文案中性/按协议（互审 P2）：双开不再偏向 iPhone。
                 * AP-only=开窗入口提示（§8 入口 B，2026-11-07 用户报「协议是
                 * AirPlay 手机推不上」——旧文案「等待 iPhone 投送」在窗口关闭态
                 * 是误导：推送实际不可用；现语义=短按任意处开窗） */
                if (v == CIV_AP_ONLY)
                    lv_label_set_text(s_subLbl, "等待 iPhone 投送"); /* 常驻侦听：手机随时可推（章程模型 M） */
                else if (v == CIV_DL_ONLY)
                    lv_label_set_text(s_subLbl, "手机 App 推送");
                else
                    lv_label_set_text(s_subLbl, "等待手机推送");
            }
            lv_obj_align(s_subLbl, LV_ALIGN_TOP_LEFT, CP_TX, IDLE_GUIDE_Y);
            lv_obj_remove_flag(s_subLbl, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (s_devLbl)
    {
        if (v == CIV_NONE || blocked) /* 需求③：起不来不显示信号名 */
            lv_obj_add_flag(s_devLbl, LV_OBJ_FLAG_HIDDEN);
        else
        {
            /* 设备名按可见协议取（互审 P2）：AP-only=AirPlay 名（§13.4 统一口径），
             * 其余=DLNA 信号名（双开默认两协议同名） */
            lv_label_set_text(s_devLbl,
                              (v == CIV_AP_ONLY) ? cast_ap_device_name() : castDeviceName());
            lv_obj_align(s_devLbl, LV_ALIGN_TOP_LEFT, CP_TX, IDLE_DEV_Y);
            lv_obj_remove_flag(s_devLbl, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

/* 黑胶唱片（DlnaUI 2.23.148 方案 B1+154 高光弧，全族平移） */
static lv_obj_t *s_vDisc = NULL;
static lv_obj_t *s_vG1 = NULL;
static lv_obj_t *s_vG2 = NULL;
static lv_obj_t *s_vG3 = NULL;
static lv_obj_t *s_vLabel = NULL;
static lv_obj_t *s_vHole = NULL;
static lv_obj_t *s_vHi = NULL;

/* ===== 方案 B1 几何（DlnaUI 定稿原样） ===== */

static void vinyl_apply(bool dim)
{
    /* 跟肤双色版（2.23.153 用户抓包 iPod 银定稿，原样平移） */
    uint32_t bgHex = uiHexBg();
    bool light = (((bgHex >> 16) & 0xFF) * 299 + ((bgHex >> 8) & 0xFF) * 587 +
                  (bgHex & 0xFF) * 114) > 128000;
    lv_color_t discBg, discLn, groove, label, hole;
    if (light)
    {
        discBg = lv_color_hex(uiMonoMap(dim ? 0xD6DAE2 : 0xE4E7ED));
        discLn = lv_color_hex(uiMonoMap(dim ? 0xBAC1CD : 0xC4CAD6));
        groove = lv_color_hex(uiMonoMap(dim ? 0xC7CCD7 : 0xD3D8E1));
        label  = lv_color_hex(dim ? uiHexDim() : uiHexBrand());
        hole   = lv_color_hex(uiMonoMap(dim ? 0xB4BAC4 : 0xAEB4BF));
    }
    else
    {
        discBg = lv_color_hex(uiMonoMap(dim ? 0x1A1E28 : CP_DISC_BG));
        discLn = lv_color_hex(uiMonoMap(dim ? 0x262C38 : CP_DISC_LN));
        groove = lv_color_hex(uiMonoMap(dim ? 0x21262F : CP_GROOVE));
        label  = lv_color_hex(dim ? 0x766C44 : CP_BRAND);
        hole   = lv_color_hex(CP_HOLE);
    }
    lv_color_t grooveBg = light ? discBg : lv_color_hex(0x000000);
    struct { lv_obj_t *o; lv_color_t bg; lv_color_t ln; } spec[] = {
        {s_vDisc,  discBg,  discLn},
        {s_vG1,    grooveBg, groove},
        {s_vG2,    grooveBg, groove},
        {s_vG3,    grooveBg, groove},
        {s_vLabel, label,   label},
        {s_vHole,  hole,    hole},
    };
    for (auto &sp : spec)
    {
        if (!sp.o)
            continue;
        lv_obj_set_style_bg_color(sp.o, sp.bg, 0);
        lv_obj_set_style_bg_opa(sp.o, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(sp.o, sp.ln, 0);
    }
    if (s_vHi)
    {
        uint8_t hiOpa = light ? (dim ? LV_OPA_30 : LV_OPA_80)
                              : (dim ? LV_OPA_20 : LV_OPA_40);
        lv_obj_set_style_arc_opa(s_vHi, hiOpa, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(s_vHi, lv_color_hex(0xFFFFFF), LV_PART_INDICATOR);
    }
}

static void vinyl_build(lv_obj_t *scr)
{
    struct { lv_obj_t **o; lv_coord_t d; lv_coord_t off; } parts[] = {
        {&s_vDisc,  CP_VIN_DIA, 0},
        {&s_vG1,    58, (CP_VIN_DIA - 58) / 2},
        {&s_vG2,    69, (CP_VIN_DIA - 69) / 2},
        {&s_vG3,    81, (CP_VIN_DIA - 81) / 2},
        {&s_vLabel, 31, (CP_VIN_DIA - 31) / 2},
        {&s_vHole,   6, (CP_VIN_DIA -  6) / 2},
    };
    for (auto &pa : parts)
    {
        *pa.o = lv_obj_create(scr);
        lv_obj_remove_style_all(*pa.o);
        lv_obj_set_size(*pa.o, pa.d, pa.d);
        lv_obj_set_style_radius(*pa.o, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(*pa.o, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(*pa.o, pa.o == &s_vDisc ? 2 : (pa.o == &s_vLabel ? 0 : 1), 0);
        lv_obj_clear_flag(*pa.o, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_align(*pa.o, LV_ALIGN_TOP_LEFT, CP_VIN_X + pa.off, CP_VIN_Y + pa.off);
    }
    s_vHi = lv_arc_create(scr);
    lv_obj_remove_style_all(s_vHi);
    lv_obj_set_size(s_vHi, 90, 90);
    lv_obj_align(s_vHi, LV_ALIGN_TOP_LEFT, CP_VIN_X + 3, CP_VIN_Y + 3);
    lv_arc_set_rotation(s_vHi, 0);
    lv_arc_set_bg_angles(s_vHi, 0, 360);
    lv_arc_set_angles(s_vHi, 205, 295); /* 左上→顶部一段（2.23.154） */
    lv_obj_remove_style(s_vHi, NULL, LV_PART_KNOB);
    lv_obj_set_style_arc_width(s_vHi, 0, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_vHi, 3, LV_PART_INDICATOR);
    lv_obj_clear_flag(s_vHi, LV_OBJ_FLAG_CLICKABLE);
    vinyl_apply(true);
}

/* ===== 设备信号名（DlnaUI dlnaDeviceName 平移：真机经 CastSvc 提供同一份） ===== */
static const char *castDeviceName(void) { return cast_dlna_device_name(); }

/* ===== 高光弧旋转（播放中模拟唱片转动，用户 2026-10-19 提出） =====
 * 33⅓ RPM=1.8s/圈（真实黑胶转速观感）；lv_anim 每帧插值（30fps 平滑，非 500ms
 * tick 跳变）。角度走 LVGL arc 口径（顺时针增）=唱片正视顺时针转。暂停/待连接/
 * 页删=停动画并回 205..295 静态位（2.23.154 定稿形态）。 */
#define VINYL_SPIN_PERIOD_MS 1800
#define VINYL_REST_START 205
#define VINYL_REST_END   295

static void vinyl_spin_exec_cb(void *var, int32_t v)
{
    lv_arc_set_angles((lv_obj_t *)var, v, v + (VINYL_REST_END - VINYL_REST_START));
}

static void vinylSpin(bool on)
{
    static bool s_spinning = false;
    if (on && !s_spinning && s_vHi)
    {
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_vHi);
        lv_anim_set_exec_cb(&a, vinyl_spin_exec_cb);
        lv_anim_set_values(&a, 0, 360);
        lv_anim_set_time(&a, VINYL_SPIN_PERIOD_MS);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_start(&a);
        s_spinning = true;
    }
    else if (!on && s_spinning)
    {
        lv_anim_del(s_vHi, vinyl_spin_exec_cb);
        if (s_vHi)
            lv_arc_set_angles(s_vHi, VINYL_REST_START, VINYL_REST_END);
        s_spinning = false;
    }
}

static void fmt_mmss(long sec, char *out, size_t cap)
{
    if (sec < 0)
        sec = 0;
    snprintf(out, cap, "%ld:%02ld:%02ld", sec / 3600, (sec % 3600) / 60, sec % 60);
}

static void progress_set(int permille)
{
    if (!s_progFill || !s_progTrack)
        return;
    if (permille < 0)
    {
        lv_obj_set_width(s_progFill, 0);
        return;
    }
    if (permille > 1000)
        permille = 1000;
    lv_coord_t full = lv_obj_get_width(s_progTrack) - 4;
    lv_obj_set_width(s_progFill, (lv_coord_t)(full * permille / 1000));
}

static void status_set(const char *txt, uint32_t color)
{
    if (!s_statusLbl)
        return;
    lv_label_set_text(s_statusLbl, txt);
    lv_obj_set_style_text_color(s_statusLbl, lv_color_hex(color), 0);
}

/* ===== toast（两旧 UI 同款简版） ===== */
static lv_obj_t *s_toast = NULL;
static lv_timer_t *s_toastTimer = NULL;
static void cast_toast_cb(lv_timer_t *t)
{
    (void)t;
    if (s_toast)
        lv_obj_add_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    s_toastTimer = NULL;
}
static void castToast(const char *msg)
{
    if (!s_scr)
        return;
    if (!s_toast)
    {
        s_toast = lv_obj_create(s_scr);
        lv_obj_set_size(s_toast, 200, 40);
        lv_obj_set_style_bg_color(s_toast, lv_color_hex(uiHexPanelHi()), 0);
        lv_obj_set_style_radius(s_toast, UI_RADIUS_PANEL, 0);
        lv_obj_set_style_border_width(s_toast, 0, 0);
        lv_obj_set_style_pad_all(s_toast, 0, 0);
        lv_obj_t *l = lv_label_create(s_toast);
        lv_obj_set_style_text_font(l, uiFontBody(), 0); /* 200×40 容两行 16px（方案 §3.4 定案） */
        lv_obj_set_style_text_color(l, lv_color_hex(uiHexFg()), 0);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(l);
        lv_obj_center(s_toast);
    }
    lv_obj_t *l = lv_obj_get_child(s_toast, 0);
    lv_label_set_text(l, msg);
    lv_obj_remove_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    if (s_toastTimer)
        lv_timer_del(s_toastTimer);
    s_toastTimer = lv_timer_create(cast_toast_cb, 2000, NULL);
    lv_timer_set_repeat_count(s_toastTimer, 1);
}

/* ===== 协议会话态判定 ===== */
enum CastProto : uint8_t { CP_PROTO_NONE = 0, CP_PROTO_AP = 1, CP_PROTO_DL = 2 };
static CastProto castActiveProto(void)
{
    CastOwner o = cast_arb_owner();
    if (o == CAST_OWNER_AIRPLAY)
        return CP_PROTO_AP;
    if (o == CAST_OWNER_DLNA)
        return CP_PROTO_DL;
    return CP_PROTO_NONE;
}

/* ===== 诊断覆盖层（双击进出；§5.3 全字段聚合） ===== */
static lv_obj_t *s_diagPanel = NULL;
/* §13.7：%s 实参判空包装（NULL/空→"-"，LVGL 内置 vsnprintf 对 NULL %s 无防御） */
static const char *diagStr(const char *s) { return (s && s[0]) ? s : "-"; }
static void castDiagToggle(void)
{
    if (s_diagPanel)
    {
        LOG_CPRINTF("[cast] diag close\n"); /* §13.7 取证锚 */
        lv_obj_del(s_diagPanel);
        s_diagPanel = NULL;
        return;
    }
    if (!s_scr)
        return;
    LOG_CPRINTF("[cast] diag open\n"); /* §13.7 取证锚（真机复现死机时定位段） */
    s_diagPanel = lv_obj_create(s_scr);
    lv_obj_set_size(s_diagPanel, 300, 150);
    lv_obj_center(s_diagPanel);
    lv_obj_set_style_bg_color(s_diagPanel, lv_color_hex(uiHexPanelHi()), 0);
    lv_obj_set_style_radius(s_diagPanel, UI_RADIUS_PANEL, 0);
    lv_obj_set_style_border_width(s_diagPanel, 1, 0);
    lv_obj_set_style_border_color(s_diagPanel, lv_color_hex(uiHexBrandDim()), 0);
    lv_obj_set_style_pad_all(s_diagPanel, 6, 0);
    lv_obj_clear_flag(s_diagPanel, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *txt = lv_label_create(s_diagPanel);
    lv_obj_set_style_text_font(txt, uiFontSmall(), 0); /* 诊断浮层留 14：284 宽 WRAP 多行，16px 会溢出高度 */
    lv_obj_set_style_text_color(txt, lv_color_hex(uiHexFg()), 0);
    lv_label_set_long_mode(txt, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(txt, 284);

    char apSt[16], dlSt[16];
    AirPlayState ast = AirPlay::state();
    if (ast == AirPlayState::STREAMING) snprintf(apSt, sizeof(apSt), "投流中");
    else if (ast == AirPlayState::ADVERTISING) snprintf(apSt, sizeof(apSt), "广播中");
    else snprintf(apSt, sizeof(apSt), cast_airplay_enabled() ? "未启动" : "已关闭");
    if (Dlna::started())
    {
        Dlna::State dst = Dlna::state();
        if (dst == Dlna::State::PLAYING) snprintf(dlSt, sizeof(dlSt), "播放中");
        else if (dst == Dlna::State::PAUSED) snprintf(dlSt, sizeof(dlSt), "已暂停");
        else if (dst == Dlna::State::CONNECTING) snprintf(dlSt, sizeof(dlSt), "连接中");
        else snprintf(dlSt, sizeof(dlSt), "广播中");
    }
    else
        snprintf(dlSt, sizeof(dlSt), cast_dlna_enabled() ? "未启动" : "已关闭");

    uint32_t r = 0, dc = 0, d = 0, u = 0;
    AirPlay::streamStats(&r, &dc, &d, &u);
    int apErr = AirPlay::lastStartErr();
    lv_label_set_text_fmt(txt,
        "AirPlay  %s  err=%d %s\n"
        "  收%u 解%u 丢%u 断%u\n"
        "DLNA  %s  err=%s %s\n"
        "  栈水位 %uB  canary %s\n"
        "内部堆 %uK  最大块 %uK  PSRAM %uK\n"
        "准入拒绝 A:%u D:%u  交接超时 %u",
        apSt, apErr, diagStr(AirPlay::lastStartStage()),
        (unsigned)r, (unsigned)dc, (unsigned)d, (unsigned)u,
        dlSt, diagStr(Dlna::lastStartErr()), diagStr(Dlna::lastStartStage()),
        (unsigned)Dlna::stackHwmBytes(),
        Dlna::canaryBroken() ? "破" : "好",
#ifndef SIM_BUILD
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
        (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
#else
        0u, 0u, 0u,
#endif
        (unsigned)cast_reject_airplay(), (unsigned)cast_reject_dlna(),
        (unsigned)cast_arb_timeouts());
}

/* ===== 500ms 刷新（CastSvc 常驻 tick 也驱动本函数？否——页存活时由本 timer 刷；
 * CastSvc tick 只管服务逻辑。单 timer 双职责方案改为页内 timer 自刷（现状惯例），
 * 页不在=timer 随屏删（delete cb），服务逻辑在 CastSvc tick 独立跑） ===== */

/* §7.24 单协议胶囊：只显示当前启用的那一种协议（关闭=整枚隐藏）。
 * 值列/文案随 cast_push_proto_get() 派生；切换协议时下一拍自动换名。
 * 生命周期：改变只碰 label 文本与隐藏位，不重建对象（500ms 刷新低开销）。 */
static void castPillApply(void)
{
    if (!s_pillProto)
        return;
    CastPushProto pp = cast_push_proto_get();
    uint8_t sig = (pp == CAST_PUSH_OFF) ? 0 : (pp == CAST_PUSH_AIRPLAY ? 1 : 2);
    if (sig == s_pillSig)
        return; /* 协议未变：不碰对象（500ms 刷新零写） */
    s_pillSig = sig;
    if (pp == CAST_PUSH_OFF)
    {
        lv_obj_add_flag(s_pillProto, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(s_pillProto, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t *l = lv_obj_get_child(s_pillProto, 0);
    if (!l)
        return;
    lv_label_set_text(l, (pp == CAST_PUSH_AIRPLAY) ? "AirPlay" : "DLNA");
    /* 协议胶囊（2026-10-26 统调）：绿块=状态绿（LCD 肤落墨阶），块上字=bg 反白（规则 1a） */
    lv_obj_set_style_bg_color(s_pillProto, lv_color_hex(uiConstOk()), 0);
    lv_obj_set_style_bg_opa(s_pillProto, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(uiSkinIsLcdLight() ? uiHexBg() : uiMonoMap(0xFFFFFF)), 0);
}

static void cast_status_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (!s_scr)
        return;

    CastProto proto = castActiveProto();

    /* 需求②：拒推沿→页面轻提示（读后清；仅页存活时到达=tick 随页） */
    if (cast_push_reject_consume())
        castToast("资源不足，无法播放");

    castPillApply(); /* §13.1 顶栏胶囊（灰/绿与 NVS 开关同源） */

    /* 黑胶盘 dim=无会话；高光弧旋转=真播放中（§13.6：AirPlay 加 timing 真播位——
     * 暂停期 state 不迁移仍 STREAMING，盘不得转；DLNA PLAYING/PAUSED 迁移本就正确） */
    vinyl_apply(proto == CP_PROTO_NONE);
    bool spinning = false;
    if (proto == CP_PROTO_AP)
        spinning = (AirPlay::state() == AirPlayState::STREAMING) && AirPlay::timingPlaying();
    else if (proto == CP_PROTO_DL)
        spinning = (Dlna::state() == Dlna::State::PLAYING);
    vinylSpin(spinning);

    /* --- 右列两态切换（v1.2）：idle=四态沿应用；会话=idle 元素整组隐藏 --- */
    CastIdleView s_lastIdle = (CastIdleView)s_lastIdleRaw; /* 文件作用域账（P0-1） */
    static bool s_lastBlocked = false; /* 需求③：启不来态入沿账（与四态沿并列） */
    bool idleUi = (proto == CP_PROTO_NONE);
    if (idleUi)
    {
        CastIdleView v = castIdleViewOf();
        /* 码审 P1-1 混合态：blocked 按视图选位——单开看本协议位；双开「两个都
         * 起不来」才让位（任一服务可启动就正常显示引导+信号名，防误伤已起方） */
        bool blocked = (v == CIV_AP_ONLY)  ? cast_start_blocked_ap()
                     : (v == CIV_DL_ONLY)  ? cast_start_blocked_dl()
                     : (cast_start_blocked_ap() && cast_start_blocked_dl());
        if (v != s_lastIdle || blocked != s_lastBlocked)
        {
            castIdleApply(v, blocked);
            s_lastIdleRaw = (uint8_t)v;
            s_lastBlocked = blocked;
            s_lastIdle = v;
            /* idle 沿=subLbl/devLbl 归位一次（居中版式位；互审代码轮 P2-2：不逐拍
             * align——每次触发 STYLE_CHANGED+布局失效，走 7a 补丁路径） */
            if (s_subLbl)
                lv_obj_align(s_subLbl, LV_ALIGN_TOP_LEFT, CP_TX, IDLE_GUIDE_Y);
            if (s_devLbl)
                lv_obj_align(s_devLbl, LV_ALIGN_TOP_LEFT, CP_TX, IDLE_DEV_Y);
        }
        /* 章程模型（M）：侦听常驻=手机随时推，引导行恒「等待 iPhone 投送」
         * （castIdleApply 既有文案；无窗口/无倒计时概念） */
    }
    else
    {
        if (s_lastIdle != (CastIdleView)0xFF)
        {
            castIdleHideAll(); /* idle→会话沿：行组/提示整组隐藏 */
            s_lastIdleRaw = 0xFF;
            s_lastIdle = (CastIdleView)0xFF;
            /* 会话位归位一次（P2-2 同款：原 else 死分支不可达的既有错位收口） */
            if (s_subLbl)
                lv_obj_align(s_subLbl, LV_ALIGN_TOP_LEFT, CP_TX, CP_VIN_Y + 40);
            if (s_devLbl)
                lv_obj_align(s_devLbl, LV_ALIGN_TOP_LEFT, CP_TX, CP_VIN_Y + 68);
        }
        castIdleHideAll(); /* 会话态保持期幂等（防 idle 分支遗留） */
    }

    /* 曲名/副题/设备名/进度（会话组；待连接组隐藏它们） */
    if (s_titleLbl)
    {
        bool titleVis = false;
        if (proto == CP_PROTO_AP)
        {
            lv_label_set_text(s_titleLbl, AirPlay::metaTitle()[0] ? AirPlay::metaTitle() : " ");
            titleVis = true;
        }
        else if (proto == CP_PROTO_DL)
        {
            lv_label_set_text(s_titleLbl,
                              Dlna::metaTitle()[0] ? Dlna::metaTitle() : "未知节目");
            titleVis = true;
        }
        if (titleVis)
            lv_obj_remove_flag(s_titleLbl, LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_add_flag(s_titleLbl, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_subLbl)
    {
        if (proto == CP_PROTO_AP)
        {
            const char *artist = AirPlay::metaArtist();
            const char *album = AirPlay::metaAlbum();
            if (artist[0] && album[0])
                lv_label_set_text_fmt(s_subLbl, "%s · %s", artist, album);
            else if (artist[0] || album[0])
                lv_label_set_text(s_subLbl, artist[0] ? artist : album);
            else
                lv_label_set_text(s_subLbl, " ");
            lv_obj_remove_flag(s_subLbl, LV_OBJ_FLAG_HIDDEN);
        }
        else if (proto == CP_PROTO_DL)
        {
            const char *artist = Dlna::metaArtist();
            const char *album = Dlna::metaAlbum();
            if (artist[0] && album[0])
                lv_label_set_text_fmt(s_subLbl, "%s · %s", artist, album);
            else if (artist[0] || album[0])
                lv_label_set_text(s_subLbl, artist[0] ? artist : album);
            else
                lv_label_set_text(s_subLbl, "未知艺术家");
            lv_obj_remove_flag(s_subLbl, LV_OBJ_FLAG_HIDDEN);
        }
        /* idle（proto==NONE）：引导/设备名/全关提示由 castIdleApply 沿统一布置
         * （§13.3 居中版式）；长模式已固定 SCROLL_CIRCULAR（§13.5）无需逐拍动作 */
    }
    if (s_devLbl)
    {
        /* 设备名文本由 castIdleApply 沿应用（§13.4 静态缓存不逐拍写）；本 timer 只管
         * 会话态隐藏（idle apply 的显示不得被此处打回，出图实锤口径不变） */
        if (proto != CP_PROTO_NONE)
            lv_obj_add_flag(s_devLbl, LV_OBJ_FLAG_HIDDEN);
    }

    /* --- 待连接行状态字分支已删（§13.1：协议开关态由顶栏胶囊表达；异常聚合态
     *     由右上状态字承担） --- */

    /* --- 进度+时间（会话态） --- */
    uint32_t dur = 0, pos = 0;
    bool progVis = false;
    if (s_posProto != (uint8_t)proto)
    {
        s_posProto = (uint8_t)proto;
        s_apPosRaw = -1;
        s_apWasPlaying = false;
    }
    if (proto == CP_PROTO_AP)
    {
        dur = AirPlay::metaDurSec();
        uint32_t raw = AirPlay::metaPosSec();
        uint32_t now = lv_tick_get();
        bool playing = AirPlay::timingPlaying();
        if ((int32_t)raw != s_apPosRaw)
        {
            /* 新元数据（含 seek 跳变）：以它为新基准 */
            s_apPosRaw = (int32_t)raw;
            s_apPosBase = raw;
            s_apPosTick = now;
        }
        else if (playing != s_apWasPlaying)
        {
            /* 暂停/续播沿：冻结/重启本地插值，防暂停时长被算进进度 */
            s_apPosBase = s_apPosBase + (s_apWasPlaying ? (now - s_apPosTick) / 1000u : 0);
            s_apPosTick = now;
        }
        s_apWasPlaying = playing;
        pos = s_apPosBase;
        if (playing && dur > 0)
        {
            pos += (now - s_apPosTick) / 1000u;
            if (pos > dur) pos = dur;
        }
        if (dur > 0 && pos > dur) pos = dur;
        progVis = dur > 0;
    }
    else if (proto == CP_PROTO_DL)
    {
        NetRadioStatus stn;
#ifndef SIM_BUILD
        netradio_get_status(&stn);
#else
        memset(&stn, 0, sizeof(stn));
        if (Dlna::state() == Dlna::State::PLAYING)
        {
            stn.playSeconds = 92;
            stn.bufferKB = 730;
            stn.bitrateKbps = 331;
        }
#endif
        dur = Dlna::metaDurSec();
        pos = stn.playSeconds; /* DLNA 进度源=ext 会话 playSeconds（§4.3 两源分别取） */
        progVis = true;
    }
    if (s_progTrack)
    {
        if (progVis) lv_obj_remove_flag(s_progTrack, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s_progTrack, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_timeCur)
    {
        if (progVis)
        {
            char t[16];
            fmt_mmss((long)pos, t, sizeof(t));
            lv_label_set_text(s_timeCur, t);
            lv_obj_remove_flag(s_timeCur, LV_OBJ_FLAG_HIDDEN);
        }
        else
            lv_obj_add_flag(s_timeCur, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_timeTot)
    {
        if (progVis && dur)
        {
            char t[16];
            fmt_mmss((long)dur, t, sizeof(t));
            lv_label_set_text(s_timeTot, t);
            lv_obj_remove_flag(s_timeTot, LV_OBJ_FLAG_HIDDEN);
        }
        else
            lv_obj_add_flag(s_timeTot, LV_OBJ_FLAG_HIDDEN);
    }
    if (progVis)
        progress_set(dur ? (int)(pos * 1000 / dur) : -1);

    /* --- 右上状态 --- */
    if (proto == CP_PROTO_AP)
        status_set("正在接收", CP_GREEN);
    else if (proto == CP_PROTO_DL)
    {
        Dlna::State st = Dlna::state();
        if (st == Dlna::State::PLAYING) status_set("正在播放", CP_GREEN);
        else if (st == Dlna::State::PAUSED) status_set("已暂停", CP_DIM);
        else status_set("连接中…", CP_BRAND);
    }
    else
    {
        /* 待连接：按当前唯一启用协议取态（§7.24 三声源） */
        CastPushProto pp = cast_push_proto_get();
        if (pp == CAST_PUSH_OFF)
            status_set("未配置", CP_DIM); /* v1.2：整页提示已表达，右上不再像故障态 */
        else if (!cast_wifi_ready())
            status_set("等待网络", CP_DIM); /* §13.1 补（互审代码轮 P1-2）：行组删除后
                                             * WiFi 未连的细分态由右上聚合承担——两枚
                                             * 绿胶囊+「待连接」会误读为已在侦听 */
        else if (pp == CAST_PUSH_AIRPLAY && AirPlay::lastStartErr() != 0 &&
                 !(AirPlay::lastStartErr() == 0x102 && AirPlay::lastStartStage()[0] == 'w'))
            status_set("启动失败", CP_RED); /* WiFi 未连接（0x102/wifi）不算失败（旧页口径） */
        else if (pp == CAST_PUSH_DLNA && !Dlna::started() && Dlna::lastStartErr()[0] &&
                 strcmp(Dlna::lastStartErr(), "disabled") != 0)
            status_set("启动失败", CP_RED);
        else
            status_set("待连接", CP_DIM);
    }

}

/* ===== 页生命周期 ===== */
static void cast_scr_delete_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_DELETE)
    {
        /* 章程模型（M）：侦听常驻——离开推送页不关侦听（手机仍可推）；
         * 在播会话继续（设备屏只是显示器之一）。 */
        s_scr = NULL;
        s_statusLbl = NULL;
        s_pillProto = NULL;
        s_pillSig = 0xFF; /* 页重建：新胶囊必须重刷一次 */
        s_apPosRaw = -1;
        s_apWasPlaying = false;
        s_posProto = 0xFF;
        s_titleLbl = NULL;
        s_subLbl = NULL;
        s_progTrack = NULL;
        s_progFill = NULL;
        s_timeCur = NULL;
        s_timeTot = NULL;
        s_devLbl = NULL;
        s_emptyLbl = NULL;
        s_diagPanel = NULL; /* 覆盖层随屏析构 */
        /* 先摘旋转动画（挂 s_vHi 上——DELETE 事件时对象尚未析构，句柄仍有效），
         * 再清指针；否则下一帧 anim exec 解引用已删对象 */
        lv_anim_del(s_vHi, vinyl_spin_exec_cb);
        s_vDisc = s_vG1 = s_vG2 = s_vG3 = s_vLabel = s_vHole = s_vHi = NULL;
        if (s_stTimer) { lv_timer_del(s_stTimer); s_stTimer = NULL; }
        s_toast = NULL; /* 面板随屏析构，防悬空（弹窗悬空指针事故成规） */
        if (s_toastTimer) { lv_timer_del(s_toastTimer); s_toastTimer = NULL; }
    }
}

static void cast_create(lv_obj_t *scr)
{
    s_scr = scr;
    /* 接入前页记录：AppUI.go_internal 在 create 时 s_page 仍=旧页（赋值在后），
     * 长按回它；已在 castPage（重复进入）则回 home */
    const AppPage *cur = app_ui_current_page();
    s_returnPage = (cur == &castPage) ? NULL : cur;
    s_lastIdleRaw = 0xFF; /* P0-1：idle 沿记忆随页重置——重入必走 castIdleApply */

    lv_obj_set_style_bg_color(scr, lv_color_hex(uiHexBg()), 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    /* 左上单协议胶囊（§7.24：只显示当前启用协议，关闭=隐藏）+ 右上状态（方案 D） */
    {
        lv_obj_t *pill = lv_obj_create(scr);
        lv_obj_remove_style_all(pill);
        /* 大字档 22px：「AirPlay」≈77px、行盒 23 → 胶囊 100×26（16px 档 78×20 不变） */
        lv_obj_set_size(pill, uiFontBig() ? 100 : 78, uiFontBig() ? 26 : 20);
        lv_obj_align(pill, LV_ALIGN_TOP_LEFT, 10, 6);
        lv_obj_set_style_radius(pill, LV_RADIUS_CIRCLE, 0);
        lv_obj_clear_flag(pill, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(pill, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *l = lv_label_create(pill);
        lv_obj_set_style_text_font(l, uiFontBody(), 0);
        lv_label_set_text(l, "AirPlay");
        lv_obj_center(l);
        s_pillProto = pill;
    }

    s_statusLbl = lv_label_create(scr);
    lv_obj_set_style_text_font(s_statusLbl, uiFontBody(), 0);
    lv_obj_set_style_text_color(s_statusLbl, lv_color_hex(uiHexDim()), 0);
    lv_label_set_text(s_statusLbl, "待连接");
    lv_obj_align(s_statusLbl, LV_ALIGN_TOP_RIGHT, -10, 8);

    vinyl_build(scr);

    /* 曲名（循环滚） */
    s_titleLbl = lv_label_create(scr);
    lv_obj_set_style_text_font(s_titleLbl, &font_cn_22, 0);
    lv_obj_set_style_text_color(s_titleLbl, lv_color_hex(CP_FG), 0);
    lv_label_set_long_mode(s_titleLbl, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_width(s_titleLbl, CP_TW);
    lv_label_set_text(s_titleLbl, " ");
    lv_obj_align(s_titleLbl, LV_ALIGN_TOP_LEFT, CP_TX, CP_VIN_Y);
    lv_obj_set_style_text_align(s_titleLbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_add_flag(s_titleLbl, LV_OBJ_FLAG_HIDDEN);

    /* 艺术家 · 专辑（§13.5 走马灯：超宽循环滚永不折行；idle 引导文案复用本行） */
    s_subLbl = lv_label_create(scr);
    lv_obj_set_style_text_font(s_subLbl, uiFontBody(), 0);
    lv_obj_set_style_text_color(s_subLbl, lv_color_hex(uiHexDim()), 0);
    lv_label_set_long_mode(s_subLbl, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_width(s_subLbl, CP_TW);
    lv_label_set_text(s_subLbl, " ");
    lv_obj_align(s_subLbl, LV_ALIGN_TOP_LEFT, CP_TX, CP_VIN_Y + 40);
    lv_obj_set_style_text_align(s_subLbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_add_flag(s_subLbl, LV_OBJ_FLAG_HIDDEN);

    /* 全关提示（§13.2 口径文案；互审 P1-1：独立 label 生命周期，勿复用 subLbl；
     * §13.3 右列中心两行居中） */
    s_emptyLbl = lv_label_create(scr);
    lv_obj_set_style_text_font(s_emptyLbl, uiFontBody(), 0);
    lv_obj_set_style_text_color(s_emptyLbl, lv_color_hex(uiHexDim()), 0);
    lv_label_set_long_mode(s_emptyLbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_emptyLbl, CP_TW);
    lv_label_set_text(s_emptyLbl, "未配置推送协议\n请在设备参数中配置");
    lv_obj_set_style_text_align(s_emptyLbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_emptyLbl, LV_ALIGN_TOP_LEFT, CP_TX, IDLE_EMPTY_Y);
    lv_obj_add_flag(s_emptyLbl, LV_OBJ_FLAG_HIDDEN);

    /* 设备信号名（待连接态显示；§13.3 cn_24 大字为构图锚，居中；§13.4 静态缓存名） */
    s_devLbl = lv_label_create(scr);
    lv_obj_set_style_text_font(s_devLbl, &font_cn_22, 0);
    lv_obj_set_style_text_color(s_devLbl, lv_color_hex(CP_FG), 0);
    lv_label_set_text(s_devLbl, " ");
    lv_label_set_long_mode(s_devLbl, LV_LABEL_LONG_DOT); /* 自定义 64B 名防溢出（互审 P2-5） */
    lv_obj_set_width(s_devLbl, CP_TW);
    lv_obj_set_style_text_align(s_devLbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_devLbl, LV_ALIGN_TOP_LEFT, CP_TX, IDLE_DEV_Y);

    /* 进度槽+填充（DlnaUI 定稿位：底边=唱片下缘对齐） */
    s_progTrack = lv_obj_create(scr);
    lv_obj_remove_style_all(s_progTrack);
    lv_obj_set_size(s_progTrack, CP_TW, 5);
    lv_obj_align(s_progTrack, LV_ALIGN_TOP_LEFT, CP_TX, CP_VIN_Y + CP_VIN_DIA - 5);
    lv_obj_set_style_radius(s_progTrack, 2, 0);
    lv_obj_set_style_bg_color(s_progTrack, lv_color_hex(CP_TRACK), 0);
    lv_obj_set_style_bg_opa(s_progTrack, LV_OPA_COVER, 0);
    s_progFill = lv_obj_create(s_progTrack);
    lv_obj_remove_style_all(s_progFill);
    lv_obj_set_size(s_progFill, 0, 5);
    lv_obj_set_style_radius(s_progFill, 2, 0);
    lv_obj_set_style_bg_color(s_progFill, lv_color_hex(CP_BRAND), 0);
    lv_obj_set_style_bg_opa(s_progFill, LV_OPA_COVER, 0);
    lv_obj_align(s_progFill, LV_ALIGN_LEFT_MID, 2, 0);
    lv_obj_add_flag(s_progTrack, LV_OBJ_FLAG_HIDDEN);

    /* 时间（进度上方） */
    s_timeCur = lv_label_create(scr);
    lv_obj_set_style_text_font(s_timeCur, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_timeCur, lv_color_hex(uiHexDim()), 0);
    lv_label_set_text(s_timeCur, "0:00:00");
    lv_obj_align(s_timeCur, LV_ALIGN_TOP_LEFT, CP_TX, CP_VIN_Y + CP_VIN_DIA - 28);
    s_timeTot = lv_label_create(scr);
    lv_obj_set_style_text_font(s_timeTot, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_timeTot, lv_color_hex(uiHexDim()), 0);
    lv_label_set_text(s_timeTot, " ");
    lv_obj_align(s_timeTot, LV_ALIGN_TOP_RIGHT, -12 - 8, CP_VIN_Y + CP_VIN_DIA - 28);

    if (s_stTimer) { lv_timer_del(s_stTimer); s_stTimer = NULL; }
    s_stTimer = lv_timer_create(cast_status_timer_cb, 500, NULL);
    cast_status_timer_cb(NULL); /* 首帧即正确 */

    /* 章程模型（M）：侦听常驻（协议选中即起）——推送页进入无需任何动作，
     * 手机随时推（原「进页自动开窗」随窗口机制退役）。 */

    lv_obj_add_event_cb(scr, cast_scr_delete_cb, LV_EVENT_DELETE, NULL);
}

/* ===== 交互（§4.3 统一规格） ===== */
static void cast_on_event(DialEvent ev, int8_t steps)
{
    CastProto proto = castActiveProto();
    switch (ev)
    {
    case DIAL_UP:
    case DIAL_DOWN:
        /* §7.25：旋转=上一首/下一首（AP=DACP，DL=SetNext/本地历史）；切歌前挂
         * 硬件静音窗，新曲首 PCM 后释放（CastSvc tick 收口） */
        if (proto == CP_PROTO_AP)
        {
            cast_track_mute_begin(CAST_OWNER_AIRPLAY);
            bool ok = (steps > 0) ? AirPlay::remoteNext() : AirPlay::remotePrev();
            if (!ok)
                castToast("手机不支持遥控\n(AirPlay 2 协议限制)");
        }
        else if (proto == CP_PROTO_DL)
        {
            cast_track_mute_begin(CAST_OWNER_DLNA);
            bool ok = (steps > 0) ? Dlna::nextTrack() : Dlna::prevTrack();
            if (!ok)
                castToast(steps > 0 ? "没有下一曲" : "没有上一曲");
        }
        break;
    case DIAL_HOLD_UP:
    case DIAL_HOLD_DOWN:
        /* 按住旋转：DLNA 保留音量（音量链 0~31）；AirPlay 音量由手机端控制 */
        if (proto == CP_PROTO_DL)
        {
            int v = 15; /* 缺省中值仅作方向基准：实际读全局音量快照 */
#ifndef SIM_BUILD
            {
                NetRadioStatus stn;
                netradio_get_status(&stn);
                v = (int)stn.volume;
            }
#endif
            v += steps; /* steps 带符号（±1/±2/±4） */
            if (v < 0) v = 0;
            if (v > 31) v = 31;
            netradio_cmd_volume(v);
        }
        break;
    case DIAL_CLICK:
        if (proto == CP_PROTO_NONE)
        {
            /* §7.25：DLNA 已 STOP（页面回 idle）但仍有当前 URI——单击=重播。
             * AirPlay 空闲态（章程模型 M）：侦听常驻=手机随时推，设备端单击无
             * 会话可控制（原「开窗入口」随窗口机制退役）。 */
            CastPushProto pp = cast_push_proto_get();
            if (pp == CAST_PUSH_DLNA && Dlna::hasMedia())
            {
                cast_track_mute_begin(CAST_OWNER_DLNA);
                Dlna::togglePlayStop();
            }
            else
                castToast("未连接播放源"); /* 需求①：未连接态短按不控制协议，仅轻提示 */
        }
        else if (proto == CP_PROTO_AP)
        {
            /* §7.25：单击=播放/暂停（DACP 反控 iPhone）；静音窗覆盖停/起瞬态 */
            cast_track_mute_begin(CAST_OWNER_AIRPLAY);
            if (!AirPlay::remotePlayPause())
                castToast("手机不支持遥控\n(AirPlay 2 协议限制)");
        }
        else if (proto == CP_PROTO_DL)
        {
            /* 2026-10-26 用户定案：单击=暂停/恢复（原 togglePlayStop 的 STOP 语义
             * 误断会话退役）；「已停有 URI」的重播走上方 CP_PROTO_NONE 分支不受影响 */
            cast_track_mute_begin(CAST_OWNER_DLNA);
            if (Dlna::state() == Dlna::State::PAUSED)
                Dlna::play();
            else
                Dlna::pause();
        }
        break;
    case DIAL_DOUBLE_CLICK:
        castDiagToggle();
        break;
    case DIAL_LONG_PRESS:
        /* 2026-10-26 用户定案：退出推送页=断开当前推送会话（保侦听：DL=DMR STOP
         * +ext 收尾、AP=拆输出面保 mDNS 广播），手机端呈现为已停止；重推即回 */
        if (proto == CP_PROTO_DL)
        {
            cast_track_mute_begin(CAST_OWNER_DLNA);
            Dlna::stopStream();
        }
        else if (proto == CP_PROTO_AP)
        {
            cast_track_mute_begin(CAST_OWNER_AIRPLAY);
            AirPlay::abortSession();
            /* 2.26.6：abortSession 只拆输出面——AirPlay2 的 RTSP/数据通道仍在线，
             * 手机端呈现「仍连接」。退页=用户明确终止，补 drop_clients 全拆
             * （与抢占路径同款；mDNS 侦听保留，重推即回）。 */
            cast_push_drop_clients();
        }
        if (s_returnPage)
            app_ui_go(s_returnPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else
            app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
        break;
    default:
        break;
    }
}

const AppPage castPage = {cast_create, cast_on_event, NULL, CTX_PUSH};

/**
 * @file SettingsUI.cpp
 * @brief 设置页实现（docs/设置菜单扩展与全局音量方案.md v3）：
 *
 * 一级 settingsPage（13 行）：Wi-Fi 设置（→二级）/ 亮度设置（→二级）/ 休眠设置（→二级）/
 *   响度设置（→响度弹窗，docs/网收响度对齐方案.md §4.5）/ 广播地区（→地区弹窗，§28）/
 *   闹钟设置（→二级）/ 图标风格（循环切换）/ 字体大小（循环切换，docs/字体大小切换方案.md）/
 *   开机默认（→二级，docs/开机默认方案.md）/ 固件升级（→二级）/ 关于本机（→关于页）/
 *   拨轮格数（循环切换 15格/30格，即时生效，docs/设置菜单扩展与全局音量方案.md
 *   附：拨轮格数）/ 返回（→菜单）
 * 二级 wifiSettingsPage：Wi-Fi 配置（→配网页）/ 清除 Wi-Fi 配置（二次短按确认，3s 内
 *   有效）/ 返回（→一级）——功能与 v1.1 完全一致，仅几何随模块统一
 * 二级 lightSettingsPage：当前亮度设置（→调整弹窗）/ 变暗 关·3·5·10·15s（闲置降 10%
 *   亮度，docs/亮度变暗方案.md，与熄屏并发独立计时）/ 熄屏 关·3·5·10·15·60s（短按生效，
 *   与传统收音机/网收菜单同源 disp/autooff 存储）/ 返回
 * 二级 sleepSettingsPage：取消休眠 / 1·2·3 小时休眠（定时深度休眠，SleepTimer 模块）/
 *   返回
 * 关于页 aboutPage：固定三行文案；短按回一级、长按回主菜单
 *
 * 布局（v3 升级）：行高 24 / 间距 26 / 起点 y38，5 行窗口 + 右缘滚动条（短列表 thumb
 * 拉满整条轨道，对齐 RadioUI 实况）；toast 挂标题行右侧（BOTTOM 会压末行，互审 P1）。
 * 拨轮语义：旋转移动焦点（窗口跟随）、短按进入/执行、长按任意页直接回菜单。
 */
#include "SettingsUI.h"
#include "CastService.h" /* 推送两开关（音频推送终极形态方案.md §3.3；真源在 CastSvc/两门面 NVS） */
#include "CastServiceLogic.h" /* §7.24 推送协议循环纯逻辑（native 同源） */
#include "UiTheme.h"
#include "WifiProvUI.h"
#include "WifiCreds.h"
#include "WifiConn.h" /* 优先连接+连接信息（v2.23.194 §2/§3）*/
#include "Brightness.h"
#include "UiMemOverlay.h" /* 调试信息开关：左下角内存浮窗启停（2026-11-03） */
#include "SleepTimer.h"
#include "VolumeMap.h"       /* 响度设置弹窗（docs/网收响度对齐方案.md §4.5） */
#include "CrashLog.h" /* §17.1 崩溃快照（关于页显示） */
#include "LogGate.h" /* 2.26.13 日志输出行（docs/全局日志门方案.md；非 ARDUINO=stub 可操作） */
#include "VolumeMapLogic.h"
#include "AlarmClock.h" /* 闹钟设置页（docs/闹钟SSB与在线电台目录方案.md §2.2.1） */
#include "RadioSub.h"  /* 2.25.0 电台目录 TXT 订阅刷新行 */
#include "PodSub.h"    /* 2.25.0 播客订阅刷新行 */
#include "SubSync.h"   /* 2.26.2 播放中强制刷新（docs/播放中刷新订阅方案.md） */
#include "SubSyncUI.h" /* 2.26.2 刷新进度弹窗 */
#include "OtaAgent.h"
#include "OtaNotes.h" /* OTA_NOTE_MAX/OTA_NOTES_MAX（更新内容弹窗） */
#include "FwVersion.h"
#include "RadioUiHw.h" /* uiMenuIcons/uiMenuIconsSet（图标风格行，v2.23） */
#include "Radio.h"      /* §28 广播地区：radio_region_request/get + RadioStatus.region/regionVer */
#include "NetRadio.h"   /* 响度弹窗落档补发 netradio_cmd_volume（分源方案 §3.5；桩在 radio_stub） */
#include "RemoteCtl.h"  /* 远程控制行：rc_apply_enabled（docs/远程控制方案.md v1.2；sim 桩在 radio_stub） */
#include "UiFont.h"    /* 字体档位访问器（docs/字体大小切换方案.md §4.2） */
#include "HwKeys.h"   /* 物理按键绑定配置（物理按键与收藏方案 §7） */
#include <lvgl.h>
#include <stdio.h>

LV_FONT_DECLARE(font_cn_16);
LV_FONT_DECLARE(font_cn_22);

/* 时间源用 lv_tick_get（设备=millis 同源，PC 模拟器可用；不引 Arduino.h） */

#define CONFIRM_WINDOW_MS 3000
#define ADJ_TIMEOUT_MS 3000

/* ===== 列表机制（窗口 5 行 + 右缘滚动条；v3 几何） =====
 * 两档几何（docs/字体大小切换方案.md §4.1）：标准 24/26×5 行、大字 30/32×4 行，
 * 行高/行距/窗口行数由 UiFont 访问器给；LIST_MAX_VIS 是行对象数（恒 5，大字档
 * 多余对象 hidden——对象数随档位变会产生悬垂指针/幽灵行，方案 §4.2） */
#define LIST_MAX_VIS 5
#define LIST_Y0 38
#define LIST_MAX_ROWS 24 /* 一级 15 行（六项优化方案 §B 插「网收功能」index 13，返回 13→14；历史：14 行=风格统一插主题，两级并列曾触上限，再加行须扩此宏） 原注： 一级 14 行（风格统一方案 P2 插「主题」index 12＝14 行，0~11 行步数不变量保持、「返回」11→12→13；13=亮度二级页（当前亮度+变暗 5 档+熄屏 6 档+返回，docs/亮度变暗方案.md §5 互审 P0-1），两级并列触上限，再加行须扩此宏）
 * 2026-10-23 扩到 24：按键设置四级页「键位配置」行数 = 1（作用范围）+ 最多 18（该范围候选动作）+ 2（恢复默认/返回）= 21。
 * 行对象仍是 LIST_MAX_VIS 个（滚动窗），只有文本/提示两数组随此宏扩容：
 * s_text[24][28]=672B + s_hintTxt[24]=192B（较 15 行 +324B 内部 RAM）。 */

static lv_obj_t *s_rows[LIST_MAX_ROWS];
static lv_obj_t *s_lbls[LIST_MAX_ROWS];
static lv_obj_t *s_hints[LIST_MAX_ROWS];
static lv_obj_t *s_sbTrack, *s_sbThumb;
static int s_rowN = 0;   /* 当前行数 */
static int s_focus = 0;
static lv_obj_t *s_title = NULL;
static lv_obj_t *s_toast = NULL;
/* 亮度调整弹窗（前置声明：page_delete_cb 统一清理，实现在亮度页段） */
static lv_obj_t *s_adjPanel = NULL, *s_adjVal = NULL;
static lv_timer_t *s_adjTimer = NULL;
static bool s_adjOn = false;
static uint32_t s_adjAtMs = 0;
/* 闹钟页时间/音量弹窗（前置声明同上；独立变量不与亮度弹窗共用防清理耦合） */
static lv_obj_t *s_aAdjPanel = NULL;
static lv_obj_t *s_aAdjHH = NULL, *s_aAdjColon = NULL, *s_aAdjMM = NULL, *s_aAdjVal = NULL;
static lv_obj_t *s_aAdjHint = NULL;
static lv_timer_t *s_aAdjTimer = NULL;
static bool s_aAdjOn = false;
static uint32_t s_aAdjAtMs = 0;
static uint8_t s_aAdjField = 0;   /* 0=时 1=分 */
static bool s_aAdjVolMode = false; /* false=时间弹窗 true=音量弹窗 */
/* 响度弹窗（前置声明：page_delete_cb 统一清理；实体在一级页段，响度对齐方案 §4.5；
 * 分源独立控制方案 §3.5：值域 [-30,0] 末端+「独立」档哨兵，档位状态机） */
static lv_obj_t *s_lAdjPanel = NULL, *s_lAdjVal = NULL, *s_lAdjTag = NULL;
static lv_timer_t *s_lAdjTimer = NULL;
static bool s_lAdjOn = false;
static uint32_t s_lAdjAtMs = 0;
static int8_t s_lAdjSel = 0;      /* 弹窗当前档位（[-31,0]；-31=独立档哨兵） */
static int8_t s_lAdjLastDb = -9;  /* 独立档旋回 dB 域的落点记忆（开窗时 trim 现值；防误触一格覆盖标定，互审 P2-2） */
/* §28 地区选择弹窗（独立状态机，4 轮快审 P1-3：响度框架"旋转即时生效+三出口
 * 全部持久化、无取消"语义相反，照搬骨架=3s 超时静默应用破坏性切换事故——
 * 本弹窗：旋转=仅预览/短按=下发/长按=取消/超时=取消绝不自动应用） */
static lv_obj_t *s_rAdjPanel = NULL, *s_rAdjName = NULL, *s_rAdjSpec = NULL, *s_rAdjWarn = NULL;
static lv_timer_t *s_rAdjTimer = NULL;
static bool s_rAdjOn = false;
static uint32_t s_rAdjAtMs = 0;
static uint8_t s_rAdjSel = 0xFF;   /* 预览中的目标地区（RadioRegionId） */
static uint8_t s_rAdjPhase = 0;    /* 0=预览态（超时取消）1=等待完成态（轮询 regionVer） */
static uint16_t s_rAdjVer0 = 0;    /* 提交时基线 regionVer */
#define REGION_ADJ_TIMEOUT_MS 6000 /* 预览超时（三行文案阅读余量；超时=取消） */

/* 行文本（动态重建：`*` 标记/确认文案），行序稳定 */
static char s_text[LIST_MAX_ROWS][28];
static const char *s_hintTxt[LIST_MAX_ROWS];

static void buildScreen(lv_obj_t *scr, const char *title);
static void renderList(void);

static lv_obj_t *s_curScr = NULL; /* 当前页 screen（弹窗挂靠；buildScreen 刷新） */

static void rowStyle(lv_obj_t *row, lv_obj_t *lbl, bool focused)
{
    lv_obj_set_style_bg_color(row, lv_color_hex(focused ? uiSelRowBg() : uiHexPanel()), 0);
    lv_obj_set_style_bg_opa(row, focused ? LV_OPA_COVER : LV_OPA_40, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(focused ? uiSelRowFg() : uiHexDim()), 0);
}

/* 档位切换/建页共用的列表几何+字体重排（字体大小方案 §4.2：renderList 只写文本
 * 不排几何，档位切换必须显式走这里重排，防"大盒装小字"半生效态） */
static void settingsRelayoutList(void)
{
    const int rowH = uiListRowH();
    const int step = uiListStep();
    const int trackH = step * uiListVis();
    for (int i = 0; i < LIST_MAX_VIS; i++)
    {
        lv_obj_set_size(s_rows[i], 296, rowH);
        lv_obj_align(s_rows[i], LV_ALIGN_TOP_MID, 0, LIST_Y0 + i * step);
        lv_obj_set_style_text_font(s_lbls[i], uiFontBody(), 0);
        /* 值列 hint 恒 cn_14：大字档比菜单项小一号，保住"项大值小"层级（用户定 2026-10-04 四轮） */
    }
    lv_obj_set_size(s_sbTrack, 3, trackH);
    lv_obj_set_size(s_sbThumb, 3, trackH);
}

/* 建页骨架：标题 + 5 个行对象 + 滚动条（几何/字体由 settingsRelayoutList 统一定） */
static void buildScreen(lv_obj_t *scr, const char *title)
{
    s_curScr = scr;
    lv_obj_set_style_bg_color(scr, lv_color_hex(uiHexBg()), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(scr, LV_SCROLLBAR_MODE_OFF);

    s_title = lv_label_create(scr);
    lv_obj_set_style_text_font(s_title, &font_cn_22, 0);
    lv_obj_set_style_text_color(s_title, lv_color_hex(uiHexBrand()), 0);
    lv_label_set_text(s_title, title);
    lv_obj_align(s_title, LV_ALIGN_TOP_LEFT, 12, 6);

    for (int i = 0; i < LIST_MAX_VIS; i++)
    {
        lv_obj_t *row = lv_obj_create(scr);
        lv_obj_set_style_radius(row, UI_RADIUS_ROW, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(row, LV_SCROLLBAR_MODE_OFF);

        lv_obj_t *lbl = lv_label_create(row);
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 10, 0);

        lv_obj_t *hint = lv_label_create(row);
        lv_obj_set_style_text_font(hint, uiFontSmall(), 0); /* 值列恒小号（两档都不变，四轮定案） */
        lv_obj_set_style_text_color(hint, lv_color_hex(uiHexDim()), 0);
        lv_obj_align(hint, LV_ALIGN_RIGHT_MID, -10, 0);

        s_rows[i] = row;
        s_lbls[i] = lbl;
        s_hints[i] = hint;
    }

    /* 滚动条（屏幕右缘：暗轨 + 琥珀 thumb；短列表 thumb 拉满整条；高随档位 relayout） */
    s_sbTrack = lv_obj_create(scr);
    lv_obj_set_pos(s_sbTrack, 312, LIST_Y0);
    lv_obj_set_style_bg_color(s_sbTrack, lv_color_hex(uiHexPanelHi()), 0);
    lv_obj_set_style_bg_opa(s_sbTrack, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_sbTrack, 1, 0);
    lv_obj_set_style_border_width(s_sbTrack, 0, 0);
    lv_obj_set_style_pad_all(s_sbTrack, 0, 0);
    lv_obj_clear_flag(s_sbTrack, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_sbTrack, LV_SCROLLBAR_MODE_OFF);
    s_sbThumb = lv_obj_create(s_sbTrack);
    lv_obj_set_pos(s_sbThumb, 0, 0);
    lv_obj_set_style_bg_color(s_sbThumb, lv_color_hex(uiHexBrandDim()), 0);
    lv_obj_set_style_bg_opa(s_sbThumb, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_sbThumb, 1, 0);
    lv_obj_set_style_border_width(s_sbThumb, 0, 0);
    lv_obj_set_style_pad_all(s_sbThumb, 0, 0);
    lv_obj_clear_flag(s_sbThumb, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_sbThumb, LV_SCROLLBAR_MODE_OFF);

    settingsRelayoutList(); /* 几何/字体按当前档统一摆位（含轨道高） */

    /* toast：标题行右侧（BOTTOM 会压末行 y142..166，互审 P1） */
    s_toast = lv_label_create(scr);
    lv_obj_set_style_text_font(s_toast, uiFontSmall(), 0);
    lv_obj_set_style_text_color(s_toast, lv_color_hex(uiHexBrand()), 0);
    lv_label_set_text(s_toast, "");
    lv_obj_align(s_toast, LV_ALIGN_TOP_RIGHT, -12, 12);
    lv_obj_set_hidden(s_toast, true);
}

/* 渲染窗口（s_text/s_hintTxt → 可见行；滚动条随窗口）。
 * 循环上界恒为对象数 LIST_MAX_VIS、r ≥ 窗口行数的行显式 hidden（禁止把上界写成
 * uiListVis()——档位切换后对象数≠窗口数会产生幽灵行，方案 §4.2） */
static void renderList(void)
{
    static int s_winStart = 0;
    const int vis = uiListVis();
    if (s_focus < s_winStart) s_winStart = s_focus;
    if (s_focus > s_winStart + vis - 1) s_winStart = s_focus - vis + 1;
    if (s_winStart > s_rowN - vis) s_winStart = s_rowN - vis;
    if (s_winStart < 0) s_winStart = 0;

    for (int r = 0; r < LIST_MAX_VIS; r++)
    {
        int idx = s_winStart + r;
        if (r >= vis || idx >= s_rowN)
        {
            lv_obj_set_hidden(s_rows[r], true);
            continue;
        }
        lv_obj_set_hidden(s_rows[r], false);
        lv_label_set_text(s_lbls[r], s_text[idx]);
        lv_label_set_text(s_hints[r], s_hintTxt[idx] ? s_hintTxt[idx] : "");
        /* hint 撞车隐藏：label+hint 实测宽超行可用宽（276）则藏 hint。标准档 16px 起
         * 两档都跑（2026-11-03 方案 §4-5：去掉 uiFontBig() 门——16px 下动态长文案
         * 如 OTA msg[48]、27B SSID 不再天然装得下），大字档行为不变 */
        bool hintHidden = false;
        if (s_hintTxt[idx] && s_hintTxt[idx][0])
        {
            lv_point_t w1, w2;
            lv_text_get_size(&w1, s_text[idx], uiFontBody(), 0, 0, 320, LV_TEXT_FLAG_EXPAND);
            lv_text_get_size(&w2, s_hintTxt[idx], uiFontSmall(), 0, 0, 320, LV_TEXT_FLAG_EXPAND);
            hintHidden = (w1.x + w2.x > 276);
        }
        lv_obj_set_hidden(s_hints[r], hintHidden);
        rowStyle(s_rows[r], s_lbls[r], idx == s_focus);
    }

    /* 滚动条：thumb 高=窗口占比、y=窗口偏移占比；条目≤窗口 thumb 拉满（RadioUI 实况） */
    {
        const int trackH = uiListStep() * vis;
        int th = trackH;
        int ty = 0;
        if (s_rowN > vis)
        {
            th = trackH * vis / s_rowN;
            if (th < 12) th = 12;
            ty = (trackH - th) * s_winStart / (s_rowN - vis);
        }
        lv_obj_set_size(s_sbThumb, 3, th);
        lv_obj_set_pos(s_sbThumb, 0, ty);
    }
}

static void buildListTexts(const char *const *rows, const char *const *hints, int n)
{
    s_rowN = n;
    for (int i = 0; i < n; i++)
    {
        snprintf(s_text[i], sizeof(s_text[0]), "%s", rows[i]);
        s_hintTxt[i] = hints[i];
    }
}

/* ===== toast（页共用；delete 回调统一清定时器） =====
 * 归属校验（互审 P2-5）：app_ui_go 先建新屏后删旧屏，旧页 DELETE 不得误删新页
 * 刚建的定时器——只有 DELETE 目标屏 == 归属屏时才清 */
static lv_timer_t *s_toastTimer = NULL;
static lv_obj_t *s_toastOwner = NULL;
/* 休眠页事件轮询（互审 P1-3：屏障失败/自动取消对用户可见，星标实时刷新） */
static lv_timer_t *s_sleepPoll = NULL;
static lv_obj_t *s_sleepPollOwner = NULL;
static uint32_t s_sleepEvtSeq = 0;
/* 固件升级页轮询（声明前置：page_delete_cb 统一清理；实体在 OTA 段） */
static lv_timer_t *s_otaPoll = NULL;
static lv_obj_t *s_otaPollOwner = NULL;
/* WiFi 簇轮询（v2.23.194：优先连接结果 300ms / 连接信息 1s；声明前置，page_delete_cb 统一清理） */
static lv_timer_t *s_prioPoll = NULL;
static lv_obj_t *s_prioPollOwner = NULL;
static lv_timer_t *s_linkPoll = NULL;
static lv_obj_t *s_linkPollOwner = NULL;
/* 更新内容弹窗（声明前置：on_event/poll/delete_cb 三处使用；实体在 OTA 段） */
static lv_obj_t *s_notePanel = NULL;
static lv_obj_t *s_noteBody = NULL; /* notes 滚动容器（附录 R v3；NULL=无 notes 或弹窗不在，
                                       与 s_notePanel 同点复位防悬垂，互审 P0-1） */
static lv_obj_t *s_noteBtnL = NULL, *s_noteBtnR = NULL;       /* 弹窗按钮（焦点视觉） */
static lv_obj_t *s_noteBtnLblL = NULL, *s_noteBtnLblR = NULL;
static bool s_noteOn = false;
static bool s_noteFocusUp = false; /* 弹窗焦点：false=稍后（默认防误触） */
static char s_dismissedVer[16] = "";
static void noteBuild(void);
static void noteAction(bool upgrade);
static void noteBtnStyle(bool upFocused);

static void toast_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (s_toast) lv_obj_set_hidden(s_toast, true);
    s_toastTimer = NULL;
}

static void showToast(const char *text)
{
    if (!s_toast) return;
    /* 复位普通 toast 版式（showToastWarn 会改成两行警示条） */
    lv_obj_set_width(s_toast, LV_SIZE_CONTENT);
    lv_label_set_long_mode(s_toast, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_align(s_toast, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_style_bg_opa(s_toast, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(s_toast, 0, 0);
    lv_obj_align(s_toast, LV_ALIGN_TOP_RIGHT, -12, 12);
    lv_label_set_text(s_toast, text);
    lv_obj_set_hidden(s_toast, false);
    if (s_toastTimer)
        lv_timer_del(s_toastTimer);
    s_toastTimer = lv_timer_create(toast_timer_cb, 2500, NULL);
    s_toastOwner = s_curScr;
    lv_timer_set_repeat_count(s_toastTimer, 1); /* 一次性：触发后自删 */
}

/* 长文案警示条（§7.24「都打开」拒绝）：两行深色底，避免与标题/首行文字重叠 */
static void showToastWarn(const char *text)
{
    if (!s_toast) return;
    lv_obj_set_width(s_toast, 296);
    lv_label_set_long_mode(s_toast, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_toast, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_bg_color(s_toast, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_toast, LV_OPA_80, 0);
    lv_obj_set_style_radius(s_toast, 6, 0);
    lv_obj_set_style_pad_all(s_toast, 6, 0);
    lv_obj_align(s_toast, LV_ALIGN_TOP_MID, 0, 44);
    lv_label_set_text(s_toast, text);
    lv_obj_set_hidden(s_toast, false);
    if (s_toastTimer)
        lv_timer_del(s_toastTimer);
    s_toastTimer = lv_timer_create(toast_timer_cb, 3000, NULL);
    s_toastOwner = s_curScr;
    lv_timer_set_repeat_count(s_toastTimer, 1);
}

static void page_delete_cb(lv_event_t *e)
{
    lv_obj_t *gone = (lv_obj_t *)lv_event_get_target(e);
    if (s_toastTimer && s_toastOwner == gone)
    {
        lv_timer_del(s_toastTimer);
        s_toastTimer = NULL;
    }
    if (s_sleepPoll && s_sleepPollOwner == gone)
    {
        lv_timer_del(s_sleepPoll);
        s_sleepPoll = NULL;
    }
    if (s_otaPoll && s_otaPollOwner == gone)
    {
        lv_timer_del(s_otaPoll); /* 固件升级页轮询（归属校验同 toast，互审 P2-5 同款） */
        s_otaPoll = NULL;
    }
    if (s_prioPoll && s_prioPollOwner == gone)
    {
        lv_timer_del(s_prioPoll); /* 优先连接结果轮询（v2.23.194 §2.2；连接不随页停，仅结果 toast 取消） */
        s_prioPoll = NULL;
    }
    if (s_linkPoll && s_linkPollOwner == gone)
    {
        lv_timer_del(s_linkPoll); /* 连接信息页轮询（v2.23.194 §3） */
        s_linkPoll = NULL;
    }
    s_noteOn = false;
    s_notePanel = NULL; /* 弹窗随屏销毁（lv_layer_top 对象页删即孤儿，指针必复位） */
    s_noteBody = NULL;  /* 容器随弹窗销毁（附录 R v3，互审 P0-1 同步复位） */
    /* 调整弹窗清理（互审 P2-4）：只有亮度页会持有 s_adjTimer，页被删（含串口钩子
     * 等外部切页路径）时定时器与随屏销毁的面板指针必须复位，防悬垂写 */
    if (s_adjTimer)
    {
        lv_timer_del(s_adjTimer);
        s_adjTimer = NULL;
    }
    s_adjOn = false;
    s_adjPanel = NULL;
    s_adjVal = NULL;
    /* 闹钟页时间/音量弹窗同款清理（方案 §2.2.1） */
    if (s_aAdjTimer)
    {
        lv_timer_del(s_aAdjTimer);
        s_aAdjTimer = NULL;
    }
    s_aAdjOn = false;
    s_aAdjPanel = NULL;
    s_aAdjHH = NULL;
    s_aAdjColon = NULL;
    s_aAdjMM = NULL;
    s_aAdjVal = NULL;
    /* 响度弹窗同款清理（响度对齐方案 §4.5） */
    if (s_lAdjTimer)
    {
        lv_timer_del(s_lAdjTimer);
        s_lAdjTimer = NULL;
    }
    s_lAdjOn = false;
    s_lAdjPanel = NULL;
    s_lAdjVal = NULL;
    s_lAdjTag = NULL; /* 旧页弹窗随 screen 销毁：指针复位防悬垂复用（同 s_lAdjVal 先例） */
    /* §28 地区弹窗同款清理（独立状态机；页删含串口钩子切页路径） */
    if (s_rAdjTimer)
    {
        lv_timer_del(s_rAdjTimer);
        s_rAdjTimer = NULL;
    }
    s_rAdjOn = false;
    s_rAdjPanel = NULL;
    s_rAdjName = NULL;
    s_rAdjSpec = NULL;
    s_rAdjWarn = NULL;
}

/* ===== 一级：设置（11 行；菜单排序方案 v1.1 §U1：15→11——图标/字体/配色收编「外观主题」
 * 组页、拨轮格数/广播地区/网收功能收编「设备参数」组页；行号一律走 ROW_A_* 具名常量
 * （裸数字 else-if 链为错位前科高发区，互审 P2-3；WiFi 页 ROW_B_CLEAR 先例） ===== */
#define ROW_A_WIFI 0
#define ROW_A_LIGHT 1
#define ROW_A_SLEEP 2
#define ROW_A_LOUD 3
#define ROW_A_ALARM 4
#define ROW_A_BOOT 5
#define ROW_A_APPEAR 6
#define ROW_A_PARAM 7
#define ROW_A_OTA 8
#define ROW_A_ABOUT 9
#define ROW_A_BACK 10
static const char *ROW_A[] = {"WiFi设置", "亮度设置", "休眠设置", "响度设置", "闹钟设置", "开机默认", "外观主题", "设备参数", "固件升级", "关于本机", "返回"};
static const char *HINT_A[] = {"配网 / 清除", "亮度 / 变暗 / 熄屏", "定时休眠", NULL, "响铃 / 贪睡", NULL, "主题 / 字体", "编码器/网收/推送协议", "OTA 更新", FW_VERSION_STRING, ""}; /* NULL=响度/开机默认动态值列；外观主题/设备参数=组速览（2026-10-27 用户定稿字面：需求6/需求5，未覆盖全部组行=有意省略）；关于本机=当前版本号（2026-10-13 用户定案，编译期字面量直入，无 v 前缀——值列=数据口径，v 前缀属关于页右上徽标位） */
/* 行 3「响度设置」/行 5「开机默认」右值动态同步（NULL 行由 sync 函数指向静态缓冲）；
 * 图标/字体/配色/拨轮/网收/地区的值列随各自组页（AP/PAR 行号），不再占一级槽。
 * UTF-8 中文 3B/字：「网收 -9dB」9B+0、「彩色图标」12B+0、「主菜单」9B+0，缓冲取 16 */
static char s_iconHint[16] = "彩色图标";
static char s_loudHint[16] = "网收 -9dB";
static char s_regionHint[16] = "默认";
static char s_fontHint[16] = "标准";
static char s_bootHint[16] = "主菜单";
static char s_alarmHint[3][12]; /* 闹钟页值列缓冲（hint 指静态缓冲惯例；全局走查 2026-10-12） */
static char s_netHint[8] = "开"; /* 网收功能值列（六项优化方案 §B） */
static char s_dialHint[16] = "15格";
static char s_skinHint[12] = "黑金"; /* 12B：琥珀夜/荧翠夜 9B+0 完整（[8] 曾把第三汉字劈半截=非法 UTF-8，互审 P1-4） */
/* 9 肤名单一真源（互审 P1-3：原 settings_sync_skin_hint 函数体局部 static，skinPickPage 复用不了；
 * 名字=UI 值列/选择页文案口径——UiTheme.cpp:129 注释「玄金/沧青」为内部代号不作 UI 文案） */
static const char *const SKIN_NAMES[] = {"黑金", "全青", "全金", "iPod银", "墨玉", "缥青", "宣纸", "琥珀夜", "荧翠夜"};
#define SKIN_N (int)(sizeof(SKIN_NAMES) / sizeof(SKIN_NAMES[0]))
#define ROWS_A (int)(sizeof(ROW_A) / sizeof(ROW_A[0]))
static_assert(sizeof(HINT_A) / sizeof(HINT_A[0]) == sizeof(ROW_A) / sizeof(ROW_A[0]),
              "ROW_A/HINT_A 行数失配（s_hintTxt 越界读数组）");
/* 互审 P1-2：一级/亮度二级现已并列触 LIST_MAX_ROWS=13 上限，静默再加行 = s_text/s_hintTxt
 * 静态数组越界写（.bss 相邻量被踩，无运行期提示）——编译期守住 */
static_assert(ROWS_A <= LIST_MAX_ROWS,
              "ROW_A 超 LIST_MAX_ROWS：须扩宏（s_text/s_hintTxt/s_rows/s_lbls/s_hints 数组同步）");

/* ===== 二级组页行号（菜单排序方案 v1.1 §3.1；sync 函数按宿主页槽位写值列） ===== */
#define APP_ROW_SKIN 0   /* 外观主题·颜色主题（原「配色」改名，U5） */
#define APP_ROW_ICON 1   /* 外观主题·图标风格 */
#define APP_ROW_FONT 2   /* 外观主题·字体大小 */
#define APP_ROW_BACK 3
#define PAR_ROW_DIAL 0   /* 设备参数·拨轮格数 */
#define PAR_ROW_REGION 1 /* 设备参数·广播地区（§28 弹窗宿主随迁） */
#define PAR_ROW_NET 2    /* 设备参数·网收功能 */
#define PAR_ROW_KEY 3    /* 设备参数·物理按键（物理按键与收藏方案 §7.1，插末尾不动现有行号） */
#define PAR_ROW_PUSH 4   /* 设备参数·推送协议（§7.24 三声源：关闭/AirPlay/DLNA/都打开拒绝档） */
#define PAR_ROW_BANDMENU 5 /* 设备参数·波段菜单样式（§17.23；插末尾不动现有行号惯例） */
#define PAR_ROW_DBG 6      /* 设备参数·调试信息（2026-11-03：开=左下角内存浮窗） */
#define PAR_ROW_WIFIPWR 7  /* 设备参数·无线功率（docs/无线功率设置方案.md v1.1：高15/中11/低7dBm） */
#define PAR_ROW_RC 8       /* 设备参数·远程控制（docs/远程控制方案.md v1.2：开/关，默认关） */
#define PAR_ROW_AMP 9      /* 设备参数·功放控制（docs/功放AB-D模式控制方案.md v2/§11：D类(默认)/A/B类/自动，
                            * 三档循环；延后应用——切档落 NVS，下次功放开启序列内由 radioTask 按声源补脉冲生效） */
#define PAR_ROW_LOG 10     /* 设备参数·日志输出（docs/全局日志门方案.md：开/关直切，默认关） */
#define PAR_ROW_BACK 11    /* 日志输出行插入后顺移（互审 P1-13 惯例：撞号=返回行变功能行的焦点错位） */

/* 设置页值域（P2-1：独立 UI 枚举，BOTH 只存在于 UI 层——服务层入参是
 * CastPushProto（0..2），类型上就传不进 BOTH）。前 3 值与协议枚举同值。 */
enum : uint8_t
{
    PUSH_UI_OFF = 0,
    PUSH_UI_AP = 1,
    PUSH_UI_DL = 2,
    PUSH_UI_BOTH = 3, /* 选中=明确拒绝（资源不足，不能同时打开） */
};
static_assert(PUSH_UI_OFF == CAST_PUSH_OFF && PUSH_UI_AP == CAST_PUSH_AIRPLAY &&
                  PUSH_UI_DL == CAST_PUSH_DLNA,
              "UI 推送协议值域与服务枚举错位");

static void settings_sync_region_hint(void); /* 前置：地区弹窗确认路径使用 */

static void settings_sync_icon_hint(void)
{
    /* 外观主题页 APP_ROW_ICON 槽（renderList 直接读指针） */
    snprintf(s_iconHint, sizeof(s_iconHint), "%s", uiMenuIcons() ? "彩色图标" : "字体符号");
    s_hintTxt[APP_ROW_ICON] = s_iconHint;
}

static void settings_sync_loud_hint(void)
{
    /* 一级 ROW_A_LOUD 槽（响度对齐方案 §4.5：值变即刷，超时关闭路径天然正确）；
     * 分源独立控制方案 §3.5：独立模式尾注=「独立」 */
    if (volmap_mode() == VOLMAP_MODE_SPLIT)
        snprintf(s_loudHint, sizeof(s_loudHint), "独立");
    else
        snprintf(s_loudHint, sizeof(s_loudHint), "网收 %ddB", (int)volmap_net_trim());
    s_hintTxt[ROW_A_LOUD] = s_loudHint;
}

static void settings_sync_font_hint(void)
{
    /* 外观主题页 APP_ROW_FONT 槽 */
    snprintf(s_fontHint, sizeof(s_fontHint), "%s", uiFontBig() ? "大字" : "标准");
    s_hintTxt[APP_ROW_FONT] = s_fontHint;
}

static void settings_sync_region_hint(void)
{
    /* 设备参数页 PAR_ROW_REGION 槽（§28：值列=当前地区名；region 为 RadioRegionId） */
    static const char *RN[] = {"默认", "中国", "欧洲", "日本", "美国", "俄国"};
    uint8_t rg = radio_region_get();
    const char *n = "默认";
    if (rg != 0xFF && rg >= 1 && rg < 6)
        n = RN[rg];
    snprintf(s_regionHint, sizeof(s_regionHint), "%s", n);
    s_hintTxt[PAR_ROW_REGION] = s_regionHint;
}

static void settings_sync_boot_hint(void)
{
    /* 一级 ROW_A_BOOT 槽（开机默认方案 §5） */
    static const char *N[] = {"主菜单", "日历", "收音机", "网收"};
    uint8_t v = disp_bootpage();
    snprintf(s_bootHint, sizeof(s_bootHint), "%s", N[v > 3 ? 0 : v]);
    s_hintTxt[ROW_A_BOOT] = s_bootHint;
}

static void settings_sync_net_hint(void)
{
    /* 设备参数页 PAR_ROW_NET 槽（六项优化方案 §B；关态 bootpage=3 已被读取侧钳 0，boot hint 天然自洽） */
    snprintf(s_netHint, sizeof(s_netHint), "%s", disp_netradio() ? "开" : "关");
    s_hintTxt[PAR_ROW_NET] = s_netHint;
}

/* settings_reskin 已删（2026-11-08 互审 P2-1：唯一调用点=颜色主题直切循环，该直切
 * 已改二级选择列表页 skinPickPage——换肤经切页重建天然重着色，本函数成死代码） */

static void settings_sync_skin_hint(void)
{
    /* 外观主题页 APP_ROW_SKIN 槽（风格统一方案 P2；4..8=LCD 单色肤 2026-10-26 定稿：
     * 墨玉/缥青/宣纸/琥珀夜/荧翠夜，docs/老式液晶主题方案.md；名单=SKIN_NAMES 单一真源） */
    uint8_t v = disp_skin();
    snprintf(s_skinHint, sizeof(s_skinHint), "%s", SKIN_NAMES[v >= SKIN_N ? 0 : v]);
    s_hintTxt[APP_ROW_SKIN] = s_skinHint;
}

static void settings_sync_dial_hint(void)
{
    /* 设备参数页 PAR_ROW_DIAL 槽（拨轮格数方案：0=15格原装 4计数/格 / 1=30格半周期 2计数/格） */
    snprintf(s_dialHint, sizeof(s_dialHint), "%s", disp_dialdet() ? "30格" : "15格");
    s_hintTxt[PAR_ROW_DIAL] = s_dialHint;
}

/* 响度弹窗（暗色 150×80，照亮度弹窗骨架；响度对齐方案 §4.5；分源独立控制方案 §3.5）：
 * 旋转/HOLD ±1dB 范围 [-30,0] + 末端「独立」档（哨兵 -31）即时生效（曲线每 audio tick
 * 重算，1 tick 内可听；落档切模式并补发两源音量命令=R4 生效点）；三关闭路径
 * （短按/长按/3s 超时）统一 loudAdjClose 单一出口。 */
static void loudAdjClose(void)
{
    if (!s_lAdjOn) return;
    s_lAdjOn = false;
    if (s_lAdjTimer)
    {
        lv_timer_del(s_lAdjTimer);
        s_lAdjTimer = NULL;
    }
    if (s_lAdjPanel)
        lv_obj_set_hidden(s_lAdjPanel, true);
    settings_sync_loud_hint(); /* 尾注兜底刷（旋转路径已即时刷） */
    renderList();
    volmap_flush(); /* 确认即持久（方案 §4.2：堵 1.5s 防抖窗口断电丢值） */
}

static void ladj_timer_cb(lv_timer_t *t)
{
    /* 周期检查（200ms）：无操作 3s 到点关闭（同亮度弹窗互审 P1-1 机制） */
    if (!s_lAdjOn || lv_tick_get() - s_lAdjAtMs < ADJ_TIMEOUT_MS) return;
    s_lAdjTimer = NULL; /* 先置空：loudAdjClose 不再重复删除 */
    lv_timer_del(t);    /* 周期定时器到点自删（LVGL 支持回调内删自身） */
    loudAdjClose();
}

/* 弹窗值行/tag 刷新（分源方案 §3.5：dB 档=%ddB、独立档=「独立」；tag 随模式切换） */
static void loudAdjRefresh(void)
{
    if (s_lAdjVal)
    {
        if (s_lAdjSel == VOLMAP_LOUD_SEL_IND)
            lv_label_set_text(s_lAdjVal, "独立");
        else
            lv_label_set_text_fmt(s_lAdjVal, "%ddB", (int)s_lAdjSel);
    }
    if (s_lAdjTag)
        lv_label_set_text(s_lAdjTag, s_lAdjSel == VOLMAP_LOUD_SEL_IND ? "音量分源" : "网收响度");
}

static void loudAdjOpen(void)
{
    if (!s_lAdjPanel)
    {
        s_lAdjPanel = lv_obj_create(s_curScr);
        lv_obj_set_size(s_lAdjPanel, 150, 80);
        lv_obj_align(s_lAdjPanel, LV_ALIGN_CENTER, 0, 0);
        lv_obj_set_style_bg_color(s_lAdjPanel, lv_color_hex(uiHexPanel()), 0);
        lv_obj_set_style_bg_opa(s_lAdjPanel, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(s_lAdjPanel, UI_RADIUS_PANEL, 0);
        lv_obj_set_style_border_color(s_lAdjPanel, lv_color_hex(uiHexBrandDim()), 0);
        lv_obj_set_style_border_width(s_lAdjPanel, 2, 0);
        lv_obj_set_style_pad_all(s_lAdjPanel, 6, 0);
        lv_obj_clear_flag(s_lAdjPanel, LV_OBJ_FLAG_SCROLLABLE);
        s_lAdjTag = lv_label_create(s_lAdjPanel);
        lv_obj_set_style_text_font(s_lAdjTag, uiFontSmall(), 0); /* tag 小号：值列已 cn_24 大数字（层级，四轮） */
        lv_obj_set_style_text_color(s_lAdjTag, lv_color_hex(uiHexDim()), 0);
        lv_obj_align(s_lAdjTag, LV_ALIGN_TOP_LEFT, 0, 0);
        s_lAdjVal = lv_label_create(s_lAdjPanel);
        lv_obj_set_style_text_font(s_lAdjVal, &font_cn_22, 0);
        lv_obj_set_style_text_color(s_lAdjVal, lv_color_hex(uiHexBrand()), 0);
        lv_obj_center(s_lAdjVal);
    }
    s_lAdjOn = true;
    s_lAdjAtMs = lv_tick_get();
    /* 档位初值（分源方案 §3.5）：独立模式开窗=独立档；统一=trim 现值。
     * s_lAdjLastDb=trim 现值（独立档旋回 dB 域落点，防误触一格覆盖标定，互审 P2-2） */
    s_lAdjLastDb = volmap_net_trim();
    s_lAdjSel = (volmap_mode() == VOLMAP_MODE_SPLIT) ? VOLMAP_LOUD_SEL_IND : s_lAdjLastDb;
    loudAdjRefresh();
    lv_obj_set_hidden(s_lAdjPanel, false);
    if (s_lAdjTimer)
        lv_timer_del(s_lAdjTimer);
    s_lAdjTimer = lv_timer_create(ladj_timer_cb, 200, NULL); /* 周期检查（互审 P1-1） */
}

/* ===== §28 地区选择弹窗（180×96 三行；样式照响度弹窗，语义独立状态机） =====
 * 旋转=循环 6 地区仅预览 / 短按=下发 latest-wins 原子槽并转等待完成态（轮询
 * regionVer，4s 未变 toast 超时）/ 长按=取消 / 预览超时 6s=取消（绝不自动应用）。
 * 预告行条件化：目标 VHF 范围 ⊉ 当前 →「越界台将被移除」警示色；放宽 →「不删除电台」
 * （终审 P2-2：放宽方向写死"将移除"会吓退「切回默认」安全回退路径）。 */
static const char *regionAdjName(uint8_t id)
{
    static const char *RN[] = {"默认", "中国", "欧洲", "日本", "美国", "俄国"};
    if (id == 0xFF) return RN[0];
    if (id >= 1 && id < 6) return RN[id];
    return "?";
}

static void regionAdjVhf(uint8_t id, uint32_t *lo, uint32_t *hi)
{
    if (id == 0xFF) { *lo = 64000; *hi = 108000; return; } /* 出厂默认宽表 */
    const RadioRegionInfo &r = RADIO_REGIONS[id - RG_CN];
    *lo = r.vhfLoKhz;
    *hi = r.vhfHiKhz;
}

static void regionAdjRefresh(void)
{
    char b[28];
    lv_label_set_text(s_rAdjName, regionAdjName(s_rAdjSel));
    if (s_rAdjSel == 0xFF)
        snprintf(b, sizeof(b), "FM 64-108 / MW 9k");
    else
    {
        const RadioRegionInfo &r = RADIO_REGIONS[s_rAdjSel - RG_CN];
        snprintf(b, sizeof(b), "FM %lu-%lu / MW %uk",
                 (unsigned long)(r.vhfLoKhz / 1000),
                 (unsigned long)(r.vhfHiKhz / 1000), (unsigned)r.mwStepKhz);
    }
    lv_label_set_text(s_rAdjSpec, b);
    uint32_t curLo, curHi, newLo, newHi;
    regionAdjVhf(radio_region_get(), &curLo, &curHi);
    regionAdjVhf(s_rAdjSel, &newLo, &newHi);
    bool widen = (newLo <= curLo && newHi >= curHi);
    lv_label_set_text(s_rAdjWarn, widen ? "不删除电台" : "越界台将被移除");
    lv_obj_set_style_text_color(s_rAdjWarn, lv_color_hex(widen ? uiHexDim() : uiHexBrand()), 0);
}

static void regionAdjClose(bool applied)
{
    if (!s_rAdjOn) return;
    s_rAdjOn = false;
    if (s_rAdjTimer)
    {
        lv_timer_del(s_rAdjTimer);
        s_rAdjTimer = NULL;
    }
    if (s_rAdjPanel)
        lv_obj_set_hidden(s_rAdjPanel, true);
    if (applied)
        radio_region_request(s_rAdjSel); /* latest-wins 原子槽；完成由 regionVer 轮询带出 */
}

static void rAdj_timer_cb(lv_timer_t *t)
{
    if (!s_rAdjOn) return;
    if (s_rAdjPhase == 0)
    { /* 预览态：超时=取消（绝不自动应用） */
        if (lv_tick_get() - s_rAdjAtMs < REGION_ADJ_TIMEOUT_MS) return;
        s_rAdjTimer = NULL;
        lv_timer_del(t);
        regionAdjClose(false);
        return;
    }
    /* 等待完成态：轮询 regionVer（radioTask 异步消费原子槽） */
    RadioStatus st;
    radio_get_status(&st);
    if (st.region == s_rAdjSel && st.regionVer != s_rAdjVer0)
    {
        s_rAdjTimer = NULL;
        lv_timer_del(t);
        s_rAdjOn = false;
        if (s_rAdjPanel) lv_obj_set_hidden(s_rAdjPanel, true);
        settings_sync_region_hint();
        renderList();
        char b[24];
        snprintf(b, sizeof(b), "已切换:%s", regionAdjName(s_rAdjSel));
        showToast(b);
        return;
    }
    if (lv_tick_get() - s_rAdjAtMs > 4000)
    { /* 4s 未生效：超时提示（原子槽不会被丢弃，超时≈radioTask 假死） */
        s_rAdjTimer = NULL;
        lv_timer_del(t);
        s_rAdjOn = false;
        if (s_rAdjPanel) lv_obj_set_hidden(s_rAdjPanel, true);
        showToast("切换超时,请重试");
    }
}

static void regionAdjOpen(void)
{
    if (!s_rAdjPanel)
    {
        s_rAdjPanel = lv_obj_create(s_curScr);
        lv_obj_set_size(s_rAdjPanel, 180, 96); /* 三行余量（4 轮快审 P2-1：150×80 放不下） */
        lv_obj_align(s_rAdjPanel, LV_ALIGN_CENTER, 0, 0);
        lv_obj_set_style_bg_color(s_rAdjPanel, lv_color_hex(uiHexPanel()), 0);
        lv_obj_set_style_bg_opa(s_rAdjPanel, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(s_rAdjPanel, UI_RADIUS_PANEL, 0);
        lv_obj_set_style_border_color(s_rAdjPanel, lv_color_hex(uiHexBrandDim()), 0);
        lv_obj_set_style_border_width(s_rAdjPanel, 2, 0);
        lv_obj_set_style_pad_all(s_rAdjPanel, 6, 0);
        lv_obj_clear_flag(s_rAdjPanel, LV_OBJ_FLAG_SCROLLABLE);
        s_rAdjName = lv_label_create(s_rAdjPanel); /* 主行：地区名（cn_24） */
        lv_obj_set_style_text_font(s_rAdjName, &font_cn_22, 0);
        lv_obj_set_style_text_color(s_rAdjName, lv_color_hex(uiHexBrand()), 0);
        lv_obj_align(s_rAdjName, LV_ALIGN_TOP_MID, 0, 2);
        s_rAdjSpec = lv_label_create(s_rAdjPanel); /* 副行：制式预览（正文档） */
        lv_obj_set_style_text_font(s_rAdjSpec, uiFontBody(), 0);
        lv_obj_set_style_text_color(s_rAdjSpec, lv_color_hex(uiHexDim()), 0);
        lv_obj_align(s_rAdjSpec, LV_ALIGN_CENTER, 0, 2);
        s_rAdjWarn = lv_label_create(s_rAdjPanel); /* 预告行：条件化（正文档，颜色动态） */
        lv_obj_set_style_text_font(s_rAdjWarn, uiFontBody(), 0);
        lv_obj_align(s_rAdjWarn, LV_ALIGN_BOTTOM_MID, 0, -2);
    }
    s_rAdjOn = true;
    s_rAdjPhase = 0;
    s_rAdjAtMs = lv_tick_get();
    {
        RadioStatus st;
        radio_get_status(&st);
        s_rAdjVer0 = st.regionVer;
    }
    s_rAdjSel = radio_region_get();
    regionAdjRefresh();
    lv_obj_set_hidden(s_rAdjPanel, false);
    if (s_rAdjTimer)
        lv_timer_del(s_rAdjTimer);
    s_rAdjTimer = lv_timer_create(rAdj_timer_cb, 200, NULL);
}

/* ===== 子页返回焦点恢复（用户反馈 2026-10-11：返上一级应回原选中项，原一律归零） =====
 * 返回前登记目标行号，目标页 create 消费后复位 -1；长按 exit/go_home 不登记
 * （下次进入保持"新进入归零"语义）。收音机/网收菜单族已有 s_l1Sel/s_l1Focus 同款机制 */
static int8_t s_retSettings = -1; /* 回一级设置（settingsPage）的行号（ROW_A_*） */
static int8_t s_retWifi = -1;     /* 回 WiFi 二级（wifiSettingsPage）的行号（ROW_B_*） */

static void goSettingsBack(int row)
{
    s_retSettings = (int8_t)row;
    app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
}

static void settings_create(lv_obj_t *scr)
{
    buildScreen(scr, "设置");
    buildListTexts(ROW_A, HINT_A, ROWS_A);
    settings_sync_loud_hint();
    settings_sync_boot_hint(); /* 一级仅这两行有动态值列；组页值列随各自 create 同步（菜单排序方案 §3.1） */
    s_focus = (s_retSettings >= 0 && s_retSettings < ROWS_A) ? (int)s_retSettings : 0; /* 子页返回恢复原选中项（用户 2026-10-11） */
    s_retSettings = -1;
    s_lAdjOn = false;
    if (s_lAdjTimer) /* 旧页弹窗定时器先清（直跳同页防孤儿定时器，同 lightset_create 先例） */
    {
        lv_timer_del(s_lAdjTimer);
        s_lAdjTimer = NULL;
    }
    s_lAdjPanel = NULL; /* 旧页弹窗随 screen 销毁：指针复位防悬垂复用 */
    s_lAdjVal = NULL;
    s_lAdjTag = NULL;
    renderList();
    lv_obj_add_event_cb(scr, page_delete_cb, LV_EVENT_DELETE, NULL);
}

static void moveFocus(int8_t steps)
{
    int f = (s_focus + steps) % s_rowN;
    if (f < 0) f += s_rowN;
    s_focus = f;
}

static void settings_on_event(DialEvent ev, int8_t steps)
{
    if (s_lAdjOn)
    {
        switch (ev)
        {
        case DIAL_UP:
        case DIAL_HOLD_UP:
        case DIAL_DOWN:
        case DIAL_HOLD_DOWN:
        {
            s_lAdjAtMs = lv_tick_get();
            int8_t prev = s_lAdjSel;
            /* 独立档旋回 dB 域落 s_lAdjLastDb（开窗时 trim 现值）——不落 −30，
             * 防误触一格覆盖用户标定（互审 P2-2）；其余档位走纯函数步进（双向钳位） */
            int8_t sel = (prev == VOLMAP_LOUD_SEL_IND && steps > 0)
                             ? s_lAdjLastDb
                             : volmap_loud_sel_step(prev, steps);
            if (sel == prev) break; /* 端点连转档位未变：不重复应用（写放大/噪声控制） */
            s_lAdjSel = sel;
            if (volmap_mode() != (sel == VOLMAP_LOUD_SEL_IND ? VOLMAP_MODE_SPLIT
                                                             : VOLMAP_MODE_UNIFIED))
            {
                /* 落档切模式（R4 即转即生效）+补发两源音量命令（互审 P1-1：在播链路
                 * 立即跟随，不等下次进页；两命令无 pageActive 门，设置页可安全投递） */
                volmap_set_mode(sel == VOLMAP_LOUD_SEL_IND ? VOLMAP_MODE_SPLIT
                                                           : VOLMAP_MODE_UNIFIED);
                radio_cmd_volume(volmap_get_radio());
                netradio_cmd_volume(volmap_get_net());
            }
            if (sel != VOLMAP_LOUD_SEL_IND)
                volmap_set_net_trim(sel); /* 即时生效（响度方案 §4.2：下一 audio tick 可听） */
            settings_sync_loud_hint();    /* 值变即刷尾注（超时路径天然正确，互审 P1-1） */
            loudAdjRefresh();             /* 值行/tag 随档位（分源方案 §3.5） */
            break;
        }
        case DIAL_CLICK:
        case DIAL_LONG_PRESS:
            loudAdjClose(); /* 短按/长按同确认（方案 §4.5） */
            break;
        default:
            break;
        }
        return;
    }

    switch (ev)
    {
    case DIAL_UP:
    case DIAL_HOLD_UP:
    case DIAL_DOWN:
    case DIAL_HOLD_DOWN:
        moveFocus(steps);
        renderList();
        break;
    case DIAL_CLICK:
        /* 行号全具名（菜单排序方案 v1.1 §3.1，互审 P2-3）；图标/字体/配色/拨轮/
         * 广播地区/网收功能的执行体已随「外观主题」「设备参数」两组页迁移 */
        if (s_focus == ROW_A_WIFI)
            app_ui_go(&wifiSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (s_focus == ROW_A_LIGHT)
            app_ui_go(&lightSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (s_focus == ROW_A_SLEEP)
            app_ui_go(&sleepSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (s_focus == ROW_A_LOUD)
            loudAdjOpen(); /* 响度设置弹窗（响度对齐方案 §4.5；单项直达不开二级页） */
        else if (s_focus == ROW_A_ALARM)
            app_ui_go(&alarmSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (s_focus == ROW_A_BOOT)
            app_ui_go(&bootSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); /* 开机默认（开机默认方案 §2） */
        else if (s_focus == ROW_A_APPEAR)
            app_ui_go(&appearanceSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); /* 外观主题组页 */
        else if (s_focus == ROW_A_PARAM)
            app_ui_go(&paramSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); /* 设备参数组页 */
        else if (s_focus == ROW_A_OTA)
            app_ui_go(&otaSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (s_focus == ROW_A_ABOUT)
            app_ui_go(&aboutPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else
            app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250); /* ROW_A_BACK=返回 */
        break;
    case DIAL_LONG_PRESS:
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
        break;
    default:
        break;
    }
}

/* ===== 二级：外观主题（菜单排序方案 v1.1 §3.1：颜色主题/图标风格/字体大小三直切收编；
 * 交互语义原样：短按循环+值列现值，字体大小档位切换设置页自身即时重排） ===== */
static const char *ROW_APPEAR[] = {"颜色主题", "图标风格", "字体大小", "返回"};
static const char *HINT_APPEAR[] = {NULL, NULL, NULL, ""}; /* 前三行动态值列（sync 函数写槽） */
#define ROWS_APPEAR (int)(sizeof(ROW_APPEAR) / sizeof(ROW_APPEAR[0]))
static_assert(sizeof(HINT_APPEAR) / sizeof(HINT_APPEAR[0]) == ROWS_APPEAR, "ROW_APPEAR/HINT_APPEAR rows mismatch");

static void appear_create(lv_obj_t *scr)
{
    buildScreen(scr, "外观主题");
    buildListTexts(ROW_APPEAR, HINT_APPEAR, ROWS_APPEAR);
    settings_sync_skin_hint();
    settings_sync_icon_hint();
    settings_sync_font_hint();
    s_focus = 0;
    renderList();
    lv_obj_add_event_cb(scr, page_delete_cb, LV_EVENT_DELETE, NULL);
}

static void appear_on_event(DialEvent ev, int8_t steps)
{
    switch (ev)
    {
    case DIAL_UP:
    case DIAL_HOLD_UP:
    case DIAL_DOWN:
    case DIAL_HOLD_DOWN:
        moveFocus(steps);
        renderList();
        break;
    case DIAL_CLICK:
        if (s_focus == APP_ROW_SKIN)
        {
            /* 颜色主题（原「配色」，U5）：二级选择列表页（用户 2026-11-08：直切循环
             * 改为进列表直接选，方案 docs/设置亮度值显示与颜色主题二级菜单方案.md §3.2） */
            app_ui_go(&skinPickPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        }
        else if (s_focus == APP_ROW_ICON)
        {
            /* 图标风格：短按循环切换（0 字体/1 彩色），NVS 记忆；回主菜单重建生效 */
            uint8_t next = uiMenuIcons() ? 0 : 1;
            uiMenuIconsSet(next);
            settings_sync_icon_hint();
            renderList();
            showToast(next ? "已切换:彩色图标" : "已切换:字体符号");
        }
        else if (s_focus == APP_ROW_FONT)
        {
            /* 字体大小：标准/大字两档（docs/字体大小切换方案.md §4.2）。
             * 设置页自身即时重排（relayout 字体+几何防"大盒装小字"）；其余页面
             * 回主菜单重建生效；toast 保持 cn_14（方案定案，防既有长文案超带） */
            uint8_t next = uiFontBig() ? 0 : 1;
            disp_set_uifont(next);
            settings_sync_font_hint();
            settingsRelayoutList();
            renderList();
            showToast(next ? "已切换:大字" : "已切换:标准");
        }
        else
            goSettingsBack(ROW_A_APPEAR); /* 回一级并恢复原选中行（用户 2026-10-11） */
        break;
    case DIAL_LONG_PRESS:
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
        break;
    default:
        break;
    }
}

/* ===== 二级：设备参数（菜单排序方案 v1.1 §3.1：拨轮格数/广播地区/网收功能收编；
 * 广播地区仍走 §28 弹窗（regionAdjOpen，机制原样），网收开关分支不再回写一级
 * boot 槽（互审 P2-4：本页不可见，回一级 create 天然重 sync） ===== */
static const char *ROW_PARAM[] = {"拨轮格数", "广播地区", "网收功能", "按键设置", "推送协议", "波段菜单样式", "调试信息", "无线功率", "远程控制", "功放控制", "日志输出", "返回"};
static const char *HINT_PARAM[] = {NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, ""}; /* [5]=动态值列（互审 P1-4：写字面量=三值同显） */
#define ROWS_PARAM (int)(sizeof(ROW_PARAM) / sizeof(ROW_PARAM[0]))
static_assert(sizeof(HINT_PARAM) / sizeof(HINT_PARAM[0]) == ROWS_PARAM, "ROW_PARAM/HINT_PARAM rows mismatch");
static_assert(ROWS_PARAM <= LIST_MAX_ROWS,
              "ROW_PARAM 超 LIST_MAX_ROWS：须扩宏（s_text/s_hintTxt 数组同步；与一级 ROWS_A 护栏对齐）");

/* 物理按键值列（「可配置/未接」；引脚全 -1=未接，页面仍可进可配）。
 * 三级页焦点恢复变量在此前置（keyset/keysel 段与 param_create 共用） */
static char s_keyPHint[12] = "可配置";
static int s_keyCfgIdx = 0;    /* 正在配置的事件位（0..11，行号即位号） */
static int s_retKeyRow = -1;   /* keyset 焦点恢复（keysel 返回） */
static int s_retParamRow = -1; /* param 焦点恢复（keyset 返回） */
static void settings_sync_keyp_hint(void)
{
    snprintf(s_keyPHint, sizeof(s_keyPHint), "%s", hwKeysPresent() ? "可配置" : "未接");
    s_hintTxt[PAR_ROW_KEY] = s_keyPHint;
}

/* 推送协议值列（§7.24 三声源：关闭/AirPlay/DLNA；都打开仅 UI 值域占位不落盘） */
static char s_pushHint[12] = "关闭";
/* 短按循环的候选位（0=关 1=AirPlay 2=DLNA 3=都打开[拒绝]）。页内局部量：
 * 页面重建即按当前值重算，不做持久化——值列永远显示真实生效值。
 * s_pushLastCur=上次看到的生效值：外部改变/切换失败后自动重锚，防「卡在拒绝档」。 */
static uint8_t s_pushNext = 0;
static uint8_t s_pushLastCur = 0;
/* 已选 AirPlay 行首击旗（窗口方案 v1.3 §8 入口 A「已选再按=开窗/续期」补实现，
 * 2026-11-07 用户报「协议是 AirPlay 手机推不上」：真凶=窗口未开+循环无直达开窗
 * 入口——再按=切 DLNA。现语义=进本行后首击开窗/续期，再击才循环切走（切走路径
 * 保留）。进页/离行/外部改变时复位。 */
static const char *pushProtoName(uint8_t v)
{
    return v == CAST_PUSH_AIRPLAY ? "AirPlay" : v == CAST_PUSH_DLNA ? "DLNA" : "关闭";
}
static void settings_sync_push_hint(void)
{
    snprintf(s_pushHint, sizeof(s_pushHint), "%s", pushProtoName((uint8_t)cast_push_proto_get()));
    s_hintTxt[PAR_ROW_PUSH] = s_pushHint;
}

/* 波段菜单样式值列（§17.23：0=轮盘 1=条带 2=自动默认） */
static char s_bandMenuHint[8] = "自动";
static void settings_sync_bandmenu_hint(void)
{
    uint8_t v = disp_bandmenu();
    snprintf(s_bandMenuHint, sizeof(s_bandMenuHint), "%s", v == 0 ? "轮盘" : v == 1 ? "条带" : "自动");
    s_hintTxt[PAR_ROW_BANDMENU] = s_bandMenuHint;
}

/* 调试信息值列（2026-11-03：0=关（默认）/1=开；开=左下角内存浮窗） */
static char s_dbgmemHint[4] = "关";
static void settings_sync_dbgmem_hint(void)
{
    snprintf(s_dbgmemHint, sizeof(s_dbgmemHint), "%s", disp_dbgmem() ? "开" : "关");
    s_hintTxt[PAR_ROW_DBG] = s_dbgmemHint;
}

/* 无线功率值列（docs/无线功率设置方案.md v1.1：0=高15dBm(默认)/1=中11dBm/2=低7dBm；
 * 0xFF=NVS 读失败（不干预，值列按默认高档显示——读失败极罕见且不改变实际 20dBm 行为） */
static char s_wifiPwrHint[8] = "高";
static void settings_sync_wifipwr_hint(void)
{
    uint8_t v = disp_wifipwr();
    snprintf(s_wifiPwrHint, sizeof(s_wifiPwrHint), "%s", v == 1 ? "中" : v == 2 ? "低" : "高");
    s_hintTxt[PAR_ROW_WIFIPWR] = s_wifiPwrHint;
}

/* 远程控制值列（docs/远程控制方案.md v1.2：0=关（默认）/1=开） */
static char s_rcHint[4] = "关";
static void settings_sync_rc_hint(void)
{
    snprintf(s_rcHint, sizeof(s_rcHint), "%s", disp_rc() ? "开" : "关");
    s_hintTxt[PAR_ROW_RC] = s_rcHint;
}

/* 功放控制值列（docs/功放AB-D模式控制方案.md v2/§11：0=D类（默认）/1=A/B类/2=自动） */
static char s_ampHint[8] = "D类";
static void settings_sync_amp_hint(void)
{
    uint8_t v = disp_ampmode();
    snprintf(s_ampHint, sizeof(s_ampHint), "%s", v == 1 ? "A/B类" : v == 2 ? "自动" : "D类");
    s_hintTxt[PAR_ROW_AMP] = s_ampHint;
}

/* 日志输出值列（docs/全局日志门方案.md：默认关=串口宏短路+esp_log 压 ERROR（保留
 * 错误级取证底线）；开=全量恢复。NVS=loggate/on；旁路 ~log1/0/?） */
static char s_logHint[4] = "关";
static void settings_sync_log_hint(void)
{
    snprintf(s_logHint, sizeof(s_logHint), "%s", logGateOn() ? "开" : "关");
    s_hintTxt[PAR_ROW_LOG] = s_logHint;
}

static void param_create(lv_obj_t *scr)
{
    buildScreen(scr, "设备参数");
    buildListTexts(ROW_PARAM, HINT_PARAM, ROWS_PARAM);
    settings_sync_dial_hint();
    settings_sync_region_hint();
    settings_sync_net_hint();
    settings_sync_keyp_hint();
    settings_sync_push_hint();
    settings_sync_bandmenu_hint();
    settings_sync_dbgmem_hint();
    settings_sync_wifipwr_hint();
    settings_sync_rc_hint();
    settings_sync_amp_hint();
    settings_sync_log_hint();
    /* 短按候选位按当前生效值起步（关→AP→DL→都打开[拒绝]→关） */
    s_pushLastCur = (uint8_t)cast_push_proto_get();
    s_pushNext = (uint8_t)((s_pushLastCur + 1) & 3);
    s_focus = (s_retParamRow >= 0 && s_retParamRow < ROWS_PARAM) ? s_retParamRow : 0; /* 三级页返回恢复焦点 */
    s_retParamRow = -1;
    renderList();
    lv_obj_add_event_cb(scr, page_delete_cb, LV_EVENT_DELETE, NULL);
}

static void param_on_event(DialEvent ev, int8_t steps)
{
    if (s_rAdjOn)
    {
        /* §28 地区弹窗事件链（菜单排序方案 v1.1 §3.1：弹窗宿主随「设备参数」组页迁移——
         * 弹窗从本页打开，事件必须由本页消费，留在 settings_on_event 会让旋转落到组页行） */
        static const uint8_t SEQ[6] = {0xFF, 1, 2, 3, 4, 5}; /* 默认/中国/欧洲/日本/美国/俄国 */
        int idx = 0;
        for (int i = 0; i < 6; i++)
            if (SEQ[i] == s_rAdjSel) { idx = i; break; }
        switch (ev)
        {
        case DIAL_UP:
        case DIAL_HOLD_UP:
        case DIAL_DOWN:
        case DIAL_HOLD_DOWN:
            s_rAdjAtMs = lv_tick_get(); /* 操作刷新预览超时窗 */
            idx = (idx + (steps > 0 ? 1 : -1) + 6) % 6;
            s_rAdjSel = SEQ[idx];
            regionAdjRefresh();
            break;
        case DIAL_CLICK:
            s_rAdjPhase = 1; /* 转等待完成态（面板隐藏，timer 继续轮询 regionVer） */
            s_rAdjAtMs = lv_tick_get();
            if (s_rAdjPanel) lv_obj_set_hidden(s_rAdjPanel, true);
            radio_region_request(s_rAdjSel);
            break;
        case DIAL_LONG_PRESS:
            regionAdjClose(false); /* 长按=取消（设置页全局语义不变） */
            break;
        default:
            break;
        }
        return;
    }

    switch (ev)
    {
    case DIAL_UP:
    case DIAL_HOLD_UP:
    case DIAL_DOWN:
    case DIAL_HOLD_DOWN:
        /* 离开「推送协议」行即复位尝试位（P1-2：隔行返回后不得延续拒绝档） */
        if (s_focus == PAR_ROW_PUSH)
        {
            s_pushLastCur = (uint8_t)cast_push_proto_get();
            s_pushNext = (uint8_t)((s_pushLastCur + 1) & 3);
        }
        moveFocus(steps);
        renderList();
        break;
    case DIAL_CLICK:
        if (s_focus == PAR_ROW_DIAL)
        {
            /* 拨轮格数（docs/设置菜单扩展与全局音量方案.md §拨轮格数）：15格=原装直通
             * （4 计数/格，如 SIQ-02FVS3）/ 30格=半周期件（2 计数/格，如 EC11B15202AA，
             * 15脉冲/30定位）。短按循环切换；uiDialDetSet 即时生效（本设置切完立刻用
             * 拨轮本身验证，不等重启）；NVS 记忆开机恢复 */
            uint8_t next = disp_dialdet() ? 0 : 1;
            disp_set_dialdet(next);
            uiDialDetSet(next);
            settings_sync_dial_hint();
            renderList();
            showToast(next ? "已切换:30格" : "已切换:15格");
        }
        else if (s_focus == PAR_ROW_REGION)
            regionAdjOpen(); /* §28 广播地区弹窗（预览/确认机制原样随迁） */
        else if (s_focus == PAR_ROW_NET)
        {
            /* 网收功能开关（六项优化方案 §B）：直切即时落 NVS；主菜单/轮盘/开机默认
             * 网收项在下次页面 create 时收敛（关态 bootpage=3 读取侧已钳 0） */
            uint8_t next = disp_netradio() ? 0 : 1;
            disp_set_netradio(next);
            settings_sync_net_hint();
            renderList();
            showToast(next ? "网收已开启" : "网收已关闭");
        }
        else if (s_focus == PAR_ROW_KEY)
        {
            /* 物理按键绑定配置（物理按键与收藏方案 §7.2）：进三级页（12 事件位）。
             * 引脚未配置（旧板）仍可进可配——配置先于硬件落地 */
            s_retKeyRow = -1;
            app_ui_go(&keySettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        }
        else if (s_focus == PAR_ROW_PUSH)
        {
            /* §7.24 推送协议单选（三声源目标）：短按按候选位循环
             * 关→AirPlay→DLNA→「都打开」→关。第 4 位是值域占位：选中即明确拒绝
             * （资源不足，不能同时打开），不调用 cast_set_push_proto、不落盘，候选位
             * 继续前进到「关闭」——保证不会卡在拒绝档。切换即时生效：旧协议由
             * CastSvc tick 先收会话再停栈，新协议下一拍过门后 start。
             * （章程模型 M：AirPlay=侦听常驻，选中即可推——无开窗动作，
             * 2.24.7 的「首击开窗」随窗口机制退役。） */
            uint8_t curNow = (uint8_t)cast_push_proto_get();
            if (curNow != s_pushLastCur)
            {
                /* 外部改变（另页/迁移/切换失败回滚）：尝试位重锚到「当前值+1」 */
                s_pushLastCur = curNow;
                s_pushNext = (uint8_t)((curNow + 1) & 3);
            }
            uint8_t attempt = s_pushNext;
            s_pushNext = cast_push_cycle_next(attempt);
            CastPushProto cur = cast_push_proto_get();
            if (!cast_push_cycle_accept(attempt))
            {
                showToastWarn("目前设备资源不足，不能同时打开\n（后续换芯片后再支持）");
                break;
            }
            bool sess = (cur == CAST_PUSH_AIRPLAY) ? cast_airplay_session_active()
                      : (cur == CAST_PUSH_DLNA)  ? cast_dlna_session_active()
                                                 : false;
            bool applied = cast_set_push_proto(
                (CastPushProto)cast_push_cycle_apply((uint8_t)cur, attempt));
            s_pushLastCur = (uint8_t)cast_push_proto_get();
            settings_sync_push_hint();
            renderList();
            if (!applied)
            {
                /* P0-3：单键 NVS 写失败=状态未变；尝试位重锚，toast 明确失败 */
                s_pushNext = (uint8_t)((s_pushLastCur + 1) & 3);
                showToast("保存失败，请重试");
            }
            else if (attempt == CAST_PUSH_AIRPLAY)
            {
                /* 章程模型（M）：侦听常驻=选到 AirPlay 即可推（无开窗动作；
                 * 2.24.7 的「选到开窗」随窗口机制退役） */
                showToast("已切换:AirPlay");
            }
            else if (sess)
                showToast("正在断开旧会话…"); /* 会话活跃：先预告（停栈由 tick 异步完成） */
            else
                showToast(attempt == CAST_PUSH_OFF ? "已切换:关闭" : "已切换:DLNA");
        }
        else if (s_focus == PAR_ROW_BANDMENU)
        {
            /* 波段菜单样式（§17.23）：轮盘→条带→自动循环，直切落 NVS 即时生效
             * （网收开关 PAR_ROW_NET 同款交互；无二次确认——样式切换零破坏性） */
            uint8_t next = (uint8_t)((disp_bandmenu() + 1) % 3);
            disp_set_bandmenu(next);
            settings_sync_bandmenu_hint();
            renderList();
            showToast(next == 0 ? "已切换:轮盘" : next == 1 ? "已切换:条带" : "已切换:自动");
        }
        else if (s_focus == PAR_ROW_DBG)
        {
            /* 调试信息（2026-11-03）：开=左下角内存浮窗（UiMemOverlay，lv_layer_top 跨页
             * 常显），关=立即销毁（不建对象/不建 timer）。直切落 NVS，即时生效，无确认。 */
            uint8_t next = disp_dbgmem() ? 0 : 1;
            disp_set_dbgmem(next);
            uiMemOverlaySetEnabled(next != 0);
            settings_sync_dbgmem_hint();
            renderList();
            showToast(next ? "调试信息已开启" : "调试信息已关闭");
        }
        else if (s_focus == PAR_ROW_WIFIPWR)
        {
            /* 无线功率（docs/无线功率设置方案.md v1.1）：高15/中11/低7dBm 三档循环，直切落 NVS；
             * 即时生效——wifiTxPowerApply 内部判 WiFi 已 started 才写（未开射频时静默跳过，
             * 下次 begin 由 funnel 兜底），功率设置失败不阻塞任何业务 */
            uint8_t next = (uint8_t)((disp_wifipwr() + 1) % 3);
            disp_set_wifipwr(next);
            wifiTxPowerApply();
            settings_sync_wifipwr_hint();
            renderList();
            showToast(next == 0 ? "已切换:高" : next == 1 ? "已切换:中" : "已切换:低");
        }
        else if (s_focus == PAR_ROW_RC)
        {
            /* 远程控制（docs/远程控制方案.md v1.2）：直切落 NVS 即时生效——开=置
             * WIFI_HOLD_RC+建 rcTask/执行器 timer（rcTask 内自等 WiFi 后监听 8123），
             * 关=清 hold+rcTask 自拆释放全部内存（无任务/无监听）。默认关。
             * 首开时 WiFi 未连由执行器 ensure（wifiPrioKick 5s 退避）拉起，无需手动配网 */
            uint8_t next = disp_rc() ? 0 : 1;
            rc_apply_enabled(next != 0);
            settings_sync_rc_hint();
            renderList();
            showToast(next ? "远程控制已开启" : "远程控制已关闭");
        }
        else if (s_focus == PAR_ROW_AMP)
        {
            /* 功放控制（docs/功放AB-D模式控制方案.md v2/§11，2026-11-05，v3 增自动档 11-08）：
             * D类→A/B类→自动→D类 三档循环直切落 NVS；**延后应用**（互审 P0-1 定案）：
             * UI 上下文**不发脉冲、不碰 IO3/IO10**（IO3 是 extMuteApplyLevel 账本脚，直写会被
             * 旧账写回；IO3 开态边沿=x1 实锤咔哒）。下次功放开启序列内由 radioTask 的
             * ampModeEnsure 按挂点声源补脉冲生效（自动档=FM 域→AB、网收/推送→D）——toast 明说 */
            uint8_t next = (uint8_t)((disp_ampmode() + 1) % 3);
            disp_set_ampmode(next);
            settings_sync_amp_hint();
            renderList();
            showToast(next == 0 ? "已切换:D类(下次播放生效)"
                       : next == 1 ? "已切换:A/B类(下次播放生效)"
                                   : "已切换:自动(下次播放生效)");
        }
        else if (s_focus == PAR_ROW_LOG)
        {
            /* 日志输出（docs/全局日志门方案.md，2.26.13）：直切落 NVS 即时生效——
             * 关=Serial 调用点宏短路（734 处）+esp_log 压 ERROR（保留错误级取证
             * 底线）；开=全量恢复。默认关（2026-11-12 用户拍板）。旁路 ~log 免 UI。
             * 注意：本行 toast 走 showToast（LVGL）不受门影响；门只管串口与 esp_log */
            bool next = !logGateOn();
            logGateSet(next);
            settings_sync_log_hint();
            renderList();
            showToast(next ? "日志输出已开启" : "日志输出已关闭");
        }
        else if (s_focus == PAR_ROW_BACK)
            goSettingsBack(ROW_A_PARAM); /* 回一级并恢复原选中行（用户 2026-10-11） */
        break;
    case DIAL_LONG_PRESS:
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
        break;
    default:
        break;
    }
}

/* ===== 三级：按键设置（docs/物理按键与全场景绑定方案.md §10.1） =====
 * 14 行 = 4 键 × 单击/双击/长按（12 槽）+「恢复默认」+「返回」。
 * 值列 = 该槽的【全局值】（用户全局覆盖优先，否则出厂全局默认）——稳定可预期：
 * 在设置页看到的永远是"全局值"，不随所在页面跳变；上下文相关的值在四级页按范围查看。
 * ※ 标记 = 该槽在别的上下文被单独改过（提示"还有别的场景被改过"）。
 * 键4 三行标注（中键）= 它就是拨轮中键（改绑会夺走该手势原有能力）。
 * 吞键钩子：配置期间按实体键不触发真实动作（互审 P1-6）。 */
static const char *ROW_KEYSET[] = {
    "键1·单击", "键1·双击", "键1·长按",
    "键2·单击", "键2·双击", "键2·长按",
    "键3·单击", "键3·双击", "键3·长按",
    "键4·单击(中键)", "键4·双击(中键)", "键4·长按(中键)",
    "恢复默认", "返回"};
#define KEYSET_ROWS_N (int)(sizeof(ROW_KEYSET) / sizeof(ROW_KEYSET[0]))
#define KEYSET_ROW_RESET (KEYSET_ROWS_N - 2)
#define KEYSET_ROW_BACK (KEYSET_ROWS_N - 1)
static_assert(KEYSET_ROWS_N <= LIST_MAX_ROWS, "ROW_KEYSET 超 LIST_MAX_ROWS");
/* s_keyCfgIdx/s_retKeyRow/s_retParamRow 声明已前置至 param 段（param_create 共用） */

static bool keySwallow(uint8_t act) { (void)act; return true; } /* 吞键钩子（见上注） */

/* 当前配置范围（三级页进入四级页时置全局；四级页范围窗可切） */
static uint8_t s_keyScope = CTX_GLOBAL;

/* 三级「恢复默认」两段确认（照项目既有"再按一次确认"范式） */
static bool s_keyResetArmed = false;
static uint32_t s_keyResetAtMs = 0;

static void keyset_refreshRows(void)
{
    for (int i = 0; i < KEYSET_ROW_RESET; i++)
    {
        uint8_t key = (uint8_t)(i / 3 + 1);
        uint8_t g = (uint8_t)(i % 3);
        if (hwKeysSlotHasAnyOverride(key, (KeyGesture)g))
            snprintf(s_text[i], sizeof(s_text[0]), "%s ※", ROW_KEYSET[i]);
        else
            snprintf(s_text[i], sizeof(s_text[0]), "%s", ROW_KEYSET[i]);
        uint8_t act = hwKeysGlobalAct(key, (KeyGesture)g);
        s_hintTxt[i] = KEY_ACT_NAMES[act < KA_COUNT ? act : KA_NONE];
    }
    snprintf(s_text[KEYSET_ROW_RESET], sizeof(s_text[0]), "%s", ROW_KEYSET[KEYSET_ROW_RESET]);
    s_hintTxt[KEYSET_ROW_RESET] = "清除全部自定义";
    snprintf(s_text[KEYSET_ROW_BACK], sizeof(s_text[0]), "%s", ROW_KEYSET[KEYSET_ROW_BACK]);
    s_hintTxt[KEYSET_ROW_BACK] = "";
    s_rowN = KEYSET_ROWS_N;
}

static void keyset_create(lv_obj_t *scr)
{
    buildScreen(scr, "按键设置");
    keyset_refreshRows();
    s_focus = (s_retKeyRow >= 0 && s_retKeyRow < KEYSET_ROWS_N) ? s_retKeyRow : 0;
    s_retKeyRow = -1;
    s_keyResetArmed = false;
    renderList();
    lv_obj_add_event_cb(scr, page_delete_cb, LV_EVENT_DELETE, NULL);
}

static void keyset_on_event(DialEvent ev, int8_t steps)
{
    switch (ev)
    {
    case DIAL_UP:
    case DIAL_HOLD_UP:
    case DIAL_DOWN:
    case DIAL_HOLD_DOWN:
        moveFocus(steps);
        renderList();
        break;
    case DIAL_CLICK:
        if (s_focus == KEYSET_ROW_BACK)
        {
            s_retParamRow = PAR_ROW_KEY; /* 回设备参数页并恢复「按键设置」行焦点 */
            app_ui_go(&paramSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        }
        else if (s_focus == KEYSET_ROW_RESET)
        {
            if (s_keyResetArmed && lv_tick_get() - s_keyResetAtMs > CONFIRM_WINDOW_MS)
                s_keyResetArmed = false; /* 确认窗超时：本次短按视为重新武装 */
            if (s_keyResetArmed)
            {
                hwKeysClearAll(); /* 全表回出厂上下文默认 */
                s_keyResetArmed = false;
                showToast("已恢复出厂默认");
                keyset_refreshRows(); /* 值列/※ 标记刷新（不重建屏） */
                renderList();
            }
            else
            {
                s_keyResetArmed = true;
                s_keyResetAtMs = lv_tick_get();
                snprintf(s_text[KEYSET_ROW_RESET], sizeof(s_text[0]), "再按一次确认清除");
                renderList();
            }
        }
        else
        {
            s_keyCfgIdx = s_focus;
            s_keyScope = CTX_GLOBAL; /* 范围先行：默认落在全局，用户可切到别的场景 */
            app_ui_go(&keySelPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); /* 四级键位配置 */
        }
        break;
    case DIAL_LONG_PRESS:
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
        break;
    default:
        break;
    }
}

/* ===== 四级：键位配置（作用范围 + 过滤后的动作候选；docs/物理按键与全场景绑定方案.md §10.2） =====
 * 行0 = 作用范围（短按弹范围选择窗）；行1..N = 该范围【允许】的动作（掩码过滤，
 * 星标 = 该格当前生效值）；末两行 = 恢复默认（本范围）/ 返回。
 * **候选按范围过滤**：不适用的动作根本不出现（如「上一个类别」只在网收范围可见），
 * 用户不会绑出"到处都不生效"的动作。 */
static int s_keyActRows = 0;            /* 候选动作行数（动作行 id 映射表） */
static uint8_t s_keyActIds[LIST_MAX_ROWS];

static void keysel_refresh(void)
{
    uint8_t key = (uint8_t)(s_keyCfgIdx / 3 + 1);
    uint8_t g = (uint8_t)(s_keyCfgIdx % 3);
    uint8_t cur = hwKeysResolveAct(s_keyScope, key, (KeyGesture)g, NULL);
    int n = 0;
    snprintf(s_text[n], sizeof(s_text[0]), "作用范围");
    s_hintTxt[n] = hwKeysCtxName(s_keyScope);
    n++;
    uint32_t mask = hwKeysScopeMask(s_keyScope);
    s_keyActRows = 0;
    for (int a = 0; a < KA_COUNT; a++)
    {
        if (a != KA_NONE && (mask & (1u << (unsigned)a)) == 0) continue; /* 范围外动作不出现 */
        if (n >= LIST_MAX_ROWS - 2) break;
        snprintf(s_text[n], sizeof(s_text[0]), "%s%s", KEY_ACT_NAMES[a], (cur == (uint8_t)a) ? " *" : "");
        s_hintTxt[n] = "";
        s_keyActIds[s_keyActRows] = (uint8_t)a;
        s_keyActRows++;
        n++;
    }
    snprintf(s_text[n], sizeof(s_text[0]), "恢复默认(本范围)");
    s_hintTxt[n] = "";
    n++;
    snprintf(s_text[n], sizeof(s_text[0]), "返回");
    s_hintTxt[n] = "";
    n++;
    s_rowN = n;
}

/* ---- 范围选择窗（overlay 弹窗；仿 §28 地区弹窗：旋转预览 / 短按确认 / 长按取消） ---- */
static lv_obj_t *s_scopePanel = NULL;
static lv_obj_t *s_scopeName = NULL;
static lv_obj_t *s_scopeInfo = NULL;
static lv_obj_t *s_scopeTip = NULL;
static uint8_t s_scopeSel = CTX_GLOBAL;
static bool s_scopeOpen = false;

static void scopePopupRefresh(void)
{
    if (!s_scopeName) return;
    lv_label_set_text(s_scopeName, hwKeysCtxName(s_scopeSel));
    uint8_t key = (uint8_t)(s_keyCfgIdx / 3 + 1);
    uint8_t g = (uint8_t)(s_keyCfgIdx % 3);
    uint8_t act = hwKeysResolveAct(s_scopeSel, key, (KeyGesture)g, NULL);
    char b[40];
    snprintf(b, sizeof(b), "当前:%s", KEY_ACT_NAMES[act < KA_COUNT ? act : KA_NONE]);
    lv_label_set_text(s_scopeInfo, b);
}

static void scopePopupOpen(void)
{
    if (!s_scopePanel)
    {
        s_scopePanel = lv_obj_create(s_curScr);
        lv_obj_set_size(s_scopePanel, 180, 96);
        lv_obj_align(s_scopePanel, LV_ALIGN_CENTER, 0, 0);
        lv_obj_set_style_bg_color(s_scopePanel, lv_color_hex(uiHexPanel()), 0);
        lv_obj_set_style_bg_opa(s_scopePanel, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(s_scopePanel, UI_RADIUS_PANEL, 0);
        lv_obj_set_style_border_color(s_scopePanel, lv_color_hex(uiHexBrandDim()), 0);
        lv_obj_set_style_border_width(s_scopePanel, 2, 0);
        lv_obj_set_style_pad_all(s_scopePanel, 6, 0);
        lv_obj_clear_flag(s_scopePanel, LV_OBJ_FLAG_SCROLLABLE);

        s_scopeName = lv_label_create(s_scopePanel); /* 范围名（cn_24） */
        lv_obj_set_style_text_font(s_scopeName, &font_cn_22, 0);
        lv_obj_set_style_text_color(s_scopeName, lv_color_hex(uiHexBrand()), 0);
        lv_obj_align(s_scopeName, LV_ALIGN_TOP_MID, 0, 2);

        s_scopeInfo = lv_label_create(s_scopePanel); /* 该范围当前生效值（正文档） */
        lv_obj_set_style_text_font(s_scopeInfo, uiFontBody(), 0);
        lv_obj_set_style_text_color(s_scopeInfo, lv_color_hex(uiHexDim()), 0);
        lv_obj_align(s_scopeInfo, LV_ALIGN_CENTER, 0, 2);

        s_scopeTip = lv_label_create(s_scopePanel); /* 操作提示（正文档） */
        lv_obj_set_style_text_font(s_scopeTip, uiFontBody(), 0);
        lv_obj_set_style_text_color(s_scopeTip, lv_color_hex(uiHexDim()), 0);
        lv_label_set_text(s_scopeTip, "旋转切换 短按确认");
        lv_obj_align(s_scopeTip, LV_ALIGN_BOTTOM_MID, 0, -2);
    }
    s_scopeSel = s_keyScope;
    s_scopeOpen = true;
    scopePopupRefresh();
    lv_obj_set_hidden(s_scopePanel, false);
    lv_obj_move_foreground(s_scopePanel);
}

static void scopePopupClose(void)
{
    if (!s_scopeOpen) return;
    s_scopeOpen = false;
    if (s_scopePanel) lv_obj_set_hidden(s_scopePanel, true);
}

static void keysel_create(lv_obj_t *scr)
{
    char title[24];
    snprintf(title, sizeof(title), "键%u·%s", (unsigned)(s_keyCfgIdx / 3 + 1),
             (s_keyCfgIdx % 3 == 0) ? "单击" : (s_keyCfgIdx % 3 == 1) ? "双击" : "长按");
    buildScreen(scr, title);
    keysel_refresh();
    s_focus = 0; /* 焦点默认落在「作用范围」行（范围先行） */
    renderList();
    lv_obj_add_event_cb(scr, page_delete_cb, LV_EVENT_DELETE, NULL);
}

static void keysel_on_event(DialEvent ev, int8_t steps)
{
    /* 范围窗开启时：旋转预览 / 短按确认 / 长按取消（其余吞） */
    if (s_scopeOpen)
    {
        if (ev == DIAL_UP || ev == DIAL_DOWN)
        {
            int n = (int)CTX_COUNT;
            int d = (ev == DIAL_UP) ? 1 : -1;
            s_scopeSel = (uint8_t)(((int)s_scopeSel + d + n) % n);
            scopePopupRefresh();
        }
        else if (ev == DIAL_CLICK)
        {
            s_keyScope = s_scopeSel;
            scopePopupClose();
            keysel_refresh();
            renderList();
        }
        else if (ev == DIAL_LONG_PRESS)
            scopePopupClose();
        return;
    }

    switch (ev)
    {
    case DIAL_UP:
    case DIAL_HOLD_UP:
    case DIAL_DOWN:
    case DIAL_HOLD_DOWN:
        moveFocus(steps);
        renderList();
        break;
    case DIAL_CLICK:
    {
        uint8_t key = (uint8_t)(s_keyCfgIdx / 3 + 1);
        uint8_t g = (uint8_t)(s_keyCfgIdx % 3);
        if (s_focus == 0)
        {
            scopePopupOpen(); /* 第 0 行=作用范围：弹范围窗 */
        }
        else if (s_focus >= 1 && s_focus <= s_keyActRows)
        {
            uint8_t act = s_keyActIds[s_focus - 1];
            hwKeysSetBinding(key, (KeyGesture)g, s_keyScope, act); /* 即时生效+落盘 */
            s_retKeyRow = s_keyCfgIdx;
            app_ui_go(&keySettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        }
        else if (s_focus == s_keyActRows + 1)
        {
            hwKeysSetBinding(key, (KeyGesture)g, s_keyScope, HWK_NO_OVERRIDE); /* 清本范围覆盖 */
            s_retKeyRow = s_keyCfgIdx;
            app_ui_go(&keySettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        }
        else
        {
            s_retKeyRow = s_keyCfgIdx;
            app_ui_go(&keySettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        }
        break;
    }
    case DIAL_LONG_PRESS:
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
        break;
    default:
        break;
    }
}

/* ===== 二级：Wi-Fi 设置（v1.1 结构 + v3 几何；v2.23.194 插「连接信息」行） ===== */
/* 5 行（docs/WiFi状态统一与配置交互修复方案.md §3）：清除确认行号走 ROW_B_CLEAR 具名常量，
 * 禁裸数字——插行错位曾致"短按已存网络误武装全清"（互审 P0-1 迁移清单） */
static const char *ROW_B[] = {"扫码配网", "已保存的网络", "连接信息", "清除WiFi配置", "返回"};
static const char *HINT_B[] = {"手机扫码配网", "查看 / 删除 / 优先", "IP/掩码/网关等", "清除后重启重新配网", ""};
#define ROWS_B (int)(sizeof(ROW_B) / sizeof(ROW_B[0]))
#define ROW_B_CLEAR 3 /* 「清除WiFi配置」行号（disarm/武装/分支三处共用） */
#define ROW_B_SAVED 1 /* 「已保存的网络」行号（三级返回恢复焦点用，用户 2026-10-11） */
#define ROW_B_INFO 2  /* 「连接信息」行号（连接信息页返回恢复焦点） */
static_assert(sizeof(HINT_B) / sizeof(HINT_B[0]) == ROWS_B, "ROW_B/HINT_B rows mismatch");
static bool s_confirmArmed = false;
static uint32_t s_confirmAtMs = 0;
static void prioPollCb(lv_timer_t *t);

static void disarmConfirm(void)
{
    s_confirmArmed = false;
    snprintf(s_text[ROW_B_CLEAR], sizeof(s_text[0]), "%s", ROW_B[ROW_B_CLEAR]);
}

static void wifiset_create(lv_obj_t *scr)
{
    buildScreen(scr, "WiFi设置");
    buildListTexts(ROW_B, HINT_B, ROWS_B);
    s_focus = (s_retWifi >= 0 && s_retWifi < ROWS_B) ? (int)s_retWifi : 0; /* 三级返回恢复「已保存的网络」行（用户 2026-10-11） */
    s_retWifi = -1;
    s_confirmArmed = false;
    renderList();
    lv_obj_add_event_cb(scr, page_delete_cb, LV_EVENT_DELETE, NULL);
}

static void wifiset_on_event(DialEvent ev, int8_t steps)
{
    switch (ev)
    {
    case DIAL_UP:
    case DIAL_HOLD_UP:
    case DIAL_DOWN:
    case DIAL_HOLD_DOWN:
        moveFocus(steps);
        disarmConfirm();
        renderList();
        break;
    case DIAL_CLICK:
        if (s_confirmArmed && lv_tick_get() - s_confirmAtMs > CONFIRM_WINDOW_MS)
        {
            disarmConfirm(); /* 确认窗口超时：本次短按视为重新武装 */
            renderList();
            return;
        }
        if (s_focus == 0)
        {
            app_ui_go(&wifiProvPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        }
        else if (s_focus == 1)
        {
            app_ui_go(&savedNetPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); /* 已保存的网络（WiFi设置方案 §3.3） */
        }
        else if (s_focus == ROW_B_INFO)
        {
            app_ui_go(&wifiInfoPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); /* 连接信息（§3） */
        }
        else if (s_focus == ROW_B_CLEAR)
        {
            if (!s_confirmArmed)
            {
                s_confirmArmed = true;
                s_confirmAtMs = lv_tick_get();
                snprintf(s_text[ROW_B_CLEAR], sizeof(s_text[0]), "再按一次确认清除");
                renderList();
            }
            else
            {
                wifiStoreClear(); /* 含 skip 标志：重启回首次引导（配网方案 §8.4） */
                disarmConfirm();
                showToast("已清除，重启后将重新配网");
            }
        }
        else
        {
            goSettingsBack(ROW_A_WIFI); /* 回一级并恢复原选中行（用户 2026-10-11） */
        }
        break;
    case DIAL_LONG_PRESS:
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250); /* 长按一步出设置 */
        break;
    default:
        break;
    }
}

/* ===== 三级：已保存的网络（docs/WiFi设置与已存网络方案.md §3.3） =====
 * 行列表=凭据仓实序（[0] 首行，hint「优先」）；短按网络行=设为优先+触发优先连接
 * （v2.23.194 §2.2：idx0 本就优先也触发；「已优先静默」旧定案由本需求取代）；
 * 长按网络行=删除两段确认（武装期短按/旋转=取消、超时后长按=重新武装不直接
 * 执行）；返回行与空态行长按不消费（回主菜单全局惯例）。操作后统一 savedRefreshRows
 * 重建（行文本/星标/空态同源）+焦点钳位。SSID 走 wstoreClipUtf8（27B 上限防劈字）。 */
static bool s_savedDelArmed = false;      /* 删除两段确认武装态（create 复位；无定时器不进 delete_cb） */
static uint32_t s_savedDelAtMs = 0;       /* 武装时刻（CONFIRM_WINDOW_MS 窗口） */

/* 优先连接触发+反馈（§2.2）：受理→toast 正在连接+起 300ms 轮询；
 * 拒收（他方占网）→置顶动作已完成，提示占用。 */
static void prioKickWithFeedback(void)
{
    if (wifiPrioKick())
    {
        showToast("正在连接…");
        if (!s_prioPoll)
        {
            s_prioPoll = lv_timer_create(prioPollCb, 300, NULL);
            s_prioPollOwner = s_curScr;
        }
    }
    else
    {
        showToast("网络被占用，稍后再试");
    }
}

static void prioPollCb(lv_timer_t *t)
{
    (void)t;
    WifiConnPhase p = wifiPrioPhase();
    if (p == WIFICONN_CONNECTING)
        return;
    lv_timer_del(s_prioPoll);
    s_prioPoll = NULL;
    if (p == WIFICONN_OK)
    {
        char ip[16], msg[40];
        wifiPrioResultIp(ip, sizeof(ip));
        snprintf(msg, sizeof(msg), "已连接 %s", ip);
        showToast(msg);
    }
    else
    {
        showToast("连接失败");
    }
}

static void savedRefreshRows(void)
{
    uint8_t n = wifiStoreCount();
    if (n == 0)
    {
        snprintf(s_text[0], sizeof(s_text[0]), "无已保存网络");
        s_hintTxt[0] = "";
        snprintf(s_text[1], sizeof(s_text[0]), "返回");
        s_hintTxt[1] = "";
        s_rowN = 2;
        return;
    }
    for (uint8_t i = 0; i < n; i++)
    {
        char ssid[WSTORE_SSID_MAX + 1], pass[WSTORE_PASS_MAX + 1];
        if (wifiStoreGet(i, ssid, sizeof(ssid), pass, sizeof(pass)))
            wstoreClipUtf8(s_text[i], sizeof(s_text[0]), ssid); /* 27B 整字符截断（§4.1） */
        else
            snprintf(s_text[i], sizeof(s_text[0]), "?");
        s_hintTxt[i] = (i == 0) ? "优先" : "";
    }
    snprintf(s_text[n], sizeof(s_text[0]), "返回");
    s_hintTxt[n] = "";
    s_rowN = n + 1;
}

static void savedDisarm(void)
{
    s_savedDelArmed = false;
    savedRefreshRows(); /* 武装文本「确认删除？」由仓重建还原 */
}

static void savednet_create(lv_obj_t *scr)
{
    buildScreen(scr, "已保存的网络");
    s_savedDelArmed = false;
    savedRefreshRows();
    s_focus = 0;
    renderList();
    lv_obj_add_event_cb(scr, page_delete_cb, LV_EVENT_DELETE, NULL);
}

static void savednet_on_event(DialEvent ev, int8_t steps)
{
    /* 网络行判定改按凭据数（v2.23.194 修）：旧判式 s_rowN>2 在**单凭据仓**（n=1，
     * 行表=[网络,返回]）把行0 误判成空仓提示行=短按无动作——旧语义 idx0 静默
     * 从未暴露，新功能「行0 短按=触发连接」依赖行0 可达，真机点亮此隐性 bug */
    uint8_t netN = wifiStoreCount();
    bool onNetRow = (netN > 0 && (int)s_focus < (int)netN);
    bool onBackRow = (s_focus == s_rowN - 1);
    switch (ev)
    {
    case DIAL_UP:
    case DIAL_HOLD_UP:
    case DIAL_DOWN:
    case DIAL_HOLD_DOWN:
        if (s_savedDelArmed)
            savedDisarm();
        moveFocus(steps);
        renderList();
        break;
    case DIAL_CLICK:
        if (onNetRow)
        {
            if (s_savedDelArmed)
            {
                savedDisarm(); /* 武装期短按=取消还原（§3.3 事件表） */
                renderList();
            }
            else if (s_focus != 0)
            {
                if (wifiStoreTop(s_focus))
                {
                    savedRefreshRows();
                    s_focus = 0; /* 被置顶行跳至首行，焦点随行 */
                    renderList();
                    prioKickWithFeedback(); /* 置顶+触发优先连接（§2.2） */
                }
                else
                    showToast("操作失败"); /* 置顶失败（idx 异常）：不触发连接（互审 P1-5） */
            }
            else
            {
                prioKickWithFeedback(); /* idx0 本就优先：只触发连接（v2.23.194 取代静默定案） */
            }
        }
        else if (onBackRow)
        {
            s_retWifi = ROW_B_SAVED; /* 回 WiFi 二级并恢复「已保存的网络」行（用户 2026-10-11） */
            app_ui_go(&wifiSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        }
        /* 空仓提示行：短按无动作 */
        break;
    case DIAL_LONG_PRESS:
        if (onNetRow)
        {
            if (s_savedDelArmed && lv_tick_get() - s_savedDelAtMs <= CONFIRM_WINDOW_MS)
            {
                wifiStoreDel(s_focus);
                s_savedDelArmed = false;
                savedRefreshRows();
                if (s_focus >= s_rowN) /* 焦点钳位（删末行后防无高亮，§25 电台先例） */
                    s_focus = s_rowN - 1;
                showToast("已删除");
                renderList();
            }
            else if (s_savedDelArmed)
            {
                /* 超时后长按=重新武装（不直接执行，§3.3 事件表） */
                s_savedDelAtMs = lv_tick_get();
                snprintf(s_text[s_focus], sizeof(s_text[0]), "确认删除？");
            }
            else
            {
                s_savedDelArmed = true;
                s_savedDelAtMs = lv_tick_get();
                snprintf(s_text[s_focus], sizeof(s_text[0]), "确认删除？");
                renderList();
            }
        }
        else
        {
            if (s_savedDelArmed)
                savedDisarm();
            app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250); /* 返回行/空态行：全局惯例不消费 */
        }
        break;
    default:
        break;
    }
}

/* ===== 三级：连接信息（v2.23.194 §3；docs/WiFi状态统一与配置交互修复方案.md） =====
 * 8 行只读信息页：网络名/IP地址/子网掩码/网关/主DNS/备DNS/信号/返回。
 * 值列走 s_hintTxt 指针——动态值须落在常驻缓冲（s_linkVals）；1s 轮询跟随连接态
 * 变化；未连值列 "--"、网络名 "（未连接）"。信息行短按无动作，返回行短按回二级
 * （恢复 ROW_B_INFO 焦点），长按回主页（设置页全局惯例）。
 * s_linkVals=7 信息行动态值（页面级常驻；s_hintTxt 指针落点） */
static char s_linkVals[7][24];
#define WINFO_ROWS 8
#define WINFO_BACK 7
static_assert(WINFO_ROWS <= LIST_MAX_ROWS, "连接信息行数超 LIST_MAX_ROWS");

static void linkRefreshRows(void)
{
    WifiLinkInfo li;
    wifiLinkInfo(&li);
    static const char *LBL[WINFO_ROWS - 1] = {
        "网络名", "IP地址", "子网掩码", "网关", "主DNS", "备DNS", "信号"};
    for (int i = 0; i < WINFO_ROWS - 1; i++)
    {
        snprintf(s_text[i], sizeof(s_text[0]), "%s", LBL[i]);
        s_hintTxt[i] = s_linkVals[i];
    }
    if (!li.up)
    {
        snprintf(s_linkVals[0], sizeof(s_linkVals[0]), "（未连接）");
        for (int i = 1; i < WINFO_ROWS - 1; i++)
            snprintf(s_linkVals[i], sizeof(s_linkVals[0]), "--");
    }
    else
    {
        /* SSID 最长 32B，值槽 24B：整字符安全截断（wstoreClipUtf8 同源口径） */
        wstoreClipUtf8(s_linkVals[0], sizeof(s_linkVals[0]), li.ssid);
        snprintf(s_linkVals[1], sizeof(s_linkVals[0]), "%s", li.ip);
        snprintf(s_linkVals[2], sizeof(s_linkVals[0]), "%s", li.mask);
        snprintf(s_linkVals[3], sizeof(s_linkVals[0]), "%s", li.gw);
        snprintf(s_linkVals[4], sizeof(s_linkVals[0]), "%s", li.dns1);
        snprintf(s_linkVals[5], sizeof(s_linkVals[0]), "%s", li.dns2);
        snprintf(s_linkVals[6], sizeof(s_linkVals[0]), "%ddBm 档%u", (int)li.rssi, (unsigned)li.level);
    }
    snprintf(s_text[WINFO_BACK], sizeof(s_text[0]), "返回");
    s_hintTxt[WINFO_BACK] = "";
    s_rowN = WINFO_ROWS;
}

static void linkPollCb(lv_timer_t *t)
{
    (void)t;
    linkRefreshRows();
    renderList();
}

static void wifiinfo_create(lv_obj_t *scr)
{
    buildScreen(scr, "连接信息");
    linkRefreshRows();
    s_focus = 0;
    renderList();
    if (!s_linkPoll)
    {
        s_linkPoll = lv_timer_create(linkPollCb, 1000, NULL);
        s_linkPollOwner = s_curScr;
    }
    lv_obj_add_event_cb(scr, page_delete_cb, LV_EVENT_DELETE, NULL);
}

static void wifiinfo_on_event(DialEvent ev, int8_t steps)
{
    switch (ev)
    {
    case DIAL_UP:
    case DIAL_HOLD_UP:
    case DIAL_DOWN:
    case DIAL_HOLD_DOWN:
        moveFocus(steps);
        renderList();
        break;
    case DIAL_CLICK:
        if (s_focus == WINFO_BACK)
        {
            s_retWifi = ROW_B_INFO; /* 回 WiFi 二级并恢复「连接信息」行 */
            app_ui_go(&wifiSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        }
        /* 信息行短按无动作（只读页） */
        break;
    case DIAL_LONG_PRESS:
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
        break;
    default:
        break;
    }
}

/* ===== 二级：亮度设置（当前亮度设置 + 变暗档 + 熄屏档；docs/亮度变暗方案.md §5） ===== */
static const uint16_t OFF_SEC[] = {0, 3, 5, 10, 15, 60}; /* 关/3s/5s/10s/15s/60s（用户定稿） */
static const uint16_t DIM_SEC[] = {0, 3, 5, 10, 15};     /* 关/3s/5s/10s/15s（变暗语义=短闲置提示，15s 封顶） */
#define LIGHT_OFF_N (int)(sizeof(OFF_SEC) / sizeof(OFF_SEC[0]))
#define LIGHT_DIM_N (int)(sizeof(DIM_SEC) / sizeof(DIM_SEC[0]))
/* 行布局（互审 P2-1 索引公式，禁硬编码）：行0=当前亮度 / 行1..LIGHT_DIM_N=变暗档 /
 * 行1+LIGHT_DIM_N..+LIGHT_OFF_N=熄屏档 / 返回行=LIGHT_DIM_N+LIGHT_OFF_N+1 */
#define LIGHT_ROWS (1 + LIGHT_DIM_N + LIGHT_OFF_N + 1)
static_assert(LIGHT_ROWS <= LIST_MAX_ROWS,
              "亮度二级行数超 LIST_MAX_ROWS：须扩宏（s_text/s_hintTxt 等数组同步）");
/* 弹窗静态量（s_adjPanel/s_adjVal/s_adjTimer/s_adjOn/s_adjAtMs）前置声明在文件头
 * （page_delete_cb 统一清理），此处不重复定义 */

static char s_lightHint[8] = "100%"; /* 行0 值列常驻缓冲（hint 指针须指常驻存储——连接信息页先例） */

static void lightRefreshRows(void)
{
    snprintf(s_text[0], sizeof(s_text[0]), "当前亮度设置");
    for (int i = 0; i < LIGHT_DIM_N; i++)
    {
        int len = (DIM_SEC[i] == 0) ? snprintf(s_text[1 + i], sizeof(s_text[0]), "变暗 关")
                                    : snprintf(s_text[1 + i], sizeof(s_text[0]), "变暗 %us", DIM_SEC[i]);
        if (DIM_SEC[i] == brightness_get_dimsec() && len > 0)
            snprintf(s_text[1 + i] + len, sizeof(s_text[0]) - len, " *");
    }
    for (int i = 0; i < LIGHT_OFF_N; i++)
    {
        int row = 1 + LIGHT_DIM_N + i; /* 熄屏组基址 = 1+LIGHT_DIM_N（变暗组之后） */
        int len = (OFF_SEC[i] == 0) ? snprintf(s_text[row], sizeof(s_text[0]), "熄屏 关")
                                    : snprintf(s_text[row], sizeof(s_text[0]), "熄屏 %us", OFF_SEC[i]);
        if (OFF_SEC[i] == brightness_get_autooff() && len > 0)
            snprintf(s_text[row] + len, sizeof(s_text[0]) - len, " *");
    }
    snprintf(s_text[LIGHT_DIM_N + LIGHT_OFF_N + 1], sizeof(s_text[0]), "返回");
    for (int i = 0; i < LIGHT_ROWS; i++)
        s_hintTxt[i] = "";
    /* 行0 值列=当前亮度（用户 2026-11-08；口径=brightness_get() 设定值，与弹窗同源；
     * 赋值必须在上方清空循环之后——否则被抹掉，互审 P0-3） */
    snprintf(s_lightHint, sizeof(s_lightHint), "%u%%", (unsigned)brightness_get());
    s_hintTxt[0] = s_lightHint;
    s_rowN = LIGHT_ROWS;
}

/* 调整弹窗（暗色：旋转 ±5 即时生效，短按确认，3s 超时自关） */
static void adjClose(void)
{
    if (!s_adjOn) return;
    s_adjOn = false;
    if (s_adjTimer)
    {
        lv_timer_del(s_adjTimer);
        s_adjTimer = NULL;
    }
    lv_obj_set_hidden(s_adjPanel, true);
    lightRefreshRows(); /* 行0 值列同步（互审 P0-3：原关闭不刷行=值列停在旧值） */
    renderList();
}

static void adj_timer_cb(lv_timer_t *t)
{
    /* 周期检查（200ms）：无操作 3s 到点关闭（互审 P1-1：原一次性定时器在旋转
     * 刷新 s_adjAtMs 后不再重臂，弹窗永不自动关闭） */
    if (!s_adjOn || lv_tick_get() - s_adjAtMs < ADJ_TIMEOUT_MS) return;
    s_adjTimer = NULL; /* 先置空：adjClose 不再重复删除 */
    lv_timer_del(t);   /* 周期定时器到点自删（LVGL 支持回调内删自身） */
    adjClose();
}

static void adjOpen(void)
{
    if (!s_adjPanel)
    {
        s_adjPanel = lv_obj_create(s_curScr);
        lv_obj_set_size(s_adjPanel, 150, 80);
        lv_obj_align(s_adjPanel, LV_ALIGN_CENTER, 0, 0);
        lv_obj_set_style_bg_color(s_adjPanel, lv_color_hex(uiHexPanel()), 0);
        lv_obj_set_style_bg_opa(s_adjPanel, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(s_adjPanel, UI_RADIUS_PANEL, 0);
        lv_obj_set_style_border_color(s_adjPanel, lv_color_hex(uiHexBrandDim()), 0);
        lv_obj_set_style_border_width(s_adjPanel, 2, 0);
        lv_obj_set_style_pad_all(s_adjPanel, 6, 0);
        lv_obj_clear_flag(s_adjPanel, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t *tag = lv_label_create(s_adjPanel);
        lv_obj_set_style_text_font(tag, uiFontSmall(), 0); /* tag 小号（层级，四轮） */
        lv_obj_set_style_text_color(tag, lv_color_hex(uiHexDim()), 0);
        lv_label_set_text(tag, "亮度");
        lv_obj_align(tag, LV_ALIGN_TOP_LEFT, 0, 0);
        s_adjVal = lv_label_create(s_adjPanel);
        lv_obj_set_style_text_font(s_adjVal, &font_cn_22, 0);
        lv_obj_set_style_text_color(s_adjVal, lv_color_hex(uiHexBrand()), 0);
        lv_obj_center(s_adjVal);
    }
    s_adjOn = true;
    s_adjAtMs = lv_tick_get();
    lv_label_set_text_fmt(s_adjVal, "%u%%", brightness_get());
    lv_obj_set_hidden(s_adjPanel, false);
    if (s_adjTimer)
        lv_timer_del(s_adjTimer);
    s_adjTimer = lv_timer_create(adj_timer_cb, 200, NULL); /* 周期检查（互审 P1-1） */
}

static void lightset_create(lv_obj_t *scr)
{
    buildScreen(scr, "亮度设置");
    lightRefreshRows();
    s_focus = 0;
    s_adjOn = false;
    if (s_adjTimer) /* 旧页弹窗定时器先清（直跳同页时防孤儿定时器，互审 P2-4） */
    {
        lv_timer_del(s_adjTimer);
        s_adjTimer = NULL;
    }
    s_adjPanel = NULL; /* 旧页弹窗随 screen 销毁：指针复位防悬垂复用 */
    s_adjVal = NULL;
    renderList();
    lv_obj_add_event_cb(scr, page_delete_cb, LV_EVENT_DELETE, NULL);
}

static void lightset_on_event(DialEvent ev, int8_t steps)
{
    if (s_adjOn)
    {
        switch (ev)
        {
        case DIAL_UP:
        case DIAL_HOLD_UP:
        case DIAL_DOWN:
        case DIAL_HOLD_DOWN:
        {
            s_adjAtMs = lv_tick_get();
            int p = brightness_get() + (steps > 0 ? 5 : -5);
            if (p < 5) p = 5;
            if (p > 100) p = 100;
            brightness_set((uint8_t)p);
            lv_label_set_text_fmt(s_adjVal, "%u%%", brightness_get());
            break;
        }
        case DIAL_CLICK:
        case DIAL_LONG_PRESS:
            adjClose();
            break;
        default:
            break;
        }
        return;
    }

    switch (ev)
    {
    case DIAL_UP:
    case DIAL_HOLD_UP:
    case DIAL_DOWN:
    case DIAL_HOLD_DOWN:
        moveFocus(steps);
        renderList();
        break;
    case DIAL_CLICK:
        if (s_focus == 0)
        {
            adjOpen(); /* 亮度调整弹窗（暗色，±5 即时生效） */
        }
        else if (s_focus >= 1 && s_focus <= LIGHT_DIM_N)
        {
            brightness_set_dimsec(DIM_SEC[s_focus - 1]); /* 变暗档（docs/亮度变暗方案.md §5） */
            lightRefreshRows();
            renderList();
            showToast("已设置");
        }
        else if (s_focus <= LIGHT_DIM_N + LIGHT_OFF_N)
        {
            brightness_set_autooff(OFF_SEC[s_focus - 1 - LIGHT_DIM_N]);
            lightRefreshRows();
            renderList();
            showToast("已设置");
        }
        else
        {
            goSettingsBack(ROW_A_LIGHT); /* 回一级并恢复原选中行（用户 2026-10-11） */
        }
        break;
    case DIAL_LONG_PRESS:
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
        break;
    default:
        break;
    }
}

/* ===== 二级：休眠设置（定时深度休眠；SleepTimer 模块） ===== */
static const uint16_t SLEEP_MIN[] = {60, 120, 180}; /* 1/2/3 小时 */
#define SLEEP_N (int)(sizeof(SLEEP_MIN) / sizeof(SLEEP_MIN[0]))
#define SLEEP_ROWS (SLEEP_N + 2) /* 取消行 + 档位 + 返回（互审 P2-12） */

static void sleepRefreshRows(void)
{
    uint16_t cur = sleep_timer_minutes();
    snprintf(s_text[0], sizeof(s_text[0]), "取消休眠%s", cur == 0 ? " *" : "");
    for (int i = 0; i < SLEEP_N; i++)
        snprintf(s_text[1 + i], sizeof(s_text[0]), "%d小时休眠%s",
                 1 + i, SLEEP_MIN[i] == cur ? " *" : "");
    snprintf(s_text[SLEEP_N + 1], sizeof(s_text[0]), "返回");
    for (int i = 0; i < SLEEP_ROWS; i++)
        s_hintTxt[i] = "";
    s_rowN = SLEEP_ROWS;
}

/* 休眠页事件轮询（互审 P1-3）：SleepTimer 屏障失败/自动取消时刷新星标 + toast */
static void sleep_poll_cb(lv_timer_t *t)
{
    (void)t;
    if (sleep_timer_event_seq() == s_sleepEvtSeq) return;
    s_sleepEvtSeq = sleep_timer_event_seq();
    sleepRefreshRows();
    renderList();
    showToast(sleep_timer_event_text());
}

static void sleepset_create(lv_obj_t *scr)
{
    buildScreen(scr, "休眠设置");
    sleepRefreshRows();
    s_focus = 0;
    s_sleepEvtSeq = sleep_timer_event_seq();
    s_sleepPoll = lv_timer_create(sleep_poll_cb, 500, NULL); /* 归属/清理见 page_delete_cb */
    s_sleepPollOwner = s_curScr;
    renderList();
    lv_obj_add_event_cb(scr, page_delete_cb, LV_EVENT_DELETE, NULL);
}

static void sleepset_on_event(DialEvent ev, int8_t steps)
{
    switch (ev)
    {
    case DIAL_UP:
    case DIAL_HOLD_UP:
    case DIAL_DOWN:
    case DIAL_HOLD_DOWN:
        moveFocus(steps);
        renderList();
        break;
    case DIAL_CLICK:
        if (s_focus == 0)
        {
            sleep_timer_cancel();
            sleepRefreshRows();
            renderList();
            showToast("已取消休眠");
        }
        else if (s_focus >= 1 && s_focus <= SLEEP_N)
        {
            sleep_timer_set_minutes(SLEEP_MIN[s_focus - 1]);
            sleepRefreshRows();
            renderList();
            char msg[32]; /* UTF-8：「已设 3 小时后休眠」25B 含尾零，24 会截断成乱码 */
            snprintf(msg, sizeof(msg), "已设 %d 小时后休眠", (int)s_focus);
            showToast(msg);
        }
        else
        {
            goSettingsBack(ROW_A_SLEEP); /* 回一级并恢复原选中行（用户 2026-10-11） */
        }
        break;
    case DIAL_LONG_PRESS:
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
        break;
    default:
        break;
    }
}

/* ===== 二级：开机默认（docs/开机默认方案.md §2） =====
 * 行：主菜单（默认）/ 日历天气 / 收音机 / 网络收音机 / 返回；星标=当前 NVS 值
 * （bootRefreshRows 动态行文本，lightRefreshRows 同款形态）。短按即时落 NVS（disp
 * namespace key bootpage）+toast；行 index 0..3 与 disp_bootpage 值域一一对应。 */
static const char *BOOT_ROWS[] = {"主菜单", "日历天气", "收音机", "网络收音机", "返回"};
#define BOOT_ROWS_N (int)(sizeof(BOOT_ROWS) / sizeof(BOOT_ROWS[0]))

/* 动态行构建（六项优化方案 §B）：网收开关关=隐藏「网络收音机」行；s_bootRowVal
 * 行→NVS 值映射（隐藏后行号≠值，点击/行名走映射）；返回行恒末行。 */
static uint8_t s_bootRowVal[BOOT_ROWS_N];
static int s_bootRowN = BOOT_ROWS_N;

static void bootRefreshRows(void)
{
    bool netEn = disp_netradio();
    uint8_t cur = disp_bootpage(); /* 关态网收值已被读取侧钳 0（Brightness disp_bootpage） */
    int n = 0;
    for (int i = 0; i < BOOT_ROWS_N - 1; i++)
    {
        if (i == 3 && !netEn) continue; /* 网收开关关：隐藏「网络收音机」行 */
        s_bootRowVal[n] = (uint8_t)i;
        snprintf(s_text[n], sizeof(s_text[0]), "%s%s", BOOT_ROWS[i], cur == (uint8_t)i ? " *" : "");
        s_hintTxt[n] = "";
        n++;
    }
    s_bootRowVal[n] = 0xFF; /* 返回行哨兵 */
    snprintf(s_text[n], sizeof(s_text[0]), "%s", BOOT_ROWS[BOOT_ROWS_N - 1]);
    s_hintTxt[n] = "";
    s_bootRowN = n + 1;
    s_rowN = s_bootRowN;
}

static void bootset_create(lv_obj_t *scr)
{
    buildScreen(scr, "开机默认");
    bootRefreshRows();
    s_focus = 0;
    renderList();
    lv_obj_add_event_cb(scr, page_delete_cb, LV_EVENT_DELETE, NULL);
}

static void bootset_on_event(DialEvent ev, int8_t steps)
{
    switch (ev)
    {
    case DIAL_UP:
    case DIAL_HOLD_UP:
    case DIAL_DOWN:
    case DIAL_HOLD_DOWN:
        moveFocus(steps);
        renderList();
        break;
    case DIAL_CLICK:
        if (s_focus < s_bootRowN - 1)
        {
            disp_set_bootpage(s_bootRowVal[s_focus]); /* 行→值映射（关态行号≠值，六项优化 §B） */
            bootRefreshRows();
            renderList();
            char msg[32]; /* 「开机进入：网络收音机」31B 含尾零；24B 会截断成乱码（sleepset 前科） */
            snprintf(msg, sizeof(msg), "开机进入：%s", BOOT_ROWS[s_bootRowVal[s_focus]]); /* 行→值映射取行名 */
            showToast(msg);
        }
        else
        {
            goSettingsBack(ROW_A_BOOT); /* 回一级并恢复原选中行（用户 2026-10-11） */
        }
        break;
    case DIAL_LONG_PRESS:
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250); /* 长按一步出设置 */
        break;
    default:
        break;
    }
}

/* ===== 三级：颜色主题选择（docs/设置亮度值显示与颜色主题二级菜单方案.md §3.2） =====
 * 9 肤列表（SKIN_NAMES 单一真源，互审 P1-3）+返回；当前肤行尾 " *"；短按=即换即存
 * （uiSkinSet+disp_set_skin）→回外观主题页（切页重建天然重着色）+toast（先切页后
 * toast，互审 P1-5 时序）；长按=出设置（全族惯例，互审 P1-1）；初始焦点=当前肤
 * （互审 P1-2：本页无取消语义，防误短按改其它肤落 NVS）。 */
static void skinpick_create(lv_obj_t *scr)
{
    buildScreen(scr, "颜色主题");
    s_rowN = 0;
    for (int i = 0; i < SKIN_N; i++)
    {
        snprintf(s_text[i], sizeof(s_text[0]), "%s%s",
                 SKIN_NAMES[i], disp_skin() == (uint8_t)i ? " *" : "");
        s_hintTxt[i] = "";
        s_rowN++;
    }
    snprintf(s_text[s_rowN], sizeof(s_text[0]), "返回");
    s_hintTxt[s_rowN] = "";
    s_rowN++;
    s_focus = disp_skin(); /* 初始焦点=当前肤（互审 P1-2） */
    renderList();
    lv_obj_add_event_cb(scr, page_delete_cb, LV_EVENT_DELETE, NULL);
}

static void skinpick_on_event(DialEvent ev, int8_t steps)
{
    switch (ev)
    {
    case DIAL_UP:
    case DIAL_HOLD_UP:
    case DIAL_DOWN:
    case DIAL_HOLD_DOWN:
        moveFocus(steps);
        renderList();
        break;
    case DIAL_CLICK:
        if (s_focus < SKIN_N)
        {
            uiSkinSet((uint8_t)s_focus);       /* 即换（运行态） */
            disp_set_skin((uint8_t)s_focus);   /* 即存（NVS disp/skin） */
            settings_sync_skin_hint();         /* 外观主题页 hint 同步 */
            app_ui_go(&appearanceSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
            /* 返回后焦点自然落 APP_ROW_SKIN=0（appear_create s_focus=0，行序即位置） */
            char msg[24]; /* 「颜色主题：琥珀夜」21B+0 */
            snprintf(msg, sizeof(msg), "颜色主题：%s", SKIN_NAMES[s_focus]);
            showToast(msg); /* 切页后发（互审 P1-5：go_internal 同步 create，归属新页） */
        }
        else
        {
            s_focus = APP_ROW_SKIN; /* 返回外观主题页恢复焦点在颜色主题行 */
            app_ui_go(&appearanceSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        }
        break;
    case DIAL_LONG_PRESS:
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250); /* 长按一步出设置（全族惯例） */
        break;
    default:
        break;
    }
}

/* ===== 二级：固件升级（docs/OTA与心跳上报方案.md §7 / 附录 H） =====
 * 行0 当前版本（hint=FW_VERSION_STRING）；行1 检查更新（netSvc 异步执行，结果轮询显示）；
 * 行2 升级模式（手动/提示/自动 循环）；行3 更新通道（稳定/测试，短按循环，附录 H）；
 * 行4 电台目录；行5 返回。检查/升级由 netSvc 任务执行，UI 只投命令 + 500ms 轮询
 * ota_get_progress。升级入口唯一化=更新内容弹窗（附录 R.6）。 */
#define OTA_ROWS 6 /* 2.25.0 三源订阅化：电台目录行改「订阅目录」+新增「播客订阅」 */
#define OTA_ROW_CHECK 0
#define OTA_ROW_MODE 1
#define OTA_ROW_CHAN 2 /* 更新通道（附录 H：stable/beta，NVS "ota"/"chan"） */
#define OTA_ROW_RB 3   /* 订阅目录（电台 TXT，RadioSub） */
#define OTA_ROW_POD 4  /* 播客订阅（PodSub） */
#define OTA_ROW_BACK 5
/* s_otaPoll/s_otaPollOwner 前置声明在文件头 toast 段（page_delete_cb 统一清理） */

static const char *otaModeName(uint8_t m)
{
    static const char *N[] = {"手动", "提示", "自动"};
    return N[m > 2 ? 0 : m];
}

/* 行文本动态重建（附录 H.5 文案对齐全局惯例：label=菜单名，右列 hint=当前值/状态；
 * 操作提醒删除——短按语义由交互本身表达，与一级页口径一致） */
static void otaRefreshRows(void)
{
    OtaProgress p;
    ota_get_progress(&p);
    char srv[OTA_URL_MAX + 1];
    bool hasSrv = ota_get_base_url(srv, sizeof(srv));

    snprintf(s_text[OTA_ROW_CHECK], sizeof(s_text[0]), "检查更新");
    /* 右列=检查结果状态（互审 P2-4：右列=值/说明皆可，同"Wi-Fi 设置|配网 / 清除"口径）；
     * 含 404「该通道暂无版本」（附录 H P1-6，经 FAIL 文案）。
     * idle 无结果=默认显示当前版本号（UI 八项优化方案 2026-10-27 需求4——原「当前版本」
     * 行删除后版本可见性移此；检查出结果后被结果文案取代=版本号让位，需求本意） */
    if (!hasSrv)
        s_hintTxt[OTA_ROW_CHECK] = "未配置服务器";
    else if (p.phase == OTA_CHECKING)
        s_hintTxt[OTA_ROW_CHECK] = "检查中…";
    else if (p.phase == OTA_IDLE && p.hasUpdate && p.remoteVer[0] &&
             strcmp(p.remoteVer, "force") != 0) /* force 哨兵不当版本显示（互审 P2-5c） */
    {
        static char updHint[32]; /* 合法上限 "发现新版本 255.255.255"=30B（互审 P2-5b） */
        snprintf(updHint, sizeof(updHint), "发现新版本 %s", p.remoteVer);
        s_hintTxt[OTA_ROW_CHECK] = updHint;
    }
    else if (p.phase == OTA_IDLE && p.remoteVer[0])
        s_hintTxt[OTA_ROW_CHECK] = "已是最新版本";
    else if (p.phase == OTA_FAIL)
    {
        static char failHint[40]; /* FAIL 常显（附录 Q P0-3：离开页面回来仍可查原因） */
        snprintf(failHint, sizeof(failHint), "失败：%s", p.msg[0] ? p.msg : "未知");
        s_hintTxt[OTA_ROW_CHECK] = failHint;
    }
    else
        s_hintTxt[OTA_ROW_CHECK] = FW_VERSION_STRING;

    snprintf(s_text[OTA_ROW_MODE], sizeof(s_text[0]), "升级模式");
    {
        /* 右列=当前模式+降级标记保留（互审 P1-1：自动连续失败降提示时手册承诺显示「降」） */
        static char modeHint[16];
        snprintf(modeHint, sizeof(modeHint), "%s%s", otaModeName(ota_effective_mode()),
                 ota_get_mode() == 2 && ota_effective_mode() == 1 ? " 降" : "");
        s_hintTxt[OTA_ROW_MODE] = modeHint;
    }
    /* 更新通道行（附录 H）：右列=当前通道；快照代际过滤由 ota_get_progress 承担，
     * 切通道后检查行 hint 自动复位（无需此处清态） */
    snprintf(s_text[OTA_ROW_CHAN], sizeof(s_text[0]), "更新通道");
    s_hintTxt[OTA_ROW_CHAN] = ota_get_channel() ? "测试版" : "稳定版";
    /* 订阅目录行（2.25.0）：右列=状态/规模；短按投 pending 位（netSvc own 会话消费） */
    snprintf(s_text[OTA_ROW_RB], sizeof(s_text[0]), "订阅目录");
    {
        char msg[64] = {0};
        int cats = 0, stns = 0;
        bool ok = false;
        uint32_t at = 0;
        bool has = radioSubInfo(msg, sizeof(msg), &cats, &stns, &ok, &at);
        static char rbTxt[64];
        if (!has)
            snprintf(rbTxt, sizeof(rbTxt), "未配置");
        else if (radioSubRefreshing())
            snprintf(rbTxt, sizeof(rbTxt), "刷新中…");
        else if (radioSubPending())
            snprintf(rbTxt, sizeof(rbTxt), "待刷新");
        else if (ok && cats > 0)
            snprintf(rbTxt, sizeof(rbTxt), "%d类%d台", cats, stns);
        else
            snprintf(rbTxt, sizeof(rbTxt), "%s", msg[0] ? msg : "未刷新");
        s_hintTxt[OTA_ROW_RB] = rbTxt;
    }
    /* 播客订阅行（2.25.0）：右列=状态/主题·集数 */
    snprintf(s_text[OTA_ROW_POD], sizeof(s_text[0]), "播客订阅");
    {
        char msg[64] = {0};
        int feeds = 0, eps = 0;
        bool ok = false;
        uint32_t at = 0;
        bool has = podsub_info(msg, sizeof(msg), &feeds, &eps, &ok, &at);
        static char podTxt[64];
        if (!has)
            snprintf(podTxt, sizeof(podTxt), "未配置");
        else if (podsub_refreshing())
            snprintf(podTxt, sizeof(podTxt), "刷新中…");
        else if (podsub_pending())
            snprintf(podTxt, sizeof(podTxt), "待刷新");
        else if (feeds > 0)
            snprintf(podTxt, sizeof(podTxt), "%d主题%d集", feeds, eps);
        else if (podsub_get_mode() == 2)
            snprintf(podTxt, sizeof(podTxt), "%s", "无数据，RC页重新解析"); /* B 方案 §4.7 */
        else
            snprintf(podTxt, sizeof(podTxt), "%s", msg[0] ? msg : "未刷新");
        s_hintTxt[OTA_ROW_POD] = podTxt;
    }
    snprintf(s_text[OTA_ROW_BACK], sizeof(s_text[0]), "返回");
    s_hintTxt[OTA_ROW_BACK] = ""; /* 全行显式赋值（互审 P1-5） */
    s_rowN = OTA_ROWS;
}

static void ota_poll_cb(lv_timer_t *t)
{
    (void)t;
    OtaProgress p;
    ota_get_progress(&p);
    static uint8_t lastPhase = 0xFF;
    static char lastMsg[48] = "";
    bool msgChanged = strcmp(lastMsg, p.msg) != 0; /* msg 变化也触发刷新（重试文案） */
    if (p.phase != lastPhase || (p.hasUpdate && lastPhase == 0xFF) || msgChanged)
    {
        uint8_t prev = lastPhase;
        lastPhase = p.phase;
        snprintf(lastMsg, sizeof(lastMsg), "%s", p.msg);
        otaRefreshRows();
        renderList();
        if (p.phase == OTA_FAIL && p.msg[0])
            showToast(p.msg);
        else if (p.phase == OTA_IDLE && prev != 0xFF && p.hasUpdate)
            showToast("发现新版本");
    }
    /* 更新内容弹窗触发（附录 R v2）：IDLE+hasUpdate+mode≠2+非 force+未读该版本；
     * 进页冷启动由 otaset_create 独立判定（lastPhase 函数级静态不依赖边沿，P1-6） */
    if (!s_noteOn && p.phase == OTA_IDLE && p.hasUpdate &&
        ota_effective_mode() != 2 &&
        strcmp(p.remoteVer, "force") != 0 &&
        strcmp(p.remoteVer, s_dismissedVer) != 0)
    {
        noteBuild();
        s_noteOn = true;
    }
    /* phase 离开 IDLE（自动升级开跑等）→ 自动关（P1-2） */
    if (s_noteOn && p.phase != OTA_IDLE)
    {
        s_noteOn = false;
        if (s_notePanel)
        {
            lv_obj_del(s_notePanel);
            s_notePanel = NULL;
        }
        s_noteBody = NULL; /* 附录 R v3：n==0 重开弹窗不复建容器，必复位（互审 P0-1） */
    }
}

static void otaPollCleanup(void)
{
    if (s_otaPoll && s_otaPollOwner == s_curScr)
    {
        lv_timer_del(s_otaPoll);
        s_otaPoll = NULL;
    }
}

static void otaset_create(lv_obj_t *scr)
{
    buildScreen(scr, "固件升级");
    s_noteOn = false;
    s_notePanel = NULL; /* 旧页随屏销毁：指针复位（先例 s_adjPanel） */
    s_noteBody = NULL;  /* 附录 R v3：同点复位（互审 P0-1） */
    otaRefreshRows();
    s_focus = 0;
    s_otaPoll = lv_timer_create(ota_poll_cb, 500, NULL); /* 归属/清理见 page_delete_cb */
    s_otaPollOwner = s_curScr;
    renderList();
    lv_obj_add_event_cb(scr, page_delete_cb, LV_EVENT_DELETE, NULL);
    /* 进页冷启动独立判定（P1-6：poll 的 lastPhase 静态边沿进页必失） */
    OtaProgress p;
    ota_get_progress(&p);
    if (p.phase == OTA_IDLE && p.hasUpdate && ota_effective_mode() != 2 &&
        strcmp(p.remoteVer, "force") != 0 && strcmp(p.remoteVer, s_dismissedVer) != 0)
    {
        noteBuild();
        s_noteOn = true;
    }
}

/* 2.26.2 刷新完成回调：状态行/列表重绘（页面已离开时由 UI 层守卫跳过） */
static void subSyncSettingsDone(bool ok)
{
    (void)ok;
    otaRefreshRows();
    renderList();
}

static void otaset_on_event(DialEvent ev, int8_t steps)
{
    if (s_noteOn)
    { /* 弹窗分派优先（P1-3）。附录 R v3 旋转状态机（互审 P1-1 修法）：
       *  焦点在「立即升级」=任何方向拨动先退回「稍后」（防误触：原方案反转被正文
       *  回滚吞掉、用户以为切回就短按=直接升级写 flash）；
       *  焦点在「稍后」=正文可滚先滚（顺=看下文/到底再顺=切「立即升级」，逆=回滚、
       *  顶上无操作——稍后已是默认焦点，再切即横跳）；短按执行、长按=稍后不变 */
        switch (ev)
        {
        case DIAL_UP:
        case DIAL_HOLD_UP:
        case DIAL_DOWN:
        case DIAL_HOLD_DOWN: /* HOLD 与普通旋转同语义（互审 P2-1：防"按住转=切焦点"分裂） */
            if (s_noteFocusUp)
            {
                s_noteFocusUp = false;
                noteBtnStyle(false);
            }
            else if (s_noteBody && steps > 0 && lv_obj_get_scroll_bottom(s_noteBody) > 0)
                lv_obj_scroll_by(s_noteBody, 0, -17 * steps, LV_ANIM_ON); /* 顺=下滚，步长随格数（互审 P2-2），越界 LVGL 自钳 */
            else if (s_noteBody && steps < 0 && lv_obj_get_scroll_y(s_noteBody) > 0)
                lv_obj_scroll_by(s_noteBody, 0, -17 * steps, LV_ANIM_ON); /* steps<0 → dy 正=回滚 */
            else if (steps > 0)
            { /* 不可滚/已到底再顺：切「立即升级」（≤4 条零溢出时与原"旋转切焦点"一致） */
                s_noteFocusUp = true;
                noteBtnStyle(true);
            }
            break;
        case DIAL_CLICK:
        {
            bool up = s_noteFocusUp;
            s_noteFocusUp = false;
            noteAction(up);
            otaRefreshRows();
            renderList();
            break;
        }
        case DIAL_LONG_PRESS:
            s_noteFocusUp = false;
            noteAction(false);
            break;
        default:
            break;
        }
        return;
    }
    switch (ev)
    {
    case DIAL_UP:
    case DIAL_HOLD_UP:
    case DIAL_DOWN:
    case DIAL_HOLD_DOWN:
        moveFocus(steps);
        otaRefreshRows();
        renderList();
        break;
    case DIAL_CLICK:
        if (s_focus == OTA_ROW_CHECK)
        {
            char srv[OTA_URL_MAX + 1];
            if (!ota_get_base_url(srv, sizeof(srv)))
            {
                showToast("未配置服务器");
            }
            else if (ota_cmd_check())
            {
                s_dismissedVer[0] = 0; /* 召回：手动检查重开弹窗（R.6 P0-1） */
                showToast("已发起检查");
            }
            else
                showToast("网络忙，稍后重试");
        }
        else if (s_focus == OTA_ROW_MODE)
        {
            uint8_t m = (ota_get_mode() + 1) % 3;
            ota_set_mode(m);
            char msg[28];
            snprintf(msg, sizeof(msg), "模式：%s", otaModeName(m));
            showToast(msg);
            otaRefreshRows();
            renderList();
        }
        else if (s_focus == OTA_ROW_CHAN)
        {
            /* 更新通道切换（附录 H）：检查/下载中拒绝（互审 P1-1 busy 门，
             * mode=2 自动路径不经弹窗、本行在途可达必须挡）；切换=NVS 即时落，
             * 旧通道快照由读侧代际过滤呈空（OtaAgent P0-1 修法），此处零清态 */
            if (ota_busy())
            {
                showToast("升级进行中");
            }
            else
            {
                uint8_t c = ota_get_channel() ? 0 : 1;
                ota_set_channel(c);
                char msg[24];
                snprintf(msg, sizeof(msg), "通道：%s", c ? "测试版" : "稳定版");
                showToast(msg);
                otaRefreshRows();
                renderList();
            }
        }
        else if (s_focus == OTA_ROW_RB)
        {
            char u[8] = {0};
            if (!radioSubGetUrl(u, sizeof(u)))
                showToast("未配置订阅地址");
            else
            {
                /* 2.26.2：播放中强制刷新（暂停本地播放→当次完成→自动恢复；进度弹窗） */
                bool started = subSyncUI_start(SUB_KIND_RADIO, subSyncSettingsDone);
                if (!started && subSyncForceActive())
                    showToast("刷新进行中");
            }
            otaRefreshRows();
            renderList();
        }
        else if (s_focus == OTA_ROW_POD)
        {
            char msg[64] = {0};
            int f = 0, e = 0;
            bool ok = false;
            uint32_t at = 0;
            if (!podsub_info(msg, sizeof(msg), &f, &e, &ok, &at))
                showToast("未配置订阅地址");
            else
            {
                bool started = subSyncUI_start(SUB_KIND_POD, subSyncSettingsDone);
                if (!started && subSyncForceActive())
                    showToast("刷新进行中");
            }
            otaRefreshRows();
            renderList();
        }
        else
            goSettingsBack(ROW_A_OTA); /* 回一级并恢复原选中行（用户 2026-10-11） */
        break;
    case DIAL_LONG_PRESS:
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
        break;
    default:
        break;
    }
}

/* ===== 更新内容弹窗（附录 R v3）：发现新版时展示 notes（全量 ≤6 条，溢出滚动）；
 * 拨轮：焦点在「稍后」顺转=滚正文/到底再顺=切「立即升级」、逆转=回滚；焦点在
 * 「立即升级」任何拨动=退回「稍后」（互审 P1-1 防误触）；短按执行、长按=稍后；
 * 离开页面/phase 离开 IDLE=自动关闭；dismissedVer RAM 记已读（本次开机不再
 * 自动弹，手动检查完成无视已读重弹——召回路径）。 */
static void noteClose(void)
{
    if (!s_noteOn)
        return;
    s_noteOn = false;
    if (s_notePanel)
        lv_obj_del(s_notePanel);
    s_notePanel = NULL;
    s_noteBody = NULL; /* 附录 R v3：同点复位（互审 P0-1） */
}

static void noteUpgradeAction(void)
{ /* 弹窗「立即升级」=弹窗即确认（R.6：跳过列表二次确认，用户定案删冗余交互）。
     失败分支（互审 P1-2）：cmd false → 弹窗保留 + toast（防闪回：dismissedVer 未置） */
    if (!ota_cmd_upgrade())
    {
        showToast("网络忙，稍后重试");
        return;
    }
    noteClose();
    app_ui_go(&otaProgressPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
}

static void noteBuild(void)
{ /* 附录 R v3：notes 全量入滚动容器（≤6 条），溢出由拨轮滚动消化；「升级将重启设备」
     提示行删除（2026-10-13 用户定案，确认语境由「立即升级」按钮承担）；每条独立
     label LONG_DOT（长英文横溢）。互审 P0-1：入口复位容器指针（n==0 不复建） */
    OtaProgress p;
    ota_get_progress(&p);
    char notes[OTA_NOTES_MAX][OTA_NOTE_MAX + 1];
    uint8_t n = ota_get_notes(notes, OTA_NOTES_MAX);
    s_noteBody = NULL;

    s_notePanel = lv_obj_create(s_curScr); /* R.6 P1-4：挂当前屏（layer_top 会成 page_delete 孤儿） */
    lv_obj_set_size(s_notePanel, 300, 158); /* 恒定布线：标题+notes 滚动窗+按钮 */
    lv_obj_set_pos(s_notePanel, 10, 6); /* 绝对定位（R.6：CENTER 受页面内容区影响实测偏 26px） */
    lv_obj_set_style_bg_color(s_notePanel, lv_color_hex(uiHexPanel()), 0);
    lv_obj_set_style_bg_opa(s_notePanel, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_notePanel, UI_RADIUS_PANEL, 0);
    lv_obj_set_style_border_color(s_notePanel, lv_color_hex(uiHexBrandDim()), 0);
    lv_obj_set_style_border_width(s_notePanel, 2, 0);
    lv_obj_set_style_pad_all(s_notePanel, 0, 0); /* 默认主题 pad 会推移子元素坐标（真机实测 23px），显式清零 */
    lv_obj_clear_flag(s_notePanel, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *t = lv_label_create(s_notePanel);
    lv_obj_set_style_text_font(t, &font_cn_22, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(uiHexBrand()), 0);
    lv_label_set_text_fmt(t, "新版本 %s", p.remoteVer);
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 9, 4);

    if (n == 0)
    { /* 退化态不建容器：空容器会出 AUTO 滚动条且旋转分派需多一层空判（互审 P0-1） */
        lv_obj_t *e = lv_label_create(s_notePanel);
        lv_obj_set_style_text_font(e, uiFontSmall(), 0); /* 与正文同档留 14（i*17 固定行距） */
        lv_obj_set_style_text_color(e, lv_color_hex(uiHexDim()), 0);
        lv_label_set_text(e, "暂无更新说明");
        lv_obj_align(e, LV_ALIGN_TOP_LEFT, 9, 40);
    }
    else
    {
        /* 滚动窗 (8,40) 284×86（按钮顶 130 留 4px）：4 条 68px 恰全显与 v2 视觉一致，
         * 5 条 85px 恰入，6 条 102px 滚 16px。整页列表关滚动条靠行焦点指示位置，
         * 弹窗正文无焦点概念，dim 细滚动条即位置指示（附录 R v3，互审认可差异） */
        s_noteBody = lv_obj_create(s_notePanel);
        lv_obj_set_pos(s_noteBody, 8, 40);
        lv_obj_set_size(s_noteBody, 284, 86);
        lv_obj_set_style_bg_opa(s_noteBody, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(s_noteBody, 0, 0);
        lv_obj_set_style_pad_all(s_noteBody, 0, 0); /* 主题 pad 前科同 panel：显式清零 */
        lv_obj_set_scroll_dir(s_noteBody, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(s_noteBody, LV_SCROLLBAR_MODE_AUTO); /* 可滚即显，≤5 条不显 */
        lv_obj_set_style_bg_color(s_noteBody, lv_color_hex(uiHexDim()), LV_PART_SCROLLBAR);
        lv_obj_set_style_bg_opa(s_noteBody, LV_OPA_COVER, LV_PART_SCROLLBAR);
        lv_obj_set_style_width(s_noteBody, 3, LV_PART_SCROLLBAR);
        lv_obj_set_style_radius(s_noteBody, 2, LV_PART_SCROLLBAR);
        for (uint8_t i = 0; i < n; i++)
        {
            lv_obj_t *l = lv_label_create(s_noteBody);
            lv_obj_set_style_text_font(l, uiFontSmall(), 0); /* 恒 16：下方固定行距 */
            lv_obj_set_style_text_color(l, lv_color_hex(uiHexFg()), 0);
            lv_label_set_text(l, notes[i]);
            lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
            lv_obj_set_width(l, 276); /* 右让 4px 滚动条 */
            /* 16px 归一：17 步距与墨迹 17px 零间隙贴死 → 18（5 条起走滚动） */
            lv_obj_align(l, LV_ALIGN_TOP_LEFT, 0, i * 18);
        }
    }

    /* 按钮行（焦点默认「稍后」防误触；R.6 焦点视觉=手动换色，照 rowStyle） */
    s_noteBtnL = lv_btn_create(s_notePanel);
    lv_obj_set_size(s_noteBtnL, 90, 24);
    lv_obj_align(s_noteBtnL, LV_ALIGN_BOTTOM_LEFT, 24, -4);
    s_noteBtnLblL = lv_label_create(s_noteBtnL);
    lv_obj_set_style_text_font(s_noteBtnLblL, uiFontBody(), 0);
    lv_label_set_text(s_noteBtnLblL, "稍后");
    lv_obj_center(s_noteBtnLblL);

    s_noteBtnR = lv_btn_create(s_notePanel);
    lv_obj_set_size(s_noteBtnR, 90, 24);
    lv_obj_align(s_noteBtnR, LV_ALIGN_BOTTOM_RIGHT, -24, -4);
    s_noteBtnLblR = lv_label_create(s_noteBtnR);
    lv_obj_set_style_text_font(s_noteBtnLblR, uiFontBody(), 0);
    lv_label_set_text(s_noteBtnLblR, "立即升级");
    lv_obj_center(s_noteBtnLblR);

    noteBtnStyle(false); /* 初始焦点=稍后 */
}

/* 弹窗按钮焦点视觉（R.6：焦点=琥珀底反色，非焦点=暗底+边框；照 rowStyle 手动换色——
 * 全仓无 LVGL 焦点体系先例，拨轮直投事件） */
static void noteBtnStyle(bool upFocused)
{
    lv_obj_t *btnF = upFocused ? s_noteBtnR : s_noteBtnL;
    lv_obj_t *lblF = upFocused ? s_noteBtnLblR : s_noteBtnLblL;
    lv_obj_t *btnN = upFocused ? s_noteBtnL : s_noteBtnR;
    lv_obj_t *lblN = upFocused ? s_noteBtnLblR : s_noteBtnLblL;
    lv_obj_set_style_bg_color(btnF, lv_color_hex(uiHexBrand()), 0);
    lv_obj_set_style_bg_opa(btnF, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(btnF, 0, 0);
    lv_obj_set_style_text_color(lblF, lv_color_hex(uiHexBg()), 0);
    lv_obj_set_style_bg_color(btnN, lv_color_hex(uiHexPanel()), 0);
    lv_obj_set_style_border_color(btnN, lv_color_hex(uiHexBrandDim()), 0);
    lv_obj_set_style_border_width(btnN, 1, 0);
    lv_obj_set_style_text_color(lblN, lv_color_hex(uiHexBrandDim()), 0);
}

static void noteAction(bool upgrade)
{
    if (upgrade)
        noteUpgradeAction();
    else
    {
        OtaProgress p;
        ota_get_progress(&p);
        snprintf(s_dismissedVer, sizeof(s_dismissedVer), "%s", p.remoteVer); /* 已读 */
        noteClose();
    }
}

/* ===== 全屏：升级进度页（锁输入；完成/失败后短按返回） =====
 * netSvc 执行下载刷写，本页只读快照刷进度；OTA_FAIL 显示原因，OTA_DONE 设备 3s 内自启 */
static lv_obj_t *s_otaPct = NULL;
static lv_obj_t *s_otaBar = NULL;
static lv_obj_t *s_otaMsg = NULL;
static lv_timer_t *s_otaPgPoll = NULL;

static void otaprog_delete_cb(lv_event_t *e)
{
    (void)e;
    if (s_otaPgPoll)
    {
        lv_timer_del(s_otaPgPoll);
        s_otaPgPoll = NULL;
    }
    s_otaPct = NULL;
    s_otaBar = NULL;
    s_otaMsg = NULL;
}

static void otaprog_poll_cb(lv_timer_t *t)
{
    (void)t;
    if (!s_otaPct)
        return;
    OtaProgress p;
    ota_get_progress(&p);
    lv_label_set_text_fmt(s_otaPct, "%u%%", p.pct);
    lv_bar_set_value((lv_obj_t *)s_otaBar, p.pct, LV_ANIM_OFF);
    const char *msg;
    switch (p.phase)
    {
    case OTA_CHECKING: msg = p.msg[0] ? p.msg : "检查更新…"; break;
    case OTA_DOWNLOADING: msg = p.msg[0] ? p.msg : "下载中…"; break;
    case OTA_FLASHING: msg = "写入中…"; break;
    case OTA_DONE: msg = "升级完成，即将重启"; break;
    case OTA_FAIL: msg = p.msg[0] ? p.msg : "升级失败"; break;
    default: msg = "请稍候…"; break;
    }
    lv_label_set_text(s_otaMsg, msg);
    lv_obj_set_style_text_color(s_otaMsg, lv_color_hex(p.phase == OTA_FAIL ? UI_RED : uiHexFg()), 0);
}

static void otaprog_create(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, lv_color_hex(uiHexBg()), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(scr, LV_SCROLLBAR_MODE_OFF);

    lv_obj_t *t = lv_label_create(scr);
    lv_obj_set_style_text_font(t, &font_cn_22, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(uiHexBrand()), 0);
    lv_label_set_text(t, "固件升级");
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 12, 6);

    s_otaPct = lv_label_create(scr);
    lv_obj_set_style_text_font(s_otaPct, &lv_font_montserrat_48, 0); /* P0a 修 bug：cn_40 是台标首字专用子集，挪用随 FIRST_CHARS 变化出方块 */
    lv_obj_set_style_text_color(s_otaPct, lv_color_hex(uiHexFg()), 0);
    lv_label_set_text(s_otaPct, "0%");
    lv_obj_align(s_otaPct, LV_ALIGN_TOP_MID, 0, 40); /* m48 行高~56：44 会压进度条(y=100)，上移至 40 */

    s_otaBar = lv_bar_create(scr);
    lv_obj_set_size(s_otaBar, 280, 12);
    lv_obj_align(s_otaBar, LV_ALIGN_TOP_MID, 0, 100);
    lv_bar_set_range(s_otaBar, 0, 100);
    lv_bar_set_value(s_otaBar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_otaBar, lv_color_hex(uiHexPanel()), 0);
    lv_obj_set_style_bg_color(s_otaBar, lv_color_hex(uiHexBrand()), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_otaBar, LV_OPA_COVER, LV_PART_INDICATOR);

    s_otaMsg = lv_label_create(scr);
    lv_obj_set_style_text_font(s_otaMsg, uiFontBody(), 0);
    lv_obj_set_style_text_color(s_otaMsg, lv_color_hex(uiHexFg()), 0);
    lv_label_set_text(s_otaMsg, "请稍候…");
    lv_obj_align(s_otaMsg, LV_ALIGN_TOP_MID, 0, 128);

    lv_obj_t *hint = lv_label_create(scr);
    lv_obj_set_style_text_font(hint, uiFontBody(), 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(uiHexDim()), 0);
    lv_label_set_text(hint, "升级中请勿断电");
    /* -4 而非 -6：16px 行盒 19 → msg 底 147，hint 顶 170-4-19=147（互审防 2px 重叠） */
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -4);

    s_otaPgPoll = lv_timer_create(otaprog_poll_cb, 500, NULL);
    lv_obj_add_event_cb(scr, otaprog_delete_cb, LV_EVENT_DELETE, NULL);
}

static void otaprog_on_event(DialEvent ev, int8_t steps)
{
    (void)steps;
    if (ota_busy())
        return; /* 升级中全吞（输入锁，防中途进网收页/起播/熄屏） */
    OtaProgress p;
    ota_get_progress(&p);
    if (ev == DIAL_CLICK &&
        (p.phase == OTA_FAIL || p.phase == OTA_IDLE || p.phase == OTA_DONE))
        app_ui_go(&otaSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
}

/* ===== 关于本机（文案 2026-10-13 更新：署名改 Bright Heart+右上版本号，用户定案
 * 推翻 §3.4「逐字固定不做版本号扩展」口径，变更记录见方案文档；
 * 2026-10-19 方案 B 重设计后文案并入下方 ABOUT_ROWS 行表，本数组退役） ===== */

/* ===== 关于本机（方案 B 重设计 2026-10-19 用户定稿：左栏二维码常驻+右栏拨轮滚动；
 * 布局与文案=tools/about_proposals/about_B_split.png 效果图） ===== */
LV_IMG_DECLARE(qr_about); /* src/qr_about.c（v3-M 29×29 真码，URL 恒定矩阵） */

#define ABOUT_VIEW_Y 36 /* 右栏视口顶（分隔线下；固件开发=右栏第一条贴上部，2026-10-21 用户澄清） */
#define ABOUT_VIEW_H 134 /* 视口高（36..170） */
#define ABOUT_STEP 18   /* 滚动步距=一行（cn_14 行距） */
static lv_obj_t *s_aboutContent = NULL; /* 右栏内容容器（随屏销毁；create 期重指） */
static int s_aboutOff = 0;              /* 滚动偏移（0..s_aboutMax） */
static int s_aboutMax = 0;
static lv_obj_t *s_aboutSbThumb = NULL;

/* 右栏行表：文案/色角色/基线 y（内容坐标系）；contentH=尾行+步距 */
static const struct
{
    const char *txt;
    uint8_t role; /* 0=dim 标签 1=fg 值 2=fg2 正文 3=data 链接 4=brandDim 摘要 5=dim 提示 */
    int16_t y;
} ABOUT_ROWS[] = {
    {"固件开发", 0, 0},
    {"Bright Heart", 1, 18},
    {"硬件开源", 0, 44},
    {"原版：你别失望", 2, 62},
    {"海中版，茂才版", 2, 80},
    {"仅供学习交流", 2, 106},
    {"请勿用于商业用途", 2, 124},
    {"项目主页", 0, 150},
    {"http://ieomkg.myds.me", 3, 168},
    {":20001/p/my4732radio", 3, 186},
    {NULL, 4, 212}, /* §17.8 重启摘要（动态文本，create 期填） */
    {"短按返回 双击重启记录", 5, 234},
};
#define ABOUT_ROWS_N (int)(sizeof(ABOUT_ROWS) / sizeof(ABOUT_ROWS[0]))
#define ABOUT_CONTENT_H (234 + ABOUT_STEP) /* 252：滚动 max=252-134=118 */

static uint32_t aboutRoleColor(uint8_t r)
{
    switch (r)
    {
    case 1: return uiHexFg();
    case 2: return uiHexFg2();
    case 3: return uiHexData();
    case 4: return uiHexBrandDim();
    default: return uiHexDim();
    }
}

static void aboutScrollApply(void)
{
    /* 修复（UI 八项优化方案 2026-10-27 需求2）：s_aboutContent 是 view 视口容器的**子对象**
     * （view 已定位在 (140, ABOUT_VIEW_Y)），此处写绝对 ABOUT_VIEW_Y=二次偏移——首行
     * 「固件开发」被坠到视口下 ~36px（≈两行空白，用户指认）。子坐标系应写 -off。
     * aboutSbThumb 父为 scr 保持绝对坐标系不动 */
    if (s_aboutContent)
        lv_obj_set_y(s_aboutContent, -s_aboutOff);
    if (s_aboutSbThumb)
    {
        int thumbH = ABOUT_VIEW_H * ABOUT_VIEW_H / ABOUT_CONTENT_H;
        if (thumbH < 18) thumbH = 18;
        int ty = ABOUT_VIEW_Y + (ABOUT_VIEW_H - thumbH) * s_aboutOff / (ABOUT_CONTENT_H - ABOUT_VIEW_H);
        lv_obj_set_pos(s_aboutSbThumb, 314, ty);
        lv_obj_set_size(s_aboutSbThumb, 3, thumbH);
    }
}

static void about_create(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, lv_color_hex(uiHexBg()), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(scr, LV_SCROLLBAR_MODE_OFF);
    s_aboutOff = 0;
    s_aboutMax = ABOUT_CONTENT_H - ABOUT_VIEW_H;

    lv_obj_t *t = lv_label_create(scr);
    lv_obj_set_style_text_font(t, &font_cn_22, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(uiHexBrand()), 0);
    lv_label_set_text(t, "关于本机");
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 12, 6);

    lv_obj_t *ver = lv_label_create(scr); /* 右上版本号（2026-10-13 用户定案）；
        正文档 y=12 与标题 font_cn_22 y=6（22px 行盒 6..29） */
    lv_obj_set_style_text_font(ver, uiFontBody(), 0);
    lv_obj_set_style_text_color(ver, lv_color_hex(uiHexBrandDim()), 0);
    lv_label_set_text_fmt(ver, "v%s", FW_VERSION_STRING);
    lv_obj_align(ver, LV_ALIGN_TOP_RIGHT, -12, 12);

    /* 左栏二维码卡片（常驻——扫码不用滚屏，方案 B 核心诉求） */
    lv_obj_t *card = lv_obj_create(scr);
    lv_obj_set_pos(card, 10, 42);
    lv_obj_set_size(card, 120, 118);
    lv_obj_set_style_bg_color(card, lv_color_hex(uiHexPanel()), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 6, 0);
    lv_obj_set_style_border_width(card, 0, 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(card, LV_SCROLLBAR_MODE_OFF);

    lv_obj_t *qrBg = lv_obj_create(card); /* 白底衬（A8 码的黑模块画其上，保静区白） */
    lv_obj_set_pos(qrBg, 11, 1);
    lv_obj_set_size(qrBg, 97, 97);
    lv_obj_set_style_bg_color(qrBg, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(qrBg, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(qrBg, 4, 0);
    lv_obj_set_style_border_width(qrBg, 0, 0);
    lv_obj_clear_flag(qrBg, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *qr = lv_image_create(card);
    lv_image_set_src(qr, &qr_about);
    lv_obj_set_pos(qr, 11, 1);
    lv_obj_set_style_img_recolor(qr, lv_color_hex(0x0A0A0E), 0);
    lv_obj_set_style_img_recolor_opa(qr, LV_OPA_COVER, 0);

    lv_obj_t *cap = lv_label_create(card); /* 卡内底注（卡片中线对齐） */
    lv_obj_set_style_text_font(cap, uiFontBody(), 0);
    lv_obj_set_style_text_color(cap, lv_color_hex(uiHexDim()), 0);
    lv_label_set_text(cap, "扫码访问");
    lv_obj_align(cap, LV_ALIGN_TOP_MID, 0, 100);

    /* 右栏滚动视口+内容容器（子溢出裁剪=视口；滚动=容器 y 平移） */
    lv_obj_t *view = lv_obj_create(scr);
    lv_obj_set_pos(view, 140, ABOUT_VIEW_Y);
    lv_obj_set_size(view, 172, ABOUT_VIEW_H);
    lv_obj_set_style_bg_opa(view, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(view, 0, 0);
    lv_obj_set_style_pad_all(view, 0, 0);
    lv_obj_clear_flag(view, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(view, LV_SCROLLBAR_MODE_OFF);
    s_aboutContent = lv_obj_create(view);
    lv_obj_set_pos(s_aboutContent, 0, 0);
    lv_obj_set_size(s_aboutContent, 172, ABOUT_CONTENT_H);
    lv_obj_set_style_bg_opa(s_aboutContent, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_aboutContent, 0, 0);
    lv_obj_set_style_pad_all(s_aboutContent, 0, 0);
    lv_obj_clear_flag(s_aboutContent, LV_OBJ_FLAG_SCROLLABLE);

    for (int i = 0; i < ABOUT_ROWS_N; i++)
    {
        lv_obj_t *l = lv_label_create(s_aboutContent);
        lv_obj_set_style_text_font(l, uiFontSmall(), 0); /* 恒 16：ABOUT_STEP 18 固定行距（墨迹 17 贴行，互审实测） */
        /* 16px 归一：最长行「二合一 嘉立创-abcdef2022」192 > 视口 172 → DOTS 截尾 */
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        lv_obj_set_width(l, 172);
        lv_obj_set_style_text_color(l, lv_color_hex(aboutRoleColor(ABOUT_ROWS[i].role)), 0);
        lv_obj_set_pos(l, 0, ABOUT_ROWS[i].y);
        if (ABOUT_ROWS[i].txt)
            lv_label_set_text(l, ABOUT_ROWS[i].txt);
        else
        { /* §17.8 摘要一行（双击进 restartPage；原 y134 常驻位随重设计并入滚动流） */
            char snap[64];
            crashlog_desc(snap, sizeof(snap));
            lv_label_set_text(l, snap);
        }
    }

    /* 右缘滚动条（项目惯例：暗轨+琥珀 thumb；settings 同款几何） */
    lv_obj_t *track = lv_obj_create(scr);
    lv_obj_set_pos(track, 314, ABOUT_VIEW_Y);
    lv_obj_set_size(track, 3, ABOUT_VIEW_H);
    lv_obj_set_style_bg_color(track, lv_color_hex(uiHexPanelHi()), 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(track, 1, 0);
    lv_obj_set_style_border_width(track, 0, 0);
    lv_obj_clear_flag(track, LV_OBJ_FLAG_SCROLLABLE);
    s_aboutSbThumb = lv_obj_create(scr);
    lv_obj_set_style_bg_color(s_aboutSbThumb, lv_color_hex(uiHexBrand()), 0);
    lv_obj_set_style_bg_opa(s_aboutSbThumb, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_aboutSbThumb, 1, 0);
    lv_obj_set_style_border_width(s_aboutSbThumb, 0, 0);
    lv_obj_clear_flag(s_aboutSbThumb, LV_OBJ_FLAG_SCROLLABLE);

    aboutScrollApply();
}

static void about_on_event(DialEvent ev, int8_t steps)
{
    switch (ev)
    {
    case DIAL_UP:
    case DIAL_HOLD_UP:
    case DIAL_DOWN:
    case DIAL_HOLD_DOWN:
        /* 方案 B（2026-10-19）：拨轮上下=右栏逐行滚动（每格一行；连转乘 steps；
         * DIAL 契约 steps 带符号，DOWN 为负——v2.23.21 音量方向因子前科） */
        s_aboutOff += (int)steps * ABOUT_STEP;
        if (s_aboutOff < 0) s_aboutOff = 0;
        if (s_aboutOff > s_aboutMax) s_aboutOff = s_aboutMax;
        aboutScrollApply();
        break;
    case DIAL_CLICK:
        goSettingsBack(ROW_A_ABOUT); /* 短按回一级并恢复原选中行（用户 2026-10-11） */
        break;
    case DIAL_DOUBLE_CLICK: /* §17.8：崩溃取证详情页（PC/回溯/水位/运行时长） */
        app_ui_go(&restartPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        break;
    case DIAL_LONG_PRESS:
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
        break;
    default:
        break;
    }
}

/* ===== 重启记录页（§17.8 崩溃取证详情；关于页双击进入） ===== */
static void restart_create(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, lv_color_hex(uiHexBg()), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(scr, LV_SCROLLBAR_MODE_OFF);

    lv_obj_t *t = lv_label_create(scr);
    lv_obj_set_style_text_font(t, &font_cn_22, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(uiHexBrand()), 0);
    lv_label_set_text(t, "重启记录");
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 12, 6);

    char report[256];
    crashlog_report(report, sizeof(report));
    int y = 38; /* 六行 38..153（step 18，16px 墨迹 17 需 18 步距）；距底部 hint 充裕 */
    for (char *line = strtok(report, "\n"); line; line = strtok(NULL, "\n"))
    {
        lv_obj_t *l = lv_label_create(scr);
        lv_obj_set_style_text_font(l, uiFontSmall(), 0); /* 恒 16：下方固定行距 */
        lv_obj_set_style_text_color(l, lv_color_hex(uiHexFg()), 0);
        lv_label_set_text(l, line);
        lv_obj_align(l, LV_ALIGN_TOP_LEFT, 16, y);
        y += 18;
    }

    lv_obj_t *hint = lv_label_create(scr);
    lv_obj_set_style_text_font(hint, uiFontBody(), 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(uiHexDim()), 0);
    lv_label_set_text(hint, "短按返回");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -6);
}

static void restart_on_event(DialEvent ev, int8_t steps)
{
    (void)steps;
    switch (ev)
    {
    case DIAL_CLICK:
    case DIAL_DOUBLE_CLICK:
        app_ui_go(&aboutPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        break;
    case DIAL_LONG_PRESS:
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
        break;
    default:
        break;
    }
}

/* ===== 二级：闹钟设置（docs/闹钟SSB与在线电台目录方案.md §2.2.1） =====
 * 行：开关 / 时间（双字段 ADJ，P2-7 新组件）/ 重复 / 响铃音量 / 贪睡 / 返回。
 * 开启校验（P1-4）：系统时间或时区无效当场拒绝并提示（深睡路径无 toast 渲染窗口）。
 * 时间弹窗：旋转调当前字段、单击切 时↔分、长按确认；3s 无操作=确认写入。
 * 响铃音量独立于日常音量（P1-1）：响铃走 Radio ring 覆盖通道，不改 volmap 真源。 */
static void alarmRefreshRows(void)
{
    AlarmCfg c;
    alarm_get_cfg(&c);
    /* 值拆 hint 列居右小字（与设置页值列同格式；全局走查 2026-10-12——
     * 原值嵌行名与一级/其余二级的「行名+右值」视觉语言不一致） */
    snprintf(s_text[0], sizeof(s_text[0]), "闹钟开关");
    s_hintTxt[0] = c.en ? "开" : "关";
    snprintf(s_text[1], sizeof(s_text[0]), "闹钟时间");
    snprintf(s_alarmHint[0], sizeof(s_alarmHint[0]), "%02u:%02u", c.hh, c.mm);
    s_hintTxt[1] = s_alarmHint[0];
    snprintf(s_text[2], sizeof(s_text[0]), "重复");
    s_hintTxt[2] = c.days == 0 ? "仅一次" : "每天";
    snprintf(s_text[3], sizeof(s_text[0]), "响铃音量");
    snprintf(s_alarmHint[1], sizeof(s_alarmHint[1]), "%u", c.vol);
    s_hintTxt[3] = s_alarmHint[1];
    snprintf(s_text[4], sizeof(s_text[0]), "贪睡");
    snprintf(s_alarmHint[2], sizeof(s_alarmHint[2]), "%u 分钟", alarmSnoozeMinAt(c.snooze));
    s_hintTxt[4] = s_alarmHint[2];
    snprintf(s_text[5], sizeof(s_text[0]), "返回");
    s_hintTxt[5] = "";
    s_rowN = 6;
}

static void aAdjClose(void)
{
    if (s_aAdjTimer)
    {
        lv_timer_del(s_aAdjTimer);
        s_aAdjTimer = NULL;
    }
    if (s_aAdjPanel)
        lv_obj_set_hidden(s_aAdjPanel, true);
    s_aAdjOn = false;
}

static void aAdjSync(void)
{
    if (!s_aAdjOn) return;
    if (s_aAdjVolMode)
    {
        AlarmCfg c;
        alarm_get_cfg(&c);
        lv_label_set_text_fmt(s_aAdjVal, "%u", c.vol);
        return;
    }
    AlarmCfg c;
    alarm_get_cfg(&c);
    lv_label_set_text_fmt(s_aAdjHH, "%02u", c.hh);
    lv_label_set_text_fmt(s_aAdjMM, "%02u", c.mm);
    lv_obj_set_style_text_color(s_aAdjHH, lv_color_hex(s_aAdjField == 0 ? uiHexBrand() : uiHexDim()), 0);
    lv_obj_set_style_text_color(s_aAdjMM, lv_color_hex(s_aAdjField == 1 ? uiHexBrand() : uiHexDim()), 0);
}

static void aAdjTimerCb(lv_timer_t *t)
{
    /* 无操作 3s = 确认写入（字段值即时生效，超时只是收起弹窗） */
    if (!s_aAdjOn || lv_tick_get() - s_aAdjAtMs < ADJ_TIMEOUT_MS) return;
    s_aAdjTimer = NULL;
    lv_timer_del(t);
    aAdjClose();
    alarmRefreshRows();
    renderList();
}

static void aAdjOpen(bool volMode)
{
    if (!s_aAdjPanel)
    {
        s_aAdjPanel = lv_obj_create(s_curScr);
        lv_obj_set_size(s_aAdjPanel, 190, 96);
        lv_obj_align(s_aAdjPanel, LV_ALIGN_CENTER, 0, 0);
        lv_obj_set_style_bg_color(s_aAdjPanel, lv_color_hex(uiHexPanel()), 0);
        lv_obj_set_style_bg_opa(s_aAdjPanel, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(s_aAdjPanel, UI_RADIUS_PANEL, 0);
        lv_obj_set_style_border_color(s_aAdjPanel, lv_color_hex(uiHexBrandDim()), 0);
        lv_obj_set_style_border_width(s_aAdjPanel, 2, 0);
        lv_obj_set_style_pad_all(s_aAdjPanel, 6, 0);
        lv_obj_clear_flag(s_aAdjPanel, LV_OBJ_FLAG_SCROLLABLE);
        s_aAdjHint = lv_label_create(s_aAdjPanel);
        lv_obj_set_style_text_font(s_aAdjHint, uiFontBody(), 0);
        lv_obj_set_style_text_color(s_aAdjHint, lv_color_hex(uiHexDim()), 0);
        lv_obj_align(s_aAdjHint, LV_ALIGN_BOTTOM_MID, 0, 0);
        s_aAdjHH = lv_label_create(s_aAdjPanel);
        s_aAdjMM = lv_label_create(s_aAdjPanel);
        s_aAdjColon = lv_label_create(s_aAdjPanel);
        lv_obj_set_style_text_font(s_aAdjHH, &font_cn_22, 0);
        lv_obj_set_style_text_font(s_aAdjMM, &font_cn_22, 0);
        lv_obj_set_style_text_font(s_aAdjColon, &font_cn_22, 0);
        lv_obj_set_style_text_color(s_aAdjColon, lv_color_hex(uiHexDim()), 0);
        lv_label_set_text(s_aAdjColon, ":");
        lv_obj_align(s_aAdjHH, LV_ALIGN_TOP_MID, -34, 4);
        lv_obj_align(s_aAdjColon, LV_ALIGN_TOP_MID, 0, 4);
        lv_obj_align(s_aAdjMM, LV_ALIGN_TOP_MID, 34, 4);
        s_aAdjVal = lv_label_create(s_aAdjPanel);
        lv_obj_set_style_text_font(s_aAdjVal, &font_cn_22, 0);
        lv_obj_set_style_text_color(s_aAdjVal, lv_color_hex(uiHexBrand()), 0);
        lv_obj_align(s_aAdjVal, LV_ALIGN_TOP_MID, 0, 4);
    }
    s_aAdjVolMode = volMode;
    s_aAdjField = 0;
    lv_label_set_text(s_aAdjHint, volMode ? "旋转调整 短按确认"
                                          : "旋转调整 短按换位 长按确认");
    lv_obj_set_hidden(s_aAdjHH, volMode);
    lv_obj_set_hidden(s_aAdjColon, volMode);
    lv_obj_set_hidden(s_aAdjMM, volMode);
    lv_obj_set_hidden(s_aAdjVal, !volMode);
    s_aAdjOn = true;
    s_aAdjAtMs = lv_tick_get();
    aAdjSync();
    lv_obj_set_hidden(s_aAdjPanel, false);
    if (s_aAdjTimer)
        lv_timer_del(s_aAdjTimer);
    s_aAdjTimer = lv_timer_create(aAdjTimerCb, 200, NULL);
}

static void alarmset_create(lv_obj_t *scr)
{
    buildScreen(scr, "闹钟设置");
    alarmRefreshRows();
    s_focus = 0;
    s_aAdjOn = false;
    if (s_aAdjTimer)
    {
        lv_timer_del(s_aAdjTimer);
        s_aAdjTimer = NULL;
    }
    s_aAdjPanel = NULL;
    s_aAdjHH = NULL;
    s_aAdjColon = NULL;
    s_aAdjMM = NULL;
    s_aAdjVal = NULL;
    renderList();
    lv_obj_add_event_cb(scr, page_delete_cb, LV_EVENT_DELETE, NULL);
}

static void alarmset_on_event(DialEvent ev, int8_t steps)
{
    if (s_aAdjOn)
    {
        switch (ev)
        {
        case DIAL_UP:
        case DIAL_HOLD_UP:
        case DIAL_DOWN:
        case DIAL_HOLD_DOWN:
        {
            s_aAdjAtMs = lv_tick_get();
            AlarmCfg c;
            alarm_get_cfg(&c);
            int d = (steps > 0) ? 1 : -1;
            if (s_aAdjVolMode)
            {
                int v = (int)c.vol + d;
                if (v < 0) v = 0;
                if (v > 31) v = 31;
                alarm_set_vol((uint8_t)v);
            }
            else if (s_aAdjField == 0)
            {
                int h = ((int)c.hh + d + 24) % 24;
                alarm_set_hhmm((uint8_t)h, c.mm);
            }
            else
            {
                int m = ((int)c.mm + d + 60) % 60;
                alarm_set_hhmm(c.hh, (uint8_t)m);
            }
            aAdjSync();
            break;
        }
        case DIAL_CLICK:
            if (s_aAdjVolMode)
            {
                aAdjClose(); /* 音量弹窗：短按确认 */
            }
            else
            {
                s_aAdjField ^= 1; /* 时间弹窗：短按时↔分 */
                s_aAdjAtMs = lv_tick_get();
                aAdjSync();
            }
            break;
        case DIAL_LONG_PRESS:
            aAdjClose(); /* 长按确认 */
            alarmRefreshRows();
            renderList();
            showToast("已保存");
            break;
        default:
            break;
        }
        return;
    }

    AlarmCfg c;
    alarm_get_cfg(&c);
    switch (ev)
    {
    case DIAL_UP:
    case DIAL_HOLD_UP:
    case DIAL_DOWN:
    case DIAL_HOLD_DOWN:
        moveFocus(steps);
        renderList();
        break;
    case DIAL_CLICK:
        if (s_focus == 0)
        {
            if (!c.en && !alarm_time_valid_now())
            {
                showToast("时间未同步 无法开启"); /* P1-4：设置时拒绝（深睡路径无提示窗口） */
                break;
            }
            alarm_set_en(!c.en);
            alarmRefreshRows();
            renderList();
            showToast(c.en ? "闹钟已关闭" : "闹钟已开启");
        }
        else if (s_focus == 1)
        {
            aAdjOpen(false);
        }
        else if (s_focus == 2)
        {
            alarm_set_days(c.days == 0 ? 0x7F : 0); /* 每天↔仅一次（字段=7 位掩码留扩展） */
            alarmRefreshRows();
            renderList();
        }
        else if (s_focus == 3)
        {
            aAdjOpen(true);
        }
        else if (s_focus == 4)
        {
            alarm_set_snooze_idx((uint8_t)((c.snooze + 1) % ALARM_SNOOZE_N));
            alarmRefreshRows();
            renderList();
        }
        else
        {
            goSettingsBack(ROW_A_ALARM); /* 回一级并恢复原选中行（用户 2026-10-11） */
        }
        break;
    case DIAL_LONG_PRESS:
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
        break;
    default:
        break;
    }
}

const AppPage settingsPage = {settings_create, settings_on_event, NULL, CTX_SETTING};
const AppPage appearanceSettingsPage = {appear_create, appear_on_event, NULL, CTX_SETTING}; /* 菜单排序方案 v1.1 §3.1 */
const AppPage paramSettingsPage = {param_create, param_on_event, NULL, CTX_SETTING}; /* 菜单排序方案 v1.1 §3.1 */
const AppPage keySettingsPage = {keyset_create, keyset_on_event, keySwallow, CTX_SETTING, NULL, 1}; /* 按键设置三级页（吞键+输入锁：独立键1..3 全吞，键4 走原生拨轮语义，互审 P1-6/P0-4） */
const AppPage keySelPage = {keysel_create, keysel_on_event, keySwallow, CTX_SETTING, NULL, 1}; /* 键位配置四级页（作用范围+过滤动作；吞键+输入锁） */
const AppPage wifiSettingsPage = {wifiset_create, wifiset_on_event, NULL, CTX_SETTING};
const AppPage savedNetPage = {savednet_create, savednet_on_event, NULL, CTX_SETTING};
const AppPage wifiInfoPage = {wifiinfo_create, wifiinfo_on_event, NULL, CTX_SETTING}; /* 连接信息（v2.23.194 §3） */
const AppPage lightSettingsPage = {lightset_create, lightset_on_event, NULL, CTX_SETTING};
const AppPage sleepSettingsPage = {sleepset_create, sleepset_on_event, NULL, CTX_SETTING};
const AppPage alarmSettingsPage = {alarmset_create, alarmset_on_event, NULL, CTX_SETTING};
const AppPage bootSettingsPage = {bootset_create, bootset_on_event, NULL, CTX_SETTING};
const AppPage skinPickPage = {skinpick_create, skinpick_on_event, NULL, CTX_SETTING}; /* 三级：颜色主题选择 */
const AppPage otaSettingsPage = {otaset_create, otaset_on_event, NULL, CTX_SETTING};
const AppPage otaProgressPage = {otaprog_create, otaprog_on_event, NULL, CTX_SETTING, NULL, 1}; /* keyLock=1：终态短按返回直达（§修复①，同 wifiProvPage）；升级中全吞语义不变 */
const AppPage aboutPage = {about_create, about_on_event, NULL, CTX_SETTING};
const AppPage restartPage = {restart_create, restart_on_event, NULL, CTX_SETTING}; /* §17.8 重启记录（关于双击进） */

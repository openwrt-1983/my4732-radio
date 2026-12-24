/**
 * @file WifiProvUI.cpp
 * @brief WiFi 配网页实现（docs/WiFi配网方案.md §8.1/§8.2）
 *
 * 布局（320×170 横屏，暗底琥珀配色，与菜单一致；v1.1 热点无密码，右列不放密码）：
 *   左：lv_qrcode 120×120（WIFI:T:nopass 载荷 = 热点名；扫码→加入热点→
 *       强制门户自动弹配置页）
 *   右：热点名 / 四行操作提示（含不扫码的手动加入兜底路径；2026-10-31 起设备已
 *       联网时追加第 ④ 行「或访问 <局域网IP>」=同 WiFi 免连热点直达门户，起会话
 *       时快照 staIp 非空才显示，首配场景不出现）
 *   底：状态行（phase+result 组合渲染）+「短按退出」
 * 生命周期：create→wifiProvStart()（owner 被占则仅显示提示）；DELETE→wifiProvStop()。
 * 轮询 250ms；会话收尾（IDLE）自动退出：成功→跳日历天气页（进页自动连 WiFi/
 * 对时/拉天气），其余（失败/超时/手动）→回首页。退出统一把首页复位为菜单——
 * 首次引导场景 home 即本页，不复位会形成"退出又回配网页"的陷阱。
 * 配网全程每 250ms 打一次活动点（brightness_activity_ping）：用户在手机上操作
 * 期间无拨轮输入，否则自动熄屏会在连接中途关背光（真机"配网黑屏"根因）。
 * 交互：短按/长按=退出（CONN 中也允许）；旋转不解释。
 * 字体注意：中文行用 font_cn_*（simhei 子集，无 FontAwesome 符号），符号只出现在
 * montserrat 标签（LV_SYMBOL_* 不在子集内）。
 */
#include "UiFont.h" /* uiFontSmall：密排豁免页恒 14 */
#include "WifiProvUI.h"
#include "UiTheme.h"
#include "WifiProv.h"
#include "Brightness.h"
#include <lvgl.h>
#include <stdio.h>
#include <string.h>

LV_FONT_DECLARE(font_cn_16);
LV_FONT_DECLARE(font_cn_22);


#define QR_SIZE 120 /* 128 会压到底部状态行（170 高：标题 26 + 状态行 20，余量 124）；sim 出图已核 */
#define QR_Y 28
#define POLL_MS 250

static lv_obj_t *s_qr, *s_lblName, *s_lblLan, *s_lblLanIp, *s_lblStatus;
static lv_timer_t *s_pollTimer = NULL;
static bool s_seenActive = false; /* 见过非 IDLE（防启动瞬间的快照误判收尾） */
static bool s_started = false;
static bool s_qrDone = false;
static const AppPage *s_exitPage = NULL; /* 退出目的地（缺省 NULL=直接 go_home） */
static const AppPage *s_okPage = NULL;   /* 成功收尾目的地（NULL=同普通退出回首页） */

void wifiProvUI_setExitPage(const AppPage *page) { s_exitPage = page; }
void wifiProvUI_setOkPage(const AppPage *page) { s_okPage = page; }

/* 退出：目的地已注入则把首页复位过去再走（首次引导陷阱，§8.4）。
 * 成功收尾（ok 且注入了目标页，固件=日历天气页）：直接进目标页——凭据已入库，
 * 日历页进页即自动连 WiFi/对时/拉天气；首页仍是菜单，长按回首页语义不变。 */
static void exitToMenu(bool ok)
{
    if (s_exitPage)
        app_ui_set_home(s_exitPage);
    if (ok && s_okPage)
        app_ui_go(s_okPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    else
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
}

static void page_delete_cb(lv_event_t *e)
{
    (void)e;
    if (s_pollTimer)
    {
        lv_timer_del(s_pollTimer);
        s_pollTimer = NULL;
    }
    if (s_started)
    {
        wifiProvStop(); /* 统一收尾：停 AP/DNS/WebServer、释放 owner */
        s_started = false;
    }
}

/* 首帧 QR/信息渲染（START 受理后任务 25ms 内填快照；轮询里补齐） */
static void renderApInfo(const WifiProvSnap &s)
{
    if (s_qrDone || !s.apSsid[0])
        return;
    lv_qrcode_update(s_qr, s.qrPayload, (uint32_t)strlen(s.qrPayload));
    lv_label_set_text_fmt(s_lblName, LV_SYMBOL_WIFI " %s", s.apSsid); /* montserrat_14 含符号，不放中文 */
    /* ④ 局域网入口（2026-10-31）：仅设备已联网（快照 staIp 非空）才出现，与 ③
     * 热点路线对仗；IP 访问只在会话存活期有效——本页可见即会话在，语义自洽。
     * 16px 归一（2026-11-03）：「④ 或访问 +15 字 IP」=200px 出屏（340>320）→
     * 拆两 label：④ 号 cn_16 + IP 纯 ASCII 走 montserrat_14（120px 贴 ④ 右） */
    if (s.staIp[0])
    {
        lv_label_set_text(s_lblLan, "④");
        lv_label_set_text(s_lblLanIp, s.staIp);
    }
    s_qrDone = true;
}

/* 状态行：phase+result 组合（纯中文文案，font_cn_14 无符号字形） */
static void renderStatus(const WifiProvSnap &s)
{
    char buf[96];
    lv_opa_t opa = LV_OPA_COVER;
    uint32_t col = uiHexDim();
    if (s.phase == WPROV_AP_UP)
    {
        if (s.result == WPROV_RES_FAIL)
        {
            snprintf(buf, sizeof(buf), "失败：%s", s.err); /* 手机端同显原因，设备端不赘述 */
            col = UI_RED;
        }
        else if (s.stationNum > 0)
        {
            snprintf(buf, sizeof(buf), "手机已连上热点，请在手机上操作");
            col = uiHexFg();
        }
        else
        {
            snprintf(buf, sizeof(buf), "等待手机连接…");
        }
    }
    else if (s.phase == WPROV_CONN)
    {
        snprintf(buf, sizeof(buf), "配置中：正在连接 %s …", s.staSsid);
        col = uiHexFg();
    }
    else if (s.phase == WPROV_OK_CLOSING)
    {
        /* 门户保持（六项优化方案 §C）：手机已跳门户编辑，STA IP 在热点未断时无意义 */
        snprintf(buf, sizeof(buf), "手机编辑中 短按退出");
        col = UI_OK;
    }
    else
    {
        buf[0] = 0;
        opa = LV_OPA_TRANSP;
    }
    lv_label_set_text(s_lblStatus, buf);
    lv_obj_set_style_text_color(s_lblStatus, lv_color_hex(col), 0);
    lv_obj_set_style_opa(s_lblStatus, opa, 0);
}

static void poll_timer_cb(lv_timer_t *t)
{
    (void)t;
    WifiProvSnap s;
    wifiProvPoll(&s);

    /* 配网全程屏幕常亮：手机操作期间没有拨轮输入，不打点会被自动熄屏关背光 */
    brightness_activity_ping();

    if (s.phase != WPROV_IDLE)
        s_seenActive = true;

    renderApInfo(s);

    if (!s_started)
        return; /* START 被拒（owner 占用）：维持 create 时的提示，不刷"正在启动" */

    if (!s_seenActive)
    {
        lv_label_set_text(s_lblStatus, "正在启动热点…");
        return;
    }
    if (s.phase == WPROV_IDLE)
    {
        /* 会话收尾：成功→跳日历天气页；失败/超时/退出→回首页（先删自身定时器防野指针） */
        bool ok = (s.result == WPROV_RES_OK);
        lv_timer_del(t);
        s_pollTimer = NULL;
        exitToMenu(ok);
        return;
    }
    renderStatus(s);
}

static void prov_create(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, lv_color_hex(uiHexBg()), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(scr, LV_SCROLLBAR_MODE_OFF);

    /* 标题 */
    lv_obj_t *title = lv_label_create(scr);
    lv_obj_set_style_text_font(title, &font_cn_22, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(uiHexBrand()), 0);
    lv_label_set_text(title, "设备配置");
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 10, 4);

    /* 左：二维码（载荷由轮询补上；先用占位数据建对象占住布局） */
    s_qr = lv_qrcode_create(scr);
    lv_qrcode_set_size(s_qr, QR_SIZE);
    lv_qrcode_set_dark_color(s_qr, lv_color_hex(UI_QR_DARK));
    lv_qrcode_set_light_color(s_qr, lv_color_hex(UI_QR_LIGHT));
    lv_obj_align(s_qr, LV_ALIGN_TOP_LEFT, 10, QR_Y);

    /* 右列（x=140 起：原 148 左移 8px，给 ④ 行最长 IP「x.x.x.x」15 字符留出屏余量；
     * v1.1 无密码行，提示上移补位） */
    s_lblName = lv_label_create(scr);
    lv_obj_set_style_text_font(s_lblName, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lblName, lv_color_hex(uiHexFg()), 0);
    lv_label_set_text(s_lblName, "");
    lv_obj_align(s_lblName, LV_ALIGN_TOP_LEFT, 140, 28);

    const char *hints[3] = {
        "① 手机扫码进入配置页",
        "② 自动弹出配置界面",
        "③ 或访问 192.168.4.1",
    };
    for (int i = 0; i < 3; i++)
    {
        lv_obj_t *h = lv_label_create(scr);
        lv_obj_set_style_text_font(h, uiFontSmall(), 0);
        lv_obj_set_style_text_color(h, lv_color_hex(uiHexDim()), 0);
        lv_label_set_text(h, hints[i]);
        lv_obj_align(h, LV_ALIGN_TOP_LEFT, 140, 56 + i * 24);
    }

    /* ④ 局域网配置入口（设备已联网才有内容，renderApInfo 一次性填充）；
     * 16px 归一：④ 号与 IP 拆两 label（IP 走 montserrat_14 纯 ASCII） */
    s_lblLan = lv_label_create(scr);
    lv_obj_set_style_text_font(s_lblLan, uiFontSmall(), 0);
    lv_obj_set_style_text_color(s_lblLan, lv_color_hex(uiHexDim()), 0);
    lv_label_set_text(s_lblLan, "");
    lv_obj_align(s_lblLan, LV_ALIGN_TOP_LEFT, 140, 128); /* ③(104) 下一拍 */
    s_lblLanIp = lv_label_create(scr);
    lv_obj_set_style_text_font(s_lblLanIp, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lblLanIp, lv_color_hex(uiHexDim()), 0);
    lv_label_set_text(s_lblLanIp, "");
    lv_obj_align(s_lblLanIp, LV_ALIGN_TOP_LEFT, 164, 131);

    /* 底部状态行 + 退出提示；16px 归一：状态 DOTS 定宽 232（10..242），
     * 退出「短按退出」64（246..310）不再重叠（原最长 15 字 240 → 250 压退出） */
    s_lblStatus = lv_label_create(scr);
    lv_obj_set_style_text_font(s_lblStatus, uiFontSmall(), 0);
    lv_obj_set_style_text_color(s_lblStatus, lv_color_hex(uiHexDim()), 0);
    lv_label_set_long_mode(s_lblStatus, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_lblStatus, 232);
    lv_label_set_text(s_lblStatus, "正在启动热点…");
    lv_obj_align(s_lblStatus, LV_ALIGN_BOTTOM_LEFT, 10, -6);

    lv_obj_t *lblExit = lv_label_create(scr);
    lv_obj_set_style_text_font(lblExit, uiFontSmall(), 0);
    lv_obj_set_style_text_color(lblExit, lv_color_hex(uiHexDim()), 0);
    lv_label_set_text(lblExit, "短按退出");
    lv_obj_align(lblExit, LV_ALIGN_BOTTOM_RIGHT, -10, -6);

    /* 进入会话（owner CAS 同步返回成败；附录 Q：拒绝原因分流，可重试） */
    s_seenActive = false;
    s_qrDone = false;
    int res = wifiProvStartRes();
    s_started = (res == WPROV_START_OK);
    if (!s_started)
        lv_label_set_text(s_lblStatus, res == WPROV_START_NOMEM ? "内存不足，请稍后再试"
                                                                : "网络被其他功能占用，请稍后再试");

    s_pollTimer = lv_timer_create(poll_timer_cb, POLL_MS, NULL);
    lv_obj_add_event_cb(scr, page_delete_cb, LV_EVENT_DELETE, NULL);
}

/* 拨轮：短按/长按=退出（停 AP 回菜单，CONN 中也允许）；旋转不解释 */
static void prov_on_event(DialEvent ev, int8_t steps)
{
    (void)steps;
    switch (ev)
    {
    case DIAL_CLICK:
    case DIAL_LONG_PRESS:
    {
        WifiProvSnap cur; /* 事件上下文取快照副本（wifiProvPoll=互斥锁拷贝，无副作用） */
        wifiProvPoll(&cur);
        bool okClosing = (cur.phase == WPROV_OK_CLOSING); /* 门户保持期=成功收尾（六项优化 §C） */
        if (s_pollTimer)
        {
            lv_timer_del(s_pollTimer);
            s_pollTimer = NULL;
        }
        wifiProvStop();
        s_started = false;
        /* 门户保持期退出=成功收尾（跳 okPage 天气页，六项优化方案 §C）；
         * 其余阶段退出维持原语义（回菜单） */
        exitToMenu(okClosing);
        break;
    }
    default:
        break;
    }
}

/* keyLock=1（docs/WiFi状态统一与配置交互修复方案.md §1）：键4 走原生拨轮语义直达
 * 本页（短按/长按=退出），键1-3 全吞——3afe5d3 键4 绑定重映射后未设 keyLock，
 * 出厂透传 KA_D_CLICK 被 pageBlocksKeys 拦截=短按退出失效的根因 */
const AppPage wifiProvPage = {prov_create, prov_on_event, NULL, 0, NULL, 1};

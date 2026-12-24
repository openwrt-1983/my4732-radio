/**
 * @file main.cpp
 * @brief LVGL 脱机模拟器：真实 LVGL 软件渲染管线跑 RadioUI v2，帧导出 PNG 可读 raw
 *
 * 用法：sim.exe <场景> [帧数]
 *   场景（交互方案 v2）：
 *     normal  主界面（AUTO 模式，FM 97.40）
 *     band    双击开波段轮盘          band2 轮盘转动 3 格后
 *     menu    长按全功能菜单          menu2 菜单二级（电台列表）
 *     volc    HOLD 音量弹窗（白底居中）
 *     icon1   手动模式（放大镜）      icon0 自动模式（圆环+A）  icon2 电台模式（列表）
 *     nopreset SW 波段 + 直注入 PRESET（§40 后空列表残留态=手册「无电台信息」截图语义）
 *     bfo     LSB 模式拍频调整弹窗
 *     mw      MW 波段                 fm100 100.00 最宽   sw10 SW 10000   weak 弱信号
 *   场景（启动链 v2.22：真机装配 bootPage→home，见下方装配段）：
 *     boot    启动动画自然播放（帧数默认 195=播完进菜单；可传帧数看中段）
 *     bootskip 帧 30 按压跳过 → 主菜单（跳过路径）
 *     mm0..mm4     主菜单 5 聚焦位稳态（含电池状态栏）
 *     mm0_go..mm4_go 短按进入对应功能页（真实旋转+click 事件链）
 *     firstboot    真机 needProv 判定（凭据空→boot 播完进配网页）
 * 输出：frame.raw（RGB565）——tools/shot_all.py 转 PNG
 */
#include <lvgl.h>
#include "UiTheme.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "AppUI.h"
#include "RadioUI.h"
#include "RadioUiHw.h" /* uiFreqFontSet（v2.17b 候选字体场景） */
#include "RadioUiBandList.h" /* §17.22 兜底列表效果稿场景 */
#include "NetRadioUI.h"
#include "NetSrcPicker.h" /* npick* 网收双击源类弹层效果稿场景（docs/网收双击源类弹层方案.md §7） */
#include "WeatherUI.h"
#include "ClockUI.h"  /* v1.4 时钟独立入口 */
#include "WifiProvUI.h"
#include "SettingsUI.h"
#include "BootAnim.h"
#include "MainMenu.h"
#include "menu_icons.h" /* 彩色图标套件表（sim/menu_icons 生成物，审核用） */
#include "WifiCreds.h" /* wifiStoreCount/SkipGet：firstboot 场景真机 needProv 判定 */
#include "Brightness.h" /* disp_bootpage：开机默认装配镜像读值（假体在 radio_stub） */
#include "Radio.h"
#include "DialEncoder.h"
#include "HwKeys.h"   /* 四物理按键绑定表（sim：RAM 镜像，键盘/场景注入直调 app_ui_handle_key） */
#include "FavStore.h" /* 收藏存取（sim：RAM 持久化装配） */
#include "FavUI.h"    /* favPage（收藏列表场景） */
#include "NetRadio.h" /* NetRadioStatus/cur_ids（收藏功能补全 §6 场景；纯 C 头 sim 安全，
                       * 与上方局部假体声明同签名共存） */
#include "CastUI.h"   /* castPage（音频推送统一播放页场景；音频推送终极形态方案.md） */
#include "WebDavUI.h" /* webdavPage（定阅播放页场景；docs/WebDAV订阅播放方案.md） */
#include "UiMemOverlay.h" /* 内存余量全局浮层（标题栏方案 v1.4） */
#include "CastService.h" /* cast_sim_takeover 注态/owner 查询 */
#include "AirPlay.h" /* cast_off/ap_only/dl_only 场景注开关（桩在 radio_stub） */
#include "Dlna.h"    /* 同上+Dlna::start 注 started */
#include "SubSync.h"   /* subsync 场景：进度/状态注态（docs/播放中刷新订阅方案.md） */
#include "SubSyncUI.h" /* 刷新进度弹窗 */
/* radio_stub.cpp 注态钩子（dlna 系场景）：st 0=ADVERTISING 1=PLAYING 2=PAUSED 3=CONNECTING */
void simDlnaSetState(int st, const char *title);
/* radio_stub.cpp 注态钩子（cast_ap 场景）：st 0=IDLE 1=ADVERTISING 2=STREAMING */
void simAirPlaySetState(int st);
/* 2.26.2 subsync 场景注态（radio_stub/subsync_stub） */
extern "C" void radioSubSimProgress(uint8_t stage, int32_t got, int32_t total);
extern "C" void podsubSimProgress(uint8_t stage, int32_t got, int32_t total);
extern "C" void subSyncSimSet(uint8_t phase, uint8_t kind, uint8_t result, const char *msg);
void simAirPlaySetTiming(bool playing); /* §13.6 真播位注入（cast_ap_pause） */
#include "NetSrc.h"   /* NSRC_*/QTFM 表（收藏种子注入） */

extern "C" void uiSimSetRssiBase(int v);
extern "C" void uiSimSetCharging(bool c);
extern "C" void uiSimSetBattery(int mv, int pct, int usb); /* 标题栏方案：电池注入（stub 恒 79% 缺省） */
extern "C" void uiSimSetWifiGlobal(int st, int lv); /* 标题栏方案：主菜单全局 WiFi 注入 */
extern "C" void uiSimSetMem(int intK, int psK);     /* 标题栏方案：资源栏/浮层注入 */
extern "C" void uiSimSetBgTasks(int fm, int net, int ext); /* 标题栏方案：FM/NET/ext 后台位注入 */
extern "C" void uiSimSetWifi(int state, int level, int clients); /* v2.3 WiFi 四态注入 */
extern "C" void uiSimSetWifiGlobal(int st, int lv); /* v2.23.194 全局口径注入（radio_stub） */
extern "C" void uiSimSetWifiPrio(int phase, const char *ip); /* v2.23.194 优先连接相位注入（wifi_prov_stub） */
extern "C" void uiSimSetWifiLink(int up, const char *ssid, const char *ip); /* v2.23.194 链路信息注入 */
extern "C" void uiSimSetAnimFx(int fx); /* v2.12 动画效果注入 */
extern "C" void uiSimSetReady(bool r);  /* v2.13 芯片未就绪注入 */
extern "C" void uiSimSetTimeValid(bool v); /* v2.3 时钟占位场景 */
extern "C" void uiSimSetNetClock(bool v);  /* v2.14 NTP 时钟有效开关 */
extern "C" void uiSimSetRds(bool v);       /* v2.14 RDS 有效开关（三级优先链验证） */
extern "C" void uiSimTickRadio(void);      /* v2.6 模拟 radio 任务拍进（seek 异步生效） */
extern "C" void uiSimSetWeatherScene(int kind); /* 日历天气假体注入（weather_stub） */
extern "C" void uiSimSetProvScene(int kind);    /* WiFi 配网假体注入（wifi_prov_stub） */
extern "C" void otaSimSetScene(int kind);       /* 固件升级假体注入（ota_stub，OTA 方案 §7） */
extern "C" void netSimSetState(int wifi, int play, const char *title); /* 网收状态注入（radio_stub） */
extern "C" void netSimSetErr(const char *err); /* 六修 §2.B：过程态 errInfo 注入（启动中/重试） */
extern "C" void netSimSetStation(const char *name, int cat, int st); /* 选中台注入（§11.1 假体；name=NULL=清空，cat/st 可 -1） */
extern "C" void uiSimGetMutexReq(int *ampHold, int *power); /* 互斥请求记录读出（§11.2 断言钩子） */
uint8_t netradio_spec_style(void);        /* 频谱风格假体（radio_stub；C++ 链接同真头） */
void netradio_cmd_spec_style(uint8_t st);
uint8_t netradio_ui_pref(void);           /* 界面偏好假体（radio_stub；界面与双击改绑方案 §2.2） */
void netradio_cmd_ui_pref(uint8_t v);
void netradio_cmd_play(int cat, int idx); /* 播放命令假体（radio_stub；netcat_star 星标前置用） */
int netradio_cur_cat(void);               /* 任务侧当前分类（netplay_cat 探针用，§10互审 P1-3） */
int netradio_cur_station(void);
const char *netradio_station_name(int cat, int idx);
void netradio_get_status(NetRadioStatus *out); /* 收藏功能补全 §6 场景用（NetRadio.h 经 NetRadioUI 链可见） */
bool netradio_cur_ids(uint16_t *catId, uint32_t *stnId);
bool netPlayUI_isOpen(void);              /* 播放页覆盖层在场（NetRadioPlayUI） */
extern "C" void uiSimSetNetLogo(int ready); /* 台标图假体就绪注入（台标图方案 §10） */
extern "C" void uiSimPrefillSig(int seconds, int rssiBase); /* 信号曲线预填（信号曲线与ETM扫频方案 §6） */
extern "C" void uiSimSetAlarmRing(bool on);                 /* 闹钟响铃态注入（闹钟SSB与在线电台目录方案 §2） */
extern "C" void uiSimPrefillWf(int rows);                    /* 瀑布行预填（附录 D；帧 3 注入避开发起时的清帧） */
extern "C" void uiSimSetBootPage(int v);                     /* 开机默认值注入（docs/开机默认方案.md §6） */
extern "C" void uiSimSeedWifiCreds(int n);                   /* 已存网络种子注入（WiFi设置方案 §4.3） */

/* ===== 收藏 RAM 持久化（sim 装配；物理按键与收藏方案 §2.1——sim 不镜像采样链/不落盘） ===== */
static bool s_favSimOk = false;
static uint8_t s_favSimN = 0;
static FavItem s_favSim[FAV_MAX];
static bool favSimLoad(uint8_t *n, FavItem *items)
{
    if (!s_favSimOk) return false;
    *n = s_favSimN;
    memcpy(items, s_favSim, sizeof(FavItem) * s_favSimN);
    return true;
}
static void favSimSave(uint8_t n, const FavItem *items)
{
    s_favSimOk = true;
    s_favSimN = n;
    memcpy(s_favSim, items, sizeof(FavItem) * n);
}
/* 收藏种子（favlist 场景用；radio 条目×2 + net 条目×1 混合） */
static void uiSimSeedFavs(void)
{
    s_favSimOk = false; /* 重置装载态 */
    favStoreInit(favSimLoad, favSimSave);
    FavItem it;
    memset(&it, 0, sizeof(it));
    it.type = 1;
    it.net.src = NSRC_QTFM;
    it.net.catId = 120 + 1;                       /* QTFM 音乐类（虚拟类号） */
    it.net.stnId = QTFM_STATIONS[QTFM_CATS[1].off].cid; /* 音乐类首台 cid（回放链可命中） */
    snprintf(it.name, sizeof(it.name), "%s", netradio_station_name(120 + 1, 0));
    favStoreAdd(&it);
    memset(&it, 0, sizeof(it));
    it.type = 0;
    it.radio.band = 0; /* FM1 */
    it.radio.freqKhz = 98100;
    snprintf(it.name, sizeof(it.name), "%s", "FM 98.1MHz");
    favStoreAdd(&it);
    memset(&it, 0, sizeof(it));
    it.type = 0;
    it.radio.band = 6; /* MW */
    it.radio.freqKhz = 549;
    snprintf(it.name, sizeof(it.name), "%s", "MW 549kHz");
    favStoreAdd(&it);
}

/* 宣传视频收藏种子（2026-11-19）：跨源混排——FM / 中波 / 网收 / RSS 播客节目。
 * 头插序=add 逆序，故显示自上而下 = 中波 549 → FM 97.4 → 大猫1台 → 三体第3集。
 * 播客条目走真 podsub 假体名（radio_stub 种子），回放链可命中。 */
static void uiSimSeedPromoFavs(void)
{
    s_favSimOk = false;
    favStoreInit(favSimLoad, favSimSave);
    FavItem it;
    memset(&it, 0, sizeof(it));
    it.type = 1;
    it.net.src = NSRC_PODCAST;
    it.net.catId = NRC_POD_CAT;
    it.net.stnId = 2;
    snprintf(it.name, sizeof(it.name), "%s", netradio_station_name(NRC_POD_CAT, 2));
    favStoreAdd(&it);
    memset(&it, 0, sizeof(it));
    it.type = 1;
    it.net.src = NSRC_RADIO;
    it.net.catId = 1;
    it.net.stnId = 1;
    snprintf(it.name, sizeof(it.name), "%s", netradio_station_name(1, 1));
    favStoreAdd(&it);
    memset(&it, 0, sizeof(it));
    it.type = 0;
    it.radio.band = 0; /* FM1 */
    it.radio.freqKhz = 97400;
    snprintf(it.name, sizeof(it.name), "%s", "FM 97.4MHz");
    favStoreAdd(&it);
    memset(&it, 0, sizeof(it));
    it.type = 0;
    it.radio.band = 6; /* MW */
    it.radio.freqKhz = 549;
    snprintf(it.name, sizeof(it.name), "%s", "MW 549kHz");
    favStoreAdd(&it);
}

/* 失效标种子（favdead 场景；收藏功能补全方案 §4/§6）：活/死两态混排——
 * 本地活（catId=1/stnId=2，wifi_prov_stub 假目录命中）/本地死（stnId=99 不在目录）/
 * QTFM 活（真表首台 cid）/QTFM 死（cid 999999 不在表）。
 * 头插序=add 逆序：QTFM死→QTFM活→本地死→本地活（5 行窗内全可见） */
static void uiSimSeedFavsDead(void)
{
    s_favSimOk = false;
    favStoreInit(favSimLoad, favSimSave);
    FavItem it;
    memset(&it, 0, sizeof(it));
    it.type = 1;
    it.net.src = NSRC_RADIO;
    it.net.catId = 1;
    it.net.stnId = 2; /* 假目录「新闻」类第 2 台=活 */
    snprintf(it.name, sizeof(it.name), "%s", "新闻台2");
    favStoreAdd(&it);
    memset(&it, 0, sizeof(it));
    it.type = 1;
    it.net.src = NSRC_RADIO;
    it.net.catId = 1;
    it.net.stnId = 99; /* 目录无此 id=死 */
    snprintf(it.name, sizeof(it.name), "%s", "下架的台");
    favStoreAdd(&it);
    memset(&it, 0, sizeof(it));
    it.type = 1;
    it.net.src = NSRC_QTFM;
    it.net.catId = 120 + 1;
    it.net.stnId = QTFM_STATIONS[QTFM_CATS[1].off].cid;
    snprintf(it.name, sizeof(it.name), "%s", netradio_station_name(120 + 1, 0));
    favStoreAdd(&it);
    memset(&it, 0, sizeof(it));
    it.type = 1;
    it.net.src = NSRC_QTFM;
    it.net.catId = 120 + 1;
    it.net.stnId = 999999u; /* 表无此 cid=死 */
    snprintf(it.name, sizeof(it.name), "%s", "已停播电台");
    favStoreAdd(&it);
}
extern "C" void uiSimSetNetRadio(int en);                  /* 网收功能开关注入（六项优化方案 §B） */
extern "C" void uiSimSetDbgMem(int on);                    /* 调试信息开关镜像注入（2026-11-03） */
extern "C" void uiSimSetFontBig(int v);                      /* 大字档直设注入（docs/字体大小切换方案.md §4.5） */
extern "C" void uiSimSetPreset(int band, int slot, uint32_t khz); /* 跳槽预置表注入（§30.3 徽章口径出图） */
extern "C" void uiSimSetAutoscanDemo(bool en); /* §40：演示存台开关（seekauto0 取证） */
extern "C" void uiSimSetCrashResidue(int on); /* §17.8 崩溃残留注入（restart_full 六行态出图） */
extern "C" void uiSimSetBlOff(int v);       /* 熄屏态直设注入（docs/亮度变暗方案.md §10 守卫测试） */
/* ---- 物理键注入（sim）：键1..3 电平直驱 HwKeys 手势状态机（bit0..2） ----
 * BOOT 音量键已下线（2026-10-23），原 uiSimSetButtons(A/B) 一并退役；
 * 新入口按 HwKeys 的真机语义喂电平+虚拟时钟（sim_tick，与 lv_timer 同源）。 */
static uint16_t s_keyMask = 0;
extern "C" void uiSimSetKeys(uint16_t mask) { s_keyMask = mask; }
extern "C" void uiSimSetClockOffset(int32_t secs); /* 时钟页确定性时刻注入（§15.6 逐帧验收；ClockUI.cpp sim 分支） */

static uint16_t s_frame[320 * 170];

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    (void)disp;
    lv_coord_t w = area->x2 - area->x1 + 1;
    lv_coord_t h = area->y2 - area->y1 + 1;
    for (lv_coord_t y = 0; y < h; y++)
        for (lv_coord_t x = 0; x < w; x++)
        {
            const uint8_t *p = px_map + ((y * w + x) * 2);
            uint16_t v = p[0] | (p[1] << 8);
            int dx = area->x1 + x, dy = area->y1 + y;
            if (dx >= 0 && dx < 320 && dy >= 0 && dy < 170)
                s_frame[dy * 320 + dx] = v;
        }
    lv_display_flush_ready(disp);
}

static uint32_t sim_tick = 0;
static uint32_t my_tick(void) { return sim_tick; }
static time_t s_clkBase = 0; /* clk* 场景钉死基准时刻（§15.6 逐帧验收用；0=未启用） */
/* 模拟时钟注入 stub（否则墙钟 vs 模拟钟双轨，按 uiMillis 计时的逻辑在出图器里永不到期） */
extern "C" void uiSimSetTick(uint32_t t);

/* ===== autoicon 场景：AUTO 模式图标候选对比（v2.16b 选型，纯展示不走收音机页） =====
 * 每行 = 真机尺寸 30×22 青底黑图形（与顶栏 uiModeIconObj 一致）+ 2 倍放大 + 中文标注；
 * autoicon=候选 0..2，autoicon2=候选 3..5 */
LV_FONT_DECLARE(font_cn_16);

static lv_area_t aiRect(int x, int y, int s, int ox, int oy, int w, int h)
{
    lv_area_t a = {x + ox * s, y + oy * s, x + (ox + w) * s - 1, y + (oy + h) * s - 1};
    return a;
}

/* 单候选绘制：id 0..5，s=1 真机尺寸 / s=2 放大；ox/oy/w/h 均为 30×22 块内偏移 */
static void drawAutoIconCand(lv_layer_t *layer, int id, int x, int y, int s)
{
    lv_draw_rect_dsc_t rd;
    lv_draw_rect_dsc_init(&rd);
    rd.bg_color = lv_color_hex(uiHexData()); /* 真机数据青同款（UiTheme） */
    rd.bg_opa = LV_OPA_COVER;
    rd.border_width = 0;
    lv_area_t blk = aiRect(x, y, s, 0, 0, 30, 22);
    lv_draw_rect(layer, &rd, &blk);

    lv_draw_rect_dsc_init(&rd);
    rd.bg_color = lv_color_hex(0x000000);
    rd.bg_opa = LV_OPA_COVER;
    rd.radius = LV_RADIUS_CIRCLE;
    lv_draw_rect_dsc_t hole;
    lv_draw_rect_dsc_init(&hole);
    hole.bg_color = lv_color_hex(0x00D8F0);
    hole.bg_opa = LV_OPA_COVER;
    hole.radius = LV_RADIUS_CIRCLE;
    hole.border_width = 0;

    lv_draw_line_dsc_t ld;
    lv_draw_line_dsc_init(&ld);
    ld.color = lv_color_hex(0x000000);
    ld.opa = LV_OPA_COVER;
    ld.width = 2 * s;

    lv_area_t a1, a2, a3, a4;
    lv_point_precise_t p1, p2;

    switch (id)
    {
    case 0: /* 现版表盘（对照；RadioUI modeIconDrawCb AUTO 分支同款） */
        a1 = aiRect(x, y, s, 7, 3, 16, 16);
        lv_draw_rect(layer, &rd, &a1);
        a2 = aiRect(x, y, s, 10, 6, 10, 10);
        lv_draw_rect(layer, &hole, &a2);
        ld.width = 3 * s;
        p1.x = x + 15 * s; p1.y = y + 11 * s;
        p2.x = x + 18 * s; p2.y = y + 7 * s;
        ld.p1 = p1; ld.p2 = p2;
        lv_draw_line(layer, &ld);
        a3 = aiRect(x, y, s, 13, 9, 4, 4);
        lv_draw_rect(layer, &rd, &a3);
        break;
    case 1: /* 循环箭头（FontAwesome REFRESH，spinner 同源符号） */
    {
        lv_draw_label_dsc_t dsc;
        lv_draw_label_dsc_init(&dsc);
        dsc.color = lv_color_hex(0x000000);
        dsc.opa = LV_OPA_COVER;
        const lv_font_t *f = (s > 1) ? &lv_font_montserrat_24 : &lv_font_montserrat_14;
        dsc.font = f;
        dsc.text = LV_SYMBOL_REFRESH;
        lv_point_t gsz;
        lv_text_get_size(&gsz, LV_SYMBOL_REFRESH, f, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        a1.x1 = x + (30 * s - gsz.x) / 2;
        a1.y1 = y + (22 * s - gsz.y) / 2;
        a1.x2 = a1.x1 + gsz.x - 1;
        a1.y2 = a1.y1 + gsz.y - 1; /* 2x 墨迹偏左补偿 */
        lv_draw_label(layer, &dsc, &a1);
        break;
    }
    case 2: /* 放大镜 + 内嵌 A（自动搜索；与 MANUAL 放大镜同族） */
        a1 = aiRect(x, y, s, 5, 1, 16, 16);
        lv_draw_rect(layer, &rd, &a1);
        a2 = aiRect(x, y, s, 8, 4, 10, 10);
        lv_draw_rect(layer, &hole, &a2);
        p1.x = x + 19 * s; p1.y = y + 15 * s;
        p2.x = x + 24 * s; p2.y = y + 20 * s;
        ld.p1 = p1; ld.p2 = p2;
        lv_draw_line(layer, &ld);
        p1.x = x + 13 * s; p1.y = y + 4 * s; p2.x = x + 9 * s; p2.y = y + 13 * s;
        ld.p1 = p1; ld.p2 = p2;
        lv_draw_line(layer, &ld);
        p1.x = x + 13 * s; p1.y = y + 4 * s; p2.x = x + 16 * s; p2.y = y + 13 * s;
        ld.p1 = p1; ld.p2 = p2;
        lv_draw_line(layer, &ld);
        p1.x = x + 10 * s; p1.y = y + 10 * s; p2.x = x + 15 * s; p2.y = y + 10 * s;
        ld.p1 = p1; ld.p2 = p2;
        lv_draw_line(layer, &ld);
        break;
    case 3: /* AUTO 直书（实测宽居中） */
    {
        lv_point_t sz;
        const lv_font_t *f = (s > 1) ? &lv_font_montserrat_16 : &lv_font_montserrat_10;
        lv_text_get_size(&sz, "AUTO", f, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        lv_draw_label_dsc_t dsc;
        lv_draw_label_dsc_init(&dsc);
        dsc.color = lv_color_hex(0x000000);
        dsc.opa = LV_OPA_COVER;
        dsc.font = f;
        dsc.text = "AUTO";
        a1.x1 = x + (30 * s - sz.x) / 2;
        a1.y1 = y + (22 * s - sz.y) / 2;
        a1.x2 = a1.x1 + sz.x - 1;
        a1.y2 = a1.y1 + sz.y - 1;
        lv_draw_label(layer, &dsc, &a1);
        break;
    }
    case 4: /* åç¯ + ä¸­å¿ Aï¼A=Autoï¼ç¯=å¾ªç¯è¿è½¬ï¼äºç¨¿ï¼ç»ç¯ 2px + A å­ååå¨åç 1px å±ä¸­ï¼ */
        a1 = aiRect(x, y, s, 6, 2, 18, 18);
        lv_draw_rect(layer, &rd, &a1);
        a2 = aiRect(x, y, s, 8, 4, 14, 14);
        lv_draw_rect(layer, &hole, &a2);
        /* çº¿å®½åå¤æ© s pxï¼æ¹å¸½ï¼ï¼åæ åæ¶ 1ï¼A å¢¨è¿¹ x9..20 y5..16ï¼12Ã12ï¼å­ååå¨å 1pxï¼ */
        p1.x = x + 14 * s; p1.y = y + 6 * s; p2.x = x + 10 * s; p2.y = y + 15 * s;
        ld.p1 = p1; ld.p2 = p2;
        lv_draw_line(layer, &ld);
        p1.x = x + 14 * s; p1.y = y + 6 * s; p2.x = x + 19 * s; p2.y = y + 15 * s;
        ld.p1 = p1; ld.p2 = p2;
        lv_draw_line(layer, &ld);
        p1.x = x + 11 * s; p1.y = y + 10 * s; p2.x = x + 18 * s; p2.y = y + 10 * s;
        ld.p1 = p1; ld.p2 = p2;
        lv_draw_line(layer, &ld);
        break;
    default: /* 5 雷达（中心点 + 双同心环 + 45° 扫描线=自动扫台） */
        a1 = aiRect(x, y, s, 5, 1, 20, 20);
        lv_draw_rect(layer, &rd, &a1);
        a2 = aiRect(x, y, s, 7, 3, 16, 16);
        lv_draw_rect(layer, &hole, &a2);
        a3 = aiRect(x, y, s, 9, 5, 12, 12);
        lv_draw_rect(layer, &rd, &a3);
        a4 = aiRect(x, y, s, 11, 7, 8, 8);
        lv_draw_rect(layer, &hole, &a4);
        a1 = aiRect(x, y, s, 13, 9, 4, 4);
        lv_draw_rect(layer, &rd, &a1);
        p1.x = x + 15 * s; p1.y = y + 11 * s;
        p2.x = x + 21 * s; p2.y = y + 5 * s;
        ld.p1 = p1; ld.p2 = p2;
        lv_draw_line(layer, &ld);
        break;
    }
}

static void autoIconDrawCb(lv_event_t *e)
{
    int first = (int)(intptr_t)lv_event_get_user_data(e);
    lv_layer_t *layer = (lv_layer_t *)lv_event_get_layer(e);
    for (int i = 0; i < 3; i++)
    {
        int rowY = i * 56 + 1;
        drawAutoIconCand(layer, first + i, 10, rowY + 17, 1); /* 真机尺寸 */
        drawAutoIconCand(layer, first + i, 50, rowY + 6, 2);  /* 2 倍放大 */
    }
}

static void autoIconScene(int first)
{
    static const char *NAMES[6] = {
        "0 现版表盘", "1 循环箭头", "2 放大镜+A", "3 AUTO 文字", "4 圆环+A", "5 雷达"};
    static const char *DESC[6] = {
        "对照:现状", "通用(自动)符号", "自动搜索/手动同族", "直书最直白", "A=Auto 循环运转", "自动扫台·扫描波"};
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0);
    for (int i = 0; i < 3; i++)
    {
        int id = first + i;
        int rowY = i * 56 + 1;
        lv_obj_t *a = lv_label_create(scr);
        lv_label_set_text(a, NAMES[id]);
        lv_obj_set_style_text_color(a, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_text_font(a, &font_cn_16, 0);
        lv_obj_set_pos(a, 124, rowY + 10);
        lv_obj_t *b = lv_label_create(scr);
        lv_label_set_text(b, DESC[id]);
        lv_obj_set_style_text_color(b, lv_color_hex(0x8AAAAA), 0);
        lv_obj_set_style_text_font(b, &font_cn_16, 0);
        lv_obj_set_pos(b, 124, rowY + 30);
    }
    lv_obj_add_event_cb(scr, autoIconDrawCb, LV_EVENT_DRAW_MAIN, (void *)(intptr_t)first);
}

/* 场景事件注入（走真实 app_ui_handle_event 分发链） */
static void inject(const char *scene)
{
    /* skinN 前缀（P2 换肤审核出图）：skin1menu = 先切皮肤 1 再走 menu 场景；
     * 2026-10-26 扩到 0..9（id4..9=LCD 单色草稿肤「老式液晶效果」选版出图） */
    if (!strncmp(scene, "skin", 4) && scene[4] >= '0' && scene[4] <= '9' && scene[5])
    {
        disp_set_skin((uint8_t)(scene[4] - '0'));
        uiSkinSet((uint8_t)(scene[4] - '0')); /* 同步 UiTheme 缓存（真机由设置页/启动链双调，桩路径此处补齐） */
        scene += 5;
    }
    if (!strcmp(scene, "menuclock_off"))
    {
        /* 主菜单顶栏时钟未对时（2026-11-03）：应出 --:--:--（不是 00:00:00/方块） */
        uiSimSetNetClock(false);
        app_ui_go(&menuPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "menuclock"))
    {
        /* 主菜单顶栏时钟已对时（2026-11-03）：stub 默认 10:28:xx 走时 */
        app_ui_go(&menuPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "dbgmem"))
    {
        /* 调试信息=开（2026-11-03）：sim 改镜像不会自动建窗，须显式启浮窗 */
        uiSimSetDbgMem(1);
        uiMemOverlaySetEnabled(true);
        app_ui_go(&menuPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); /* 主菜单 + 左下角浮窗 */
    }
    else if (!strcmp(scene, "dbgmemui"))
    {
        /* 调试信息开关真实 UI 链（2026-11-03）：设置→设备参数→「调试信息」短按开启 */
        app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "setwifipwr"))
    {
        /* 无线功率行真实 UI 链（docs/无线功率设置方案.md v1.1）：设置→设备参数→
         * 「无线功率」短按循环 高→中→低（值列+toast 出图） */
        app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "setrc"))
    {
        /* 远程控制行真实 UI 链（docs/远程控制方案.md v1.2）：设置→设备参数→
         * 「远程控制」短按循环 关↔开（值列+toast 出图；rc_apply_enabled 走 radio_stub
         * 空桩只翻镜像——sim 无 WiFi/任务栈） */
        app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "menu"))
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
    }
    else if (!strncmp(scene, "menun", 5)) /* menunN：开菜单滚 N 格（N=0..20，全 21 项巡查；ETM 恢复插位 17=频谱后，MI_BGPLAY 17→18/MI_FAV 18→19/MI_HOME 19→20） */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        int rot = atoi(scene + 5);
        for (int i = 0; i < rot; i++) app_ui_handle_event(DIAL_UP, 1);
    }
    else if (!strcmp(scene, "menu2"))
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);            /* 开菜单 */
        app_ui_handle_event(DIAL_UP, 1);                    /* 向下拨一格 → 电台（第 1 项） */
        app_ui_handle_event(DIAL_CLICK, 0);                 /* 进二级列表 */
    }
    else if (!strcmp(scene, "band"))
    {
        app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);          /* 双击开轮盘 */
    }
    else if (!strcmp(scene, "band2"))
    {
        app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
        for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1); /* 转 3 格 */
    }
    else if (!strcmp(scene, "menu10"))   /* v2.10：菜单选台路径（电台二级→电台1→关→再开菜单） */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        app_ui_handle_event(DIAL_UP, 1);     /* →电台 */
        app_ui_handle_event(DIAL_CLICK, 0);  /* 进二级 */
        for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1); /* →电台1 */
        app_ui_handle_event(DIAL_CLICK, 0);  /* 选台关菜单 */
        app_ui_handle_event(DIAL_LONG_PRESS, 0); /* 再开菜单（用户查看场景） */
    }
    else if (!strcmp(scene, "manualtune")) /* v2.10：手动调频偏离后开菜单 → 应显示 手动
        （§33 加速：DIAL_UP,10 首事件 conn=10→×2，位移 20 格=+2.0MHz，偏离幅度较原 +1.0M 翻倍，场景语义不变） */
    {
        app_ui_handle_event(DIAL_CLICK, 0);  /* →MANUAL */
        app_ui_handle_event(DIAL_UP, 10);    /* 调频偏离（偏离即可，幅值非断言点） */
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
    }
    else if (!strcmp(scene, "accel")) /* §33 手动调谐加速：MANUAL 连拨 40 格 → 档位渐进
        （[tuneaccel] 日志序列：conn1-5 ×1 / 6-14 ×2 / 15-29 ×4 / 30+ ×8；频率从默认 94500
        逐格加速位移；开菜单后「电台」行=手动） */
    {
        app_ui_handle_event(DIAL_CLICK, 0); /* AUTO→MANUAL（reset 连击） */
        for (int i = 0; i < 40; i++) app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
    }
    else if (!strcmp(scene, "tunetop")) /* §34 刻度尺边界现状取证：MANUAL 连拨 80 格（§33
        加速 ×8 位移远超上界）→ clamp 顶在 VHF 上限 108.0 静置出图——展示顶边刻度无限
        延伸无边界标记、右沿 109 标签盒越屏被整体裁掉的现况 */
    {
        app_ui_handle_event(DIAL_CLICK, 0); /* AUTO→MANUAL（reset 连击） */
        for (int i = 0; i < 80; i++) app_ui_handle_event(DIAL_UP, 1);
    }
    else if (!strcmp(scene, "tunetop2")) /* §34.8 越界保持/停拨回弹帧序列（效果 1）：f30 一拍
        30 连发（§33 加速 na=8）→ 真实频率 clamp 108.0、hold 越界偏移顶满 109.0 → 保持恒定
        （f32-f58 验证不误弹）；f60 再拨 2 格=回弹中续接顶出（hold≈0.5M）；再保持；
        停拨 450ms 后 f89+ 弹簧振荡归位 108.0。配 dumpdir 逐帧导出核对。 */
    {
        app_ui_handle_event(DIAL_CLICK, 0); /* AUTO→MANUAL（reset 连击） */
    }
    else if (!strcmp(scene, "tunetop2b")) /* §34.8 同 tunetop2 但效果 2（指针停在 15% 边界
        随带顶出弹回——窗口/指针同步叠加，指针相对带静止不出屏） */
    {
        uiSimSetAnimFx(1);
        app_ui_handle_event(DIAL_CLICK, 0);
    }
    else if (!strcmp(scene, "tunemid")) /* §34.8 标签钉柱半截显示取证：直调 101.9M →
        窗口左沿 99.9 → major 100.0 标签盒 x=8px 越出左屏 20px=「100.0」首字符半截显示 */
    {
        radio_cmd_tune(BAND_VHF, 101900);
    }
    else if (!strcmp(scene, "menu8"))    /* v2.10：电台模式+已选台 → 菜单"电台"行显示 电台1 */
    {
        app_ui_handle_event(DIAL_CLICK, 0);  /* AUTO→MANUAL */
        app_ui_handle_event(DIAL_CLICK, 0);  /* MANUAL→PRESET */
        app_ui_handle_event(DIAL_UP, 1);     /* 旋转选台 → 电台1 */
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
    }
    else if (!strcmp(scene, "menu9"))    /* v2.10 对照：PRESET 模式但未选台 → 显示 手动 */
    {
        app_ui_handle_event(DIAL_CLICK, 0);
        app_ui_handle_event(DIAL_CLICK, 0);  /* →PRESET，未旋转 */
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
    }
    else if (!strcmp(scene, "menu7"))    /* 菜单滚到底部（20=MI_HOME，值列空；ETM 恢复插位 17 后 21 项） */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 20; i++) app_ui_handle_event(DIAL_UP, 1);
    }
    else if (!strcmp(scene, "setgain") || !strcmp(scene, "setgainadj"))
    {
        /* 增益自由值 v12（互斥单值）：setgain=长按→旋 4 格(增益，菜单排序方案 §U6 5→4)→短按直进 ADJ 弹窗（AGC 态显示「AGC」无条）；
         * setgainadj 续旋 +4：首格消耗在出 AGC（AGC→0→1→2→3），终值 ATT3 */
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 4; i++) app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_CLICK, 0);
        if (!strcmp(scene, "setgainadj"))
        {
            for (int i = 0; i < 4; i++) app_ui_handle_event(DIAL_UP, 1);
        }
    }
    else if (!strcmp(scene, "setdenadj")) /* 降噪自由值（§5.5）：长按→旋 5 格(降噪，§U6 6→5)→短按直进 ADJ→旋 +3 */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 5; i++) app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_CLICK, 0);
        for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1);
    }
    else if (!strcmp(scene, "setdenoff")) /* 降噪 0=关显示（v1.2 用户迭代）：进弹窗后 −3 归 0 → 大数字显示「关」 */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 5; i++) app_ui_handle_event(DIAL_UP, 1); /* 降噪=5（§U6） */
        app_ui_handle_event(DIAL_CLICK, 0);
        app_ui_handle_event(DIAL_DOWN, -3); /* DialEncoder 契约：DOWN 恒负 steps */
    }
    else if (!strcmp(scene, "setsqadj")) /* 静噪自由值（§5.5）：长按→旋 6 格(静噪，§U6 7→6)→短按直进 ADJ→旋 +3 */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 6; i++) app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_CLICK, 0);
        for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1);
    }
    else if (!strcmp(scene, "setgain_ok") || !strcmp(scene, "setden_ok") ||
             !strcmp(scene, "setsq_ok") || !strcmp(scene, "setseek_ok"))
    {
        /* 弹窗值错位修复断言（2026-10-12）：弹窗改值→确认→行值列必须=弹窗终值
         * （命令即回显+一级行即时同步+sig4）；setseek_ok 兼验"确认回二级列表+焦点保留"。
         * 预期：增益 AGC+2=ATT1（首格出 AGC）；降噪 0+2=2dB；静噪 0+2=2dB；FM RSSI 10+2=12 */
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        if (!strcmp(scene, "setseek_ok"))
        {
            for (int i = 0; i < 10; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_SEEKTHR=10 → 二级 */
            app_ui_handle_event(DIAL_CLICK, 0);
            app_ui_handle_event(DIAL_UP, 1);    /* →FM RSSI 行 */
            app_ui_handle_event(DIAL_CLICK, 0); /* 开弹窗 */
        }
        else
        {
            int rot = !strcmp(scene, "setden_ok") ? 5 : (!strcmp(scene, "setsq_ok") ? 6 : 4); /* 增益4/降噪5/静噪6（§U6） */
            for (int i = 0; i < rot; i++) app_ui_handle_event(DIAL_UP, 1);
            app_ui_handle_event(DIAL_CLICK, 0); /* 开弹窗 */
        }
        for (int i = 0; i < 2; i++) app_ui_handle_event(DIAL_UP, 1); /* 弹窗 +2 */
        app_ui_handle_event(DIAL_CLICK, 0); /* 确认（值列断言帧） */
    }
    /* lightset 场景退役（自由值方案 §4.1：亮度二级已删；亮度调整走设置页 lightSettingsPage） */
    else if (!strcmp(scene, "fx2") || !strcmp(scene, "fx2b"))
    {
        /* v2.12：注入分两段——首帧落位后（帧 30）再调频，避免被 bandChanged 落位吞掉 */
        uiSimSetAnimFx(1);
        if (!strcmp(scene, "fx2b"))
            radio_cmd_search_mode(SM_MANUAL);
    }
    else if (!strcmp(scene, "autoseek")) /* v2.6 回归：AUTO 模式旋转触发搜台（协议模拟下应停台） */
    {
        app_ui_handle_event(DIAL_UP, 1); /* 向下拨一格 → radio_cmd_seek(true) */
    }
    else if (!strncmp(scene, "bandlist", 8)) /* §17.22 兜底列表效果稿：bandlistA/B/C 三变体选型（选型后转正式实现） */
    {
        uiBandListMock(scene[8] - 'A');
    }
    else if (!strcmp(scene, "wheelblock")) /* §17.22：模拟门拦→兜底列表全链演练（双击注入被拦→列表接管） */
    {
        uiSimSetWheelBlocked(1);
        app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
    }
    else if (!strncmp(scene, "bandmenu", 8)) /* §17.23 样式行为演练：bandmenu0=固定轮盘/bandmenu1=固定条带/bandmenu2=自动；后缀 b=条带注入阻断（资源不足分支） */
    {
        uiSimSetBandMenu((uint8_t)(scene[8] - '0'));
        if (scene[9] == 'b')
            uiSimSetBandListBlocked(1);
        app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
    }
    else if (!strcmp(scene, "blist")) /* §17.22 正式实现：收音机页 VHF 稳态（B 案宽幅信息式） */
        uiBandListOpenAt(BAND_VHF);
    else if (!strcmp(scene, "blist2")) /* 转 2 格：窗口滚动+内容重绑（VHF→MW3） */
    {
        uiBandListOpenAt(BAND_VHF);
        uiBandListMove(2);
    }
    else if (!strcmp(scene, "blistok")) /* 短按落地：焦点波段生效+列表关闭 */
    {
        uiBandListOpenAt(BAND_VHF);
        uiBandListMove(1); /* →LW */
        uiBandListClose(true);
    }
    /* 2026-11-05 轮盘 NET 项退役：以下场景随之退役（双击入口/NET 卡/带盘跳页/挂起
     * 落地链均不存在）——保留场景名打印退役标记，防脚本静默假绿：
     * blistnet / wheelnet / wheelnet2 / wheelnet_playin / netband /
     * netdbl_wheel 系 / netwheel 系 / netplay_wheel 系 */
    else if (!strcmp(scene, "blistnet") || !strcmp(scene, "wheelnet") || !strcmp(scene, "wheelnet2") ||
             !strcmp(scene, "wheelnet_playin") || !strcmp(scene, "netband") ||
             !strcmp(scene, "netdbl_wheel") || !strcmp(scene, "netdbl_wheel2") ||
             !strcmp(scene, "netwheel_auto") || !strcmp(scene, "netwheel_stress") ||
             !strcmp(scene, "netwheelband") || !strcmp(scene, "netplay_wheel") ||
             !strcmp(scene, "netplay_wheel2"))
    {
        printf("[scene] %s retired (NET wheel removed 2026-11-05)\n", scene);
        return; /* inject 为 void（场景分发在 main 的 return 检查在 run 侧） */
    }
    else if (false && !strcmp(scene, "blistnet")) /* NET 行落地：关列表跳网收页 */
    {
        uiBandListOpenAt(BAND_COUNT);
        uiBandListClose(true);
    }
    else if (!strcmp(scene, "wheelnet")) /* v2.13：ALL 起转 1 格 → NET 卡（左翼 ALL/右翼 VHF） */
    {
        radio_cmd_band(BAND_ALL);
        app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
        app_ui_handle_event(DIAL_UP, 1);
    }
    else if (!strcmp(scene, "wheelnet2")) /* v2.13：NET 短按跳转网络收音机页 */
    {
        radio_cmd_band(BAND_ALL);
        app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
        app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_CLICK, 0); /* 确认 NET → 跳页 */
    }
    else if (!strncmp(scene, "wheelarc", 8) ||
             !strcmp(scene, "wheelgoaway") || !strcmp(scene, "wheelnet_playin"))
    { /* §17.12.3：非 wheelarc 前缀的轮盘族场景须显式列入（原入口截胡=wheelgoaway 注入
       * 从未跑、[4g] 真空 PASS——终帧只证天气页无轮盘未证收盘路径） */
        /* 半圆波段轮盘（docs/半圆波段轮盘方案.md §9 断言网）：
         * wheelarc 稳态 / wheelarc2[.r] 分拍连转（帧循环注入）/ wheelarc3 跨缝（dumpdir 逐帧）/
         * wheelarc4 开+2 帧即转（半径展开并发）/ wheelarc5 静置倒计时（§16 重定义：开而不转，
         * 停稳 no-op 防误切回归）/ wheelarcOff 开→双击关（正反两态）；
         * §16 跟随制：wheelarc9 停稳跟切+3s 关（对照 10b）/ wheelarc10 停稳跟切轮盘保持打开 /
         * wheelarc10b 直落基线 / wheelarc11 NET 停稳跳页 */
        if (!strcmp(scene, "wheelarc5"))
        {
            /* §16 重定义：开轮盘不转格——焦点==呼出项，停稳 no-op；静置验倒计时+3s 自动关
             * （不换波段：终帧对 normal 基线零 diff 断言要求停在默认 VHF） */
            app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
        }
        else if (!strcmp(scene, "wheelarc10b")) /* wheelarc9 对照基线：LW 直落静置（无轮盘） */
            radio_cmd_band(BAND_LW);
        else if (!strcmp(scene, "wheelarc11"))
        {
            /* §17.2-B 路径 2：开轮盘（VHF）转 1 格到 NET，停稳带盘跳网收页（layer_top 存活） */
            app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
            app_ui_handle_event(DIAL_DOWN, 1);
        }
        else if (!strcmp(scene, "wheelnet_playin"))
        {
            /* §17.12.3：偏好=播放页+带盘跳入网收——直达链开覆盖层时 NU_WHEEL 必须保持
             * （原无条件 NU_PLAY=「能播但显示缺失/拨轮切台」根因） */
            netradio_cmd_ui_pref(1);
            app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
            app_ui_handle_event(DIAL_DOWN, 1); /* →NET 停稳带盘跳网收（直达链首拍开覆盖层） */
        }
        else if (!strcmp(scene, "wheelgoaway"))
        {
            /* §17.2-B 观察者收盘：开轮盘后无关切页（天气页）——盘应被观察者收掉 */
            app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
        }
        else if (!strcmp(scene, "wheelarc3"))
        {
            radio_cmd_band(BAND_MW);
            app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
        }
        else
        {
            app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
            if (!strcmp(scene, "wheelarcOff"))
                app_ui_handle_event(DIAL_DOUBLE_CLICK, 0); /* 轮盘态双击=取消关闭 */
            if (!strcmp(scene, "wheelarcHold"))
                app_ui_handle_event(DIAL_LONG_PRESS, 0); /* 长按=整层关闭（§14 手段④ 死界面修复验证） */
            if (!strcmp(scene, "wheelarc9") || !strcmp(scene, "wheelarc10"))
                app_ui_handle_event(DIAL_UP, 1); /* §16 停稳跟切：VHF→LW；9=220 帧验 3s 关，10=60 帧验轮盘保持打开 */
        }
    }
    else if (!strcmp(scene, "wheel6"))   /* v2.6 回归：MW 开轮盘，左翼应=LW、左外=VHF（对调修复；LW 拆分后 idx2 左邻=idx1 LW） */
    {
        radio_cmd_band(BAND_MW);
        app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
    }
    else if (!strcmp(scene, "menu4"))    /* v2.6 回归：菜单→进二级→返回，一级焦点应保持"电台" */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        app_ui_handle_event(DIAL_UP, 1); /* → 电台（第 1 项） */
        app_ui_handle_event(DIAL_CLICK, 0);  /* 进二级 */
        app_ui_handle_event(DIAL_CLICK, 0);  /* 首行返回 */
    }
    else if (!strcmp(scene, "wheel2"))   /* 复现：MW 起始双击首开 */
    {
        radio_cmd_band(BAND_MW);
        app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
    }
    else if (!strcmp(scene, "wheel3"))   /* 复现：MW 菜单「波段」呼起 */
    {
        radio_cmd_band(BAND_MW);
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        app_ui_handle_event(DIAL_UP, 9); /* → 波段（第 9 项；菜单排序方案 v1.1 §U6：2→9） */
        app_ui_handle_event(DIAL_CLICK, 0);
    }
    else if (!strcmp(scene, "wheel4"))   /* 复现：MW 开→短按关→再开（焦点=当前波段） */
    {
        radio_cmd_band(BAND_MW);
        app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
        app_ui_handle_event(DIAL_CLICK, 0); /* 同波段仅关闭 */
        app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
    }
    else if (!strcmp(scene, "wheel5"))   /* 复现：MW 转 3 格回转 1 格 */
    {
        radio_cmd_band(BAND_MW);
        app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
        for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_DOWN, 1);
    }
    else if (!strcmp(scene, "band6"))
    {
        /* v2.5 回归：轮盘转 5 格后确认，顶栏波段简写应=SW1（VHF+5），频率 4880 */
        app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
        for (int i = 0; i < 5; i++) app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_CLICK, 0);
    }
    else if (!strcmp(scene, "band4"))
    {
        /* v2.2：转 1 格后停帧——侧翼无汉字标签、焦点大/侧翼小、倒计时条 */
        app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
        app_ui_handle_event(DIAL_UP, 1);
    }
    else if (!strcmp(scene, "band3"))
    {
        /* v2.2 3s 自动确认场景——功能已删（§14，2026-10-10），现为「开轮盘静置」帧 */
        app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
    }
    else if (!strcmp(scene, "volc"))
    {
        app_ui_handle_event(DIAL_HOLD_UP, 1);               /* 按住向下拨=音量+，白底居中弹窗 */
        app_ui_handle_event(DIAL_HOLD_UP, 1);
    }
    else if (!strcmp(scene, "icon1"))
    {
        app_ui_handle_event(DIAL_CLICK, 0);                 /* AUTO→MANUAL 放大镜 */
    }
    else if (!strcmp(scene, "icon2"))
    {
        app_ui_handle_event(DIAL_CLICK, 0);
        app_ui_handle_event(DIAL_CLICK, 0);                 /* →PRESET 列表图标 */
    }
    else if (!strcmp(scene, "nopreset"))
    {
        /* §40 后语义：空列表 PRESET 残留态=「同波段删光」真路径——波段先落位
         * （f1 消化 bandChanged），PRESET 经帧循环 f10 延迟注入（同帧注入会被
         * R3 扩展回落逻辑逮住=「切波段进空列表」形态，场景失真） */
        radio_cmd_band(BAND_SW1);                           /* SW 无存储台（stub 种子） */
    }
    else if (!strcmp(scene, "modecycle0")) /* §40 R3 取证：空列表波段循环切模式——
        第 1 击→MANUAL（正常），第 2 击→PRESET 回落 AUTO +「无列表 已切自动搜索」 */
    {
        radio_cmd_band(BAND_SW1);                           /* SW 空列表（stub 种子） */
        app_ui_handle_event(DIAL_CLICK, 0);                 /* AUTO→MANUAL */
        app_ui_handle_event(DIAL_CLICK, 0);                 /* MANUAL→PRESET→回落 AUTO */
    }
    else if (!strcmp(scene, "modesw0")) /* §40 R3 扩展取证（互审 P1-1）：列表模式切空
        波段一线主路径回落——VHF（有台）进 PRESET → band 切 SW1 → 落位拍回落 AUTO */
    {
        app_ui_handle_event(DIAL_CLICK, 0);                 /* AUTO→MANUAL */
        app_ui_handle_event(DIAL_CLICK, 0);                 /* MANUAL→PRESET（VHF 有台不回落） */
        radio_cmd_band(BAND_SW1);                           /* 切空波段 → refresh 落位拍回落 */
    }
    else if (!strcmp(scene, "seekauto0")) /* §40 R2 取证：SW1 空列表（无种子台）+关 demo
        存台→扫完 found=0 且 count=0→「未发现电台」、模式不动（无 search_mode=2 探针） */
    {
        radio_cmd_band(BAND_SW1);
        uiSimSetAutoscanDemo(false);
        app_ui_handle_event(DIAL_LONG_PRESS, 0);            /* 与 seekauto 同链 */
        app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_CLICK, 0);
        app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_CLICK, 0);
    }
    else if (!strcmp(scene, "seekautodup")) /* §40 三分支取证：灌满全部槽（批2 60）→demo
        无空槽→found=0+满标→「列表已满(60) 未存新台」+切列表（探针 2；互审 C-P2-1） */
    {
        for (int s = 1; s <= RADIO_PRESET_N; s++)
            uiSimSetPreset(0, s, 87500u + s * 100u);        /* 灌满 VHF 全 60 槽 */
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_CLICK, 0);
        app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_CLICK, 0);
    }
    else if (!strcmp(scene, "bfo"))
    {
        radio_cmd_band(BAND_SW1);                           /* AM 类波段（真机 SSB 落点） */
        radio_cmd_mod(MOD_LSB);                             /* LSB 模式 */
        app_ui_handle_event(DIAL_LONG_PRESS, 0);            /* 菜单 */
        for (int i = 0; i < 7; i++) app_ui_handle_event(DIAL_UP, 1); /* 向下拨 7 格 → 拍频（第 7 项；菜单排序方案 v1.1 §U6：9→7） */
        app_ui_handle_event(DIAL_CLICK, 0);                 /* 进调整 */
        for (int i = 0; i < 5; i++) app_ui_handle_event(DIAL_UP, 1); /* 调值 +500Hz */
    }
    else if (!strcmp(scene, "weak"))
    {
        uiSimSetRssiBase(15);
    }
    else if (!strcmp(scene, "mw"))
    {
        radio_cmd_band(BAND_MW);
    }
    else if (!strcmp(scene, "fm100"))
    {
        radio_cmd_tune(BAND_VHF, 100000);
    }
    else if (!strcmp(scene, "sw10"))
    {
        radio_cmd_band(BAND_SW1);
        radio_cmd_tune(BAND_SW1, 10000);
    }
    else if (!strcmp(scene, "sw4")) /* 手册用图：SW4 9~11MHz 米波段（SW1=4~5.5MHz 收不到 10MHz，真机会夹紧） */
    {
        radio_cmd_band(BAND_SW4);
        radio_cmd_tune(BAND_SW4, 10000);
    }
    else if (!strcmp(scene, "v349sw")) /* §34.9 取证：SW4 近下界 9050（窗 8850..9250、
        bandL=lo−50=8950 映射 x≈80）——MW 档窗下单侧带缘收窄+界外空白（双端帽永不同屏） */
    {
        radio_cmd_band(BAND_SW4);
        radio_cmd_tune(BAND_SW4, 9050);
    }
    else if (!strcmp(scene, "v349all")) /* §34.9 取证：ALL 波段极低频 400（窗左钳 0、
        bandL=lo=150 映射 x≈12）——左帽不画（D2 口径）+带左缘外 12px 空白 */
    {
        radio_cmd_band(BAND_ALL);
        radio_cmd_tune(BAND_ALL, 400);
    }
    else if (!strcmp(scene, "chg"))
    {
        uiSimSetCharging(true); /* v2.3：闪电图标替代百分比 */
    }
    else if (!strcmp(scene, "batfull"))
    {
        uiSimSetBattery(4190, 100, 0); /* 2026-10-24 电池分格柱重叠修复出图：非充电满电五段全绿 */
    }
    else if (!strcmp(scene, "noclock"))
    {
        uiSimSetTimeValid(false); /* v2.3：时钟占位 --:--:-- 验证 */
    }
    else if (!strcmp(scene, "wifi"))
    {
        uiSimSetWifiGlobal(2, 3); /* 已连绿块+弧3（v2.23.198 渐进弧） */
    }
    else if (!strcmp(scene, "wifi2"))
    {
        uiSimSetWifiGlobal(2, 1); /* 已连弱 1（点+1 弧） */
    }
    else if (!strcmp(scene, "wifi2b"))
    {
        uiSimSetWifiGlobal(2, 2); /* 已连档 2（点+2 弧） */
    }
    else if (!strcmp(scene, "wifi3"))
    {
        uiSimSetWifiGlobal(0, 0); /* 关=熄灭槽灰块（v2.23.194：AP 态全局口径不可达，改 OFF 档） */
    }
    else if (!strcmp(scene, "wifi4"))
    {
        uiSimSetWifiGlobal(1, 0); /* 开未连=暗青块+红底「!」角标 */
    }
    else if (!strcmp(scene, "menu3"))
    {
        /* v2.3：菜单下移后（y=26），同时进入音量调整验证同步 */
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        app_ui_handle_event(DIAL_CLICK, 0); /* 确认音量 → 调整弹窗 */
        app_ui_handle_event(DIAL_UP, 5);    /* 旋转 +5（菜单行应实时跟随） */
    }
    else if (!strcmp(scene, "band5"))
    {
        /* v2.3 倒计时底色场景——3s 自动确认已删（§14，2026-10-10），现为「开轮盘静置」帧 */
        app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
    }
    else if (!strcmp(scene, "bwam"))  /* v2.13：AM 4.0K + MW 步进（窄值居中核验） */
    {
        radio_cmd_band(BAND_MW);
        radio_cmd_bw(1); /* AM 表 idx1 = "4.0K" */
    }
    else if (!strcmp(scene, "bwssb")) /* v2.13：SSB 2.2K（LSB 落 SW1，同 bfo 场景路径） */
    {
        radio_cmd_band(BAND_SW1);
        radio_cmd_mod(MOD_LSB);
        radio_cmd_bw(2); /* SSB 表 idx2 = "2.2K" */
    }
    else if (!strcmp(scene, "bwmenu")) /* v2.13：菜单带宽二级选 84K → 关整层回主界面（签名缓存联动帧） */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0); /* 开菜单（焦点=第 0 项音量） */
        for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1); /* 下拨 3 格 → 带宽（MI_BW=3，菜单排序方案 §U6：4→3） */
        app_ui_handle_event(DIAL_CLICK, 0); /* 进带宽二级列表（首行=返回，焦点置 0） */
        app_ui_handle_event(DIAL_UP, 3);    /* 返回→AUTO→110K→84K */
        app_ui_handle_event(DIAL_CLICK, 0); /* 选中生效回一级 */
        app_ui_handle_event(DIAL_LONG_PRESS, 0); /* 整层关闭回 NORMAL */
    }
    else if (!strcmp(scene, "notready")) /* v2.13：芯片未就绪首刷（notReadyLbl + BW/ST 行占位） */
    {
        uiSimSetReady(false);
    }
    else if (!strcmp(scene, "netclock_off")) /* v2.14：无凭据/取不到时间 → 00:00:00 占位 */
    {
        uiSimSetNetClock(false);
    }
    else if (!strcmp(scene, "bgmenu")) /* v2.16§18：菜单滚到 MI_BGPLAY 确认开后台 → 值列应显示开 */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 18; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_BGPLAY=18（ETM 恢复插位 17 后 +1） */
        app_ui_handle_event(DIAL_CLICK, 0); /* toggle 开 */
    }
    else if (!strcmp(scene, "seekauto")) /* §25：自动搜索存台扫描中（RDS 条计数+刻度黄点渐现） */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);   /* 开菜单 */
        app_ui_handle_event(DIAL_UP, 1);           /* MI_STATION */
        app_ui_handle_event(DIAL_CLICK, 0);        /* 进电台列表 */
        app_ui_handle_event(DIAL_UP, 1);           /* 高亮「自动搜索存台」 */
        app_ui_handle_event(DIAL_CLICK, 0);        /* 触发（关菜单+扫描） */
    }
    else if (!strcmp(scene, "seekalgo")) /* §36：菜单「算法」行+值列（toggle 直切一次）。
        §42 后出厂默认=官方，本场景点击=官方→自研，出图值列「自研」反证默认官方 */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 11; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_SEEKALGO=11（MI_SEEKTHR 后） */
        app_ui_handle_event(DIAL_CLICK, 0);
    }
    else if (!strcmp(scene, "seeklib")) /* §36/§37：官方算法普通搜台（MW 段空名频点多，
        进度文案「搜索中 · x/y 点」可见；§37.5 验证场景） */
    {
        radio_cmd_seek_algo(RADIO_SEEK_ALGO_LIB);
        radio_cmd_band(BAND_MW);
        radio_cmd_tune(BAND_MW, 783);
        app_ui_handle_event(DIAL_UP, 1); /* AUTO 模式旋转=向上搜台 */
    }
    else if (!strcmp(scene, "seeklibauto")) /* §36：官方算法自动存台扫描中 */
    {
        radio_cmd_seek_algo(RADIO_SEEK_ALGO_LIB);
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        app_ui_handle_event(DIAL_UP, 1);           /* MI_STATION */
        app_ui_handle_event(DIAL_CLICK, 0);        /* 进电台列表 */
        app_ui_handle_event(DIAL_UP, 1);           /* 高亮「自动搜索存台」 */
        app_ui_handle_event(DIAL_CLICK, 0);        /* 触发 */
    }
    else if (!strcmp(scene, "seeklibcancel")) /* §36：官方搜台用户取消（AUTO 态旋转=触发，镜像 seekcancel 帧序） */
    {
        radio_cmd_seek_algo(RADIO_SEEK_ALGO_LIB);
    }
    else if (!strcmp(scene, "stdel")) /* §25.6：电台列表长按删除确认态 */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);   /* 开菜单 */
        app_ui_handle_event(DIAL_UP, 1);           /* MI_STATION */
        app_ui_handle_event(DIAL_CLICK, 0);        /* 进电台列表 */
        for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1); /* 到第一个电台行 */
        app_ui_handle_event(DIAL_LONG_PRESS, 0);   /* 长按=删除确认态 */
    }
    else if (!strcmp(scene, "station2")) /* §30.1：电台二级频率小字值列（选中行值列白字联动） */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);   /* 开菜单 */
        app_ui_handle_event(DIAL_UP, 1);           /* MI_STATION */
        app_ui_handle_event(DIAL_CLICK, 0);        /* 进电台列表 */
        for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1); /* 焦点=电台1 行（值列=97.40M） */
    }
    else if (!strcmp(scene, "simplefm")) /* §31 简约播放页：FM 态（菜单链真实开启：其他→简约界面） */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 13; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_VIEW=13（§36 插「算法」位 11 后 +1） */
        app_ui_handle_event(DIAL_CLICK, 0);  /* 切「简约」（面板即时覆盖） */
        app_ui_handle_event(DIAL_LONG_PRESS, 0); /* 整层关菜单，露出简约页 */
    }
    else if (!strcmp(scene, "simpleheart")) /* 收藏功能补全 §3.1：简约页+当前频率已收藏（心形右上角） */
    {
        RadioStatus st;
        radio_get_status(&st);
        favUiAddRadio(st.band, st.freqKhz);
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 13; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_VIEW=13（同 simplefm 链） */
        app_ui_handle_event(DIAL_CLICK, 0);
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
    }
    else if (!strcmp(scene, "simplekhz")) /* §31 简约播放页：SW 态 10001KHZ（5 位 kHz 口径；
        互审 P1-5：tune 跨波段是 no-op（stub 与真机契约同），必须先 band 再 tune） */
    {
        radio_cmd_band(BAND_SW1);
        radio_cmd_tune(BAND_SW1, 10001);
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 13; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_VIEW=13（§36 插「算法」位 11 后 +1） */
        app_ui_handle_event(DIAL_CLICK, 0);
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
    }
    else if (!strcmp(scene, "simplepreset")) /* §31 互审 P0-1 回归：列表模式+表外频率+清 RDS → 频道名须显「电台4」（兜底不被覆盖） */
    {
        uiSimSetRds(false);
        uiSimSetPreset(0, 1, 0);
        uiSimSetPreset(0, 3, 0);
        uiSimSetPreset(0, 4, 106300); /* 槽 4=106.30MHz（内置表外→兜底「电台4」） */
        app_ui_handle_event(DIAL_CLICK, 0);  /* AUTO→MANUAL */
        app_ui_handle_event(DIAL_CLICK, 0);  /* MANUAL→PRESET */
        for (int i = 0; i < 2; i++) app_ui_handle_event(DIAL_UP, 1); /* 选台 → 槽 4 */
        app_ui_handle_event(DIAL_LONG_PRESS, 0); /* 开菜单 */
        for (int i = 0; i < 13; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_VIEW=13（§36 插「算法」位 11 后 +1） */
        app_ui_handle_event(DIAL_CLICK, 0);  /* 开简约 */
        app_ui_handle_event(DIAL_LONG_PRESS, 0); /* 关菜单露出简约页 */
    }
    else if (!strcmp(scene, "rdscenter")) /* §30.7 热修回归：非列表模式短台名容器居中（清 RDS 强制走内置表名短文本路径） */
    {
        uiSimSetRds(false); /* radio_init 默认注入长 RT 会走跑马灯分支，测不到短文本公式（互审 P0-1） */
        radio_cmd_tune(BAND_VHF, 97400);
    }
    else if (!strcmp(scene, "presetidx")) /* §30.3：列表模式主界面，刻度尺右端 [n/N] 徽章（默认 3 台，选中台 1） */
    {
        app_ui_handle_event(DIAL_CLICK, 0);  /* AUTO→MANUAL */
        app_ui_handle_event(DIAL_CLICK, 0);  /* MANUAL→PRESET */
        app_ui_handle_event(DIAL_UP, 1);     /* 旋转选台 → 电台1（97.40） */
    }
    else if (!strcmp(scene, "presetidx2")) /* §30.3：跳槽表（槽 2/4 有台）→ 序号口径 [1/2]、槽号口径 [2/2] 分辨出图 */
    {
        uiSimSetPreset(0, 1, 0);     /* 清槽 1 */
        uiSimSetPreset(0, 3, 0);     /* 清槽 3 */
        uiSimSetPreset(0, 4, 10630); /* 槽 4=106.30 */
        app_ui_handle_event(DIAL_CLICK, 0);  /* AUTO→MANUAL */
        app_ui_handle_event(DIAL_CLICK, 0);  /* MANUAL→PRESET */
        app_ui_handle_event(DIAL_UP, 1);     /* 旋转选台 → 槽 2（102.50） */
    }
    else if (!strcmp(scene, "rdspreset")) /* §30.9 共存回归：清 RDS + 列表模式选台 → 「电台N」短文本居中与徽章同屏各归其位 */
    {
        uiSimSetRds(false); /* 清长 RT：台名链落到「电台N」兜底（对应用户报告的缺失形态） */
        uiSimSetPreset(0, 1, 0);     /* 清槽 1 */
        uiSimSetPreset(0, 3, 0);     /* 清槽 3 */
        uiSimSetPreset(0, 4, 106300); /* 槽 4=106.30MHz（内置表外→兜底「电台4」） */
        app_ui_handle_event(DIAL_CLICK, 0);  /* AUTO→MANUAL */
        app_ui_handle_event(DIAL_CLICK, 0);  /* MANUAL→PRESET */
        for (int i = 0; i < 2; i++) app_ui_handle_event(DIAL_UP, 1); /* 旋转选台 → 槽 4（106.30） */
    }
    else if (!strcmp(scene, "presetidxback")) /* §30.9 反向门：列表模式选台后切回 AUTO → 徽章立即消失、台名/跑马灯恢复 */
    {
        app_ui_handle_event(DIAL_CLICK, 0);  /* AUTO→MANUAL */
        app_ui_handle_event(DIAL_CLICK, 0);  /* MANUAL→PRESET */
        app_ui_handle_event(DIAL_UP, 1);     /* 旋转选台 → 电台1（97.40），徽章显示 */
        app_ui_handle_event(DIAL_CLICK, 0);  /* PRESET→AUTO，徽章应消失 */
    }
    else if (!strcmp(scene, "bgopen")) /* §30.2：后台偏好=开 → 菜单「后台」值列显示 开（偏好镜像口径） */
    {
        radio_cmd_bg_play(true);
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 18; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_BGPLAY=18（ETM 恢复插位 17 后 +1） */
    }
    else if (!strcmp(scene, "sigfall")) /* 信号瀑布页（菜单→MI_SPEC→默认瀑布视图；帧 3 预填 60 行） */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 16; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_SPEC=16（§36 插「算法」位 11 后 +1） */
        app_ui_handle_event(DIAL_CLICK, 0); /* 进信号页（发起瀑布扫频+清帧） */
    }
    else if (!strcmp(scene, "mutewarn")) /* 无声 S2：userMuted 态（顶栏音量图标=静音符号+琥珀色告警） */
    {
        radio_cmd_mute(true);
    }
    else if (!strcmp(scene, "mutewarnfix")) /* 无声 S1+S2 组合：静音态下动音量 → 自动解除（图标复原） */
    {
        radio_cmd_mute(true);
        radio_cmd_volume(20); /* 动音量 → S1 自动清静音 */
    }
    else if (!strcmp(scene, "menutoggle")) /* §32 验收：三项一级直切各切一次（字体/界面/刻度），一图看三值列翻转后状态 */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 12; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_FONT=12（§36 插「算法」位 11 后 +1） */
        app_ui_handle_event(DIAL_CLICK, 0);  /* 字体 普通→数码 */
        app_ui_handle_event(DIAL_UP, 1);     /* →MI_VIEW=13（§36 +1） */
        app_ui_handle_event(DIAL_CLICK, 0);  /* 界面 完整→简约 */
        app_ui_handle_event(DIAL_UP, 1);     /* →MI_SCALE=14（§36 +1） */
        app_ui_handle_event(DIAL_CLICK, 0);  /* 刻度 效果1→效果2 */
        /* 焦点停 14：5 行窗口=12..16（字体/界面/刻度/场强/频谱） */
    }
    else if (!strcmp(scene, "sigfallw0")) /* 单击切档 W1→W2（附录 F：单击切档原地换窗） */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 16; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_SPEC=16（§36 插「算法」位 11 后 +1） */
        app_ui_handle_event(DIAL_CLICK, 0); /* 进信号页（W1 默认发起） */
        app_ui_handle_event(DIAL_CLICK, 0); /* 单击=W1→W2（50 点） */
    }
    else if (!strcmp(scene, "sigselfsel")) /* 旋转进入选频（F.3：暂停+指针到中心+出声路径） */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 16; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_SPEC=16（§36 插「算法」位 11 后 +1） */
        app_ui_handle_event(DIAL_CLICK, 0); /* 进信号页（SEL 延迟到帧 5，见主循环） */
    }
    else if (!strcmp(scene, "sigselmove")) /* 选频移动 2 格（指针右移+频率跟随出声） */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 16; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_SPEC=16（§36 插「算法」位 11 后 +1） */
        app_ui_handle_event(DIAL_CLICK, 0); /* SEL 延迟到帧 5/6，见主循环 */
    }
    else if (!strcmp(scene, "sigfallcancel")) /* 选频态长按退出（F.6 P0-1 回归：cancel 在暂停态必须被评估） */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 16; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_SPEC=16（§36 插「算法」位 11 后 +1） */
        app_ui_handle_event(DIAL_CLICK, 0);
        app_ui_handle_event(DIAL_UP, 1);    /* 进入选频 */
        app_ui_handle_event(DIAL_LONG_PRESS, 0); /* 长按退出 → 主界面（不应死锁） */
    }
    else if (!strcmp(scene, "sigfield")) /* 场强页直进（G.1：MI_FIELD=12 曲线+不扫频；§A 插行） */
    {
        uiSimPrefillSig(60, 32);
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 15; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_FIELD=15（§36 插「算法」位 11 后 +1） */
        app_ui_handle_event(DIAL_CLICK, 0);
    }
    else if (!strcmp(scene, "sigplot")) /* 曲线视图直出（预填 60s 正弦衰落；按压切换回归） */
    {
        uiSimPrefillSig(60, 32);
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 15; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_FIELD=15（§36 插「算法」位 11 后 +1） */
        app_ui_handle_event(DIAL_CLICK, 0); /* 场强=曲线直进（G.1） */
    }
    else if (!strcmp(scene, "sigplot30")) /* 曲线视图旋转切 30s 窗（决策 D3 验证） */
    {
        uiSimPrefillSig(60, 32);
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 15; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_FIELD=15（§36 插「算法」位 11 后 +1） */
        app_ui_handle_event(DIAL_CLICK, 0);
        app_ui_handle_event(DIAL_UP, 1); /* 旋转=窗长 60→30s */
    }
    else if (!strcmp(scene, "menuetm")) /* ETM 恢复：菜单滚到 MI_ETM=17（频谱后）→ 标题 "ETM"+图标非空白+断言防线 */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 17; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_ETM=17（用户定案：频谱之后） */
    }
    else if (!strcmp(scene, "etmscan")) /* ETM 扫描中：进度层（当前频率+已搜台数+进度条+门限） */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 17; i++) app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_CLICK, 0); /* 发起扫描进进度层（延迟拍内=「启动中…」/生效后=扫频中） */
    }
    else if (!strcmp(scene, "etmscanall")) /* ETM 扫描中·ALL 全频段（2026-10-29 支持ALL）：
                                            * 2986 点@10k，stub 1 拍 3 格 ≈996 拍扫完；
                                            * f520 出图 ≈15600k（越过 15000 验收点） */
    {
        radio_cmd_band(BAND_ALL);
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 17; i++) app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_CLICK, 0);
    }
    else if (!strcmp(scene, "etmwaveall")) /* ETM 扫完波形态·ALL（2986 格 1:1 窗口+高档演示台
                                            * 15100/22500；f1040 键1 切波形，出图 1100 帧末帧） */
    {
        radio_cmd_band(BAND_ALL);
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 17; i++) app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_CLICK, 0);
    }
    else if (!strcmp(scene, "etmwave")) /* ETM 扫完波形态：MW 扫完（默认进列表）→键1切波形看全景+台亮标 */
    {
        radio_cmd_band(BAND_MW);
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 17; i++) app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_CLICK, 0); /* 发起（扫完自动进列表） */
        /* f60 键1 切波形（MW 完成于 ~f46；键1 走 app_ui_handle_key 原始键直通） */
    }
    else if (!strcmp(scene, "etmwavevhf")) /* ETM 扫完波形态·VHF（441 格>320：1:1 窗口模式，旋转浏览提示） */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 17; i++) app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_CLICK, 0); /* 发起（VHF 147 拍 ~f150 完成，自动进列表） */
        /* f160 键1 切波形（1:1 窗口+台亮标+「旋转浏览 键1列表」） */
    }
    else if (!strcmp(scene, "etmadj")) /* ETM 长按弹窗：VHF 扫完切波形→键1 长按=RSSI 设置弹窗（2026-10-29 键位重排） */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 17; i++) app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_CLICK, 0);
        /* f260 键1 切波形；f270 键1 长按弹 RSSI 窗 */
    }
    else if (!strcmp(scene, "etmstep")) /* ETM 步进弹窗：VHF 扫完切波形→键3 长按=步进调整弹窗（2026-10-29 新增） */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 17; i++) app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_CLICK, 0);
        /* f260 键1 切波形；f270 键3 长按弹步进窗 */
    }
    else if (!strcmp(scene, "etmlist")) /* ETM 结果页：MW 窄波段（131 点/3≈44 拍）等扫描完成自然转场 */
    {
        radio_cmd_band(BAND_MW);
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 17; i++) app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_CLICK, 0);
    }
    else if (!strcmp(scene, "etmclear")) /* ETM 清空：先出结果再选「清空」操作项 → 空态 */
    {
        radio_cmd_band(BAND_MW);
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 17; i++) app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_CLICK, 0);
        /* f40 注入：结果页旋转回绕到操作域（DOWN 3 格=清空）+按压执行，见主循环 */
    }
    else if (!strcmp(scene, "etmcancel")) /* ETM 半程取消：按压=取消 →「正在结束…」→ 转结果页保已闭合结果 */
    {
        radio_cmd_band(BAND_MW);
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 17; i++) app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_CLICK, 0);
        /* f12 注入按压取消（扫描中段），见主循环 */
    }
    else if (!strcmp(scene, "etmentrybusy")) /* G.0 回归：瀑布运行中进 ETM=接管（不挂 0%） */
    {
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 16; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_SPEC=16 */
        app_ui_handle_event(DIAL_CLICK, 0);  /* 开瀑布（扫频进行中） */
        app_ui_handle_event(DIAL_LONG_PRESS, 0); /* 长按退瀑布（回主界面，出声恢复） */
        app_ui_handle_event(DIAL_LONG_PRESS, 0); /* 再开菜单 */
        for (int i = 0; i < 17; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_ETM=17 */
        app_ui_handle_event(DIAL_CLICK, 0); /* 进 ETM（接管瀑布在途 cancel——不挂起） */
    }
    else if (!strcmp(scene, "etmfail")) /* P0-4 回归：cold repup 窗内进入=FAILED toast（uiSimSetReady(false) 链） */
    {
        uiSimSetReady(false); /* 芯片未就绪 → uiEtmOpen 双门拒绝 toast */
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 17; i++) app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_CLICK, 0);
    }





    else if (!strcmp(scene, "rdschain")) /* v2.14：无 RDS+电台模式选台3（99900 不在名称表）→ 电台3 */
    {
        uiSimSetRds(false);
        app_ui_handle_event(DIAL_CLICK, 0);
        app_ui_handle_event(DIAL_CLICK, 0); /* AUTO→MANUAL→PRESET */
        for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1); /* 97400→102500→99900 */
    }
    else if (!strcmp(scene, "rdschain2")) /* v2.14：无 RDS 选台1（97400 在名称表）→ 存储频率名 */
    {
        uiSimSetRds(false);
        app_ui_handle_event(DIAL_CLICK, 0);
        app_ui_handle_event(DIAL_CLICK, 0);
        app_ui_handle_event(DIAL_UP, 1); /* →97400 北京人民广播电台音乐广播 */
    }
    /* ===== 网络收音机场景（docs/网络收音机方案.md）===== */
    else if (!strcmp(scene, "netlistfav"))
    {
        /* 节目列表收藏心形标（三轮优化 #3）：本地类 0 台 1/3 两行已收藏→行右缘心形 */
        FavItem it;
        memset(&it, 0, sizeof(it));
        s_favSimOk = false;
        favStoreInit(favSimLoad, favSimSave);
        it.type = 1;
        it.net.src = NSRC_RADIO;
        it.net.catId = 0;
        it.net.stnId = 1; /* sim 假体 row_ids=镜像 idx：cat0 台1 */
        snprintf(it.name, sizeof(it.name), "%s", "已收藏台一");
        favStoreAdd(&it);
        it.net.stnId = 3; /* cat0 台3 */
        snprintf(it.name, sizeof(it.name), "%s", "已收藏台二");
        favStoreAdd(&it);
        app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "promopodpick"))
    {
        /* 宣传镜头：网收源类弹层 → 播客主题 → 节目列表（真实事件链，见主循环注入） */
        netSimSetStation("测试电台", 1, 1);
        netSimSetState(2, 2, "正在播出：测试电台");
        app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "promopodplay"))
    {
        /* 宣传镜头：播客节目播放页（直注在播 + 界面偏好=播放页） */
        netradio_cmd_ui_pref(1);
        netradio_cmd_play(NRC_POD_CAT, 0);
        netSimSetState(2, 2, NULL);
        app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "promofav"))
    {
        /* 宣传镜头：收藏管理页（跨源混排）→ 旋到播客条目 → 短按一键直达 */
        uiSimSeedPromoFavs();
        app_ui_go(&favPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "promoskinpick"))
    {
        /* 宣传镜头：设置 → 外观主题 → 颜色主题（9 肤列表）→ 选 iPod银 → 回收音机页 */
        app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "promoskinsel"))
    {
        /* 宣传镜头：颜色主题列表逐格浏览（9 肤全名滚动可见，不落地换肤） */
        app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strncmp(scene, "net", 3))
    {
        /* 切到网络收音机页（ANIM_NONE 不生效，走 FADE_IN）；事件延迟注入防切页时序吞事件 */
        if (!strcmp(scene, "netui_play"))
            netradio_cmd_ui_pref(1); /* 界面偏好=播放页：进页直达（改绑方案 §2.2；须在切页前设，create 读偏好置旗） */
        else if (!strcmp(scene, "netwifi_disc") || !strcmp(scene, "netwifi_conn") ||
                 !strcmp(scene, "netwifi_g0") || !strcmp(scene, "netwifi_t1") || !strcmp(scene, "netwifi_t2"))
        {
            /* v2.23.197 §4.1：网收列表页顶栏 WiFi 三态（全局口径）——disc=开未连
             * （暗青块+红!角标）/conn=已连档3。v2.23.198 档位弧：g0=关/t1=点+1弧/
             * t2=点+2弧。列表页直达（无 ui_pref=不进播放页，播放页本就无 WiFi 图标） */
            if (!strcmp(scene, "netwifi_conn"))
                uiSimSetWifiGlobal(2, 3);
            else if (!strcmp(scene, "netwifi_g0"))
                uiSimSetWifiGlobal(0, 0);
            else if (!strcmp(scene, "netwifi_t1"))
                uiSimSetWifiGlobal(2, 1);
            else if (!strcmp(scene, "netwifi_t2"))
                uiSimSetWifiGlobal(2, 2);
            else
                uiSimSetWifiGlobal(1, 0);
        }
        else if (!strcmp(scene, "netwifi_off"))
        {
            /* §11.1 报障态：快照台名空+WiFi 未连——断言台名=选中台解析（中国之声）、状态=网络错误、[1/2]。
             * 注入 (NULL,0,0)=清台名+选中记忆 0/0（真机冷态：快照身份 -1 与选中对分离，但显示链
             * 只依赖「名空+选中对+wifi 态」三元，stub 快照身份不可注入亦不影响像素）；偏好=播放页直达。
             * v2.23.194：顶栏 WiFi 块改全局口径，同步注入 Global 开未连（红「!」） */
            netradio_cmd_ui_pref(1);
            netSimSetStation(NULL, 0, 0);
            netSimSetState(0, 0, NULL);
            uiSimSetWifiGlobal(1, 0);
        }
        else if (!strcmp(scene, "netclock0"))
        {
            /* 六修 §2.D：网收页未对时——顶栏应显 00:00:00（无 '-' 占位方块；
             * stub fallback 对齐真机 helper，互审 P1-6） */
            uiSimSetNetClock(false);
        }
        else if (!strcmp(scene, "netproc"))
        {
            /* 2026-11-03：启动过程态——顶栏恒 NET（亮档），底栏「启动中...」青底。
             * netSimSetErr 必须后调：netSimSetState 会用 wifi 值覆写 errInfo */
            netSimSetState(NW_CONNECTING, NP_CONNECTING, NULL);
            netSimSetErr("启动中");
        }
        else if (!strcmp(scene, "netfail"))
        {
            /* 2026-11-03：WiFi 失败——顶栏恒 NET（暗档 fg 字），底栏橙底「网络错误」 */
            netSimSetState(NW_FAILED, NP_IDLE, NULL); /* 内部置 errInfo=connect failed */
        }
        app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strncmp(scene, "npick", 5))
    {
        /* 效果稿底图=网收播放页：同 net 前缀切页（FADE_IN），f20 注入链见主循环注入表 */
        app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    /* ===== 日历天气场景（docs/日历天气方案.md §7 步骤 7）===== */
    else if (!strncmp(scene, "wea", 3))
    {
        if (!strcmp(scene, "wea_loading")) uiSimSetWeatherScene(1);
        else if (!strcmp(scene, "wea_offline")) uiSimSetWeatherScene(2);
        else if (!strcmp(scene, "wea_fail")) uiSimSetWeatherScene(3);
        else uiSimSetWeatherScene(0); /* wea_normal */
        app_ui_go(&weatherPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    /* ===== 时钟页场景（docs/日历天气方案.md §13/§15.6/§16；两态：默认翻页，clk_seg/clk_rot 切段码）=====
     * 全部 clk* 钉死确定性基准时刻 10:08:39（逐帧重钉见帧循环；clk_flip 另按帧推进秒，
     * 供 dumpdir 逐帧验收纸张翻页动效） */
    else if (!strncmp(scene, "clk", 3))
    {
        struct tm bt = {};
        bt.tm_year = 2026 - 1900;
        bt.tm_mon = 9; /* 10 月 */
        bt.tm_mday = !strcmp(scene, "clkfest") ? 1 : 13; /* clkfest：10/1 国庆节（节假日胶囊验证） */
        bt.tm_hour = 10;
        bt.tm_min = 8;
        bt.tm_sec = 39;
        s_clkBase = mktime(&bt);
        uiSimSetClockOffset((int32_t)(s_clkBase - time(nullptr)));
        app_ui_go(&clockPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    /* ===== WiFi 配网场景（docs/WiFi配网方案.md §11.2）===== */
    else if (!strncmp(scene, "prov", 4))
    {
        if (!strcmp(scene, "prov_conn")) uiSimSetProvScene(1);
        else if (!strcmp(scene, "prov_ok")) uiSimSetProvScene(2);
        else if (!strcmp(scene, "prov_fail")) uiSimSetProvScene(3);
        else if (!strcmp(scene, "prov_lan")) uiSimSetProvScene(4); /* 已联网进入=④ 局域网入口行 */
        else uiSimSetProvScene(0); /* prov：等待手机连接 */
        app_ui_go(&wifiProvPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    /* ===== 大字档场景族（docs/字体大小切换方案.md §4.5）：进页前直设 uifont=1，
     * 页面 create 期取档；bigfont_menu 走设置页 toggle 链验页内即时重排+3 次来回；
     * bigfont_wifiset 验 hint 撞车行隐藏（P0-3）；bigfont_netplay 复用播放页呼出链 ===== */
    else if (!strncmp(scene, "bigfont_", 8))
    {
        if (strcmp(scene, "bigfont_menu") != 0)
            uiSimSetFontBig(1); /* menu 场景靠 toggle 链自设（验 NVS 写入路径） */
        if (!strcmp(scene, "bigfont_mm"))
            app_ui_go(&menuPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (!strcmp(scene, "bigfont_settings") || !strcmp(scene, "bigfont_menu"))
            app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (!strcmp(scene, "bigfont_wifiset"))
            app_ui_go(&wifiSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (!strcmp(scene, "bigfont_otaset"))
            app_ui_go(&otaSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); /* H.5：大字档 4 行窗+滚动验 RB 行（P2-1） */
        else if (!strcmp(scene, "bigfont_radio"))
            app_ui_go(&radioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (!strcmp(scene, "bigfont_netroll")) /* 选中行跑马灯验证（五轮）：旋 10 格选中 index10「CGTN英语资讯广播」（大字 192>180 触发滚动） */
            app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else /* bigfont_netlist / bigfont_netplay */
            app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    /* ===== 设置页场景（v3 五页：settings 一级 / wifiset / setlight / setsleep / about） ===== */
    else if (!strcmp(scene, "settings") || !strcmp(scene, "settings_b"))
    {
        app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "setappear") || !strcmp(scene, "setparam") || !strcmp(scene, "setskin") ||
             !strcmp(scene, "setskin2") ||
             !strcmp(scene, "setamp") || !strcmp(scene, "setamp2") || !strcmp(scene, "setamp3"))
    {
        /* 菜单排序方案 v1.1 §3.5 组页验收：setappear=「外观主题」组页静帧（颜色主题/图标
         * 风格/字体大小三值列）；setparam=「设备参数」组页静帧（拨轮格数/广播地区/网收
         * 功能）；setskin=外观主题页短按颜色主题→进二级选择页（skinPickPage，当前肤星标，
         * docs/设置亮度值显示与颜色主题二级菜单方案.md §3.2）；setskin2=二级页内短按确认
         * 换肤回外观主题页+toast；setamp=设备参数页聚焦「功放控制」行静帧 / setamp2=短按切
         * A/B类（延后应用 toast）（docs/功放AB-D模式控制方案.md v2 出图验收）；
         * 旋转/短按在 f==20/f==30 注入段 */
        app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "setlog") || !strcmp(scene, "setlog2"))
    {
        /* 2.26.13 日志输出行出图族（docs/全局日志门方案.md §2.4）：直达设备参数组页
         * （不经一级导航，避免 go 节流吞注入）；setlog=f30 聚焦「日志输出」行静帧
         * （值列=关 默认）；setlog2=f50 短按切开门+toast（stub 门态翻转=值列「开」）。 */
        app_ui_go(&paramSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strncmp(scene, "setpush", 7))
    {
        /* §7.24 三声源：推送协议行出图族。预注协议态→**直达设备参数组页**
         * （不经一级导航，避免 go 节流/动画窗吞注入）；f30 聚焦行，both 族 f50 拒选。 */
        CastPushProto pp = CAST_PUSH_AIRPLAY;
        if (!strcmp(scene, "setpush_dl") || !strcmp(scene, "setpush_both"))
            pp = CAST_PUSH_DLNA;
        else if (!strcmp(scene, "setpush_off"))
            pp = CAST_PUSH_OFF;
        cast_set_push_proto(pp);
        app_ui_go(&paramSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "seticon") || !strcmp(scene, "seticon2"))
    {
        /* 图标风格切换链（菜单排序方案 v1.1 §U1 收编「外观主题」组页）：
         * 进设置页→帧30 旋 6 格+短按进组页 →帧40 组页内旋 1 格+短按切换(toast)；
         * seticon2 帧60 长按回主菜单（验证新风格重建生效） */
        app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "setdial") || !strcmp(scene, "setdial2"))
    {
        /* 拨轮格数切换链（docs/设置菜单扩展与全局音量方案.md 附：拨轮格数；菜单排序方案
         * v1.1 §U1 收编「设备参数」组页）：帧20 旋 7 格+短按进组页（首行即拨轮格数，
         * 值列 15格）→ 帧40 短按切换 30格(toast+值列联动)；
         * setdial2 帧60 再短按切回 15格（两档循环） */
        app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    /* ===== 音量弹窗模态族（用户反馈 2026-10-11：弹窗显示中事件不得穿透下层） ===== */
    else if (!strcmp(scene, "volhold_base") || !strcmp(scene, "volhold_stick"))
    {
        /* 收音机页按住旋转=音量弹窗：base 只 HOLD×2（弹窗+音量+2）；
         * stick 再 DIAL_UP×3（修复前=穿透调频，修复后=弹窗内音量继续 +3）——
         * 断言：两图弹窗矩形(90,47..230,123)外像素 diff==0（频率/刻度未动） */
        app_ui_go(&radioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "netvol_hold") || !strcmp(scene, "netvol_play"))
    {
        /* 网收按住旋转=音量（本次新增交互）：netvol_hold 列表页直呼；
         * netvol_play 先走播放页链（长按菜单→旋 4 格→短按「界面」，菜单排序方案 §U7）
         * 再呼出——弹窗出现+松开拨动继续调音量（NU_ADJ 模态），列表焦点/播放页不动 */
        app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "setdial_big"))
    {
        /* 大字档×设备参数组页（拨轮格数互审 P2-6a 演化）：预偏大字档（4 行窗口），
         * 帧 20 旋 7 格+短按进「设备参数」组页——4 行整页无滚窗，验大字档组页渲染 */
        uiSimSetFontBig(1);
        app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "setloud") || !strcmp(scene, "setloudadj") ||
             !strcmp(scene, "setloudmin") || !strcmp(scene, "setloudend") ||
             !strcmp(scene, "setloudind"))
    {
        /* 响度设置（响度对齐方案 §6；分源独立控制方案 §5）：setloud 帧20 旋 3 格聚焦
         * 「响度设置」行（尾注）；setloudend 帧20 旋 10 格聚焦末行「返回」（11 行窗口
         * 裁剪基线；菜单排序方案 v1.1 15→11 行，历史 10→12→13→14→10）；
         * setloudadj 帧20 旋3格+短按开弹窗+旋 2 格（-9→-11dB 即时生效，中段覆盖）；
         * setloudmin 同链再旋 21 格触底（v2 重算：-9-21=-30dB 精确钳底——原 25 格在
         * 分源模式下会落「独立」档，语义漂移，互审 P2-1）；
         * setloudind 同链再旋 22 格（-31=独立档哨兵：值行「独立」/tag「音量分源」） */
        app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "wifiset"))
    {
        app_ui_go(&wifiSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strncmp(scene, "setsaved", 8))
    {
        /* 已保存的网络（docs/WiFi设置与已存网络方案.md §4.3）：seed 须在进页前注入；
         * setsaved=列表（默认 3 条，[0] hint「优先」）；setsaved2 帧 30 长按武装；
         * setsaved3 帧 20 旋 1+帧 30 短按置顶（v2.23.194 起置顶联动优先连接：toast
         * 正在连接→已连接 IP，stub 800ms 自落 OK）；setsaved4 帧 20 旋 1+
         * 帧 30 长按武装+帧 50 长按执行删除（stub stderr 打 count 3→2 断言）；
         * setsaved0 空仓提示态；setsaved5 满仓 5 条（窗口滚动） */
        int n = 3;
        if (!strcmp(scene, "setsaved0")) n = 0;
        else if (!strcmp(scene, "setsaved1")) n = 1; /* v2.23.194：单凭据仓行0 短按=触发连接（旧 onNetRow 判式隐性 bug 回归锚） */
        else if (!strcmp(scene, "setsaved5")) n = 5;
        uiSimSeedWifiCreds(n);
        app_ui_go(&savedNetPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strncmp(scene, "wifiinfo", 8))
    {
        /* 连接信息页（v2.23.194 §3）：wifiinfo=已连态（SSID/IP/掩码/网关/主备DNS/信号）；
         * wifiinfo_off=未连态（值列 --、网络名（未连接）） */
        bool off = !strcmp(scene, "wifiinfo_off");
        uiSimSetWifiLink(off ? 0 : 1, off ? "" : "SimHome-5G", off ? "" : "192.168.1.88");
        app_ui_go(&wifiInfoPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strncmp(scene, "savednet_conn", 13))
    {
        /* 优先连接（v2.23.194 §2.2）：3 条凭据；帧 20 旋 1 到行 1、帧 30 短按=置顶+kick
         * → toast 正在连接…；stub 800ms（≈帧 80）自落 OK → 页面 300ms 轮询换
         * 「已连接 192.168.1.66」toast（终帧两态均可见断言） */
        uiSimSeedWifiCreds(3);
        app_ui_go(&savedNetPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "setkey") || !strcmp(scene, "keysel") ||
             !strcmp(scene, "keyscope") || !strcmp(scene, "keyselnet") ||
             !strcmp(scene, "keybind"))
    {
        /* 按键设置（docs/物理按键与全场景绑定方案.md §10）：
         * setkey   = 三级页（14 行：12 槽 + 恢复默认 + 返回；值列=全局值）
         * keysel   = 四级页（键1·长按 · 全局范围：行0=作用范围 + 过滤后候选动作）
         * keyscope = 四级页 + 范围选择窗打开（预览=网收·播放）
         * keyselnet= 四级页（键1·长按 · 网收·播放范围：候选含类别/播放暂停，不含搜台）
         * keybind  = 改绑「无操作」后回三级页（值列回显 + ※ 标记）
         * 注：多步导航必须分帧注入——同帧连续 app_ui_go 会被切页节流（s_switching
         * 350ms）丢弃第二次（首版踩坑：出图停在三级页）。 */
        app_ui_go(&keySettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "favlist") || !strcmp(scene, "favempty") || !strcmp(scene, "favdead"))
    {
        /* 收藏列表（物理按键与收藏方案 §9.4）：favlist=混合条目（QTFM 台/FM/MW 频率）；
         * favempty=空态；favdead=失效标两态（收藏功能补全 §4：本地/QTFM 各活死一对，
         * wifi_prov_stub 小目录供本地校验，帧 130≈2.1s 覆盖 4 拍分步校验） */
        if (!strcmp(scene, "favlist")) uiSimSeedFavs();
        else if (!strcmp(scene, "favdead")) uiSimSeedFavsDead();
        app_ui_go(&favPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "favmenu_on"))
    {
        /* 菜单收藏行已收藏态（二轮优化：值列心形）：种当前频率→菜单旋 18 格=MI_FAV */
        RadioStatus st;
        radio_get_status(&st);
        favUiAddRadio(st.band, st.freqKhz);
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 19; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_FAV=19（ETM 恢复插位 17 后 +1；收藏功能补全 §2.1） */
    }
    else if (!strcmp(scene, "favheart"))
    {
        /* 收音机页心形（收藏功能补全 §3.1 方案B）：当前频率收藏→顶部空带心形显示
         * （默认页即收音机页，无需跳转；refreshTimerCb 200ms 签名块驱动显隐） */
        RadioStatus st;
        radio_get_status(&st);
        favUiAddRadio(st.band, st.freqKhz);
    }
    else if (!strncmp(scene, "wdav", 4)) /* 定阅播放页（v2-28 docs/WebDAV订阅播放方案.md sim 场景族）
                                          * wdav=一级目录 / wdavfiles=二级文件列表 /
                                          * wdavbig、wdavfilesbig=大字档同两屏（行高 30/32 几何）/
                                          * wdavpause=播放暂停态（§10） / wdavvol=音量弹层（§10）/
                                          * wdavplay_m1..m7=六+1皮肤播放态（docs/播放界面六皮肤方案.md §13）/
                                          * wdavfail=加载失败态（§14 端口1 必败：原因+短按重试文案）/
                                          * wdavdav=子路径挂载（basePath=/dav/，2026-11-19 兼容批） */
    {
        if (!strcmp(scene, "wdavfail"))
            webdavui_cfg_set("http://127.0.0.1:1/", "", "", ""); /* §14：端口1 必败（连接超时态） */
        else if (!strcmp(scene, "wdavdav"))
            webdavui_cfg_set("http://127.0.0.1:8080/dav/", "", "", ""); /* 子路径挂载：basePath=/dav/ */
        else
            webdavui_cfg_set("http://127.0.0.1:8080/", "", "", ""); /* sim 假配置：页面直接列目录 */
        if (!strcmp(scene, "wdavbig") || !strcmp(scene, "wdavfilesbig"))
            uiSimSetFontBig(1);
        if (!strncmp(scene, "wdavplay_m", 10))
            webdavui_set_play_skin((uint8_t)(scene[10] - '1'));
        app_ui_go(&webdavPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strncmp(scene, "subsync", 7))
    {
        /* 订阅强制刷新进度弹窗（docs/播放中刷新订阅方案.md §4.5）：
         * subsync=电台下载 45% / subsync_pod=播客下载 1/3 /
         * subsync_done=完成态 / subsync_fail=失败态 */
        if (!strcmp(scene, "subsync_pod"))
        {
            podsubSimProgress(SUB_STAGE_DOWNLOAD, 1, 3);
            subSyncUI_start(SUB_KIND_POD, NULL);
        }
        else
        {
            radioSubSimProgress(SUB_STAGE_DOWNLOAD, 118000, 262000); /* ≈45% */
            subSyncUI_start(SUB_KIND_RADIO, NULL);
            if (!strcmp(scene, "subsync_done"))
                subSyncSimSet(SUB_PHASE_DONE, SUB_KIND_RADIO, SUB_OK, "8类779台");
            else if (!strcmp(scene, "subsync_fail"))
                subSyncSimSet(SUB_PHASE_FAIL, SUB_KIND_RADIO, SUB_ERR_HTTP, "HTTP 500");
        }
    }
    else if (!strncmp(scene, "cast", 4) || !strcmp(scene, "bigcast")) /* cast 系（音频推送终极形态方案.md §5.2A/§13 sim 场景族；bigcast=大字档验收 2026-11-03） */
    {
        /* castPage：直跳统一播放页（待连接态=§13.3 右列居中版式）。
         * cast=双开待连接 /cast_ap=AirPlay 会话态 /cast_ap_pause=AirPlay 暂停（盘停 §13.6）/
         * cast_dlna=DLNA 会话态 / cast_diag=诊断覆盖层（f30 双击注入）/
         * cast_blocked=双开但起不来（资源不足无法启用，需求③）/
         * cast_reject=f30 注拒推（资源不足 toast，需求②）/
         * cast_idleclick=f30 未连接态短按（未连接播放源 toast，需求①）/
         * cast_off=全关提示页 / cast_ap_only=只开 AirPlay / cast_dl_only=只开 DLNA */
        simAirPlaySetTiming(true); /* 真播位缺省（cast_ap_pause 翻假） */
        /* §7.24 三声源：默认场景=AirPlay 单协议（旧双开在此固件已不可达） */
        AirPlay::setEnabled(true);
        Dlna::setEnabled(false);
        if (!strcmp(scene, "cast_ap") || !strcmp(scene, "bigcast"))
        {
            if (!strncmp(scene, "big", 3))
                uiSimSetFontBig(1); /* bigcast=大字档推送页验收（2026-11-03 字体归一） */
            simAirPlaySetState(2); /* STREAMING */
            cast_sim_takeover(CAST_OWNER_AIRPLAY); /* 会话态 UI（owner 槽驱动内容分流） */
        }
        else if (!strcmp(scene, "cast_ap_pause"))
        {
            simAirPlaySetState(2); /* STREAMING 但 timing 翻假：iPhone 暂停（§13.6 出图） */
            simAirPlaySetTiming(false);
            cast_sim_takeover(CAST_OWNER_AIRPLAY);
        }
        else if (!strcmp(scene, "cast_dlna"))
        {
            AirPlay::setEnabled(false);
            Dlna::setEnabled(true);
            simDlnaSetState(1, "周杰伦 - 晴天 Long Title Marquee Test");
            cast_sim_takeover(CAST_OWNER_DLNA);
        }
        else if (!strcmp(scene, "cast_blocked"))
        {
            /* 需求③出图：开关开但水位门拒=起不来——引导/信号名让位「资源不足，无法启用」 */
            simAirPlaySetState(1); /* ADVERTISING（开关绿、服务未起） */
            cast_sim_set_start_blocked(true);
        }
        else if (!strcmp(scene, "cast_reject"))
        {
            /* 需求②出图：f30 注拒推沿→页面 toast「资源不足，无法播放」 */
            simAirPlaySetState(1);
        }
        else if (!strcmp(scene, "cast_idleclick"))
        {
            /* 需求①出图：f30 未连接态短按→toast「未连接播放源」（协议控制已禁用） */
            simAirPlaySetState(1);
        }
        else if (!strcmp(scene, "cast_off"))
        {
            AirPlay::setEnabled(false); /* 桩内存态；§13.2：全关=未配置提示页 */
            Dlna::setEnabled(false);
        }
        else if (!strcmp(scene, "cast_ap_only"))
        {
            simAirPlaySetState(1); /* ADVERTISING */
            Dlna::setEnabled(false);
        }
        else if (!strcmp(scene, "cast_dl_only"))
        {
            Dlna::setEnabled(true);
            Dlna::start(nullptr); /* 桩：s_started=true（胶囊绿判据=开关，非 started） */
            AirPlay::setEnabled(false);
        }
        else
        {
            simAirPlaySetState(1); /* ADVERTISING（AirPlay 单协议待连接） */
        }
        app_ui_go(&castPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "wifiset_clear"))
    {
        /* P0-1 回归锚（WiFi设置方案 §4.3）：二级旋 2 格到「清除WiFi配置」短按，
         * 确认文案必须落在 index 2 行（行索引迁移错位即在此暴露） */
        app_ui_go(&wifiSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "setseek") || !strcmp(scene, "setseekadj"))
    {
        /* 搜台阈值（六项优化方案 §A，菜单名「阈值」）：setseek=长按开菜单→旋 10 格(MI_SEEKTHR=10，菜单排序方案 §U6 8→10)→短按进二级；
         * setseekadj 再旋 1 格到 FM RSSI 行→短按进 ADJ 弹窗→旋 +3（值列/即时投递） */
        app_ui_handle_event(DIAL_LONG_PRESS, 0);
        for (int i = 0; i < 10; i++) app_ui_handle_event(DIAL_UP, 1);
        app_ui_handle_event(DIAL_CLICK, 0);
        if (!strcmp(scene, "setseekadj"))
        {
            app_ui_handle_event(DIAL_UP, 1);
            app_ui_handle_event(DIAL_CLICK, 0);
            for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1);
        }
    }
    else if (!strcmp(scene, "wheel_off"))
    {
        /* 网收开关关·轮盘收敛（六项优化方案 §B）：ALL 焦点开轮盘=20 项（无 NET 卡，
         * 右翼=VHF 回绕）；对照场景 wheelnet（开态 21 项） */
        uiSimSetNetRadio(0);
        radio_cmd_band(BAND_ALL);
        app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
    }
    else if (!strcmp(scene, "setnet"))
    {
        /* 设置页「网收功能」toggle（六项优化方案 §B；菜单排序方案 v1.1 §U1 收编
         * 「设备参数」组页）：旋 7 格+短按进组页→组页内旋 2 格+短按关+toast */
        app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "mm_off"))
    {
        /* 主菜单 4 项乙布局（六项优化方案 §B）：装配族场景，mm 前缀自动走启动链；
         * 注入在帧循环前（menu_create 于 bootskip 落菜单时读开关） */
        uiSimSetNetRadio(0);
    }
    else if (!strcmp(scene, "mmpushoff") || !strcmp(scene, "mmpushdlna") ||
             !strcmp(scene, "mmpushoff_netoff"))
    {
        /* 主菜单推送卡跟协议剔卡（UI 八项优化方案 2026-10-27 需求1）：mmpushoff=协议关
         * 7 卡（无音频推送）；mmpushdlna=DLNA 8 卡（协议名变化，卡在）；mmpushoff_netoff=
         * 双关 6 卡（SLOT_CX6 槽位表）。create 期取态——注入须先于 menu_create（同 mm_off） */
        cast_set_push_proto(!strcmp(scene, "mmpushdlna") ? CAST_PUSH_DLNA : CAST_PUSH_OFF);
        if (!strcmp(scene, "mmpushoff_netoff"))
            uiSimSetNetRadio(0);
    }
    else if (!strcmp(scene, "netvu"))
    {
        /* 网收列表页 VU 峰值帽验证（需求7）：netlist 场景的「先停旧再播新」链会把 stub
         * playState 置回 IDLE 且 cmd_play 不恢复（假体缺口，非本批引入）——本场景直注
         * CONNECTED+PLAYING 后进页，电平正弦假体驱动 L/R 柱+帽 */
        netSimSetState(2, 2, NULL);
        app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "strip") || !strcmp(scene, "strip_low") ||
             !strcmp(scene, "strip_chg") || !strcmp(scene, "strip_off"))
    {
        /* 主菜单顶带（标题栏方案 §C.2/C.6；§7.24 三声源单协议槽）：
         * strip=FM/NET 播放亮绿+推送(AirPlay)推流亮绿；strip_low=仅 FM 亮+DLNA 侦听暗亮+
         * WiFi 关灰+1 段红；strip_chg=充电态+AirPlay 侦听暗亮；strip_off=协议全关（推送槽隐藏） */
        if (!strcmp(scene, "strip"))
        {
            cast_set_push_proto(CAST_PUSH_AIRPLAY);
            uiSimSetBgTasks(1, 1, 0);
            simAirPlaySetState(2);                  /* STREAMING → 亮绿 */
            uiSimSetWifiGlobal(2, 3);
            uiSimSetMem(96, 3096);
            uiSimSetBattery(3900, 60, 0);
        }
        else if (!strcmp(scene, "strip_low"))
        {
            cast_set_push_proto(CAST_PUSH_DLNA);
            uiSimSetBgTasks(1, 0, 0);
            Dlna::start(nullptr);                   /* 桩 start=started+ADVERTISING → 侦听暗亮 */
            uiSimSetWifiGlobal(0, 0);
            uiSimSetMem(88, 2980);
            uiSimSetBattery(3450, 15, 0);
        }
        else if (!strcmp(scene, "strip_chg"))
        {
            cast_set_push_proto(CAST_PUSH_AIRPLAY);
            uiSimSetBgTasks(0, 0, 0);
            simAirPlaySetState(1);                  /* ADVERTISING → 侦听暗亮 */
            uiSimSetWifiGlobal(1, 0);               /* 已开启未连接 → 暗青 */
            uiSimSetMem(91, 3096);
            uiSimSetBattery(4190, 100, 1);          /* 充电（闪电+全绿段） */
        }
        else /* strip_off */
        {
            cast_set_push_proto(CAST_PUSH_OFF);
            uiSimSetBgTasks(1, 0, 0);
            uiSimSetWifiGlobal(2, 3);
            uiSimSetMem(96, 3096);
            uiSimSetBattery(3900, 60, 0);
        }
    }
    else if (!strcmp(scene, "setboot") || !strcmp(scene, "setboot2") ||
             !strcmp(scene, "setboot3") || !strcmp(scene, "setboot4"))
    {
        /* 开机默认设置链（docs/开机默认方案.md §8；菜单排序方案 v1.1 §U1「开机默认」8→5）：
         * setboot 帧 20 旋 5 格聚焦一级「开机默认」行（hint 当前值）；setboot2 再帧 30 短按
         * 进二级（星标态）；setboot3 再帧 40 旋 1 格到「日历天气」+ 帧 50 短按选择
         * （toast+星标迁移）；setboot4 再帧 60 旋 3 格到「返回」+ 帧 70 短按回一级
         * （焦点自动恢复「开机默认」行+hint 联动，s_retSettings 机制） */
        app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    /* 子页返回焦点恢复回归（用户 2026-10-11 反馈）：帧 20 旋 6 格、帧 30 进「外观主题」、
     * 帧 50 组页内旋到「返回」、帧 60 短按返回——一级焦点应恢复在「外观主题」行（非归零） */
    else if (!strcmp(scene, "setback"))
    {
        app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    /* §28 广播地区场景族（docs/收音机交互方案v2.md §28.6；菜单排序方案 v1.1 §U1 收编
     * 「设备参数」组页）：setregion 组页地区行值列；setregion_jp 弹窗预览日本（收紧警示行）；
     * setregion_ok 确认切换（toast）；setregion_back 确认默认（放宽文案「不删除电台」） */
    else if (!strcmp(scene, "setregion") || !strcmp(scene, "setregion_jp") ||
             !strcmp(scene, "setregion_ok") || !strcmp(scene, "setregion_back"))
    {
        app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "region_radio_jp") || !strcmp(scene, "region_radio_us"))
    {
        /* §28.6 收音机页网格验收：先经设置页链切地区（帧 20-50 同 setregion 链），
         * 帧 70 长按回主菜单、帧 80 进收音机页（VHF 刻度/轮盘读新表；
         * stub 频率 clamp 后日本=80.0/美国=100.1 落新网格） */
        app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "setlight") || !strcmp(scene, "setlight_dim") ||
             !strcmp(scene, "setlight_off"))
    {
        /* setlight=新首屏（行0+变暗组前 4 档）；setlight_dim/setlight_off 的旋转/短按
         * 在 f==20 注入段（docs/亮度变暗方案.md §7） */
        app_ui_go(&lightSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    /* ===== 唤醒吞拍族（docs/亮度变暗方案.md §10.5）：md5 断言对两侧"已派发事件集"
     * 必须一致（stub RSSI 抖动按 radio_get_status 调用计数）；帧内延时注入见主循环
     * f==25/30/38/40/41/50 段 ===== */
    else if (!strcmp(scene, "wakebase") || !strcmp(scene, "wakerot") ||
             !strcmp(scene, "wakerot2") || !strcmp(scene, "wakerot_ref") ||
             !strcmp(scene, "wakeregr") || !strcmp(scene, "wakeclick") ||
             !strcmp(scene, "wakehold") || !strcmp(scene, "wakehold2") ||
             !strcmp(scene, "wakekey") || !strcmp(scene, "wakekey2") ||
             !strcmp(scene, "wakekey_ref") || !strcmp(scene, "offbase"))
    {
        /* 顺序敏感：CLICK 必须在置熄屏前执行（亮屏态切 MANUAL 作基线动作）；
         * 置熄屏后的首拍（rot/PD）才是被吞的唤醒拍 */
        if (!strcmp(scene, "wakebase") || !strcmp(scene, "wakerot") ||
            !strcmp(scene, "wakerot2") || !strcmp(scene, "wakerot_ref") ||
            !strcmp(scene, "wakeregr"))
            app_ui_handle_event(DIAL_CLICK, 0); /* AUTO→MANUAL（对照基线动作） */
        const bool off = !strcmp(scene, "wakerot") || !strcmp(scene, "wakerot2") ||
                         !strcmp(scene, "wakeclick") || !strcmp(scene, "wakehold") ||
                         !strcmp(scene, "wakehold2") || !strcmp(scene, "wakekey") ||
                         !strcmp(scene, "offbase");
        if (off) uiSimSetBlOff(1);
        if (!strcmp(scene, "wakerot") || !strcmp(scene, "wakerot2") ||
            !strcmp(scene, "wakeregr"))
            app_ui_handle_event(DIAL_UP, 1); /* 旋转首拍：off 态=被吞，wakeregr=执行 */
        if (!strcmp(scene, "wakeclick"))
            app_ui_handle_event(DIAL_CLICK, 0); /* 中键首拍：off 态=被吞 */
        if (!strcmp(scene, "wakehold") || !strcmp(scene, "wakehold2"))
            app_ui_handle_event(DIAL_PRESS_DOWN, 0); /* 按下沿：off 态=被吞+latch */
    }
    else if (!strcmp(scene, "setlightadj"))
    {
        app_ui_go(&lightSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "setsleep") || !strcmp(scene, "settoast"))
    {
        app_ui_go(&sleepSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "about"))
    {
        app_ui_go(&aboutPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "about2"))
    {
        /* 关于页方案 B 滚动下位（2026-10-19）：进页后旋 7 格（每格一行 18px，
         * 126 钳 118=底部）——出图断言声明+URL 行+滚动条 thumb 落底 */
        app_ui_go(&aboutPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        for (int i = 0; i < 7; i++) app_ui_handle_event(DIAL_UP, 1);
    }
    else if (!strcmp(scene, "restart") || !strcmp(scene, "restart_full"))
    {
        /* §17.8 重启记录页；restart_full=注入假残留出六行态图（P1-3：桩注入口） */
        if (!strcmp(scene, "restart_full"))
            uiSimSetCrashResidue(1);
        app_ui_go(&aboutPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    /* ===== 闹钟场景（docs/闹钟SSB与在线电台目录方案.md §2；alarmadj/alarmvol 帧 30 注入弹窗） ===== */
    else if (!strcmp(scene, "alarmset") || !strcmp(scene, "alarmadj") || !strcmp(scene, "alarmvol"))
    {
        app_ui_go(&alarmSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    else if (!strcmp(scene, "alarmring"))
    {
        uiSimSetAlarmRing(true); /* 深睡响铃来路（stub 注入） */
        app_ui_go(&radioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
    /* ===== 固件升级场景（docs/OTA与心跳上报方案.md §7 sim 接入） ===== */
    else if (!strcmp(scene, "setota") || !strcmp(scene, "setotaupd") ||
             !strcmp(scene, "setotamax") || !strcmp(scene, "setotanonotes") ||
             !strcmp(scene, "setotachan") || !strcmp(scene, "setotachansw") ||
             !strcmp(scene, "setotachanpop") || !strcmp(scene, "setotachanempty") ||
             !strcmp(scene, "setotacheck") || !strcmp(scene, "setotascroll") ||
             !strcmp(scene, "setotaprog") || !strcmp(scene, "setotafail"))
    {
        if (!strcmp(scene, "setotaupd"))
            otaSimSetScene(1); /* 发现新版本（3 条 notes） */
        else if (!strcmp(scene, "setotamax"))
            otaSimSetScene(11); /* 上限样本 4 条满格 */
        else if (!strcmp(scene, "setotanonotes"))
            otaSimSetScene(12); /* 退化态（无 notes） */
        else if (!strcmp(scene, "setotachan") || !strcmp(scene, "setotachansw") ||
                 !strcmp(scene, "setotachanpop"))
            otaSimSetScene(13); /* beta 通道态：发现 2.23.25（附录 H） */
        else if (!strcmp(scene, "setotachanempty"))
            otaSimSetScene(14); /* beta 未发版：404 文案（附录 H P1-6） */
        else if (!strcmp(scene, "setotacheck"))
            otaSimSetScene(15); /* 检查中态（H.5 P2-2） */
        else if (!strcmp(scene, "setotascroll"))
            otaSimSetScene(16); /* 6 条满配：弹窗滚动链（附录 R v3） */
        else if (!strcmp(scene, "setotaprog"))
            otaSimSetScene(2); /* 下载中 45% */
        else if (!strcmp(scene, "setotafail"))
            otaSimSetScene(3); /* 失败（进度页错误态） */
        /* 切页延到 f==20（帧循环内；立即切会被 radioPage 进入动画节流吞掉） */
    }
    /* normal：无注入 */
}

int main(int argc, char **argv)
{
    const char *scene = argc > 1 ? argv[1] : "normal";
    int frames = argc > 2 ? atoi(argv[2]) : 0;
    /* 输出名可选（argv[3]，默认 frame.raw）——并行会话共享工作树时防互覆（撞车教训） */
    const char *outfile = argc > 3 ? argv[3] : "frame.raw";
    const char *dumpdir = argc > 4 ? argv[4] : NULL; /* 宣传视频：逐帧导出前缀（目录须已存在） */

    if (frames <= 0)
    {
        /* 新场景族默认帧数（每帧 16ms）：boot/firstboot=动画自然播完 2400ms(150帧)
         * + go_home FADE_IN 300ms + 落位余量；bootskip=帧30跳过+菜单落位；
         * mmN=跳过+帧60旋转聚焦落位；mmN_go=再加帧100短按进入目标页（v1.6：0=收藏
         * 1=日历 2=时钟 3=收音机 4=网收 5=设置 6=关于）；icN=同 mmN */
        if (!strcmp(scene, "boot") || !strcmp(scene, "firstboot") ||
            !strcmp(scene, "bootwea") || !strcmp(scene, "bootrad") || !strcmp(scene, "bootnet"))
            frames = 195; /* 动画自然播完 2400ms(150帧) + 出口切换 300ms + 落位余量 */
        else if (!strcmp(scene, "bootskip")) frames = 95;
        else if (!strncmp(scene, "wifimenu", 8)) frames = 95; /* 主菜单 WiFi 四态（boot 链跳过落菜单） */
        else if (!strncmp(scene, "mm", 2)) frames = scene[3] == '_' ? 140 : 95;
        else if (!strncmp(scene, "ic", 2)) frames = 95;
        else if (!strncmp(scene, "strip", 5)) frames = 95; /* 主菜单顶带（标题栏方案） */
        else if (!strcmp(scene, "seticon")) frames = 95;  /* toast(2.5s)可见 */
        else if (!strcmp(scene, "seticon2")) frames = 130; /* 切换+回菜单落位 */
        else if (!strcmp(scene, "setdial")) frames = 95;  /* 拨轮格数切换 toast(2.5s)可见 */
        else if (!strcmp(scene, "setdial2")) frames = 130; /* 两档循环第二切（toast 1/2） */
        else if (!strcmp(scene, "setdial_big")) frames = 60; /* 大字深窗落位（帧 20 旋 11 格） */
        else if (!strcmp(scene, "dbgmemui")) frames = 95; /* f50 开启+toast(2.5s)可见 */
        else if (!strcmp(scene, "setwifipwr")) frames = 95; /* f50 切中 / f60 切低+toast 可见 */
        else if (!strcmp(scene, "setrc")) frames = 95;      /* f50 切开 / f60 切关+toast 可见（远程控制 v1.2） */
        else if (!strcmp(scene, "volhold_base") || !strcmp(scene, "volhold_stick")) frames = 55; /* 弹窗 3s 内可见（帧30 注入后余量） */
        else if (!strcmp(scene, "netvol_hold")) frames = 55;
        else if (!strcmp(scene, "netvol_play")) frames = 90; /* 播放页链(f20)+弹窗(f45)+拨动(f55) 落位 */
        else if (!strcmp(scene, "setlight_dim")) frames = 95; /* 帧 20 设档后 toast(2.5s)可见 */
        else if (!strcmp(scene, "wakerot2") || !strcmp(scene, "wakerot_ref")) frames = 90; /* 帧 40 二次旋转+落位 */
        else if (!strcmp(scene, "setboot")) frames = 70;   /* 旋 8 格聚焦落位 */
        else if (!strcmp(scene, "setboot2")) frames = 110; /* 进二级页落位（帧 30 短按+16 帧动画） */
        else if (!strcmp(scene, "setboot3")) frames = 130; /* 选择+toast(帧 50)可见 */
        else if (!strcmp(scene, "setboot4")) frames = 130; /* 回一级 hint 联动落位 */
        else if (!strcmp(scene, "setsaved")) frames = 70;   /* 列表落位（[0]「优先」hint） */
        else if (!strcmp(scene, "setsaved1")) frames = 115; /* 单凭据行0 触发连接（帧 30 短按+stub 自落 OK） */
        else if (!strcmp(scene, "setsaved2")) frames = 95;  /* 武装态（帧 30 长按） */
        else if (!strcmp(scene, "setsaved3")) frames = 110; /* 置顶+优先连接（帧 30 短按；stub 800ms 自落 OK） */
        else if (!strcmp(scene, "setsaved4")) frames = 130; /* 删除执行+toast（帧 50 长按） */
        else if (!strncmp(scene, "wifiinfo", 8)) frames = 70; /* 连接信息页落位 */
        else if (!strncmp(scene, "savednet_conn", 13)) frames = 115; /* kick(帧30)+stub OK(≈帧80)+轮询换 toast */
        else if (!strcmp(scene, "setsaved0") || !strcmp(scene, "setsaved5")) frames = 70; /* 空态/满仓 */
        else if (!strcmp(scene, "wifiset_clear")) frames = 95; /* P0-1 锚（帧 30 短按武装） */
        else if (!strcmp(scene, "setseek")) frames = 60;    /* 二级页落位 */
        else if (!strcmp(scene, "setseekadj")) frames = 95; /* ADJ 弹窗+调值 */
        else if (!strcmp(scene, "setgain")) frames = 60;    /* 增益直进弹窗（AGC 态；v1.2 互斥单值） */
        else if (!strcmp(scene, "setgainadj")) frames = 95; /* 弹窗+3=ATT3（出手动） */
        else if (!strcmp(scene, "setdenadj")) frames = 95;  /* 降噪直进 ADJ+调值 */
        else if (!strcmp(scene, "setdenoff")) frames = 95;  /* 降噪归 0 显示「关」 */
        else if (!strcmp(scene, "setsqadj")) frames = 95;   /* 静噪直进 ADJ+调值 */
        else if (!strcmp(scene, "setnet")) frames = 95;     /* toggle toast 可见（帧 50 toggle） */
        /* 菜单排序方案 v1.1 组页链（go 节流 ≥22 帧纪律：f20 旋/f30 进组页/f40+ 交互） */
        else if (!strcmp(scene, "setregion") || !strcmp(scene, "setregion_jp")) frames = 80;
        else if (!strcmp(scene, "setregion_ok") || !strcmp(scene, "setregion_back")) frames = 95; /* 帧 65 确认+轮询 toast */
        else if (!strncmp(scene, "region_radio_", 13)) frames = 125; /* 帧 98 进收音机页落位 */
        else if (!strcmp(scene, "setskin")) frames = 95;   /* 帧 67 进二级选择页落位 */
        else if (!strcmp(scene, "setskin2")) frames = 130; /* 帧 45 进页/帧 70 确认+回外观页 toast 可见 */
        else if (!strcmp(scene, "setback")) frames = 95;   /* 帧 60 返回+焦点恢复落位 */
        else if (!strcmp(scene, "setappear") || !strcmp(scene, "setparam")) frames = 60;
        else if (!strcmp(scene, "setamp")) frames = 60;  /* 功放控制行聚焦静帧 */
        else if (!strcmp(scene, "setamp2")) frames = 75; /* f50 短按切 A/B类，toast 可见 */
        else if (!strcmp(scene, "setamp3")) frames = 85; /* f50/f62 两击切自动档，toast 可见 */
        else if (!strncmp(scene, "setpush", 7)) frames = 100; /* §7.24：f30 聚焦行/f50 拒绝 toast 可见 */
        else if (!strcmp(scene, "setlog")) frames = 60;  /* 2.26.13：f30 聚焦「日志输出」行静帧 */
        else if (!strcmp(scene, "setlog2")) frames = 100; /* f50 短按切开门，toast 可见 */
        else if (!strcmp(scene, "setkey") || !strcmp(scene, "keysel") ||
                 !strcmp(scene, "favlist") || !strcmp(scene, "favempty")) frames = 60; /* 按键设置与收藏场景 */
        else if (!strcmp(scene, "keyscope")) frames = 70;  /* 范围窗打开态（f45 弹窗+f55 预览到网收·播放） */
        else if (!strcmp(scene, "keyselnet") || !strcmp(scene, "keybind")) frames = 85; /* f70 确认范围 / f60 改绑回显 */
        else if (!strcmp(scene, "keywheel")) frames = 60;  /* 轮盘态 + 键2 单击移焦点（f8 开盘/f20 按下/f28 松开） */
        else if (!strcmp(scene, "favdead")) frames = 130; /* 失效标：4 拍分步校验（200ms/拍≈12.5帧）+重绘（收藏功能补全 §6） */
        else if (!strcmp(scene, "favheart")) frames = 60; /* 心形：refresh 200ms 签名块首刷 */
        else if (!strcmp(scene, "netlistfav")) frames = 95; /* 列表心形：进页落位+200ms repaint */
        else if (!strcmp(scene, "favmenu_on")) frames = 60; /* 菜单收藏行已收藏值列心形 */
        else if (!strcmp(scene, "simpleheart")) frames = 60; /* 简约页心形（simplefm 同链+种子） */
        else if (!strcmp(scene, "netmenufav") || !strcmp(scene, "netmenufav2") ||
                 !strcmp(scene, "netplayheart")) frames = 130; /* f20 菜单/播放页+f40 toggle/收藏+toast(2s)可见 */
        else if (!strcmp(scene, "promopodpick")) frames = 230;  /* 宣传：源类弹层→播客主题→列表 */
        else if (!strcmp(scene, "promopodplay")) frames = 150;  /* 宣传：播客播放页 */
        else if (!strcmp(scene, "promofav")) frames = 120;      /* 宣传：收藏页一键直达 */
        else if (!strcmp(scene, "promoskinpick")) frames = 180; /* 宣传：9 肤列表→iPod银→回收音机 */
        else if (!strcmp(scene, "promoskinsel")) frames = 180;  /* 宣传：9 肤列表逐格浏览 */
        else if (!strncmp(scene, "npick", 5)) frames = 120; /* 真链回归：f20 进播放页+f40 呼出+f60/80/100 交互注入 */
        else if (!strcmp(scene, "cast_reenter"))
            frames = 100; /* P0-1 回归：f30 返回+f60 重入+250ms 动画后稳态出图 */
        else if (!strncmp(scene, "cast", 4)) frames = 60; /* cast 系（fade 250ms 后稳态；cast_diag/toggle 见注入表） */
        else if (!strncmp(scene, "wdavplay_m", 10))
            frames = 90; /* §13 六皮肤播放态：f30 进目录 f40 播放 f60 皮肤已注入 */
        else if (!strcmp(scene, "wdavpause") || !strcmp(scene, "wdavvol") ||
                 !strcmp(scene, "wdavrot"))
            frames = 130; /* §10 交互场景：f30/40/60 注入链+300ms tick 刷新/停稳提交可见 */
        else if (!strcmp(scene, "wdavhome") || !strcmp(scene, "wdavdbl"))
            frames = 100; /* §10：f30/45 注入+250ms 动画落位 */
        else if (!strncmp(scene, "wdav", 4)) frames = 60; /* 定阅播放页：fade 落位+假体列表已入（f30 需进二级者见注入表） */
        else if (!strcmp(scene, "wheel_off") || !strcmp(scene, "mm_off")) frames = 95;
        else if (!strcmp(scene, "bootnet_off")) frames = 195; /* 自然播完落主菜单 */
        else if (!strcmp(scene, "alarmadj") || !strcmp(scene, "alarmvol")) frames = 95; /* 帧30/40 弹窗注入 */
        else if (!strncmp(scene, "bigfont_", 8)) frames = strcmp(scene, "bigfont_menu") == 0 ? 130 : 60; /* menu：3 次来回 toggle 链 */
        else if (!strcmp(scene, "stdel")) frames = 95;      /* §25 确认态可见 */
        else if (!strcmp(scene, "seekauto")) frames = 30;   /* §25；§42 后默认官方 autoscan 24 拍≈f26 完成——30 帧截完成态（非旧扫描中段） */
        else if (!strcmp(scene, "seekauto0")) frames = 60;  /* §40 完成拍（~42 拍扫描完+toast 可见） */
        else if (!strcmp(scene, "modecycle0") || !strcmp(scene, "modesw0")) frames = 25; /* §40 回落 toast 可见（2 击+2s 内截图） */
        else if (!strcmp(scene, "nopreset")) frames = 80;  /* §40 f40 延迟注入后余量 */
        else if (!strcmp(scene, "seekalgo")) frames = 40;   /* §36 菜单值列翻转（真机反馈：不弹 toast，值列即反馈） */
        else if (!strcmp(scene, "seeklib")) frames = 30;    /* §36 官方搜台中段 */
        else if (!strcmp(scene, "seeklibauto")) frames = 30; /* §36 官方存台扫描中段 */
        else if (!strcmp(scene, "seeklibcancel")) frames = 44; /* §36 官方搜台取消落点（f36 取消须在出图前发生） */
        else if (!strcmp(scene, "seekcancel")) frames = 30; /* §25.8 普通搜台中段出图（台名链画面） */
        else if (!strcmp(scene, "etmscan")) frames = 30;    /* ETM 进度层中段（VHF 147 拍扫不完成） */
        else if (!strcmp(scene, "etmwave")) frames = 95;    /* ETM 扫完波形态（f60 键1切换+波形落位） */
        else if (!strcmp(scene, "etmwavevhf")) frames = 320; /* VHF 扫完键1切波形（~f150 扫完+f160 切换+落位） */
        else if (!strcmp(scene, "etmadj")) frames = 285;     /* ETM 长按弹窗（f260 切波形+f270 键1 长按 RSSI） */
        else if (!strcmp(scene, "etmstep")) frames = 285;    /* ETM 步进弹窗（f260 切波形+f270 键3 长按 STEP） */
        else if (!strcmp(scene, "etmscanall")) frames = 520; /* ETM 扫描中·ALL（996 拍全扫；f520≈15600k 越 15M 验收点） */
        else if (!strcmp(scene, "etmwaveall")) frames = 1120; /* ETM 扫完·ALL（996 拍扫完+f1040 键1 切波形+落位） */
        else if (!strcmp(scene, "etmlist")) frames = 95;    /* ETM 结果页（MW 44 拍完成+转场+落位） */
        else if (!strcmp(scene, "etmclear")) frames = 110;  /* ETM 清空（f40 注入+空态落位） */
        else if (!strcmp(scene, "etmcancel")) frames = 95;  /* ETM 取消（f12 注入+转结果页落位） */
        else if (!strcmp(scene, "etmentrybusy")) frames = 70; /* G.0 接管回归（瀑布发起+退出+进 ETM+接管落位） */
        else if (!strcmp(scene, "etmfail")) frames = 60;    /* 双门拒绝 toast 可见 */
        else if (!strcmp(scene, "clk_flip")) frames = 175; /* §15.6 逐帧：f46 双秒位翻转 + f110 跨分三位翻转 + 落位余量 */
        else if (!strcmp(scene, "clksupp")) frames = 60; /* §17 探针时序：f24 长按退出 + 250ms 动画(≈16 帧) → DELETE ≈f40 落定；仅断言探针，不做时钟页像素回归 */
        else if (!strcmp(scene, "promomenu")) frames = 300; /* 宣传：菜单转一圈 */
        else if (!strcmp(scene, "promotune")) frames = 320; /* 宣传：手动升频扫刻度 */
        else frames = 60;
    }

    lv_init();
    lv_tick_set_cb(my_tick);
    lv_display_t *disp = lv_display_create(UI_RES_W, UI_RES_H);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(disp, flush_cb);
    static uint8_t buf1[320 * 40 * 2];
    lv_display_set_buffers(disp, buf1, NULL, sizeof(buf1), LV_DISPLAY_RENDER_MODE_PARTIAL);

    /* 直接进收音机页（跳过启动动画/主菜单） */
    radio_init();
    RadioStatus chk;
    radio_get_status(&chk);
    fprintf(stderr, "[sim] after radio_init: ready=%d band=%u mod=%u freq=%lu step=%u\n",
            (int)chk.ready, chk.band, chk.mod, (unsigned long)chk.freqKhz, chk.stepKhz);
    fflush(stderr);
    /* skinN 前缀（P2 换肤审核出图）：必须在装配建页前切肤——首页顶栏等对象创建期取色，
     * inject（app_ui_init 之后）才剥离就晚了（月银总览图顶栏旧肤的根因）；
     * 2026-10-26 扩到 0..9（id4..9=LCD 单色草稿肤） */
    if (!strncmp(scene, "skin", 4) && scene[4] >= '0' && scene[4] <= '9' && scene[5])
    {
        disp_set_skin((uint8_t)(scene[4] - '0'));
        uiSkinSet((uint8_t)(scene[4] - '0'));
        scene += 5;
    }
    /* firstframe 场景：进页面前已在 MW 波段（验证首帧不闪 "VHF"，互审 P1-2 回归锚点） */
    if (!strcmp(scene, "firstframe"))
        radio_cmd_band(BAND_MW);
    /* 开机直达场景（docs/开机默认方案.md §6）：值注入必须在装配段读 disp_bootpage 之前 */
    if (!strcmp(scene, "bootwea"))
        uiSimSetBootPage(1);
    else if (!strcmp(scene, "bootrad"))
        uiSimSetBootPage(2);
    else if (!strcmp(scene, "bootnet"))
        uiSimSetBootPage(3);
    else if (!strcmp(scene, "bootnet_off"))
    {
        /* 开机默认失效态（六项优化方案 §B）：网收开关关，bootpage=3 读取侧钳 0 → 落主菜单 */
        uiSimSetBootPage(3);
        uiSimSetNetRadio(0);
    }

    /* 物理按键+收藏 sim 装配（物理按键与收藏方案 §2.1/§7.4：不镜像采样链/不落盘，
     * 绑定表 RAM 镜像+收藏 RAM 持久化；按键动作经场景/键盘直调 app_ui_handle_key） */
    hwKeysBegin();
    favStoreInit(favSimLoad, favSimSave);

    /* 页面装配：boot 系/mm 系/ic 系（彩色图标审核）/firstboot 场景族走真机启动链
     * （bootPage 第一屏 → 闹钟/按压跳过→ home），其余老场景保持 radioPage 直启
     * （60 个回归场景零破坏）。
     * 日常态 home=菜单（模拟已配网真机）；firstboot 走真机 needProv 判定
     * （sim 凭据仓默认空 → 首页=配网页，docs/WiFi配网方案.md §8.4） */
    if (!strcmp(scene, "autoicon") || !strcmp(scene, "autoicon2"))
    {
        autoIconScene(!strcmp(scene, "autoicon2") ? 3 : 0); /* 图标选型对比图（不走 app_ui） */
    }
    if (!strncmp(scene, "boot", 4) || !strncmp(scene, "mm", 2) ||
        !strncmp(scene, "wifimenu", 8) ||
        !strncmp(scene, "ic", 2) || !strcmp(scene, "firstboot") ||
        !strncmp(scene, "seticon", 7) || !strcmp(scene, "promomenu") ||
        !strncmp(scene, "strip", 5)) /* 主菜单顶带（标题栏方案）：走启动链落菜单 */
    {
        /* mmfont：主菜单「字体符号」图标模式（设置页「图标风格」另一档；skinNmmfont 可组合） */
        if (!strcmp(scene, "mmfont"))
            uiMenuIconsSet(0);
        /* wifimenu 系（v2.23.198：原 mmwifi 系改名——mmwifi* 撞 mmN 场景解析
         * （scene[2] 非数字→帧 60 乱旋转落错页，拼图出「空框」假象的根因））：
         * 主菜单 WiFi 四态——0=关(斜杠)/1=开未连(满格+红!角标)/2=已连3弧/
         * t1=1弧/t2=2弧 */
        if (!strcmp(scene, "wifimenu0")) uiSimSetWifiGlobal(0, 0);
        else if (!strcmp(scene, "wifimenu1")) uiSimSetWifiGlobal(1, 0);
        else if (!strcmp(scene, "wifimenu2")) uiSimSetWifiGlobal(2, 3);
        else if (!strcmp(scene, "wifimenut1")) uiSimSetWifiGlobal(2, 1);
        else if (!strcmp(scene, "wifimenut2")) uiSimSetWifiGlobal(2, 2);
        /* ic 系：菜单彩色图标套件注入（须在 menuPage 创建前）。
         * 场景名 ic<set>[focus]：set=3d/tw/om，末尾数字=聚焦位（缺省 0=收藏/心形） */
        if (!strncmp(scene, "ic", 2))
        {
            const lv_image_dsc_t *const *set = NULL;
            if (!strncmp(scene + 2, "3d", 2)) set = mmi_set_f3d;
            else if (!strncmp(scene + 2, "tw", 2)) set = mmi_set_tw;
            else if (!strncmp(scene + 2, "om", 2)) set = mmi_set_om;
            if (set) menu_set_icons(set);
        }
        const AppPage *home = &menuPage;
        if (!strcmp(scene, "firstboot") && wifiStoreCount() == 0 && !wifiStoreSkipGet())
            home = &wifiProvPage; /* 真机判定同 src/main.cpp:782 */
        wifiProvUI_setExitPage(&menuPage);   /* 配网页退出→菜单（真机装配同款） */
        wifiProvUI_setOkPage(&weatherPage);  /* 配网成功→日历天气页（v3.1） */
        /* 开机默认页装配镜像（docs/开机默认方案.md §6）：门控与 src/main.cpp setup
         * 装配段同款——home=菜单（=needProv=false，sim 无闹钟路径）才设出口；
         * 映射表须与 src/main.cpp 同步（sim 不编 main.cpp，互审 P2-2） */
        if (home == &menuPage)
        {
            const AppPage *bootDest = NULL;
            switch (disp_bootpage())
            {
            case 1: bootDest = &weatherPage; break;
            case 2: bootDest = &radioPage; break;
            case 3: bootDest = &netRadioPage; break;
            default: break; /* 0=主菜单 / 脏值：不设出口 */
            }
            if (bootDest)
                bootanim_set_exit_page(bootDest);
        }
        app_ui_set_home(home);
        app_ui_init(&bootPage);
    }
    else
    {
        app_ui_set_home(&radioPage);
        app_ui_init(&radioPage);
    }
    fprintf(stderr, "[sim] radio page created\n");
    fflush(stderr);

    /* 调试信息开关（2026-11-03）：真机按 NVS disp/dbgmem 决定；sim 默认关，
     * 场景需显式 uiSimSetDbgMem(1)+uiMemOverlaySetEnabled(true)（仅改镜像不建窗）。 */
    uiMemOverlaySetEnabled(disp_dbgmem() != 0);
    cast_svc_init(); /* 音频推送服务（SIM 分支=只建常驻 tick：抢页消费/开关旗走 sim 路径） */
    uiSimSetTick(sim_tick); /* 关键：inject 前统一时钟源（否则 uiMillis 走墙钟回退，s_adjAt/s_toastAt 取到真实毫秒，首帧后回绕瞬间“超时”隐藏弹窗——v2.3 出图扑空根因） */
    inject(scene);

    for (int f = 0; f < frames; f++)
    {
        sim_tick += 16;
        uiSimSetTick(sim_tick); /* stub 时钟与 lv_timer 同源 */
        uiSimTickRadio();       /* v2.6：seek 异步拍进 */
        if (f % 50 == 0)
        {
            RadioStatus d;
            radio_get_status(&d);
            fprintf(stderr, "[sim] f=%d seeking=%d done=%d/%d etm=%d freq=%lu\n", f,
                    (int)d.seeking, d.seekDone, d.seekTotal,
                    (int)radio_etm_state(), (unsigned long)d.freqKhz);
        }
        /* v2.12 延迟注入：首帧落位后（帧 30）再调频/旋转，验证效果 2 指针跟随与窗口滚动 */
        /* net* 场景：切页动画（250ms≈16 帧）落位后注入事件 */
        if (!strcmp(scene, "cast_diag") && f == 30)
            app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
        if (!strcmp(scene, "cast_toggle") && f == 30)
            app_ui_handle_event(DIAL_CLICK, 0); /* §13.2：双开→单击=全关→提示页（f60 再单击=未配置 toast） */
        if (!strcmp(scene, "cast_toggle") && f == 60)
            app_ui_handle_event(DIAL_CLICK, 0); /* 未配置态单击：不开启任何协议 */
        if (!strcmp(scene, "cast_ap_pause") && f == 30)
            simAirPlaySetTiming(false); /* 暂停注入在稳态后（盘停对照 cast_ap 转动） */
        if (!strcmp(scene, "cast_reenter") && f == 30)
            app_ui_handle_event(DIAL_LONG_PRESS, 0); /* P0-1 回归：返回接入前页 */
        if (!strcmp(scene, "cast_reenter") && f == 60)
            app_ui_go(&castPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); /* 重入：右列须完整 */
        if (!strcmp(scene, "cast_reject") && f == 30)
            cast_sim_push_reject(); /* 需求②：拒推沿（页面 500ms tick 消费→toast 2s） */
        if ((!strcmp(scene, "wdavfiles") || !strcmp(scene, "wdavfilesbig")) && f == 30)
            app_ui_handle_event(DIAL_CLICK, 0); /* 定阅播放：进一级目录 → 二级文件列表 */
        if (!strcmp(scene, "wdavspin") && f == 30)
            webdavui_sim_busy(1); /* 转圈动画视觉验收（LV_SYMBOL_REFRESH 居中 18°/拍） */
        if (!strcmp(scene, "wdavpause") && f == 30)
            app_ui_handle_event(DIAL_CLICK, 0); /* §10：进一级目录 */
        if (!strncmp(scene, "wdavplay_m", 10) && f == 30)
            app_ui_handle_event(DIAL_CLICK, 0); /* §13：进一级目录 */
        if (!strncmp(scene, "wdavplay_m", 10) && f == 40)
            app_ui_handle_event(DIAL_CLICK, 0); /* §13：播首文件（覆盖层+皮肤已建） */
        if (!strncmp(scene, "wdavplay_m", 10) && f == 60)
            webdavui_set_play_skin((uint8_t)(scene[10] - '1')); /* §13：换肤重建（播放中即时） */
        if (!strcmp(scene, "wdavpause") && f == 40)
            app_ui_handle_event(DIAL_CLICK, 0); /* §10：点文件播放（stub 置 PLAYING，覆盖层起） */
        if (!strcmp(scene, "wdavpause") && f == 60)
            app_ui_handle_event(DIAL_CLICK, 0); /* §10：短按暂停（用户拍板语义）→「已暂停」 */
        if (!strcmp(scene, "wdavvol") && f == 30)
            app_ui_handle_event(DIAL_HOLD_UP, 1); /* §10：按住旋转 → 音量弹层（15→16 步进） */
        if (!strcmp(scene, "wdavhome") && f == 30)
            app_ui_handle_event(DIAL_LONG_PRESS, 0); /* §10：长按回主页（核心修复实证） */
        if ((!strcmp(scene, "wdavdbl")) && f == 30)
            app_ui_handle_event(DIAL_CLICK, 0); /* §10：先下钻进文件态 */
        if (!strcmp(scene, "wdavdbl") && f == 45)
            app_ui_handle_event(DIAL_DOUBLE_CLICK, 0); /* §10：双击回上级→分类态 */
        if (!strcmp(scene, "wdavrot") && f == 30)
            app_ui_handle_event(DIAL_CLICK, 0); /* §10：下钻进文件态 */
        if (!strcmp(scene, "wdavrot") && f == 40)
            app_ui_handle_event(DIAL_CLICK, 0); /* §10：点文件播放 */
        if (!strcmp(scene, "wdavrot") && f == 60)
            app_ui_handle_event(DIAL_UP, 1); /* §10：旋转预览下一集（停稳锚计时起） */
        if (!strcmp(scene, "wdavrot") && f == 70)
            app_ui_handle_event(DIAL_UP, 1); /* §10：连转两格仍只切一次 */
        if (!strcmp(scene, "cast_idleclick") && f == 30)
            app_ui_handle_event(DIAL_CLICK, 0); /* 需求①：未连接态短按→toast */
        const char *npickScene = scene;
        if (!strncmp(npickScene, "skin", 4) && npickScene[4] >= '0' && npickScene[4] <= '9' &&
            npickScene[5])
            npickScene += 5; /* 同 inject() 前缀消化（skinNnpick* 多肤出图） */
        if (!strncmp(npickScene, "npick", 5) && f == 20)
        {
            /* 网收双击源类弹层（docs/网收双击源类弹层方案.md §7）：
             * f20 先进播放页（netplayheart 同链：注在播台→长按菜单→MI_UI=3→短按翻页），
             * f40 起走真实分发链（双击呼出/旋转预览/短按确认——正式实现回归） */
            netSimSetStation("测试电台", 1, 1); /* 注 cat1 在播（验证呼出焦点=正在播类：应反白「大猫电台」而非第 1 类） */
            netSimSetState(2, 2, "正在播出：测试电台");
            app_ui_handle_event(DIAL_LONG_PRESS, 0);
            for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_UI=3 */
            app_ui_handle_event(DIAL_CLICK, 0);
            if (!strcmp(npickScene, "npickF"))
                uiSimSetSrcPickerBlocked(1); /* 门拦回归：双耗尽注入→呼出被拦 toast */
        }
        if (!strncmp(npickScene, "npick", 5) && f == 40)
        {
            /* 真链注入：双击呼出（键4·双击出厂绑定=KA_D_DOUBLE 透传→页面 DIAL_DOUBLE_CLICK） */
            if (!strcmp(npickScene, "npickA") || !strcmp(npickScene, "npickA2") ||
                !strcmp(npickScene, "npickB") || !strcmp(npickScene, "npickB2") ||
                !strcmp(npickScene, "npickC") || !strcmp(npickScene, "npickC2"))
                fprintf(stderr, "[scene] %s retired (V1/V2/V3 not selected 2026-11-05)\n", npickScene);
            else if (!strcmp(npickScene, "npickF"))
                app_ui_handle_event(DIAL_DOUBLE_CLICK, 0); /* 门拦注入态双击→呼出被拦→「资源不足」toast */
            else
                app_ui_handle_event(DIAL_DOUBLE_CLICK, 0); /* 呼出 */
        }
        if (!strncmp(npickScene, "npick", 5) && f == 60)
        {
            /* 旋转语义（呼出即右列：zone=1 旋转=分类滚动） */
            if (!strcmp(npickScene, "npickD2") || !strcmp(npickScene, "npickD3"))
            {
                app_ui_handle_event(DIAL_UP, 1);
                app_ui_handle_event(DIAL_UP, 1); /* 分类 focus 0→2 */
            }
            else if (!strcmp(npickScene, "npickG"))
            {
                /* 用户路径复现（新交互）：长按回左列→zuu 切 QTFM 预览→zc 确认（13 类）
                 * →滚 7（窗口跟随）→zu×6 滚到尾（focus=12）→zu×1 回绕第 1（窗口贴顶） */
                app_ui_handle_event(DIAL_LONG_PRESS, 0); /* 分类长按→回播放源列（层级回退） */
                app_ui_handle_event(DIAL_UP, 1);
                app_ui_handle_event(DIAL_UP, 1);    /* 本地→QTFM（显示序本地→QTFM→订阅） */
                app_ui_handle_event(DIAL_CLICK, 0); /* 确认源→进右列（13 类） */
                for (int i = 0; i < 7; i++) app_ui_handle_event(DIAL_UP, 1); /* focus 0→7：窗口须滚 */
                for (int i = 0; i < 6; i++) app_ui_handle_event(DIAL_UP, 1); /* focus 7→12（尾项） */
                app_ui_handle_event(DIAL_UP, 1);    /* 尾项下旋→回绕第 1（资讯台，窗口贴顶） */
            }
            else if (!strcmp(npickScene, "npickE"))
            {
                /* 长按回左列→再旋切到订阅（右列空态） */
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                app_ui_handle_event(DIAL_UP, 1); /* 本地→QTFM→订阅（两格；链内第三格冗余删） */
                app_ui_handle_event(DIAL_UP, 1);
            }
        }
        if (!strncmp(npickScene, "npick", 5) && f == 80 &&
            !strcmp(npickScene, "npickD3"))
            app_ui_handle_event(DIAL_CLICK, 0); /* 确认源→焦点进右列（focus=lastVi 反查，无记录=0） */
        if (!strncmp(npickScene, "npick", 5) && f == 100 &&
            !strcmp(npickScene, "npickD3"))
        {
            app_ui_handle_event(DIAL_UP, 1);
            app_ui_handle_event(DIAL_UP, 1); /* 右列 focus 0→2（交通台，窗口 1..5 焦点钉 r=1） */
        }
        /* ===== 宣传镜头（2026-11-19，3 集分镜用）===== */
        if (!strcmp(scene, "promopodpick"))
        {
            /* 真实弹层链：双击呼出→长按回源列→订阅→播客→确认→主题浏览→确认投播→列表浏览 */
            if (f == 40) app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
            if (f == 60) app_ui_handle_event(DIAL_LONG_PRESS, 0);
            if (f == 70) app_ui_handle_event(DIAL_UP, 1);
            if (f == 85) app_ui_handle_event(DIAL_CLICK, 0);
            if (f == 100) app_ui_handle_event(DIAL_UP, 1);
            if (f == 115) app_ui_handle_event(DIAL_UP, 1);
            if (f == 130) app_ui_handle_event(DIAL_DOWN, -1);
            if (f == 145) app_ui_handle_event(DIAL_CLICK, 0);
            if (f == 170) app_ui_handle_event(DIAL_UP, 1);
            if (f == 185) app_ui_handle_event(DIAL_DOWN, -1);
        }
        if (!strcmp(scene, "promofav"))
        {
            /* 收藏页：焦点下移三格到 RSS 播客条目 → 短按一键直达（跨源回放） */
            if (f == 40) app_ui_handle_event(DIAL_UP, 1);
            if (f == 55) app_ui_handle_event(DIAL_UP, 1);
            if (f == 70) app_ui_handle_event(DIAL_UP, 1);
            if (f == 90) app_ui_handle_event(DIAL_CLICK, 0);
        }
        if (!strcmp(scene, "promoskinsel"))
        {
            /* 设置→外观主题→颜色主题；逐格下旋看全 9 肤（列表窗口滚动） */
            if (f == 20)
                for (int i = 0; i < 6; i++) app_ui_handle_event(DIAL_UP, 1);
            if (f == 30) app_ui_handle_event(DIAL_CLICK, 0);
            if (f == 67) app_ui_handle_event(DIAL_CLICK, 0);
            if (f == 85)  app_ui_handle_event(DIAL_UP, 2);
            if (f == 100) app_ui_handle_event(DIAL_UP, 2);
            if (f == 115) app_ui_handle_event(DIAL_UP, 1);
            if (f == 130) app_ui_handle_event(DIAL_UP, 1);
            if (f == 145) app_ui_handle_event(DIAL_UP, 1);
            if (f == 160) app_ui_handle_event(DIAL_UP, 1);
        }
        if (!strcmp(scene, "promoskinpick"))
        {
            /* 设置→外观主题→颜色主题二级页→iPod银→应用→回收音机页调频 */
            if (f == 20)
                for (int i = 0; i < 6; i++) app_ui_handle_event(DIAL_UP, 1);
            if (f == 30) app_ui_handle_event(DIAL_CLICK, 0);
            if (f == 67) app_ui_handle_event(DIAL_CLICK, 0);
            if (f == 77)
                for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1);
            if (f == 92) app_ui_handle_event(DIAL_CLICK, 0);
            if (f == 120) app_ui_go(&radioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
            if (f == 135) app_ui_handle_event(DIAL_CLICK, 0);
            if (f == 145 || f == 153 || f == 161) app_ui_handle_event(DIAL_UP, 1);
        }
        if (!strncmp(scene, "net", 3) && f == 20)
        {
            if (!strcmp(scene, "netmenufav") || !strcmp(scene, "netmenufav2"))
            {
                /* 菜单收藏 toggle（收藏功能补全 §2.2）：注在播台→菜单旋 7 格=MI_FAV；
                 * netmenufav=未收藏态出图；netmenufav2 于 f40 短按切换（真实确认链）→
                 * 「已收藏电台」toast+值列即时反馈（menuRepaint 每拍全刷）。
                 * 须置于 netmenu 前缀分支之前（"netmenufav" 会被 strncmp("netmenu") 截胡） */
                netSimSetStation("测试电台", 0, 2);
                netSimSetState(2, 2, NULL);
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                for (int i = 0; i < 6; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_FAV=6（2026-11-05：MI_BAND 退役 7→6） */
            }
            else if (!strncmp(scene, "netmenu", 7))
            {
                /* netmenu[旋转格数]：先旋 n 格再出图（L1 9 项（收藏功能补全 §2.2 插「收藏」位 7）
                 * 5 行窗口滚动验证：0=分类首屏/4=界面/6=落底（焦点后台）/7=收藏/8=主页） */
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                int rot = scene[7] ? atoi(scene + 7) : 0;
                for (int i = 0; i < rot; i++) app_ui_handle_event(DIAL_UP, 1);
            }
            else if (!strcmp(scene, "netplayheart"))
            {
                /* 播放页心形（收藏功能补全 §3.1）：进播放页+注在播台；f40 收藏→200ms tick 显心形 */
                netSimSetStation("测试电台", 0, 2);
                netSimSetState(2, 2, "正在播出：测试电台");
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_UI=3（2026-11-05：MI_BAND 退役 4→3） */
                app_ui_handle_event(DIAL_CLICK, 0);
            }
            else if (!strcmp(scene, "netsrc"))
            {
                /* 播放源二级（方案 §6）：菜单→旋 1 格到「播放源」（菜单排序方案 §U7：4→1）→短按开二级（3 项+当前源星标） */
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                for (int i = 0; i < 1; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_SRC=1（菜单排序方案 v1.1 §U7：4→1） */
                app_ui_handle_event(DIAL_CLICK, 0);
            }
            else if (!strcmp(scene, "netqtfm"))
            {
                /* 切 QTFM 源（真实交互链）：菜单→播放源→二级旋到 QTFM 行（行3）→确认
                 * → v2 落分类列表（32 省分类，4 行滚窗） */
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                for (int i = 0; i < 1; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_SRC=1（菜单排序方案 v1.1 §U7：4→1） */
                app_ui_handle_event(DIAL_CLICK, 0);
                for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1);
                app_ui_handle_event(DIAL_CLICK, 0);
            }
            else if (!strcmp(scene, "netqtfmst"))
            {
                /* QTFM 类型分类→台列表：切源后（分类列表态）旋 1 格到音乐台→确认 */
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                for (int i = 0; i < 1; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_SRC=1（菜单排序方案 v1.1 §U7：4→1） */
                app_ui_handle_event(DIAL_CLICK, 0);
                for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1);
                app_ui_handle_event(DIAL_CLICK, 0);
                app_ui_handle_event(DIAL_UP, 1); /* 分类列表：资讯台→音乐台 */
                app_ui_handle_event(DIAL_CLICK, 0); /* 确认类型分类 → 台列表 */
            }
            else if (!strcmp(scene, "netcat"))
            {
                /* 分类二级直选（改绑方案 §9）：长按菜单→短按「分类」→ 开分类二级面板
                 * （初始焦点=当前分类行，拍板 B） */
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                app_ui_handle_event(DIAL_CLICK, 0);
            }
            else if (!strcmp(scene, "netcat2"))
            {
                /* 开二级→旋 1 格→短按确认下一分类：播第 1 台+落列表（§9.1 3b 全链） */
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                app_ui_handle_event(DIAL_CLICK, 0);
                app_ui_handle_event(DIAL_UP, 1);
                app_ui_handle_event(DIAL_CLICK, 0);
            }
            else if (!strcmp(scene, "netcat_q"))
            {
                /* QTFM 源映射回归门（互审 P0-2）：切 QTFM→开二级→旋 2→短按确认第 3 类型=120+2 */
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                for (int i = 0; i < 1; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_SRC=1（菜单排序方案 v1.1 §U7：4→1） */
                app_ui_handle_event(DIAL_CLICK, 0);      /* 播放源二级 */
                for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1);
                app_ui_handle_event(DIAL_CLICK, 0);      /* 切 QTFM（落分类列表态） */
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                app_ui_handle_event(DIAL_CLICK, 0);      /* 开分类二级 */
                for (int i = 0; i < 2; i++) app_ui_handle_event(DIAL_UP, 1);
                app_ui_handle_event(DIAL_CLICK, 0);      /* 确认第 3 类型 */
            }
            else if (!strcmp(scene, "netcat_star"))
            {
                /* 星标（互审 P1-4 假体修复后可验）：先播第 2 分类→开二级→第 2 分类行尾 " *" */
                netradio_cmd_play(1, 0);
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                app_ui_handle_event(DIAL_CLICK, 0);
            }
            else if (!strcmp(scene, "netcat_roll"))
            {
                /* 幅度取模+滚窗（拍板 C）：切 QTFM→开二级→单事件旋 12 格=焦点 12（14 行窗口跟滚） */
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                for (int i = 0; i < 1; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_SRC=1（菜单排序方案 v1.1 §U7：4→1） */
                app_ui_handle_event(DIAL_CLICK, 0);
                for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1);
                app_ui_handle_event(DIAL_CLICK, 0);
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                app_ui_handle_event(DIAL_CLICK, 0);
                app_ui_handle_event(DIAL_UP, 12); /* 单事件 12 格：按幅度取模直达焦点 13 */
            }
            else if (!strcmp(scene, "netplay_cat"))
            {
                /* 播放页内切分类（§10）：开播放页→菜单→分类→旋 1→确认下一分类→**留播放页直接切台** */
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_UI=3（2026-11-05：MI_BAND 退役 4→3） */
                app_ui_handle_event(DIAL_CLICK, 0);      /* 界面→播放页覆盖层 */
                app_ui_handle_event(DIAL_LONG_PRESS, 0); /* 覆盖层内呼出菜单 */
                app_ui_handle_event(DIAL_CLICK, 0);      /* 分类→开二级 */
                app_ui_handle_event(DIAL_UP, 1);         /* 旋 1：当前类行→下一类行 */
                app_ui_handle_event(DIAL_CLICK, 0);      /* 确认下一分类→留播放页（§10 分流） */
                /* 状态探针（§10互审 P1-3）：stderr 断言用——应 cat=1/stn=0/name=分类1首台/overlay 在场 */
                fprintf(stderr, "[PROBE] cat=%d stn=%d name=%s overlay=%d\n",
                        netradio_cur_cat(), netradio_cur_station(),
                        netradio_station_name(netradio_cur_cat(), netradio_cur_station()),
                        netPlayUI_isOpen() ? 1 : 0);
            }
            else if (!strcmp(scene, "netlist"))
            {
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                app_ui_handle_event(DIAL_CLICK, 0);  /* 菜单「分类」→ 分类二级（焦点=当前类行） */
                app_ui_handle_event(DIAL_CLICK, 0);  /* 确认当前分类 → 电台列表+播第 1 台 */
            }
            else if (!strcmp(scene, "netstart"))
            {
                /* 六修 §2.B：过程态（启动中...）——底栏状态块应为主题青（同「播放中」，
                 * 非橙红）；SetState 先（会清 err）再 SetErr 注入过程态 */
                netSimSetState(2, 1, NULL);
                netSimSetErr("启动中");
            }
            else if (!strcmp(scene, "netvol"))
            {
                /* v3 重写：长按菜单→旋 2 格→短按音量行→旋转（菜单排序方案 v1.1 §U7：音量 1→2） */
                app_ui_handle_event(DIAL_LONG_PRESS, 0); /* 菜单（焦点=分类 0） */
                app_ui_handle_event(DIAL_UP, 2);         /* →音量（§U7：1→2） */
                app_ui_handle_event(DIAL_CLICK, 0);      /* 音量调整弹窗 */
                app_ui_handle_event(DIAL_UP, 6);         /* +6（乐观累加显示） */
            }
            else if (!strcmp(scene, "netvol_down"))
            {
                /* 音量失灵 P0-1 双向验证（互审 P2-3）：先 +6 再 −9（下方向回归防御——
                 * 原实现负 steps 被翻正，值会继续升到 31 而非降） */
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                app_ui_handle_event(DIAL_UP, 2); /* →音量（§U7） */
                app_ui_handle_event(DIAL_CLICK, 0);
                app_ui_handle_event(DIAL_UP, 6);
                app_ui_handle_event(DIAL_DOWN, -9); /* DialEncoder 契约：DOWN 恒负 steps（sim 直调须模拟真机口径） */
            }
            /* netlight 场景退役（自由值方案 §4.2：网收亮度二级已删；亮度/熄屏走设置页） */
            else if (!strcmp(scene, "netpause")) app_ui_handle_event(DIAL_CLICK, 0); /* 单击→已暂停 */
            else if (!strcmp(scene, "netband"))
            {
                /* 菜单→波段→确认：切收音机页并自动呼出波段轮盘（菜单排序方案 v1.1 §U7：波段=第 3 项，旋 2 格不变） */
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                app_ui_handle_event(DIAL_UP, 1);
                app_ui_handle_event(DIAL_UP, 1);
                app_ui_handle_event(DIAL_CLICK, 0);
            }
            else if (!strcmp(scene, "netroll"))
                for (int i = 0; i < 7; i++) app_ui_handle_event(DIAL_UP, 1);   /* 选中 8/96 */
            else if (!strcmp(scene, "netroll2"))
                for (int i = 0; i < 20; i++) app_ui_handle_event(DIAL_UP, 1);  /* 选中 21/96 */
            else if (!strcmp(scene, "netdbl_wheel") || !strcmp(scene, "netwheel_auto"))
            {
                /* 列表页双击=波段轮盘（改绑方案 §2.4）；netwheel_auto 同链长帧静置验 3s 自动关（§16 跟随制焦点 NET==已生效项停稳 no-op） */
                app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
            }
            else if (!strcmp(scene, "netwheel_stress"))
            {
                /* §17.10 P2-9 压力场景：双击呼起→连转→停稳跳页→回网收→再呼起 ×2 循环
                 * （生命周期回归：漏 free/悬空；内存门 sim 桩放行测不到——门在 ARDUINO 分支） */
                app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
            }
            else if (!strcmp(scene, "netwheelband"))
            {
                /* §16.2 路径 3（wheelarc12）：网收列表页呼轮盘（焦点 NET）→转 1 格（→VHF）停稳
                 * 走 hook 链：关轮盘→停流挂起→400ms 节流窗后跳收音机页落波段 */
                app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
                app_ui_handle_event(DIAL_UP, 1);
            }
            else if (!strcmp(scene, "netdbl_wheel2"))
            {
                /* 轮盘内双击=取消（§2.4 补齐对齐 RadioUI）：开→关正反两态 */
                app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
                app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
            }
            else if (!strcmp(scene, "netui_toggle")) /* 2026-11-05 步数 4→3（MI_BAND 退役位序 -1） */
            {
                /* 菜单「界面」翻转偏好并即时应用（§2.2）：长按→旋 3 格（分类 0→界面 3）→短按 */
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_UI=3（2026-11-05：MI_BAND 退役 4→3） */
                app_ui_handle_event(DIAL_CLICK, 0);
            }
            else if (!strcmp(scene, "netplay_wheel") || !strcmp(scene, "netplay_wheel2"))
            {
                /* 播放页双击=轮盘（用户拍板 2026-10-10 三台统一）：菜单开播放页后双击呼轮盘（层在覆盖层上）；
                 * netplay_wheel2 由 f==60 二段注入双击取消→回播放页（非列表，回跳判定验证） */
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                for (int i = 0; i < 4; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_UI=4（菜单排序方案 v1.1 §U7：6→4） */
                app_ui_handle_event(DIAL_CLICK, 0);
                app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
            }
            else if (!strncmp(scene, "netplay", 7))
            {
                /* 播放页覆盖层（方案 docs/网络收音机播放页方案.md）：长按菜单→旋 4 格→短按「界面」
                 * （改绑方案 §2.1：播放页菜单入口除名；菜单排序方案 v1.1 §U7 界面=第 4 项翻转偏好即时应用） */
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                for (int i = 0; i < 4; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_UI=4（菜单排序方案 v1.1 §U7：6→4） */
                app_ui_handle_event(DIAL_CLICK, 0);
                if (!strcmp(scene, "netplay_buf"))
                    netSimSetState(2, 1, NULL); /* 缓冲中（NP_CONNECTING=1） */
                else if (!strcmp(scene, "netplay_pause"))
                    app_ui_handle_event(DIAL_CLICK, 0); /* 单击 → 暂停 */
                else if (!strcmp(scene, "netplay_off"))
                    netSimSetState(3, 0, NULL); /* 断网失败 + NP_IDLE=0 */
                else if (!strcmp(scene, "netplay_chg"))
                    uiSimSetCharging(true); /* 充电态（电量图标绿色填充） */
                else if (!strcmp(scene, "netplay_cn"))
                    netSimSetState(2, 1, "正在播出：新闻和报纸摘要"); /* 中文节目名（textSanitize 真机路径的渲染验证） */
                else if (!strcmp(scene, "netplay_ok"))
                    netSimSetState(2, 2, "正在播出：新闻和报纸摘要"); /* 播放中（NP_PLAYING=2）+频谱（操作手册用图） */
                else if (!strcmp(scene, "netplay_gbk"))
                    netSimSetState(2, 1, "GB宽集独有字测试：慷慨魏渊婉约鸳"); /* 14px 宽集独有字（不在 CHARS 窄集），验证 D.1 */
                else if (!strcmp(scene, "netplay_logo"))
                {
                    /* 台标图就绪态（台标图方案 §10）：播放中态(2)+频谱 + 假瓦片注入（真 PlayUI 接图链） */
                    netSimSetState(2, 2, "正在播出：北京新闻广播");
                    uiSimSetNetLogo(1);
                }
                else if (!strcmp(scene, "netplay_ridge"))
                {
                    /* 山脊线频谱态（频谱风格方案 §5）：播放中+台标+风格=山脊（菜单切换后的记忆态出图） */
                    netSimSetState(2, 2, "正在播出：北京新闻广播");
                    uiSimSetNetLogo(1);
                    netradio_cmd_spec_style(1);
                }
                else if (!strcmp(scene, "netplay_logo_wait"))
                {
                    /* 台标图未就绪态：首字块回落路径（播放中态(2)） */
                    netSimSetState(2, 2, "正在播出：北京新闻广播");
                    uiSimSetNetLogo(0);
                }
            }
        }
        if (!strcmp(scene, "netplay_wheel2") && f == 60)
            app_ui_handle_event(DIAL_DOUBLE_CLICK, 0); /* 二段：轮盘内双击=取消→回播放页（非列表，NU_WHEEL 关闭回跳判定） */
        /* 收藏功能补全（§6）：f40 二段注入（菜单/播放页 f20 落位后） */
        if (!strcmp(scene, "netmenufav2") && f == 40)
            app_ui_handle_event(DIAL_CLICK, 0); /* MI_FAV toggle→收藏（toast+值列即时反馈） */
        else if (!strcmp(scene, "netplayheart") && f == 40)
        {
            /* 经 favUiAddNet 真实收集链收藏在播台（id 从 netradio_cur_ids 现取=与 UI 同口径） */
            NetRadioStatus st;
            netradio_get_status(&st);
            uint16_t c = 0;
            uint32_t s = 0;
            if (st.stationIdx >= 0 && netradio_cur_ids(&c, &s))
                favUiAddNet(st.src, c, s, st.stationName);
        }
        /* 播放页上呼出菜单（z 序核对：菜单须在覆盖层之上，底栏被遮属预期） */
        if (!strcmp(scene, "setotamax") && f == 60)
            app_ui_handle_event(DIAL_UP, 1); /* R.6 验证：旋转切弹窗焦点（视觉反馈） */
        /* settings_b：一级底部（2026-10-13 一级值列版本号验证）——f20 进页后旋 9 格
         * 聚焦「关于本机」行（ROW_A_ABOUT=9），窗口落底露出值列 FW_VERSION_STRING */
        if (!strcmp(scene, "settings_b") && f == 20)
            for (int i = 0; i < 9; i++)
                app_ui_handle_event(DIAL_UP, 1);
        if (!strcmp(scene, "setotaprog") && f == 20)
            app_ui_go(&otaProgressPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (!strcmp(scene, "setotafail") && f == 20)
            app_ui_go(&otaProgressPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if ((scene[0] == 's' && scene[1] == 'e' && scene[2] == 't') &&
                 (scene[3] == 'o') && f == 20 &&
                 !strcmp(scene, "setotaupd")) app_ui_go(&otaSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (!strcmp(scene, "setota") && f == 20)
            app_ui_go(&otaSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (!strcmp(scene, "setotamax") && f == 20)
            app_ui_go(&otaSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (!strcmp(scene, "setotanonotes") && f == 20)
            app_ui_go(&otaSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if ((!strcmp(scene, "setotachan") || !strcmp(scene, "setotachansw") ||
                  !strcmp(scene, "setotachanpop") || !strcmp(scene, "setotachanempty") ||
                  !strcmp(scene, "setotacheck")) &&
                 f == 20)
            app_ui_go(&otaSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (!strcmp(scene, "setotascroll") && f == 20)
            app_ui_go(&otaSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); /* 弹窗冷启动自动弹（6 条满配） */
        /* 附录 R v3 滚动编舞：f20 进页弹窗自动弹 → f40 顺转一格滚到底（6 条可滚
         * ~16px，-17 钳位）→ 末帧=第 6 条露出+滚动条常显+焦点仍「稍后」——
         * 出图管线取 120 帧末帧，末帧停非零滚动位才能自证滚动（互审 P1-3） */
        if (!strcmp(scene, "setotascroll") && f == 40)
            app_ui_handle_event(DIAL_UP, 1);
        /* 附录 H 通道场景编舞（2026-10-27 需求4 删版本行，行号整体 -1）：
         * setotachanpop f40 出图=弹窗自动弹（beta 2.23.25+2 条 notes）；
         * setotachan f40 长按关弹窗（稍后）→f50..58 焦点下移到通道行（新索引 2，两格）；
         * setotachansw 再 f62 短按切换→切回 stable（toast+快照代际清=「发现新版本」消失） */
        if ((!strcmp(scene, "setotachan") || !strcmp(scene, "setotachansw")) && f == 40)
            app_ui_handle_event(DIAL_LONG_PRESS, 0); /* 弹窗「稍后」 */
        if (!strcmp(scene, "bigfont_otaset") && f >= 40 && f < 52 && (f - 40) % 4 == 0)
            app_ui_handle_event(DIAL_DOWN, 1); /* 0→3：RB 行（新行号；H.5 P2-1 大字档 4 行窗） */
                if ((!strcmp(scene, "setotachan") || !strcmp(scene, "setotachansw")) && f >= 50 && f < 58 && (f - 50) % 4 == 0)
            app_ui_handle_event(DIAL_DOWN, 1); /* 0→2 通道行（50/54 两格） */
        if (!strcmp(scene, "setotachansw") && f == 62)
            app_ui_handle_event(DIAL_CLICK, 0); /* 切换→稳定版 */
        if (!strcmp(scene, "netplay_menu") && f == 30)
            app_ui_handle_event(DIAL_LONG_PRESS, 0);
        /* sigfall：帧 3 预填瀑布行（避开 uiSigOpen 发起时的清帧；此后 tick 继续追加新行） */
        if (!strcmp(scene, "sigfall") && f == 3)
            uiSimPrefillWf(60);
        /* 唤醒吞拍族延时注入（docs/亮度变暗方案.md §10.5）：帧=16ms，
         * wakerot_ref/wakerot2 帧 40（640ms）二次旋转（>守窗 300ms，放行）；
         * wakehold 帧内走完整慢按链（PD 已在 inject 注入）；
         * wakekey 族帧 20 按下（repeat 窗 >400ms 在帧 47）帧 50 松开 */
        if ((!strcmp(scene, "wakerot2") || !strcmp(scene, "wakerot_ref")) && f == 40)
            app_ui_handle_event(DIAL_UP, 1);
        if (!strcmp(scene, "wakehold"))
        {
            if (f == 25) app_ui_handle_event(DIAL_PRESS_UP, 0);   /* 松手沿（400ms，latch 吞+重臂） */
            if (f == 41) app_ui_handle_event(DIAL_CLICK, 0);      /* 补发单击沿（656ms<700ms 静默窗） */
        }
        if (!strcmp(scene, "wakehold2") && f == 38)
            app_ui_handle_event(DIAL_LONG_PRESS, 0);              /* 长按（608ms，latch 吞） */
        if (!strncmp(scene, "wakekey", 7))
        {
            /* 熄屏唤醒吞拍：键3（GPIO0）按下→只亮屏不派发（BOOT 音量键已下线，
             * 唤醒吞拍改由物理键3 走 HwKeys 采样链验证） */
            if (f == 20) uiSimSetKeys((uint16_t)(1u << 2)); /* 键3 按下 */
            if (f == 50) uiSimSetKeys(0);                    /* 松开 */
        }
        if (!strcmp(scene, "wakekey2") && f == 30)
            uiSimSetBlOff(1); /* 按住中熄屏（互审 P1-3a：repeat 分支须被 ping 返回值拦住） */
        /* 选频场景：SEL 在扫描生效后注入（帧 5；stub 状态门与真机同款） */
        if (f == 5)
        {
            if (!strcmp(scene, "sigselfsel")) app_ui_handle_event(DIAL_UP, 1); /* 进入选频（中心） */
            else if (!strcmp(scene, "sigselmove"))
            {
                app_ui_handle_event(DIAL_UP, 1); /* 进入选频 */
                app_ui_handle_event(DIAL_UP, 2); /* 移动 2 格（指针右移） */
            }
        }
        /* ETM 场景帧序注入（恢复方案 §4.4；二级列表模式 v2） */
        if (!strcmp(scene, "etmcancel") && f == 12)
            app_ui_handle_event(DIAL_CLICK, 0); /* 扫描中段按压=取消（「正在结束…」→es==2 转结果页） */
        if (!strcmp(scene, "etmwave") && f == 60)
            app_ui_handle_key(1, 0); /* 键1：列表→波形（全景+台亮标+探头线终点） */
        if (!strcmp(scene, "etmwaveall") && f == 1040)
            app_ui_handle_key(1, 0); /* 键1：ALL 扫完（996 拍）切波形（2986 格 1:1 窗口+高档台标） */
        if (!strcmp(scene, "etmwavevhf") && f == 260)
            app_ui_handle_key(1, 0); /* 键1：VHF 扫完切波形（1:1 窗口模式 + 旋转浏览提示） */
        if (!strcmp(scene, "etmadj") && f == 260)
            app_ui_handle_key(1, 0); /* 键1：切波形 */
        if (!strcmp(scene, "etmadj") && f == 270)
            app_ui_handle_key(1, 2); /* 键1 长按=RSSI 设置弹窗（2026-10-29 键位重排：原键2） */
        if (!strcmp(scene, "etmstep") && f == 260)
            app_ui_handle_key(1, 0); /* 键1：切波形 */
        if (!strcmp(scene, "etmstep") && f == 270)
            app_ui_handle_key(3, 2); /* 键3 长按=步进调整弹窗（2026-10-29 新增） */
        if (!strcmp(scene, "etmwavevhf") && f == 265)
            app_ui_handle_event(DIAL_UP, 1); /* 拨轮下=选下一个台（预听切台→底行台名链，2026-10-29） */
        if (!strcmp(scene, "etmwavevhf") && f == 170)
            for (int i = 0; i < 13; i++) app_ui_handle_event(DIAL_DOWN, 1); /* 窗口转回起点（演示台标） */
        if (!strcmp(scene, "etmclear") && f == 60)
        {
            /* MW 扫描 ~f46 完成转结果页后：键2（KG_CLICK=0）=清空（2026-10-28
             * 用户定案物理键绑定）→ 留页空态 */
            app_ui_handle_key(2, 0);
        }
        /* v2.17§21 交互 2：搜台中拨轮取消 → 落扫描当前频点（97.90，非起始 97.40） */
        if (!strcmp(scene, "seekcancel"))
        {
            if (f == 20) app_ui_handle_event(DIAL_UP, 1); /* 触发向上搜台（2 拍后生效，+5 格） */
            if (f == 36) app_ui_handle_event(DIAL_UP, 1); /* 扫描中再转=取消（出图帧 30 在扫描中段） */

        }
        /* §36：官方算法搜台取消（同款帧序；出图帧 30 在扫描中段） */
        if (!strcmp(scene, "seeklibcancel"))
        {
            if (f == 20) app_ui_handle_event(DIAL_UP, 1);
            if (f == 36) app_ui_handle_event(DIAL_UP, 1);
        }
        /* v2.17b：菜单链切频率字体→数码（其他→SK_FX第行3 toggle），关菜单出图 */
        /* fontdseg_menu 场景退役（32: SK_FX 二级已亡；未切换态图用 menun13） */
        /* v2.17b：候选数码字体出图（segfont<N>，N=1..5 直设偏好+应用） */
        if (!strncmp(scene, "segfont", 7))
        {
            if (f == 20)
            {
                uiFreqFontSet((uint8_t)atoi(scene + 7));
                uiFreqFontApply();
            }
        }
        if (!strcmp(scene, "fontdseg"))
        {
            if (f == 20)
            {
                app_ui_handle_event(DIAL_LONG_PRESS, 0); /* 开菜单 */
                for (int i = 0; i < 12; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_FONT=12（§36 插「算法」位 11 后 +1） */
                app_ui_handle_event(DIAL_CLICK, 0);  /* toggle → 数码 */
                app_ui_handle_event(DIAL_LONG_PRESS, 0); /* 关菜单 */
            }
        }
        if (!strcmp(scene, "fx2") && f == 30)
            radio_cmd_tune(BAND_VHF, 98400);
        if (!strcmp(scene, "nopreset") && f == 40)
            radio_cmd_search_mode(SM_PRESET); /* §40：须待 radio 页 refresh 首拍消化 bandChanged 后注入（f10 实测 ms=208 被 R3 扩展回落块逮住），残留态取证 */
        if ((!strcmp(scene, "tunetop2") || !strcmp(scene, "tunetop2b")) && f == 30)
        {
            /* §34.8：一拍 60 连发（加速累计位移 ~33M）→ clamp 108.0 + hold 顶满 109.0
             * （30 连发只累计 9.1M 到 106.5 未及边界，hold 从未建立——出图扑空教训） */
            for (int i = 0; i < 60; i++) app_ui_handle_event(DIAL_UP, 1);
        }
        if ((!strcmp(scene, "tunetop2") || !strcmp(scene, "tunetop2b")) && f == 80)
        {
            /* 回弹中再拨 2 格=从弹簧当前位置续接顶出（hold≈0.5M），再保持到释放 */
            app_ui_handle_event(DIAL_UP, 1);
            app_ui_handle_event(DIAL_UP, 1);
        }
        /* 设置页延迟注入：切页动画落位后触发。
         * 【go 节流纪律】AppUI go_internal 的 s_switching 守卫=每次切页后 ms+100（350ms≈22 帧）
         * 内下一次切页请求静默丢弃；inject 时刻的 settingsPage 入场占 f0-21.9——故所有
         * 「触发切页」的短按必须 ≥f30（480ms），且两次切页间隔 ≥22 帧；直切 toggle 不走
         * go 不受限（菜单排序方案实施期实测定案） */
        if (f == 20)
        {
            if (!strcmp(scene, "setappear") || !strcmp(scene, "setparam") || !strcmp(scene, "setskin") ||
                !strcmp(scene, "setskin2") ||
                !strcmp(scene, "setback") || !strcmp(scene, "setamp") || !strcmp(scene, "setamp2") ||
                !strcmp(scene, "setamp3"))
            {
                /* 菜单排序方案 v1.1 §3.5：旋 6(外观主题)/7(设备参数)格（旋转不受 go 节流） */
                int row = !strcmp(scene, "setparam") ? 7 : 6; /* ROW_A_APPEAR=6 / ROW_A_PARAM=7 */
                if (!strcmp(scene, "setamp") || !strcmp(scene, "setamp2") || !strcmp(scene, "setamp3"))
                    row = 7; /* 设备参数行 */
                for (int i = 0; i < row; i++) app_ui_handle_event(DIAL_UP, 1);
            }
            else if (!strcmp(scene, "setlightadj"))
            {
                app_ui_handle_event(DIAL_CLICK, 0); /* 进亮度调整弹窗（暗色） */
                app_ui_handle_event(DIAL_UP, 10);   /* +50% → 70%（即时生效） */
            }
            else if (!strcmp(scene, "setlight_dim"))
            {
                /* 亮度变暗方案 §7：旋 2 格聚焦「变暗 3s」（行 2）+ 短按设档
                 * （toast 已设置+星标从「变暗 关」迁移到「变暗 3s」） */
                for (int i = 0; i < 2; i++) app_ui_handle_event(DIAL_UP, 1);
                app_ui_handle_event(DIAL_CLICK, 0);
            }
            else if (!strcmp(scene, "setlight_off"))
            {
                /* 旋 7 格聚焦「熄屏 3s」（行 7）：窗口=变暗 10s/15s/熄屏 关/熄屏 3s+
                 * 焦点行，验证变暗组与熄屏组滚窗同屏分界 */
                for (int i = 0; i < 7; i++) app_ui_handle_event(DIAL_UP, 1);
            }
            else if (!strcmp(scene, "setloud"))
            {
                /* 帧 A：旋 3 格聚焦「响度设置」行（尾注 网收 -9dB，响度对齐方案 §6） */
                for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1);
            }
            else if (!strcmp(scene, "setloudend"))
            {
                /* 帧 B：旋 10 格聚焦末行「返回」（11 行窗口裁剪基线；菜单排序方案 v1.1 15→11 行，历史 10→12→13→14→10） */
                for (int i = 0; i < 10; i++) app_ui_handle_event(DIAL_UP, 1);
            }
            else if (!strcmp(scene, "setloudadj"))
            {
                for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1); /* →响度设置行 */
                app_ui_handle_event(DIAL_CLICK, 0); /* 开响度弹窗（150×80 暗色） */
                for (int i = 0; i < 2; i++)
                    app_ui_handle_event(DIAL_DOWN, -1); /* 旋下=更静：−9 → −11dB（方向在 steps 符号） */
            }
            else if (!strcmp(scene, "setloudmin"))
            {
                for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1); /* →响度设置行 */
                app_ui_handle_event(DIAL_CLICK, 0); /* 开响度弹窗 */
                for (int i = 0; i < 21; i++)
                    app_ui_handle_event(DIAL_DOWN, -1); /* −9 旋下 21 格：−30dB 精确钳底（分源模式重算，互审 P2-1） */
            }
            else if (!strcmp(scene, "setloudind"))
            {
                for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1); /* →响度设置行 */
                app_ui_handle_event(DIAL_CLICK, 0); /* 开响度弹窗 */
                for (int i = 0; i < 22; i++)
                    app_ui_handle_event(DIAL_DOWN, -1); /* −9 旋下 22 格：−31=独立档（值行「独立」/tag「音量分源」，分源方案 §3.5） */
            }
            else if (!strcmp(scene, "settoast"))
            {
                app_ui_handle_event(DIAL_UP, 3);    /* →3 小时休眠行（底部数据行） */
                app_ui_handle_event(DIAL_CLICK, 0); /* 生效 + toast（末行聚焦+toast 同屏，互审 P3-16） */
            }
        }
        /* 组页验收场景二段注入：进组页（f30=480ms，越过 f0 入场 go 节流窗）+颜色主题直切；
         * setback 三段：进组页→组页内旋到「返回」→短按返回（验一级焦点恢复） */
        if ((!strcmp(scene, "setappear") || !strcmp(scene, "setparam") || !strcmp(scene, "setskin") ||
             !strcmp(scene, "setskin2") ||
             !strcmp(scene, "setback") || !strcmp(scene, "setamp") || !strcmp(scene, "setamp2") ||
             !strcmp(scene, "setamp3")) && f == 30)
            app_ui_handle_event(DIAL_CLICK, 0); /* 进组页（切页；两次 go 间隔 ≥22 帧） */
        /* 功放控制行出图（docs/功放AB-D模式控制方案.md v2/§11）：组页内旋 9 格落到
         * PAR_ROW_AMP=9（窗口滚动自动跟随）；setamp2 短按=D类→A/B类（延后应用 toast）；
         * setamp3 连按两下=D→A/B→自动（v3 自动档出图，f60 第二击） */
        if ((!strcmp(scene, "setamp") || !strcmp(scene, "setamp2") || !strcmp(scene, "setamp3")) && f == 40)
        {
            for (int i = 0; i < 9; i++)
                app_ui_handle_event(DIAL_UP, 1);
        }
        if ((!strcmp(scene, "setamp2") || !strcmp(scene, "setamp3")) && f == 50)
            app_ui_handle_event(DIAL_CLICK, 0);
        if (!strcmp(scene, "setamp3") && f == 62)
            app_ui_handle_event(DIAL_CLICK, 0); /* 第二击 → 自动档（toast 换帧） */
        /* §7.24：设备参数组页内聚焦「推送协议」行。先 5 格把窗口滚到 1（焦点=波段菜单），
         * 再回 1 格落到推送协议——窗口停在 1，焦点行不贴底（避与左下内存浮层重叠）。 */
        if (!strncmp(scene, "setpush", 7) && f == 30)
        {
            for (int i = 0; i < 5; i++)
                app_ui_handle_event(DIAL_UP, 1);
            app_ui_handle_event(DIAL_DOWN, -1); /* 回 1 格落到推送协议（方向在 steps 符号） */
        }
        if ((!strcmp(scene, "setlog") || !strcmp(scene, "setlog2")) && f == 30)
        {
            /* 2.26.13：组页内旋 10 格聚焦「日志输出」行（PAR_ROW_LOG=10，窗口贴底随动） */
            for (int i = 0; i < 10; i++)
                app_ui_handle_event(DIAL_UP, 1);
        }
        if (!strcmp(scene, "setlog2") && f == 50)
            app_ui_handle_event(DIAL_CLICK, 0); /* 短按=切开门+toast（stub 门态翻转值列「开」） */
        if (!strcmp(scene, "setpush_both") && f == 50)
            app_ui_handle_event(DIAL_CLICK, 0); /* 候选位=都打开 → 拒绝 toast */
        if (!strcmp(scene, "setskin") && f == 67)
            app_ui_handle_event(DIAL_CLICK, 0); /* 颜色主题→进二级选择页（f30 后 37 帧≈592ms 过 350ms 节流窗） */
        if (!strcmp(scene, "setskin2") && f == 67)
            app_ui_handle_event(DIAL_CLICK, 0); /* setskin2：进二级选择页（同 setskin） */
        if (!strcmp(scene, "setskin2") && f == 92)
            app_ui_handle_event(DIAL_CLICK, 0); /* 短按当前焦点肤=即换即存→回外观主题页+toast（f67 后 25 帧≈400ms 过节流） */
        if (!strcmp(scene, "setback") && f == 50)
            app_ui_handle_event(DIAL_UP, 3); /* 组页内旋到「返回」行（APP_ROW_BACK=3） */
        if (!strcmp(scene, "setback") && f == 60)
            app_ui_handle_event(DIAL_CLICK, 0); /* 返回一级：焦点应恢复「外观主题」行（非归零） */
        /* 开机默认设置链（docs/开机默认方案.md §8；菜单排序方案 v1.1 §U1「开机默认」8→5）：
         * 帧 20 旋 5 格聚焦一级「开机默认」行；setboot2 帧 30 短按进二级（星标态）；
         * setboot3 帧 40 旋 1 格到「日历天气」+帧 50 短按选择（toast+星标迁移）；
         * setboot4 帧 60 旋 3 格到「返回」+帧 70 短按回一级（一级 hint 联动） */
        if (f == 20 && (!strcmp(scene, "setboot") || !strcmp(scene, "setboot2") ||
                        !strcmp(scene, "setboot3") || !strcmp(scene, "setboot4")))
        {
            /* 「开机默认」index 8→5（菜单排序方案 v1.1 §U1：闹钟/开机默认前移） */
            for (int i = 0; i < 5; i++) app_ui_handle_event(DIAL_UP, 1); /* 全族先旋到「开机默认」行 */
        }
        if (f == 30 && (!strcmp(scene, "setboot2") || !strcmp(scene, "setboot3") ||
                        !strcmp(scene, "setboot4")))
            app_ui_handle_event(DIAL_CLICK, 0);
        if (f == 40 && (!strcmp(scene, "setboot3") || !strcmp(scene, "setboot4")))
            app_ui_handle_event(DIAL_UP, 1);
        if (f == 50 && (!strcmp(scene, "setboot3") || !strcmp(scene, "setboot4")))
            app_ui_handle_event(DIAL_CLICK, 0);
        if (!strcmp(scene, "setboot4") && f == 60)
        {
            for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1);
        }
        if (!strcmp(scene, "setboot4") && f == 70)
            app_ui_handle_event(DIAL_CLICK, 0);
        /* setboot4 帧 70 返回一级后焦点自动恢复到「开机默认」行（s_retSettings 机制，用户
         * 2026-10-11）——原"再旋 5 格复核"注入已删（会跑到「返回」行），图像即恢复断言 */
        /* 已保存网络设置链（docs/WiFi设置与已存网络方案.md §4.3）：
         * setsaved2 帧 30 长按武装；setsaved3 帧 20 旋 1+帧 30 短按置顶；
         * setsaved4 帧 20 旋 1+帧 30 长按武装+帧 50 长按执行；wifiset_clear 帧 20 旋 2+帧 30 短按 */
        if (!strcmp(scene, "setsaved2") && f == 30)
            app_ui_handle_event(DIAL_LONG_PRESS, 0);
        if (!strcmp(scene, "setsaved3") || !strcmp(scene, "setsaved4"))
        {
            if (f == 20)
                app_ui_handle_event(DIAL_UP, 1);
        }
        if ((!strcmp(scene, "setsaved3") || !strcmp(scene, "wifiset_clear") || !strcmp(scene, "setsaved1")) && f == 30)
            app_ui_handle_event(DIAL_CLICK, 0); /* setsaved1=单凭据行0 短按（触发连接链） */
        if (!strcmp(scene, "savednet_conn"))
        {
            if (f == 20)
                app_ui_handle_event(DIAL_UP, 1); /* 焦点到行 1（第 2 个网络） */
            if (f == 30)
                app_ui_handle_event(DIAL_CLICK, 0); /* 置顶+kick：toast 正在连接… */
        }
        if (!strcmp(scene, "setsaved4") && f == 30)
            app_ui_handle_event(DIAL_LONG_PRESS, 0);
        if (!strcmp(scene, "setsaved4") && f == 50)
            app_ui_handle_event(DIAL_LONG_PRESS, 0);
        if (!strcmp(scene, "wifiset_clear") && f == 20)
        {
            for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1); /* v2.23.194：插「连接信息」行后清除行 2→3 */
        }
        if (!strcmp(scene, "setnet"))
        {
            if (f == 20)
            {
                /* 菜单排序方案 v1.1 §U1：网收功能收编「设备参数」组页——旋 7 格（旋转不受 go 节流） */
                for (int i = 0; i < 7; i++) app_ui_handle_event(DIAL_UP, 1);
            }
            if (f == 30)
                app_ui_handle_event(DIAL_CLICK, 0); /* 进组页（f30=480ms，越过 f0 入场 go 节流窗） */
            if (f == 50)
            {
                /* 组页内旋 2 格到「网收功能」（PAR_ROW_NET=2）+短按 toggle 关+toast（六项优化 §B；toggle 不走 go） */
                for (int i = 0; i < 2; i++) app_ui_handle_event(DIAL_UP, 1);
                app_ui_handle_event(DIAL_CLICK, 0);
            }
        }
        /* 图标风格切换链（菜单排序方案 v1.1 §U1：图标风格收编「外观主题」组页）：
         * 帧30 旋 6 格+短按进组页 → 帧40 组页内旋 1 格（APP_ROW_ICON=1）+短按切换(toast)；
         * seticon2 帧60 长按回主菜单（验证新风格重建生效） */
        if ((!strcmp(scene, "seticon") || !strcmp(scene, "seticon2")) && f == 30)
        {
            for (int i = 0; i < 6; i++) app_ui_handle_event(DIAL_UP, 1); /* 一级→「外观主题」（ROW_A_APPEAR=6） */
            app_ui_handle_event(DIAL_CLICK, 0);
        }
        if ((!strcmp(scene, "seticon") || !strcmp(scene, "seticon2")) && f == 40)
        {
            app_ui_handle_event(DIAL_UP, 1);    /* 组页内→图标风格行 */
            app_ui_handle_event(DIAL_CLICK, 0); /* toggle（toast） */
        }
        if (!strcmp(scene, "seticon2") && f == 60)
            app_ui_handle_event(DIAL_LONG_PRESS, 0);
        /* 拨轮格数切换链（docs/设置菜单扩展与全局音量方案.md 附：拨轮格数；菜单排序方案
         * v1.1 §U1 收编「设备参数」组页）：帧 20 旋 7 格（旋转不受 go 节流）→ 帧 30 短按
         * 进组页（≥f30 越 f0 入场 go 节流窗；组页首行即拨轮格数 PAR_ROW_DIAL=0，值列 15格）
         * → 帧 40 短按切换 30格（toggle 不走 go；toast+值列联动，uiDialDetSet stub 打
         * [DIALDET-STUB]）；setdial2 帧 60 再短按切回 15格；setdial_big 进组页出图（大字档） */
        if ((!strcmp(scene, "setdial") || !strcmp(scene, "setdial2") ||
             !strcmp(scene, "setdial_big")) && f == 20)
        {
            for (int i = 0; i < 7; i++) app_ui_handle_event(DIAL_UP, 1); /* 一级→「设备参数」（ROW_A_PARAM=7） */
        }
        /* 调试信息开关真实 UI 链（2026-11-03）：f20 旋 7 聚焦设备参数 → f30 进组页 →
         * f40 旋 6 聚焦「调试信息」（PAR_ROW_DBG）→ f50 短按开启（浮窗+toast） */
        if (!strcmp(scene, "dbgmemui") && f == 20)
            for (int i = 0; i < 7; i++) app_ui_handle_event(DIAL_UP, 1);
        if (!strcmp(scene, "dbgmemui") && f == 30)
            app_ui_handle_event(DIAL_CLICK, 0);
        if (!strcmp(scene, "dbgmemui") && f == 40)
            for (int i = 0; i < 6; i++) app_ui_handle_event(DIAL_UP, 1);
        if (!strcmp(scene, "dbgmemui") && f == 50)
            app_ui_handle_event(DIAL_CLICK, 0);
        /* 无线功率行真实 UI 链（docs/无线功率设置方案.md v1.1）：f20 旋 7 聚焦设备参数 →
         * f30 进组页 → f40 旋 7 聚焦「无线功率」（PAR_ROW_WIFIPWR=7）→ f50 短按切中 →
         * f60 再短按切低（值列 高→中→低 + toast「已切换:中/低」） */
        if (!strcmp(scene, "setwifipwr") && f == 20)
            for (int i = 0; i < 7; i++) app_ui_handle_event(DIAL_UP, 1);
        if (!strcmp(scene, "setwifipwr") && f == 30)
            app_ui_handle_event(DIAL_CLICK, 0);
        if (!strcmp(scene, "setwifipwr") && f == 40)
            for (int i = 0; i < 7; i++) app_ui_handle_event(DIAL_UP, 1);
        if (!strcmp(scene, "setwifipwr") && f == 50)
            app_ui_handle_event(DIAL_CLICK, 0); /* 高→中 */
        if (!strcmp(scene, "setwifipwr") && f == 60)
            app_ui_handle_event(DIAL_CLICK, 0); /* 中→低 */
        /* 远程控制行真实 UI 链（docs/远程控制方案.md v1.2）：f20 旋 7 聚焦设备参数 →
         * f30 进组页 → f40 旋 8 聚焦「远程控制」（PAR_ROW_RC=8）→ f50 短按开 →
         * f60 再短按关（值列 关↔开 + toast；10 行滚动窗验证 BACK=9 顺移无错位） */
        if (!strcmp(scene, "setrc") && f == 20)
            for (int i = 0; i < 7; i++) app_ui_handle_event(DIAL_UP, 1);
        if (!strcmp(scene, "setrc") && f == 30)
            app_ui_handle_event(DIAL_CLICK, 0);
        if (!strcmp(scene, "setrc") && f == 40)
            for (int i = 0; i < 8; i++) app_ui_handle_event(DIAL_UP, 1);
        if (!strcmp(scene, "setrc") && f == 50)
            app_ui_handle_event(DIAL_CLICK, 0); /* 关→开 */
        if (!strcmp(scene, "setrc") && f == 60)
            app_ui_handle_event(DIAL_CLICK, 0); /* 开→关 */
        if ((!strcmp(scene, "setdial") || !strcmp(scene, "setdial2") ||
             !strcmp(scene, "setdial_big")) && f == 30)
            app_ui_handle_event(DIAL_CLICK, 0); /* 进组页 */
        if ((!strcmp(scene, "setdial") || !strcmp(scene, "setdial2")) && f == 40)
            app_ui_handle_event(DIAL_CLICK, 0); /* 15格 → 30格 */
        if (!strcmp(scene, "setdial2") && f == 60)
            app_ui_handle_event(DIAL_CLICK, 0); /* 30格 → 15格（循环回默认） */
        /* 音量弹窗模态族（用户反馈 2026-10-11）：帧 20 按住旋转×2 弹音量弹窗；
         * volhold_stick/netvol_hold 帧 30 松开后普通拨动×3——修复前穿透（收音机=调频/
         * 网收=切台），修复后弹窗内音量继续 +3；netvol_play 先建播放页（f==20 同
         * netplay 链）再帧 45 呼出弹窗、帧 55 普通拨动 */
        if (( !strcmp(scene, "volhold_base") || !strcmp(scene, "volhold_stick") ||
              !strcmp(scene, "netvol_hold")) && f == 20)
        {
            app_ui_handle_event(DIAL_HOLD_UP, 1);
            app_ui_handle_event(DIAL_HOLD_UP, 1);
        }
        if ((!strcmp(scene, "volhold_stick") || !strcmp(scene, "netvol_hold")) && f == 30)
        {
            for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1);
        }
        if (!strcmp(scene, "netvol_play") && f == 20)
        {
            app_ui_handle_event(DIAL_LONG_PRESS, 0);
            for (int i = 0; i < 4; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_UI=4（菜单排序方案 v1.1 §U7：6→4） */
            app_ui_handle_event(DIAL_CLICK, 0);
        }
        if (!strcmp(scene, "netvol_play") && f == 45)
        {
            app_ui_handle_event(DIAL_HOLD_UP, 1);
            app_ui_handle_event(DIAL_HOLD_UP, 1);
        }
        if (!strcmp(scene, "netvol_play") && f == 55)
        {
            for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1);
        }
        /* §28 广播地区链（菜单排序方案 v1.1 §U1：广播地区收编「设备参数」组页）：
         * 帧 20 旋 7 格（旋转不受 go 节流）；帧 30 短按进组页（≥f30 越 f0 入场 go 节流窗）；
         * setregion 帧 50 组页内旋 1 格到「广播地区」行（值列出图）；
         * setregion_jp 帧 50 旋 1 格+短按开弹窗 + 帧 55 旋 3 格（SEQ 默认→中国→欧洲→日本，
         * 预告行「越界台将被移除」琥珀警示）；setregion_ok 帧 65 短按确认
         * （stub 同步应用→regionVer 轮询命中→toast「已切换:日本」，poll 200ms）；setregion_back
         * 帧 65 确认「默认」（放宽文案「不删除电台」）；弹窗/toggle 均非 go 不受节流 */
        if (f == 20 && (!strcmp(scene, "setregion") || !strcmp(scene, "setregion_jp") ||
                        !strcmp(scene, "setregion_ok") || !strcmp(scene, "setregion_back")))
        {
            for (int i = 0; i < 7; i++) app_ui_handle_event(DIAL_UP, 1); /* 一级→「设备参数」（ROW_A_PARAM=7） */
        }
        if (f == 30 && (!strcmp(scene, "setregion") || !strcmp(scene, "setregion_jp") ||
                        !strcmp(scene, "setregion_ok") || !strcmp(scene, "setregion_back")))
            app_ui_handle_event(DIAL_CLICK, 0); /* 进组页 */
        if (f == 50 && (!strcmp(scene, "setregion_jp") || !strcmp(scene, "setregion_ok") ||
                        !strcmp(scene, "setregion_back")))
        {
            app_ui_handle_event(DIAL_UP, 1);    /* 组页内→广播地区行（PAR_ROW_REGION=1） */
            app_ui_handle_event(DIAL_CLICK, 0); /* 开弹窗 */
        }
        else if (!strcmp(scene, "setregion") && f == 50)
            app_ui_handle_event(DIAL_UP, 1); /* 组页内→广播地区行（仅聚焦出值列，不开弹窗） */
        if (f == 55 && (!strcmp(scene, "setregion_jp") || !strcmp(scene, "setregion_ok")))
        {
            for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1);
        }
        if (f == 65 && (!strcmp(scene, "setregion_ok") || !strcmp(scene, "setregion_back")))
            app_ui_handle_event(DIAL_CLICK, 0);
        if (f == 20 && (!strcmp(scene, "region_radio_jp") || !strcmp(scene, "region_radio_us")))
        {
            /* 菜单排序方案 v1.1 §U1：先旋 7 格（旋转不受 go 节流） */
            for (int i = 0; i < 7; i++) app_ui_handle_event(DIAL_UP, 1);
        }
        if (f == 30 && (!strcmp(scene, "region_radio_jp") || !strcmp(scene, "region_radio_us")))
            app_ui_handle_event(DIAL_CLICK, 0); /* 进「设备参数」组页（≥f30 越 f0 入场 go 节流窗） */
        if (f == 50 && (!strcmp(scene, "region_radio_jp") || !strcmp(scene, "region_radio_us")))
        {
            app_ui_handle_event(DIAL_UP, 1);    /* 组页内→广播地区行 */
            app_ui_handle_event(DIAL_CLICK, 0); /* 开弹窗 */
        }
        if (!strcmp(scene, "region_radio_jp") && f == 55)
        {
            for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1); /* 默认→日本 */
        }
        if (f == 65 && (!strcmp(scene, "region_radio_jp") || !strcmp(scene, "region_radio_us")))
            app_ui_handle_event(DIAL_CLICK, 0); /* 确认（stub 同步应用表+频率 clamp） */
        if (f == 85 && (!strcmp(scene, "region_radio_jp") || !strcmp(scene, "region_radio_us")))
            app_ui_handle_event(DIAL_LONG_PRESS, 0); /* 长按回主菜单（go，距上次 go ≥22 帧） */
        if (f == 98 && (!strcmp(scene, "region_radio_jp") || !strcmp(scene, "region_radio_us")))
            app_ui_go(&radioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); /* 进收音机页（新表网格） */
        /* 大字档 toggle 链（字体大小方案 §4.5；菜单排序方案 v1.1 §U1 收编「外观主题」组页）：
         * 帧20 旋 6 格（旋转不受 go 节流）；帧 30 进组页（≥f30 越 f0 入场 go 节流窗）；
         * 帧 40 组页内旋 2 格到「字体大小」（APP_ROW_FONT=2）+短按；帧 60/80/100/120 连续
         * 短按——5 切共 3 次来回，验 settingsRelayoutList 页内即时重排无幽灵行/无悬垂
         * （P0-1 验收专项），终态大字出图 */
        if (!strcmp(scene, "bigfont_menu"))
        {
            if (f == 20)
            {
                for (int i = 0; i < 6; i++) app_ui_handle_event(DIAL_UP, 1); /* 一级→「外观主题」（ROW_A_APPEAR=6） */
            }
            if (f == 30)
                app_ui_handle_event(DIAL_CLICK, 0); /* 进组页 */
            if (f == 40)
            {
                for (int i = 0; i < 2; i++) app_ui_handle_event(DIAL_UP, 1); /* 组页内→字体大小行 */
                app_ui_handle_event(DIAL_CLICK, 0);
            }
            if (f == 60 || f == 80 || f == 100 || f == 120)
                app_ui_handle_event(DIAL_CLICK, 0);
        }
        /* 选中行跑马灯（五轮）：大字档旋 10 格选中超长名台，多帧验证 SCROLL_CIRCULAR 位移 */
        if (!strcmp(scene, "bigfont_netroll") && f == 20)
        {
            for (int i = 0; i < 10; i++) app_ui_handle_event(DIAL_UP, 1);
        }
        /* 大字播放页：复用 netplay 呼出链（长按菜单→旋 4 格→短按「界面」；v2.23.31 漏改补救，
         * 互审 P1-3；菜单排序方案 v1.1 §U7 后 MI_UI=4），缓冲中态验信息行/状态文案 cn_24 */
        if (!strcmp(scene, "bigfont_netplay") && f == 20)
        {
            app_ui_handle_event(DIAL_LONG_PRESS, 0);
            for (int i = 0; i < 4; i++) app_ui_handle_event(DIAL_UP, 1); /* MI_UI=4（菜单排序方案 v1.1 §U7：6→4） */
            app_ui_handle_event(DIAL_CLICK, 0);
            netSimSetState(2, 1, "正在播出：新闻和报纸摘要");
        }
        /* 闹钟弹窗链：alarmadj 帧30 旋 1 格到时间行 + 帧40 短按（双字段 ADJ，时字段琥珀高亮）；
         * alarmvol 帧30 旋 3 格到音量行 + 帧40 短按（单值大字弹窗） */
        if (!strcmp(scene, "alarmadj"))
        {
            if (f == 30)
                app_ui_handle_event(DIAL_UP, 1);
            if (f == 40)
                app_ui_handle_event(DIAL_CLICK, 0);
        }
        if (!strcmp(scene, "alarmvol"))
        {
            if (f == 30)
            {
                for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1);
            }
            if (f == 40)
                app_ui_handle_event(DIAL_CLICK, 0);
        }
        /* wea_flip：页面落位后翻到下月（验证翻月网格重建与跨月补位） */
        if (!strcmp(scene, "wea_flip") && f == 30)
            app_ui_handle_event(DIAL_UP, 1);
        /* 启动链场景：帧 30 按压跳过动画（PRESS_DOWN+UP 成对注入，AppUI swallow 会话
         * 协议要求成对才会恢复放行；boot/firstboot 不注入=验自然播完路径） */
        if ((!strcmp(scene, "bootskip") || !strncmp(scene, "mm", 2) || !strncmp(scene, "wifimenu", 8) ||
         !strncmp(scene, "ic", 2) || !strncmp(scene, "strip", 5) || !strcmp(scene, "promomenu")) && f == 30)
        {
            app_ui_handle_event(DIAL_PRESS_DOWN, 0);
            app_ui_handle_event(DIAL_PRESS_UP, 0);
        }
        /* mmN：帧 60 旋转聚焦（0..4 顺时针、5..7 逆时针=最近方向，间隔 16ms 触发
         * 连转 ease_out 跟手路径）；mmN_go：帧 100 短按进入目标页。
         * icN 同 mmN，聚焦位取场景名末尾数字（ic3d2 → 聚焦 2）。
         * v2-29 9 卡数据行语义（用户定案：定阅前移设置前）：0=收藏 1=日历天空 2=时钟
         * 3=收音机 4=网收 5=音频推送 6=定阅播放 7=设置 8=关于本机 */
        if (f == 60 && (!strncmp(scene, "mm", 2) || !strncmp(scene, "ic", 2)))
        {
            int idx;
            if (scene[1] == 'm')
                idx = scene[2] - '0';
            else
            {
                const char *p = scene + strlen(scene) - 1;
                idx = (*p >= '0' && *p <= '8') ? (*p - '0') : 0; /* 9 卡 0..8（v2-28） */
            }
            if (idx <= 4) for (int i = 0; i < idx; i++) app_ui_handle_event(DIAL_UP, 1);
            else          for (int i = 0; i < 9 - idx; i++) app_ui_handle_event(DIAL_DOWN, -1); /* v2-28：9 卡（定阅播放入列） */
        }
        if (!strncmp(scene, "mm", 2) && scene[3] == '_' && f == 100)
            app_ui_handle_event(DIAL_CLICK, 0);
        /* wea_time：1 按切段码 D；wea_time3：2 按切粗体 B（v1.3.1 三态循环） */
        if (!strcmp(scene, "wea_time") && f == 24)
            app_ui_handle_event(DIAL_CLICK, 0);
        if (!strcmp(scene, "wea_time3"))
        {
            if (f == 24 || f == 30)
                app_ui_handle_event(DIAL_CLICK, 0);
        }
        if (!strcmp(scene, "fx2b"))
        {
            if (f == 30) radio_cmd_tune(BAND_VHF, 98400);
            if (f >= 34 && f < 54) app_ui_handle_event(DIAL_UP, 1); /* 手动 +100k/格 ×20 */
        }
        /* §17.10 netwheel_stress 压力注入：2 环各「连转 3 格→跳 NET 带盘回网收→再呼起」 */
        if (!strcmp(scene, "netwheel_stress"))
        {
            if (f == 30) app_ui_handle_event(DIAL_UP, 3);
            if (f == 130) app_ui_handle_event(DIAL_DOWN, 3); /* 环回 NET（跳网收） */
            if (f == 260) app_ui_handle_event(DIAL_UP, 3);
            if (f == 360) app_ui_handle_event(DIAL_DOWN, 3);
        }
        /* §17.9 netwheelband：帧 90 跳页完成后转 1 格（VHF→LW）——带盘跳入后事件
         * 仍路由轮盘的实证（uiUst 保持 BANDWHEEL；radioCreate 尾重置的坑） */
        if (!strcmp(scene, "netwheelband") && f == 90)
            app_ui_handle_event(DIAL_UP, 1);
        /* §17.9 P2-1：wheelarc11 同款跳后转格（NET→环下 19=ALL）——netCreate 收编回归防御 */
        if (!strcmp(scene, "wheelarc11") && f == 90)
            app_ui_handle_event(DIAL_DOWN, 1);
        /* §17.12.3 wheelnet_playin：f120 转格侧证（覆盖层开着+盘活着=拨轮必须归轮盘） */
        if (!strcmp(scene, "wheelnet_playin") && f == 120)
            app_ui_handle_event(DIAL_DOWN, 1); /* NET→19(ALL)；若路由错归 NU_PLAY=切台，焦点不动 */
        /* §17.2-B wheelgoaway：帧 10 无关切页（天气页）——观察者应收盘（终帧==normal） */
        if (!strcmp(scene, "wheelgoaway") && f == 10)
            app_ui_go(&weatherPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        /* §17.8 restart 场景：帧 30 双击进重启记录页（同拍双击会被 s_switching
         * 节流吞——互审 P1-3 实证；250ms 动画+100ms 守卫窗 f21 解锁，f30 安全） */
        if ((!strcmp(scene, "restart") || !strcmp(scene, "restart_full")) && f == 30)
            app_ui_handle_event(DIAL_DOUBLE_CLICK, 0);
        /* 半圆轮盘分拍连转（方案 §9：帧 20/26/32 各 1 格，走真实 ease_out 接力——
         * 同拍多格会合成"一次跳变"不经补间，互审 P1-2）；wheelarc7 同注入跑 110 帧，
         * 验证滚动动画结束后 200ms tick 兜底收敛（§13.6 齿轮互审） */
        if ((!strcmp(scene, "wheelarc2") || !strcmp(scene, "wheelarc2r") ||
             !strcmp(scene, "wheelarc7")) &&
            (f == 20 || f == 26 || f == 32))
            app_ui_handle_event(!strcmp(scene, "wheelarc2r") ? DIAL_DOWN : DIAL_UP, 1);
        if (!strcmp(scene, "wheelarc3") && f == 20)
            app_ui_handle_event(DIAL_UP, 1); /* 跨缝：MW 正转 1 格（配合 dumpdir 逐帧断言轨迹） */
        if (!strcmp(scene, "wheelarc4") && f == 2)
            app_ui_handle_event(DIAL_UP, 1); /* 半径展开（300ms≈19 帧）进行中旋转（互审 P0-4 并发网） */
        /* clk*：逐帧重钉确定性时刻（抵消墙钟漂移）；clk_flip 按帧推进秒触发翻页
         * （f46 +11s → 08:50 双秒位翻转；f110 累计 +24s → 09:03 跨分三位翻转） */
        if (s_clkBase && !strncmp(scene, "clk", 3))
        {
            int add = 0;
            if (!strcmp(scene, "clk_flip"))
                add = (f >= 110) ? 24 : (f >= 46 ? 11 : 0);
            uiSimSetClockOffset((int32_t)(s_clkBase + add - time(nullptr)));
        }
        /* clk_*（§16 v1.4.3 两态）：clk_flip=默认进页即翻页（无点击，纯看动画）；
         * clk_seg=f24 一次短按切段码（并验样式记忆写入链）；clk_rot=f24 单次下拨互切 */
        if (!strcmp(scene, "clk_seg") && f == 24)
            app_ui_handle_event(DIAL_CLICK, 0);
        if (!strcmp(scene, "clk_rot") && f == 24)
            app_ui_handle_event(DIAL_DOWN, 1);
        /* clksupp（§17 v1.5 熄屏抑制探针）：f24 长按退出时钟页 → 走 go_home → 250ms
         * 动画后 DELETE 复位——stderr 探针断言 on（进页）→ off（离页）时序 */
        if (!strcmp(scene, "clksupp") && f == 24)
            app_ui_handle_event(DIAL_LONG_PRESS, 0);
        /* 宣传镜头：主菜单每 22 帧旋一格；收音机先短按切手动，再每 8 帧升一格 */
        if (!strcmp(scene, "promomenu") && f > 60 && f % 22 == 0)
            app_ui_handle_event(DIAL_UP, 1);
        if (!strcmp(scene, "promotune"))
        {
            if (f == 25) app_ui_handle_event(DIAL_CLICK, 0); /* AUTO→MANUAL */
            if (f > 40 && f % 8 == 0) app_ui_handle_event(DIAL_UP, 1);
        }
        /* 按键设置场景分帧注入（切页节流 350ms≈22 帧：跨帧且间隔 >25 帧） */
        if (!strcmp(scene, "keysel") || !strcmp(scene, "keyscope") ||
            !strcmp(scene, "keyselnet") || !strcmp(scene, "keybind"))
        {
            if (f == 8)  /* 旋到「键1·长按」(第 3 行) */
            {
                app_ui_handle_event(DIAL_UP, 1);
                app_ui_handle_event(DIAL_UP, 1);
            }
            if (f == 30) app_ui_handle_event(DIAL_CLICK, 0); /* 进四级页（焦点=作用范围行） */
            if (!strcmp(scene, "keysel") && f == 40)
            {
                /* 滚到当前值行（收藏/取消收藏 = 键1·长按的全局默认）：星标可见 */
                for (int i = 0; i < 12; i++) app_ui_handle_event(DIAL_DOWN, 1);
            }
            if (!strcmp(scene, "keyscope"))
            {
                if (f == 45) app_ui_handle_event(DIAL_CLICK, 0); /* 弹范围窗 */
                if (f == 55)                                  /* 旋到「网收·播放」(CTX_NET_PLAY=8) */
                {
                    for (int i = 0; i < 8; i++) app_ui_handle_event(DIAL_UP, 1);
                }
            }
            else if (!strcmp(scene, "keyselnet"))
            {
                if (f == 45) app_ui_handle_event(DIAL_CLICK, 0); /* 弹范围窗 */
                if (f == 55)
                {
                    for (int i = 0; i < 8; i++) app_ui_handle_event(DIAL_UP, 1);
                }
                if (f == 70) app_ui_handle_event(DIAL_CLICK, 0); /* 确认范围 → 候选按范围过滤 */
                if (f == 78)
                {
                    /* 滚到网收专属候选（上/下一个类别、播放/暂停、切换页面） */
                    for (int i = 0; i < 16; i++) app_ui_handle_event(DIAL_DOWN, 1);
                }
            }
            else if (!strcmp(scene, "keybind"))
            {
                if (f == 45) app_ui_handle_event(DIAL_UP, 1);   /* 候选第 1 行=「无操作」 */
                if (f == 60) app_ui_handle_event(DIAL_CLICK, 0); /* 选中 → 回三级页看回显 */
            }
        }
        /* 物理键在模态态可用性验证（2026-10-23 键2/键3 改透传后）：
         * 收音机页双击开波段轮盘 → 按键2 单击 → 轮盘焦点应移动一格 */
        if (!strcmp(scene, "keywheel"))
        {
            if (f == 8) app_ui_handle_event(DIAL_DOUBLE_CLICK, 0); /* 开波段轮盘 */
            if (f == 20) uiSimSetKeys(0x02u);                      /* 键2 按下 */
            if (f == 28) uiSimSetKeys(0);                          /* 松开（消抖后派发单击） */
        }
        /* 物理键采样（真机 2ms esp_timer 链；sim 侧按帧喂电平+虚拟时钟，同源语义） */
        hwKeysFeedRaw(sim_tick, s_keyMask);
        /* 出环分发（照真机 src/main.cpp:254-255：环在采样侧生产、LVGL 侧消费）——
         * 漏了这段则模拟器里物理键永远不派发（键2/键3 在轮盘/菜单里无反应即此因） */
        while (hwKeysPoll())
            app_ui_handle_key(hwKeysEventKey(), (uint8_t)hwKeysEventGesture());
        lv_timer_handler();
        if (dumpdir)
        {
            char dp[320];
            snprintf(dp, sizeof(dp), "%s_f%05d.raw", dumpdir, f);
            FILE *df = fopen(dp, "wb");
            if (df) { fwrite(s_frame, 1, sizeof(s_frame), df); fclose(df); }
        }
    }
    /* 最后一帧强制全屏重绘+导出 */
    lv_obj_invalidate(lv_screen_active());
    lv_timer_handler();

    FILE *fp = fopen(outfile, "wb");
    if (!fp) { printf("write %s failed\n", outfile); return 1; }
    fwrite(s_frame, 2, 320 * 170, fp);
    fclose(fp);
    printf("%s written (scene=%s)\n", outfile, scene);
    return 0;
}

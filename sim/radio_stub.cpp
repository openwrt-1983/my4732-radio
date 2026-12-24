/**
 * @file radio_stub.cpp
 * @brief Radio.h 的 PC 模拟实现 v2：内存态 SI4732 假体（命令即时生效+信号模拟+虚拟时钟/按键/亮度）
 */
#include "Radio.h"
#include "RadioUiHw.h"
#include "StationNames.h" /* radio_station_name（ETM 预听 RDS 恢复模拟，2026-10-29） */
#include "VolumeMap.h" /* 音量真源（PC stub 见下，与真机同签名） */
#include "VolumeMapLogic.h" /* volmap_split_seed_net/eff_trim_db（分源 stub 行为对齐真机） */
#include "SleepTimer.h" /* 定时休眠（PC stub 见下） */
#include "Battery.h"   /* 电池模块（PC stub 见下；MainMenu 状态栏依赖） */
#include "WifiCreds.h" /* g_wifiHoldBits（CastSvc §7.24 切换窗持网位） */
#include "PodSub.h"    /* 播客订阅假体（宣传视频：RSS 订阅源演示种子，2026-11-19） */
volatile uint8_t g_wifiHoldBits = 0; /* sim：无 WiFi 实体，持网位仅内存镜像 */
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib> /* malloc（瀑布缓冲；显式包含——不再依赖头文件间接声明） */
#include <string.h>

static RadioStatus g = {};
/* §28：region 显式出厂默认（零初始化 0=非法 id，4 轮快审 P2-2） */
static uint16_t g_regionVer = 0;
static uint8_t g_regionVal = 0xFF;
static uint32_t g_presets[BAND_COUNT][RADIO_PRESET_N] = {
    {97400u, 102500u, 99900u, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}, /* FM 演示 3 台 */
    {783u, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}, /* MW 空互审 P2-7 更正（SW 系空行是 BAND_SW1=5 起，未显式初始化） */
};
static int g_rssiBase = 28;
static bool g_ssbReady = true; /* 模拟 SSB patch 已载入（真机 Radio.cpp 为 false） */

/* v2.6 会话代际协议模拟（与真机 Radio.cpp 校验语义对齐） */
static uint32_t g_pageGen = 0;      /* 页面会话代际（enter ++） */
static bool g_pageActive = false;
static uint32_t g_seekReqGen = 0;   /* seek 请求计数 */
static uint32_t g_seekCancelGen = 0;
static int g_seekPending = 0;       /* 待生效扫描（延迟拍数，模拟命令队列+任务轮询） */
static int g_seekRemain = 0;        /* seeking 剩余拍数 */
static uint32_t g_seekStartKhz = 0; /* 起始频率快照（v2.17 镜像：页面失效回起始） */
static bool g_seekUp = false, g_seekAuto = false;
static bool g_autoDemoStore = true; /* §40：演示存台开关（seekauto0 关掉取证「列表空扫完 0 台」） */
extern "C" void uiSimSetAutoscanDemo(bool en) { g_autoDemoStore = en; }
/* §36 搜台算法双引擎（偏好镜像+闩锁；镜像真机 s_seekAlgo/s_seekLibAlgo 语义） */
static uint8_t g_seekAlgo = RADIO_SEEK_ALGO_LIB; /* §42 出厂默认=官方（镜像真机） */
static bool g_seekLib = false; /* 本次扫描闩锁（uiSimTickRadio 生效拍落，生效点=下一次起扫） */
static uint32_t g_etmScanIdx = 0;    /* ETM 探头索引（每拍 3 格推进） */
static void stubSeekFinish(bool storeStation); /* 前置：page_leave 使用 */

/* ===== ETM 扫频镜像状态（恢复方案 §4.4；API 实现区在 seek_algo 后）=====
 * es：0=idle 1=scan 2=done 3=failed（镜像真机 EtmState）；扫描=波段头→尾逐拍推进
 * （压缩节奏 1 拍 3 格），假台=波段 lo 固定偏移命中产台（rssi 演示梯度）。 */
#define ETM_DEMO_OFFS_N 7
static const uint32_t ETM_DEMO_OFFS[ETM_DEMO_OFFS_N] = {280, 1150, 3400, 6200, 9400, 15100, 22500}; /* kHz 偏移
                                                     * （末两档=2026-10-29 ETM 支持ALL：让 ALL@10k
                                                     * 2986 格的高位段（>15MHz）有可判读台标，
                                                     * 否则越 15000 验收图与噪底无差异） */
static const uint8_t ETM_DEMO_RSSI[ETM_DEMO_OFFS_N] = {38, 52, 26, 44, 31, 47, 35};
static uint8_t g_etmState = 0;
static uint8_t g_etmPending = 0;     /* 延迟拍（镜像命令队列） */
static uint32_t g_etmReqGen = 0;     /* 请求代际（滞留过滤镜像） */
static uint8_t g_etmPageGen = 0;     /* 提交时会话代际（接管校验镜像） */
static uint16_t g_etmCount = 0;
static uint8_t g_etmBand = 0xFF;
static uint16_t g_etmStepKhz = 0; /* 扫描步进快照（radio_etm_step 数据源，互审 P1-3 镜像） */
static RadioEtmHit g_etmTab[RADIO_ETM_MAX_N];
static uint8_t g_etmCurve[RADIO_ETM_GRID_MAX]; /* 波形镜像（真机 PSRAM 缓冲的 sim 侧；
                                                * 容量与真机写侧同源，互审 P1-2） */
static uint16_t g_etmCurveN = 0;
static uint32_t g_etmStartKhz = 0;   /* 收尾回触发频率 */
static int g_etmRemain = 0;          /* 剩余演示拍 */
static void stubEtmHitAdd(uint32_t freq, uint8_t rssi); /* 前置：tick 推进用 */
static void stubEtmFinish(void);

/* 信号曲线历史（方案 §3.1 stub：uiSimTickRadio 100ms 节流采样 + 预填钩子） */
static uint8_t g_sigRssi[600], g_sigSnr[600];
static uint16_t g_sigWr = 0, g_sigCount = 0;
static uint32_t g_sigLastMs = 0;

/* 信号瀑布（方案附录 D stub：协议镜像=命令/滞留/seeking 进度/取消恢复；
 * 行数据=每 6 拍 commit 一行伪瀑布（真机每圈一行，sim 压缩节奏出图用）） */
static bool g_wfActive = false;
static int g_wfPending = 0;
static int g_wfTickInRow = 0;
static uint8_t *g_wfBuf = NULL;      /* 惰性 malloc（行环 304×120） */
static uint16_t g_wfWr = 0, g_wfRowsN = 0;
static uint16_t g_wfRowMs = 800;     /* 假行耗时（UI 顶行标注） */
static uint32_t g_wfRows = 0;        /* 累计行数（伪数据漂移相位） */
static uint8_t g_wfSpanIdx = 1;      /* 当前档位 */
static uint8_t g_wfPendSpan = 1;     /* 待生效档位 */
static uint32_t g_wfLoKhz = 0, g_wfHiKhz = 0, g_wfCenterKhz = 0; /* 窗口导出 */
static void stubWfCommit(void);      /* 前置：uiSimTickRadio 使用 */
static bool g_wfPause = false;       /* 选频暂停（附录 F.3 镜像） */
static uint32_t g_wfLoIdx = 0;       /* 窗口头绝对索引（环绕推进用） */
static uint32_t g_wfScanIdx = 0;     /* 扫描探头网格索引（推进 g.freqKhz=指针线可见，F.6 P1-3） */
/* 档位表（Radio.cpp 不进 sim，stub 侧同值定义；Radio.h extern 声明） */
const uint16_t RADIO_WF_SPANS[RADIO_WF_SPAN_N] = {10, 20, 50, 100}; /* 附录 F：4 档（同真机） */

/* 应用监控窗口（镜像真机 wfApplyWindowLocked：radioWfWindow 纯函数+窗口导出+清帧；
 * 附录 E P1-4——stub 不镜像则 sim 对换窗类缺陷假通过） */
static void stubWfApplyWindow(uint8_t spanIdx, bool clearFrame)
{
    g_wfSpanIdx = spanIdx;
    uint16_t span = RADIO_WF_SPANS[spanIdx];
    uint32_t bandCount = radioCandidateCount(g.band, g.stepKhz);
    if (span == 0xFFFF || span > bandCount) span = (uint16_t)bandCount;
    if (!g_wfCenterKhz) g_wfCenterKhz = g.freqKhz; /* 会话中心（镜像真机 s_seekStartFreq） */
    uint32_t loIdx; uint16_t n;
    radioWfWindow(g.band, g.stepKhz, g_wfCenterKhz, span, &loIdx, &n);
    g_wfLoIdx = loIdx;
    g_wfLoKhz = loIdx * g.stepKhz + RADIO_BANDS[g.band].loKhz;
    g_wfHiKhz = (loIdx + n - 1) * g.stepKhz + RADIO_BANDS[g.band].loKhz;
    g.seekTotal = n;
    if (clearFrame) { g_wfWr = 0; g_wfRowsN = 0; }
}

/* 模拟时钟注入（sim/main.cpp 每帧调，与 lv_timer 同源）；
 * 未注入（win_main 交互窗口）时回退真实墙钟——两端各自与 LVGL tick 同源 */
static uint32_t g_simTick = 0;
static bool g_simTickSet = false;
extern "C" void uiSimSetTick(uint32_t t) { g_simTick = t; g_simTickSet = true; }
uint32_t uiMillis(void)
{
    if (!g_simTickSet)
    {
        using namespace std::chrono;
        return (uint32_t)duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    }
    return g_simTick;
}

/* BOOT 键（音量±）已于 2026-10-23 下线：GPIO0 改作物理键3
 * （docs/物理按键与全场景绑定方案.md §3.2），音量入口保留拨轮按住旋转。 */

/* 亮度/自动熄屏（PC stub：内存态） */
static uint8_t g_bright = 60;
static uint16_t g_autooff = 0;
static uint16_t g_dimsec = 0; /* 闲置变暗秒数（docs/亮度变暗方案.md；与真机 NVS disp/dimsec 同键语义） */
void uiBrightnessSet(uint8_t pct) { g_bright = pct; }
uint8_t uiBrightnessGet(void) { return g_bright; }
uint16_t uiBrightnessAutooff(void) { return g_autooff; }
void uiBrightnessAutooffSet(uint16_t s) { g_autooff = s; }
static uint8_t g_animfx = 0;
uint8_t uiAnimFx(void) { return g_animfx; }
void uiAnimFxSet(uint8_t fx) { g_animfx = fx > 1 ? 1 : fx; }
extern "C" void uiSimSetAnimFx(int fx) { g_animfx = (uint8_t)fx; }

/* 主菜单图标风格（真机 Brightness NVS "disp"/"menuicons" 的 PC 镜像；默认 1=彩色
 * 与真机出厂默认一致。ic 系审核场景经 menu_set_icons 注入其他套件时优先于本值） */
static uint8_t g_menuIcons = 1;
uint8_t uiMenuIcons(void) { return g_menuIcons; }
static uint8_t g_freqfont = 0; /* v2.17b 频率大字风格（0=经典 1=数码） */
uint8_t uiFreqFont(void) { return g_freqfont; }
static uint8_t g_simpleView = 0; /* §31 简约播放页（内存态，与真机 NVS disp/simple 同键语义） */
uint8_t uiSimpleView(void) { return g_simpleView > 1 ? (uint8_t)0 : g_simpleView; }
void uiSimpleViewSet(uint8_t v) { g_simpleView = v > 1 ? (uint8_t)1 : v; }
void uiFreqFontSet(uint8_t f) { g_freqfont = f > 5 ? 1 : f; } /* 1..5=候选字体选型期透传 */
void uiMenuIconsSet(uint8_t style) { g_menuIcons = style > 1 ? 1 : style; }
extern "C" void uiSimSetMenuIconStyle(int style) { g_menuIcons = (uint8_t)(style > 1 ? 1 : style); }

/* WiFi 模拟注入（v2.3 顶栏图标；win_main 无注入时默认关闭态） */
static uint8_t g_wifiState = 0; /* UiWifiState */
static uint8_t g_wifiLevel = 0;
static uint8_t g_wifiClients = 0;
uint8_t uiWifiState(void) { return g_wifiState; }
uint8_t uiWifiLevel(void) { return g_wifiLevel; }
uint8_t uiWifiClients(void) { return g_wifiClients; }
extern "C" void uiSimSetWifi(int state, int level, int clients)
{
    g_wifiState = (uint8_t)state;
    g_wifiLevel = (uint8_t)level;
    g_wifiClients = (uint8_t)clients;
}
extern "C" void uiSimSetTimeValid(bool v) { g.timeValid = v; }

/* v2.14 RDS 信息条三级优先链注入：valid=false 同时清 PS/RT（模拟无 RDS 电台） */
extern "C" void uiSimSetRds(bool valid)
{
    g.rdsValid = valid;
    if (!valid)
    {
        g.rdsName[0] = '\0';
        g.rdsText[0] = '\0';
    }
}

/* v2.14 顶栏时钟 NTP 规则注入：creds+clockValid 才显示真实时间，否则 00:00:00 */
static bool g_netCreds = true;
static bool g_netClockValid = true;
bool uiWifiCredsStored(void) { return g_netCreds; }
bool uiNetClockValid(void) { return g_netClockValid; }
extern "C" void uiSimSetNetClock(bool valid) { g_netClockValid = valid; }

static bool g_charging = false;
bool uiBatteryCharging(void) { return g_charging; }
extern "C" void uiSimSetCharging(bool c) { g_charging = c; }

/* ===== 电池模块 stub（Battery.cpp 绑 ADC 不入 sim；MainMenu 状态栏依赖）===== */
static uint32_t g_batMv = 3980;
static int g_batPct = 79;
static bool g_batUsb = false;
void battery_init(void) {}
void battery_sample(void) {}
uint32_t battery_mv(void) { return g_batMv; }
int32_t battery_pct(void) { return g_batPct; }
bool battery_on_usb(void) { return g_batUsb; }
bool battery_charging(void) { return g_charging; } /* MainMenu 顶带直调（Battery.h 无 extern C，C++ 链接名） */
/* battery_charging 即上方 uiBatteryCharging（同一充电判定，注入器共用 uiSimSetCharging） */
extern "C" void uiSimSetBattery(int mv, int pct, int usb)
{
    g_batMv = (uint32_t)mv;
    g_batPct = pct;
    g_batUsb = usb != 0;
}

int uiBatteryPct(void) { return g_batPct; }

/* ===== 主菜单顶带 stub（标题栏方案 §C.2/C.5；真身 Radio.cpp/NetRadio.cpp 不入 sim 链）===== */
static bool g_bgFmRun = false;
static bool g_bgNetRun = false;
static bool g_netExt = false;
bool radio_bg_running(void) { return g_bgFmRun; }
bool netradio_bg_active(void) { return g_bgNetRun; } /* sim 注入直通（真身=三条件组合；stub page_active 恒 true 组合不出「后台」演示态） */
bool netradio_ext_active(void) { return g_netExt; }  /* CastService.cpp SIM 外分支引用+bg_active 真身依赖；sim 恒由注入 */

/* ===== v2-28 WebDAV ext 接口桩（lib/WebDavUI sim 链；真身 NetRadio.cpp 不入 sim）===== */
#define NET_EXT_TAG_DLNA 0   /* v2-28（真身 NetRadio.h 不入 sim 链） */
#define NET_EXT_TAG_WEBDAV 1
uint8_t netradio_ext_owner(void) { return NET_EXT_TAG_DLNA; }
bool netradio_ext_ended_consume(int *reason) { (void)reason; return false; }
bool netradio_ext_ended_consume_tag(uint8_t tag, int *reason) { (void)tag; (void)reason; return false; }
void netradio_cmd_play_ext(const char *url, const char *title) { (void)url; (void)title; }
/* play_ext_ex 假体定义在 netStubInit 之后（需置 g_net.playState，互审 P2-G3） */
void netradio_cmd_ext_enter(void) {}
void netradio_cmd_ext_leave(void) {} /* §10：WebDavUI davDeleteCb 调用（sim 无真身任务） */
void netradio_ext_set_auth(const char *user, const char *pwd) { (void)user; (void)pwd; }
static uint8_t g_wifiGState = 2;  /* 0=OFF 1=DISCONNECTED 2=CONNECTED */
static uint8_t g_wifiGLevel = 3;
static char g_wifiGIp[16] = "";   /* 主菜单右下角 IP（wifimenu 已连场景注入） */
uint8_t uiWifiStateGlobal(void) { return g_wifiGState; }
uint8_t uiWifiLevelGlobal(void) { return g_wifiGState == 2 ? g_wifiGLevel : 0; }
void uiWifiIpGlobal(char *out, int cap) { snprintf(out, (size_t)cap, "%s", g_wifiGIp); }
static uint32_t g_memIntK = 96, g_memPsK = 3096;
uint32_t uiMemInternalK(void) { return g_memIntK; }
uint32_t uiMemPsramK(void) { return g_memPsK; }
bool uiBatteryValid(void) { return g_batMv != 0; }
bool uiBatteryOnUsb(void) { return g_batUsb; }
extern "C" void uiSimSetWifiGlobal(int st, int lv)
{
    g_wifiGState = (uint8_t)st;
    g_wifiGLevel = (uint8_t)lv;
    /* 已连态缺省带 IP（右下角显示 2026-11-15，取真机现值 192.168.68.103 逼真）；
     * 未连/关态清空=隐藏 */
    if (g_wifiGState == 2 && !g_wifiGIp[0])
        snprintf(g_wifiGIp, sizeof(g_wifiGIp), "%s", "192.168.68.103");
    else if (g_wifiGState != 2)
        g_wifiGIp[0] = 0;
}
extern "C" void uiSimSetMem(int intK, int psK) { g_memIntK = (uint32_t)intK; g_memPsK = (uint32_t)psK; }
extern "C" void uiSimSetBgTasks(int fm, int net, int ext)
{
    g_bgFmRun = fm != 0;
    g_bgNetRun = net != 0;
    g_netExt = ext != 0;
}

/* ===== 音量真源 stub（VolumeMap.cpp 依赖 NVS/FreeRTOS 不入 sim）=====
 * 分源独立控制方案 §5：行为对齐真机四契约——统一=单值共享（两端同页同步可演示）、
 * 独立=分槽、首拆=等效响度折算播种（防暴音语义与真机一致）、trim 旁路（eff 口径） */
static uint8_t g_volGlobal = 15;
static uint8_t g_mode = 0;   /* VOLMAP_MODE_UNIFIED */
static uint8_t g_volR = 15, g_volN = 15;
static uint8_t g_seeded = 0;
/* 网收响度 trim（先于播种函数声明——set_mode 折算引用；初值=出厂缺省 −9dB，
 * 设置页「响度设置」弹窗走查全链可出图——响度对齐方案 §5） */
static int8_t g_netTrimDb = -9; /* VOLMAP_NET_TRIM_DB */
void volmap_init(void) {}
uint8_t volmap_mode(void) { return g_mode; }
void volmap_set_mode(uint8_t m)
{
    m = (m == 1) ? 1 : 0;
    if (m == g_mode) return; /* 幂等契约（对齐真机互审 P3-1） */
    if (m == 1 && g_seeded == 0)
    {
        g_volR = g_volGlobal;
        g_volN = volmap_split_seed_net(g_volGlobal, g_netTrimDb);
        g_seeded = 1;
    }
    g_mode = m;
}
uint8_t volmap_get_radio(void) { return g_mode ? g_volR : g_volGlobal; }
uint8_t volmap_get_net(void) { return g_mode ? g_volN : g_volGlobal; }
void volmap_notify_radio(uint8_t v)
{
    if (v > 31) v = 31;
    if (g_mode) g_volR = v; else g_volGlobal = v;
}
void volmap_notify_net(uint8_t v)
{
    if (v > 31) v = 31;
    if (g_mode) g_volN = v; else g_volGlobal = v;
}
void volmap_flush(void) {}

int8_t volmap_net_trim(void) { return g_netTrimDb; }
float volmap_net_trim_eff_db(void) { return volmap_eff_trim_db(g_mode, (float)g_netTrimDb); }
void volmap_set_net_trim(int8_t db)
{
    if (db > 0) db = 0;
    if (db < -30) db = -30; /* v2：下限随 VOLMAP_NET_TRIM_MIN 扩展 */
    g_netTrimDb = db;
}

/* 亮度/自动熄屏真实 API stub（Brightness.cpp 不入 sim；SettingsUI 直连真实头文件，
 * 与上方 uiBrightness* 别名同源——互审 P1：只 stub 别名会链接失败） */
static bool g_blOff = false; /* 熄屏态镜像（uiSimSetBlOff 注入，§10 守卫测试） */
static int g_blWakeCnt = 0;  /* 唤醒计数（stderr 打点供脚本断言"确实唤醒"，互审 P2-3） */
void brightness_init(void) {}
void brightness_set(uint8_t pct) { uiBrightnessSet(pct); }
void brightness_apply(uint8_t pct) { uiBrightnessSet(pct); }
uint8_t brightness_get(void) { return uiBrightnessGet(); }
void brightness_set_autooff(uint16_t seconds) { uiBrightnessAutooffSet(seconds); }
uint16_t brightness_get_autooff(void) { return uiBrightnessAutooff(); }
void brightness_set_dimsec(uint16_t seconds) { g_dimsec = seconds; }
uint16_t brightness_get_dimsec(void) { return g_dimsec; }
bool brightness_activity_ping(void)
{
    if (g_blOff)
    {
        g_blOff = false;
        g_blWakeCnt++;
        fprintf(stderr, "[bl-stub] woke #%d\n", g_blWakeCnt);
        fflush(stderr);
        return true;
    }
    return false;
}
bool brightness_is_off(void) { return g_blOff; }
/* 熄屏抑制 stub（§17 v1.5；Brightness.cpp 不入 sim）：仅此一处定义（先例教训：
 * brightness_activity_ping 曾两 stub 重复定义）——值变才打探针，与真机幂等口径一致 */
static bool g_blSuppress = false;
void brightness_suppress_autooff(bool on)
{
    if (g_blSuppress == on)
        return;
    g_blSuppress = on;
    fprintf(stderr, "[bl-stub] suppress %s\n", on ? "on" : "off");
    fflush(stderr);
}
bool brightness_autooff_suppressed(void) { return g_blSuppress; }
void brightness_autooff_tick(void) {}
extern "C" void uiSimSetBlOff(int v) { g_blOff = v != 0; } /* 场景注入：熄屏态直设 */
uint8_t disp_animfx(void) { return uiAnimFx(); }
void disp_set_animfx(uint8_t fx) { uiAnimFxSet(fx); }

/* 定时休眠 stub（SleepTimer.cpp 依赖 esp_sleep/rtc_io/lvgl 不入 sim）：
 * 内存态 armed/minutes，UI 的星标/toast 路径可完整出图；'Z' 路径只打日志 */
static bool g_sleepArmed = false;
static uint16_t g_sleepMin = 0;
static uint32_t g_sleepEvtSeq = 0;
static char g_sleepEvtText[32] = "";
static void sleepStubEvent(const char *txt)
{
    snprintf(g_sleepEvtText, sizeof(g_sleepEvtText), "%s", txt);
    g_sleepEvtSeq++;
}
uint8_t disp_freqfont(void) { return uiFreqFont(); } /* v2.17b 预偏假体：内存态，与真机 NVS 同键语义 */
void disp_set_freqfont(uint8_t f) { uiFreqFontSet(f); }

/* 开机默认页（真机 Brightness NVS "disp"/"bootpage" 的 PC 镜像；docs/开机默认方案.md）：
 * 0=主菜单（默认）/1=日历天气/2=收音机/3=网络收音机，>3 脏值按 0（与真机同守卫） */
uint8_t disp_netradio(void); /* 前向引用（实现在下方镜像段；bootpage 钳 0 依赖） */
static uint8_t g_bootPage = 0;
uint8_t disp_bootpage(void)
{
    if (g_bootPage > 3) return 0;
    if (g_bootPage == 3 && !disp_netradio()) return 0; /* 网收开关关钳 0（真机同款，六项优化 §B） */
    return g_bootPage;
}
void disp_set_bootpage(uint8_t v)
{
    if (v > 3) v = 0;
    g_bootPage = v;
    fprintf(stderr, "[BOOTPAGE-STUB] set %u\n", (unsigned)v);
}
extern "C" void uiSimSetBootPage(int v) { g_bootPage = (uint8_t)(v > 3 ? 0 : v); }

/* 网收功能开关（真机 Brightness NVS "disp"/"netradio" 的 PC 镜像；默认 1=开，
 * 全部既有场景零破坏；六项优化方案 §B） */
static uint8_t g_netRadioEn = 1;
uint8_t disp_netradio(void) { return g_netRadioEn; }

static uint8_t g_bandMenu = 2; /* §17.23 波段菜单样式镜像（0=轮盘 1=条带 2=自动默认） */
bool netradio_task_running(void) { return true; } /* §7.13 刀3：sim 恒真=自愈短路（降级分支 sim 不可达，互审 P2-6 零变化） */
uint8_t disp_bandmenu(void) { return g_bandMenu > 2 ? 2 : g_bandMenu; }
void disp_set_bandmenu(uint8_t v) { g_bandMenu = v > 2 ? 2 : v; }
void uiSimSetBandMenu(uint8_t v) { g_bandMenu = v > 2 ? 2 : v; } /* sim 场景注入 */

/* 调试信息开关（真机 Brightness NVS "disp"/"dbgmem" 的 PC 镜像；默认 0=关，2026-11-03）：
 * 注意 sim 的 brightness_init 是空桩，改镜像不会自动建浮窗——场景需再调
 * uiMemOverlaySetEnabled()（真机开机由 main.cpp 按此值建窗）。 */
static uint8_t g_dbgMem = 0;
uint8_t disp_dbgmem(void) { return g_dbgMem > 1 ? 0 : g_dbgMem; }
void disp_set_dbgmem(uint8_t en) { g_dbgMem = en > 1 ? 0 : en; }
extern "C" void uiSimSetDbgMem(int on) { g_dbgMem = on ? 1 : 0; }
/* 无线功率档位镜像（真机 Brightness NVS "disp"/"wifipwr" 的 PC 镜像；docs/无线功率设置方案.md v1.1）：
 * 0=高(默认)/1=中/2=低，>2 脏值钳 0（与真机同守卫）；sim 无射频，wifiTxPowerApply 在
 * wifi_prov_stub 为空桩 */
static uint8_t g_wifiPwr = 0;
uint8_t disp_wifipwr(void) { return g_wifiPwr > 2 ? 0 : g_wifiPwr; }
void disp_set_wifipwr(uint8_t v) { g_wifiPwr = v > 2 ? 0 : v; }
extern "C" void uiSimSetWifiPwr(int v) { g_wifiPwr = v > 2 ? 0 : (uint8_t)v; }

/* 远程控制开关（真机 Brightness NVS "disp"/"rc" 的 PC 镜像；docs/远程控制方案.md v1.2）：
 * 0=关（默认）/1=开；sim 无 WiFi/任务栈，rc_apply_enabled 只翻镜像（真机=置
 * WIFI_HOLD_RC+建 rcTask/执行器 timer）。场景注态走 uiSimSetRc 同款 */
static uint8_t g_rcEn = 0;
uint8_t disp_rc(void) { return g_rcEn > 1 ? 0 : g_rcEn; }
void disp_set_rc(uint8_t en) { g_rcEn = en > 1 ? 0 : en; }
void rc_apply_enabled(bool en) /* 真机 lib/RemoteCtl 不入 sim 编译，同签名空桩 */
{
    g_rcEn = en ? 1 : 0;
    fprintf(stderr, "[RC-STUB] apply %d（sim 无服务体，仅镜像）\n", (int)g_rcEn);
}
extern "C" void uiSimSetRc(int en) { g_rcEn = en ? 1 : 0; }

/* 功放模式镜像（真机 Brightness NVS "disp"/"ampmode" 的 PC 镜像；docs/功放AB-D模式控制方案.md v2/§11）：
 * 0=D类（默认）/1=A/B类/2=自动（FM 域→AB、5102 路径→D），>2 脏值钳 0（与真机同守卫）；
 * sim 无真机功放，rt 影子与存储同值 */
static uint8_t g_ampMode = 0;
uint8_t disp_ampmode(void) { return g_ampMode > 2 ? 0 : g_ampMode; }
void disp_set_ampmode(uint8_t v) { g_ampMode = v > 2 ? 0 : v; }
uint8_t disp_ampmode_rt(void) { return g_ampMode > 2 ? 0 : g_ampMode; }
extern "C" void uiSimSetAmpMode(int v) { g_ampMode = v > 2 ? 0 : (uint8_t)v; }
void disp_set_netradio(uint8_t en) { g_netRadioEn = en ? 1 : 0; }
extern "C" void uiSimSetNetRadio(int en) { g_netRadioEn = en ? 1 : 0; }
uint8_t uiNetRadioEnabled(void) { return disp_netradio(); } /* RadioUiHw.h 模拟侧声明（MainMenu/轮盘读） */

/* 时钟页视图记忆（真机 Brightness NVS "disp"/"clkview" 的 PC 镜像；日历天气方案 §16 v1.4.3）：
 * 0=翻页（默认）/1=段码，>1 脏值钳 0（与真机同守卫）；场景经真实点击链写入同款 */
static uint8_t g_clkView = 0;
uint8_t disp_clkview(void) { return g_clkView > 1 ? (uint8_t)0 : g_clkView; }
void disp_set_clkview(uint8_t v)
{
    g_clkView = v > 1 ? (uint8_t)0 : v;
    fprintf(stderr, "[CLKVIEW-STUB] set %u\n", (unsigned)g_clkView);
}

/* UI 字体大小（真机 Brightness NVS "disp"/"uifont" 的 PC 镜像；docs/字体大小切换方案.md）：
 * 0=标准 / 1=大字，脏值钳制与真机同守卫；bigfont 系场景经 uiSimSetFontBig 直设 */
static uint8_t g_uiFont = 0;
uint8_t disp_uifont(void) { return g_uiFont > 1 ? (uint8_t)0 : g_uiFont; }
void disp_set_uifont(uint8_t v) { g_uiFont = v > 1 ? (uint8_t)1 : v; }
uint8_t disp_simpleview(void) { return uiSimpleView(); } /* §31 预偏假体：内存态，与真机 NVS 同键语义 */
void disp_set_simpleview(uint8_t v) { uiSimpleViewSet(v); }
extern "C" void uiSimSetFontBig(int v) { g_uiFont = (uint8_t)(v ? 1 : 0); }

/* 拨轮格数（真机 Brightness NVS "disp"/"dialdet" 的 PC 镜像；docs/设置菜单扩展与全局
 * 音量方案.md §拨轮格数）：0=15格原装（4计数/格，默认）/ 1=30格半周期（2计数/格），
 * 脏值钳制与真机同守卫；sim 不跑硬件解码链，uiDialDetSet 仅日志供场景对账 */
static uint8_t g_dialDet = 0;
static uint8_t g_skin = 0; /* UI 皮肤（真机 NVS disp/skin 的 PC 镜像；风格统一方案 §4.5；
                            * sim 放宽到 0..9：id4..9=LCD 单色草稿肤，真机 NVS 仍钳 0..3） */
uint8_t disp_skin(void) { return g_skin > 9 ? (uint8_t)0 : g_skin; }
void disp_set_skin(uint8_t v) { g_skin = v > 9 ? (uint8_t)0 : v; }
uint8_t disp_dialdet(void) { return g_dialDet > 1 ? (uint8_t)0 : g_dialDet; }
void disp_set_dialdet(uint8_t v) { g_dialDet = v > 1 ? (uint8_t)0 : v; }
void uiDialDetSet(uint8_t v) { fprintf(stderr, "[DIALDET-STUB] set %u\n", (unsigned)v); }
void sleep_timer_init(void) {}
void sleep_timer_set_minutes(uint16_t minutes)
{
    if (minutes == 0) { sleep_timer_cancel(); return; }
    g_sleepArmed = true;
    g_sleepMin = minutes;
    fprintf(stderr, "[SLEEP-STUB] armed: %u min\n", (unsigned)minutes);
}
void sleep_timer_cancel(void)
{
    if (g_sleepArmed) fprintf(stderr, "[SLEEP-STUB] cancelled\n");
    g_sleepArmed = false;
    g_sleepMin = 0;
}
bool sleep_timer_armed(void) { return g_sleepArmed; }
uint16_t sleep_timer_minutes(void) { return g_sleepMin; }
uint32_t sleep_timer_remaining_sec(void) { return 0; }
void sleep_timer_tick(void) {}
uint32_t sleep_timer_event_seq(void) { return g_sleepEvtSeq; }
const char *sleep_timer_event_text(void) { return g_sleepEvtText; }
void sleep_timer_debug_set_seconds(uint16_t seconds)
{
    if (seconds == 0) { sleep_timer_cancel(); return; }
    g_sleepArmed = true;
    g_sleepMin = 1;
    fprintf(stderr, "[SLEEP-STUB] debug set %us (1 min tier)\n", (unsigned)seconds);
}
void sleep_timer_debug_enter_now(void)
{
    fprintf(stderr, "[SLEEP-STUB] enter now (no-op on PC)\n");
    sleepStubEvent("休眠未就绪,60s后重试"); /* PC 验证休眠页轮询/toast 路径（互审 P1-3） */
}

void radio_init(void)
{
    g = {};
    g.ready = true;
    g.band = BAND_VHF;
    g.mod = MOD_FM;
    g.freqKhz = 97400;
    g.stepKhz = 100;
    g.gainAgc = true; /* 自由值方案：缺省 AGC 开对齐真机（零初始化会落 false=手动，sim 出图全变「ATT0」错口径） */
    g.volume = 15; /* 全局音量 0-31（方案 §3.7） */
    g.searchMode = SM_AUTO;
    g.presetIdx = 0;
    g.timeValid = true;
    g.hour = 10;
    g.minute = 28;
    g.rdsValid = true;
    strncpy(g.rdsName, "保定燕赵之声", sizeof(g.rdsName) - 1);
    g.rdsName[sizeof(g.rdsName) - 1] = '\0';
    /* v2.14：伪造 RadioText 长文本（14px 下实测 >316px 触发跑马灯；汉字须在字体子集） */
    strncpy(g.rdsText, "保定燕赵之声 News: Traffic Report 08:30 FM98.2MHz",
            sizeof(g.rdsText) - 1);
    g.rdsText[sizeof(g.rdsText) - 1] = '\0';
    g.stereo = true;
    fprintf(stderr, "[stub] radio_init: ready=%d band=%u mod=%u freq=%lu step=%u\n",
            (int)g.ready, g.band, g.mod, (unsigned long)g.freqKhz, g.stepKhz);
}

bool radio_ready(void) { return g.ready; }
bool radio_powered(void) { return g.ready; } /* sim：就绪=上电（真机为独立 SI4732 上电位，ETM 双门用） */
bool radio_ssb_ready(void) { return g_ssbReady; }
bool radio_ssb_enabled(void) { return true; } /* stub：patch 数据恒可用（与真机能力口径一致） */
extern "C" void uiSimSetReady(bool r) { g.ready = r; } /* v2.13 未就绪场景 */

/* 搜台阈值（六项优化方案 §A）：内存镜像（真机 NVS radio/sk* 四键同语义）；
 * 定义前置（radio_get_status 快照引用） */
static RadioSeekThr g_seekThr = RADIO_SEEK_THR_DEFAULT;

void radio_get_status(RadioStatus *out)
{
    if (!out) return;
    *out = g;
    out->region = g_regionVal; /* §28：聚合零初始化 region=0 非法，读出口恒对齐地区值 */
    out->regionVer = g_regionVer;
    out->seekThr[0] = g_seekThr.fmRssi; /* 搜台阈值镜像（六项优化方案 §A） */
    out->seekThr[1] = g_seekThr.fmSnr;
    out->seekThr[2] = g_seekThr.amRssi;
    out->seekThr[3] = g_seekThr.amSnr;
    /* 模拟信号抖动 */
    static uint32_t tick = 0;
    out->rssi = g_rssiBase - (tick % 5);
    /* v2.11：SNR 随信号强度模拟（原固定 12±，弱信号场景 SNR 不变——LED 条段数无从体现） */
    out->snr = (g_rssiBase >= 25) ? (12 - (tick % 4)) : (g_rssiBase / 2 - (tick % 3));
    if (out->snr < 0) out->snr = 0;
    out->stereo = (g.mod == MOD_FM) && (out->rssi >= 25);
    tick++;
}

extern "C" void uiSimSetRssiBase(int v) { g_rssiBase = v; }
extern "C" void uiSimSetSsbReady(bool r) { g_ssbReady = r; }
extern "C" void uiSimSetPreset(int band, int slot, uint32_t khz)
{
    /* §30.3：跳槽预置表注入（徽章序号/槽号口径分辨出图；khz=0 清槽） */
    if (band < 0 || band >= BAND_COUNT || slot < 1 || slot > RADIO_PRESET_N) return;
    g_presets[band][slot - 1] = khz;
    g.presetVer++;
}

/* 页面生命周期（v2.6：代际计数，与真机协议对齐） */
static uint32_t g_pageGenLocal = 0;
static bool g_bgRadio = false;     /* §30.2 前置：page_enter 恢复用（运行位） */
static bool g_bgRadioPref = false; /* §30.2：后台偏好镜像（真机=NVS radio/bgplay 键语义） */
uint32_t radio_cmd_page_enter(void)
{
    g_pageGen++;
    g_pageActive = true;
    g_seekCancelGen = g_seekReqGen; /* 新会话覆盖旧请求 */
    g_bgRadio = g_bgRadioPref;      /* §30.2：进页恢复用户后台偏好（对齐真机 radio_cmd_page_enter） */
    g_sigWr = 0;   /* 曲线缓冲清零（方案 §3.1：进页重新积累） */
    g_sigCount = 0;
    return g_pageGen;
}
void radio_cmd_page_leave(uint32_t gen)
{
    (void)gen;
    g_pageActive = false;
    if (g.seeking && g_seekStartKhz) g.freqKhz = g_seekStartKhz; /* 镜像 SC_PAGE：页面失效回起始 */
    stubSeekFinish(false); /* 离页收尾扫描 */
}

uint32_t radio_get_preset(uint8_t band, int idx)
{
    if (band >= BAND_COUNT || idx < 1 || idx > RADIO_PRESET_N) return 0;
    return g_presets[band][idx - 1];
}

int radio_preset_find_by_freq(uint8_t band, uint32_t freqKhz) /* 批2：stub 同款（单锁在真机侧） */
{
    if (band >= BAND_COUNT || freqKhz == 0) return 0;
    for (int p = 0; p < RADIO_PRESET_N; p++)
        if (g_presets[band][p] == freqKhz) return p + 1;
    return 0;
}

int radio_get_preset_count(uint8_t band)
{
    if (band >= BAND_COUNT) return 0;
    int n = 0;
    for (int p = 0; p < RADIO_PRESET_N; p++)
        if (g_presets[band][p] != 0) n++;
    return n;
}

/* ===== 分步扫描模拟（v2.6 协议加固）=====
 * 真机协议 bug 教训：旧 stub 的 seek 是即时假实现，完全绕过会话代际协议，
 * Radio.cpp 的 token 误用（seekReqGen 当 pageGen）在 PC 不可见。
 * 现模拟真机协议：页面代际计数 + seek 请求/取消代际 + 扫描异步多拍生效（seeking 持续
 * 数拍供 UI 闪烁/取消路径真测），与 Radio.cpp 的校验语义对齐 */
static void stubSeekFinish(bool storeStation)
{
    fprintf(stderr, "[stub] seekFinish store=%d etmIdx=%lu etmSt=%u t=%lu\n",
            (int)storeStation, (unsigned long)g_etmScanIdx,
            (unsigned)g_etmState, (unsigned long)uiMillis());
    g.seeking = false;
    g_seekRemain = 0;
    if (g_etmState == 1) /* ETM 扫描被收编（接管/取消）：转 done（保已产台，镜像真机 seekFinish 门） */
    {
        g_etmState = 2;
        g_etmRemain = 0;
    }
    /* 互审 §40 P1-4：对齐真机 seekFinish 口径——自然完成（stop/round，storeStation=true）
     * completed=true；取消/离页（storeStation=false）completed=false。
     * §40 R1 下降沿判据依赖此字段，sim 曾恒 true=autoscan 取消场景假阳性源 */
    g.seekCompleted = storeStation;
    if (storeStation && g_seekAuto && g_autoDemoStore) /* §40：开关同时管收尾存台（seekauto0 全链零存台取证） */
    {
        for (int p = 0; p < RADIO_PRESET_N; p++)
            if (g_presets[g.band][p] == 0)
            {
                g_presets[g.band][p] = g.freqKhz;
                g.presetIdx = (int8_t)(p + 1);
                g.autoscanFound++; /* §25 演示 */
                g.presetVer++;
                break;
            }
    }
}

/* 每帧拍进（sim main 循环调用：模拟 radio 任务消费） */
extern "C" void uiSimTickRadio(void)
{
    /* 曲线采样（真机口径 100ms 节流；非扫描才记——方案 §3.1 采样门） */
    if (!g.seeking && (uiMillis() - g_sigLastMs) >= 100)
    {
        g_sigLastMs = uiMillis();
        int r = g_rssiBase - (int)(g_sigWr % 5);
        g_sigRssi[g_sigWr] = (uint8_t)(r < 0 ? 0 : (r > 127 ? 127 : r));
        int s = (g_rssiBase >= 25) ? 12 - (int)(g_sigWr % 4) : g_rssiBase / 2;
        g_sigSnr[g_sigWr] = (uint8_t)(s < 0 ? 0 : (s > 127 ? 127 : s));
        g_sigWr = (uint16_t)((g_sigWr + 1) % 600);
        if (g_sigCount < 600) g_sigCount++;
    }
    /* ETM 扫描推进（恢复方案 §4.4 镜像）：生效延迟拍→波段头起扫→逐拍 3 格推进+假台产出→
     * 到尾 done（stubSeekFinish(false) 口径收尾回起始频率） */
    if (g_etmPending > 0 && --g_etmPending == 0)
    {
        if (g_etmReqGen <= g_seekCancelGen) { g_etmState = 0; return; } /* 滞留二次校验 */
        if (g_pageGen != g_etmPageGen) { g_etmState = 3; return; } /* 会话已换：failed（P0-4 镜像） */
        g_etmState = 1;
        g_etmCount = 0;
        g_etmBand = g.band;
        g_etmStepKhz = g.stepKhz; /* 扫描步进快照（真机互审 P1-3 镜像） */
        g_etmCurveN = 0;
        memset(g_etmCurve, 0, sizeof(g_etmCurve)); /* 波形清零（镜像真机 etmStart） */
        g_etmStartKhz = g.freqKhz;
        g.seeking = true;
        g.seekAuto = false;
        g.seekCompleted = false;
        g.seekTotal = radioCandidateCount(g.band, g.stepKhz);
        g.seekDone = 0;
        g.freqKhz = RADIO_BANDS[g.band].loKhz; /* fromLo 波段头起（真机 seekStart fromLo 镜像） */
        g_etmScanIdx = 0;
        g_etmRemain = (g.seekTotal + 2) / 3; /* 1 拍 3 格 */
        g.rdsValid = false;
        g.rdsName[0] = '\0';
        g.rdsText[0] = '\0';
        fprintf(stderr, "[stub] etm begin band=%u total=%u\n", (unsigned)g.band, (unsigned)g.seekTotal);
        fflush(stderr);
    }
    else if (g_etmState == 1 && g.seeking)
    {
        uint32_t cnt = radioCandidateCount(g.band, g.stepKhz);
        for (int k = 0; k < 3 && g_etmScanIdx < cnt; k++, g_etmScanIdx++) /* 1 拍 3 格 */
        {
            uint32_t f = radioIndexToFreq(g.band, g.stepKhz, g_etmScanIdx);
            g.freqKhz = f; /* 探头跟随（波形探头竖线数据源） */
            uint32_t off = f - RADIO_BANDS[g.band].loKhz;
            /* 波形写点（镜像真机 etmCurvePut）：假台格=演示 RSSI，其余=噪底锯齿 */
            uint8_t rv = 4 + (uint8_t)(g_etmScanIdx % 5);
            for (int j = 0; j < ETM_DEMO_OFFS_N; j++)
            {
                if (off == ETM_DEMO_OFFS[j] - (ETM_DEMO_OFFS[j] % g.stepKhz))
                {
                    stubEtmHitAdd(f, ETM_DEMO_RSSI[j]);
                    rv = ETM_DEMO_RSSI[j]; /* 假台峰（波形亮标位） */
                }
            }
            if (g_etmScanIdx < RADIO_ETM_GRID_MAX)
            {
                g_etmCurve[g_etmScanIdx] = rv;
                if ((uint16_t)(g_etmScanIdx + 1) > g_etmCurveN)
                    g_etmCurveN = (uint16_t)(g_etmScanIdx + 1);
            }
        }
        g.seekDone = (uint16_t)g_etmScanIdx;
        if (g_etmScanIdx >= 140)
            fprintf(stderr, "[stub] etm tick idx=%lu remain=%d seeking=%d st=%d\n",
                    (unsigned long)g_etmScanIdx, g_etmRemain,
                    (int)g.seeking, (unsigned)g_etmState);
        g_etmRemain--;
        if (g_etmRemain <= 0 || g_etmScanIdx >= cnt)
            stubEtmFinish();
    }
    else if (g_wfPending > 0 && --g_wfPending == 0)
    {
        if (g_seekReqGen <= g_seekCancelGen) return; /* 滞留守卫（真机 processCommand 同判定） */
        g_wfActive = true;
        g.seeking = true;
        stubWfApplyWindow(g_wfPendSpan, true); /* 监控窗口（清帧+记 loIdx） */
        g_wfScanIdx = g_wfLoIdx; /* 窗口头起扫（镜像真机 s_seekIdx=loIdx） */
        g_wfTickInRow = 0;
        g.rdsValid = false;
        g.rdsName[0] = '\0';
        g.rdsText[0] = '\0';
    }
    else if (g_wfActive && !g_wfPause)
    {
        g_wfTickInRow++;
        /* 探头推进（F.6 P1-3 镜像：窗口基址环绕→g.freqKhz 跟随=指针线/顶行频率可见） */
        g_wfScanIdx = radioWfNextIdx(g_wfLoIdx, g.seekTotal ? g.seekTotal : 1, g_wfScanIdx);
        g.freqKhz = radioIndexToFreq(g.band, g.stepKhz, g_wfScanIdx);
        g.seekDone = (uint16_t)(g.seekTotal * (g_wfTickInRow % 6) / 6); /* 圈内进度往复（演示） */
        if (g_wfTickInRow % 6 == 0) stubWfCommit();
    }
    else if (g_wfActive && g_wfPause)
    {
        /* 暂停态（F.6 P0-1 镜像）：不推进；取消即时评估（stub 单线程简化=cancel 即 finish） */
    }
    else if (g_seekPending > 0 && --g_seekPending == 0)
    {
        /* 扫描生效：token 校验语义与真机一致（pageGen 匹配才启动） */
        g.seeking = true;
        g.seekAuto = g_seekAuto; /* §25 镜像 */
        g.autoscanFound = 0;
        g.seekCompleted = false;
        g.seekTotal = radioCandidateCount(g.band, g.stepKhz);
        g.seekDone = g.seekTotal / 2;
        g_seekStartKhz = g.freqKhz; /* 镜像真机 s_seekStartFreq（§35 E2=C1：收尾回触发频率） */
        /* §35 镜像：autoscan 起点=波段头（真机 seekStart fromLo 分支）；演示节奏仍
         * 每拍 5 格上行（不镜像逐点环绕——真机已无环绕） */
        uint32_t origin = g_seekAuto ? RADIO_BANDS[g.band].loKhz : g.freqKhz;
        if (g_seekAuto)
            fprintf(stderr, "[stub] autoscan start @%lu (trigger %lu)\n",
                    (unsigned long)RADIO_BANDS[g.band].loKhz, (unsigned long)g_seekStartKhz);
        uint32_t step = g.stepKhz * (g_seekUp ? 5 : 3);
        g.freqKhz = radioAlignDown(g.band, g.stepKhz,
                                   origin + (g_seekUp ? step : 0u - step));
        /* §36：官方算法闩锁（生效点=下一次起扫；SSB 域谓词强制自研镜像真机）。
         * 官方=芯片自主扫更快（演示节奏缩短；cancel/存台/收尾链与自研同款走查） */
        g_seekLib = radioSeekAlgoEffective(g_seekAlgo, g.mod) == RADIO_SEEK_ALGO_LIB;
        g_seekRemain = g_seekLib ? (g_seekAuto ? 24 : 16) : (g_seekAuto ? 40 : 30);
        if (g_seekLib)
            fprintf(stderr, "[stub] lib seek algo=%u mod=%u autoscan=%d\n",
                    g_seekAlgo, g.mod, g_seekAuto);
        /* 对齐真机：扫描首步 tune→rdsClear（扫描中 RDS 条清空） */
        g.rdsValid = false;
        g.rdsName[0] = '\0';
        g.rdsText[0] = '\0';
    }
    else if (g.seeking)
    {
        /* §37 镜像：扫描期 freqKhz/seekDone 逐拍推进（互审 P1-2：真机 READFREQ 全程
         * 跟随，进度文案数据源；步长 1 格、出波段界环绕——镜像真机芯片环绕/围栏） */
        uint32_t cnt = radioCandidateCount(g.band, g.stepKhz);
        uint32_t ci = radioFreqToIndex(g.band, g.stepKhz, g.freqKhz);
        uint32_t si = radioFreqToIndex(g.band, g.stepKhz, g_seekStartKhz ? g_seekStartKhz : g.freqKhz);
        ci = (g_seekUp ? ci + 1 : ci + cnt - 1) % cnt;
        g.freqKhz = radioIndexToFreq(g.band, g.stepKhz, ci);
        g.seekDone = (uint16_t)radioSeekSweepPos(g_seekUp, ci, si, cnt);
        if (--g_seekRemain <= 0)
        {
            stubSeekFinish(true);
            if (g_seekAuto) /* §35 镜像 C1：自然完成收尾回触发频率（finish 后改，防演示存台收走） */
            {
                g.freqKhz = g_seekStartKhz;
                fprintf(stderr, "[stub] autoscan round -> @%lu\n", (unsigned long)g.freqKhz);
            }
        }
    }
    /* §25 演示：autoscan 扫描期按拍存台（真机 autoscanStore 实时存；sim 压缩节奏
     * 演出「已发现 N 台」跳动+刻度黄点渐现+列表 ver 重建） */
    if (g.seeking && g_seekAuto)
    {
        static int s_demoTick = 0;
        if (g_autoDemoStore && ++s_demoTick % 4 == 0 && g.autoscanFound < 6)
        {
            for (int p = 0; p < RADIO_PRESET_N; p++)
                if (g_presets[g.band][p] == 0)
                {
                    g_presets[g.band][p] = g.freqKhz;
                    g.autoscanFound++;
                    g.presetVer++;
                    break;
                }
        }
    }
}

void radio_cmd_tune(uint8_t band, uint32_t freqKhz)
{
    if (band == g.band)
    {
        g.freqKhz = freqKhz;
        /* ETM 预听切台后 RDS 恢复模拟（真机=切台数秒重新解码 PS；stub 立即同步，
         * 桩名沿用 v2.14「保定燕赵之声」——底行台名显示链验证数据源） */
        g.rdsValid = true;
        strncpy(g.rdsName, "保定燕赵之声", sizeof(g.rdsName) - 1);
        g.rdsName[sizeof(g.rdsName) - 1] = '\0';
    }
}
void radio_cmd_seek(bool up)
{
    if (!g_pageActive) return;
    g_seekReqGen++;
    if (g_seekReqGen <= g_seekCancelGen) return; /* 滞留请求（与真机判定一致） */
    g_seekUp = up;
    g_seekAuto = false;
    g_seekPending = 2; /* 异步延迟 2 拍 */
}
void radio_cmd_autoscan(void)
{
    if (!g_pageActive) return;
    g_seekReqGen++;
    g_seekUp = true;
    g_seekAuto = true;
    g_seekPending = 2;
}
void radio_cmd_seek_cancel(void)
{
    g_seekCancelGen = g_seekReqGen; /* 覆盖一切已发出请求（真机语义） */
    g_etmPending = 0; /* 清在途 ETM 请求（历史 G.9：取消清 pending；恢复互审 P1-12） */
    g_wfActive = false; /* 瀑布取消=真机 seekFinish 同款退出（帧保留） */
    g_wfPause = false;
    stubSeekFinish(false);
}

/* ===== §36 搜台算法双引擎（直写镜像；sim 无 NVS 不持久化） ===== */
uint8_t radio_seek_algo_get(void) { return g_seekAlgo; }
void radio_cmd_seek_algo(uint8_t algo)
{
    g_seekAlgo = (algo == RADIO_SEEK_ALGO_LIB) ? RADIO_SEEK_ALGO_LIB : RADIO_SEEK_ALGO_CUSTOM;
}

/* ===== ETM 扫频镜像 API（恢复方案 §4.4；协议保真——延迟拍+接管+代际，禁即时假实现） ===== */

static void stubEtmHitAdd(uint32_t freq, uint8_t rssi)
{
    if (g_etmCount >= RADIO_ETM_MAX_N) return;
    for (uint16_t i = 0; i < g_etmCount; i++)
        if (g_etmTab[i].freqKhz == freq) return; /* 去重镜像 */
    g_etmTab[g_etmCount].freqKhz = freq;
    g_etmTab[g_etmCount].rssi = rssi;
    g_etmTab[g_etmCount].snr = (uint8_t)(rssi / 3);
    g_etmCount++;
}

static void stubEtmFinish(void)
{
    g.seeking = false;
    g_etmState = 2; /* done（取消也保已闭合结果——真机 seekFinish 门同语义） */
    g_etmRemain = 0;
    g.freqKhz = g_etmStartKhz;
    g.seekCompleted = false; /* why="etm" 使 completed=false（真机口径镜像） */
    fprintf(stderr, "[stub] etm done n=%u band=%u\n", (unsigned)g_etmCount, (unsigned)g_etmBand);
    fflush(stderr);
}

void radio_cmd_etm_scan(void)
{
    if (!g_pageActive) return;
    g_etmReqGen = g_seekReqGen + 1;
    g_seekReqGen = g_etmReqGen;
    if (g_etmReqGen <= g_seekCancelGen) return; /* 滞留过滤（真机 processCommand 同判定） */
    g_etmPageGen = g_pageGen;
    if (g.seeking) /* 接管镜像（互审 P1-1 a 案）：静音罩住收编（stub 无音频，直接收） */
    {
        stubSeekFinish(false);
        fprintf(stderr, "[stub] etm takeover\n");
        fflush(stderr);
    }
    g_etmPending = 2; /* 异步延迟 2 拍 */
}

void radio_cmd_etm_clear(void)
{
    g_etmCount = 0;
    g_etmState = 0;
}

uint8_t radio_etm_state(void) { return g_etmState; }
int radio_etm_count(void) { return (int)g_etmCount; }
uint8_t radio_etm_band(void) { return g_etmBand; }
uint16_t radio_etm_step(void) { return g_etmStepKhz; }
int radio_etm_curve(uint8_t *out, int cap)
{
    if (!out || cap <= 0) return 0;
    int n = (int)g_etmCurveN;
    if (n > cap) n = cap;
    if (n > 0) memcpy(out, g_etmCurve, (size_t)n);
    return n;
}
int radio_etm_get(RadioEtmHit *out, int cap)
{
    if (!out || cap <= 0) return 0;
    int n = (int)g_etmCount;
    if (n > cap) n = cap;
    if (n > 0) memcpy(out, g_etmTab, (size_t)n * sizeof(RadioEtmHit));
    return n;
}
bool radio_etm_ready(void) { return g_etmState != 1; }

void radio_cmd_band(uint8_t band)
{
    /* §16 对齐真机 processCommand 过滤（Radio.cpp RCMD_BAND）：同波段同基调制=no-op
     * （真机不动频率/不重载；旧桩无条件落默认频率，跳页回同波段路径终帧因此漂移） */
    if (band < BAND_COUNT && (band != g.band || g.mod != RADIO_BANDS[band].baseMod))
    {
        g.band = band;
        fprintf(stderr, "[stub] band=%u\n", (unsigned)band); /* §16 断言钩子：停稳跟切落波段取证 */
        fflush(stderr);
        const RadioBandInfo &b = RADIO_BANDS[band];
        g.mod = b.baseMod;
        g.freqKhz = radioAlignDown(band, b.stepKhz, b.defaultKhz);
        g.stepKhz = b.stepKhz;
        g.bwIdx = 0;
        g.gainAgc = true; /* 自由值方案：切波段缺省 AGC 开（真机 bandSwitch 装载记忆值，stub 简化为缺省） */
        g.gainVal = 0;
        g.denDb = 0;
        g.squelchDb = 0;
        g.bfoHz = 0;
        g.presetIdx = 0;
        g_rssiBase = (b.baseMod == MOD_FM) ? 28 : 20;
        /* 对齐真机 bandSwitch→rdsClear：切波段清 RDS（否则 AM 帧仍滚上一台 RT） */
        g.rdsValid = false;
        g.rdsName[0] = '\0';
        g.rdsText[0] = '\0';
        /* 对齐真机 bandSwitch：ETM 结果随波段失效（恢复互审 P1-10）；瀑布帧同理（附录 D） */
        g_wfRowsN = 0;
        g_wfLoKhz = g_wfHiKhz = g_wfCenterKhz = 0; /* 窗口随波段失效（镜像真机） */
        g_etmCount = 0;
        g_etmBand = 0xFF;
        g_etmState = 0;
        g_etmCurveN = 0;
    }
}

void radio_cmd_wheel_band(uint8_t band)
{
    /* §17.19 B：真机侧为 latest-wins 槽；stub 单线程无积压场景，直接对齐 radio_cmd_band 语义 */
    radio_cmd_band(band);
}

void radio_cmd_mod(uint8_t mod)
{
    if (mod >= MOD_COUNT) return;
    if ((mod == MOD_LSB || mod == MOD_USB) && !g_ssbReady) return;
    if (mod == MOD_FM && RADIO_BANDS[g.band].baseMod != MOD_FM)
    {
        radio_cmd_band(BAND_VHF);
        g.mod = MOD_FM;
        return;
    }
    g.mod = mod;
}

void radio_cmd_volume(int v)
{
    if (g.muted) g.muted = false; /* S1 对齐：动音量=想听声（真机 radioTask 同款） */
    if (v < 0) v = 0;
    if (v > 31) v = 31; /* 全局音量契约 0-31 */
    g.volume = (uint8_t)v;
    fprintf(stderr, "[stub] volume=%u t=%lu\n", (unsigned)g.volume, (unsigned long)uiMillis()); /* §10 wakekey 断言：nudge 计数+时序 */
    fflush(stderr);
    volmap_notify_radio(g.volume); /* 对齐真机 RCMD_VOLUME：写回收音机槽（分源方案） */
}
void radio_cmd_mute(bool m) { g.muted = m; }
void radio_cmd_step(uint16_t s)
{
    /* 协议保真镜像（互审 P1-6：禁即时假实现）——真机三件事：扫描中 drop/表内校验/重对齐 */
    if (g.seeking)
    {
        fprintf(stderr, "[stub] step change dropped (seeking)\n");
        return;
    }
    bool hit = false;
    for (int i = 0; i < radioStepCount(RADIO_BANDS[g.band]); i++)
        if (RADIO_BANDS[g.band].steps[i] == s) { g.stepKhz = s; hit = true; break; }
    if (!hit) return;
    g.freqKhz = radioAlignDown(g.band, g.stepKhz, g.freqKhz);
}
void radio_cmd_bw(uint8_t idx) { g.bwIdx = idx; }
void radio_cmd_gain(uint8_t v) /* 自由值方案 §3.3：255=AGC；否则手动指数（域夹紧同真机语义） */
{
    if (v == RADIO_GAIN_AGC) { g.gainAgc = true; return; }
    if (v <= radioGainMaxOf(g.mod)) { g.gainAgc = false; g.gainVal = v; }
}
void radio_cmd_den(uint8_t db) { if (db <= RADIO_DEN_MAX) g.denDb = db; }
void radio_cmd_squelch(uint8_t db) { if (db <= radioSqlMaxOf(g.mod)) g.squelchDb = db; }

void radio_cmd_seek_thr(uint8_t kind, uint8_t val) /* 无 seeking 守卫（sim 搜台为演示节奏，drop 语义不可复现；审核 P2-12） */
{
    if (kind > 3 || val > RADIO_SEEK_THR_MAX) return;
    switch (kind)
    {
    case 0: g_seekThr.fmRssi = val; break;
    case 1: g_seekThr.fmSnr = val; break;
    case 2: g_seekThr.amRssi = val; break;
    default: g_seekThr.amSnr = val; break;
    }
    fprintf(stderr, "[stub] seek_thr kind=%u val=%u\n", (unsigned)kind, (unsigned)val);
}
void radio_cmd_bfo(int hz) { g.bfoHz = radioBfoClamp(hz); }
void radio_cmd_stereo_mode(bool f) { g.forceMono = f; }
void radio_cmd_search_mode(uint8_t mode)
{
    if (mode >= SM_COUNT) return;
    g.searchMode = mode;
    fprintf(stderr, "[stub] search_mode=%u band=%u ms=%u\n", (unsigned)mode, (unsigned)g.band, (unsigned)uiMillis()); /* §40 断言探针：模式切换唯一裁判 */
    fflush(stderr);
}
void radio_cmd_preset_clear(void)
{
    memset(g_presets[g.band], 0, sizeof(g_presets[g.band]));
    g.presetIdx = 0;
}
void radio_cmd_preset_load(int idx)
{
    if (idx >= 1 && idx <= RADIO_PRESET_N && g_presets[g.band][idx - 1])
    {
        g.freqKhz = g_presets[g.band][idx - 1];
        g.presetIdx = (int8_t)idx;
    }
}

/* §25 假体：单台删除（同步生效——PC 复现不出真机异步时序，互审已知） */
void radio_cmd_preset_del(uint8_t band, uint8_t idx)
{
    (void)band;
    if (idx < 1 || idx > RADIO_PRESET_N) return;
    if (g_presets[g.band][idx - 1] == 0) return;
    g_presets[g.band][idx - 1] = 0;
    if (g.presetIdx == (int8_t)idx) g.presetIdx = 0;
    g.presetVer++;
}

void radio_get_presets(uint8_t band, uint32_t out[RADIO_PRESET_N])
{
    if (!out || band >= BAND_COUNT) return;
    memcpy(out, g_presets[band], sizeof(uint32_t) * RADIO_PRESET_N);
}

#include "NetRadio.h"
#include "NetSrc.h" /* 播放源视图纯逻辑（临时桥假体用） */
#include "NetLogo.h" /* NETLOGO_TILE_*（台标假体瓦片尺寸；假体签名与真模块一致） */

/* ===== NetRadio stub（sim 无网络栈；用真实生成数据 NetConfigData.h 出图） ===== */
#include "NetConfigData.h"
#include "QtfmStations.h" /* QTFM 内置台表真数据（生成；方案 §8 出图真实） */

static NetRadioStatus g_net = {};
static bool g_netInited = false;
static int g_curCat = 0; /* 任务侧当前分类记忆（真机=s_curCat int16；QTFM 虚拟段 120+ 超 int8 域故独立存，改绑方案 §9） */
static int g_curStn = 0; /* 任务侧当前台记忆（§11 假体缺口修复） */

static void netStubInit(void)
{
    if (g_netInited) return;
    g_netInited = true;
    g_net.wifiState = NW_CONNECTED;
    g_net.playState = NP_PLAYING;
    g_net.catIdx = 0;
    g_net.stationIdx = 0;
    snprintf(g_net.stationName, sizeof(g_net.stationName), "%s", NET_CATS[0].stations[0].name);
    snprintf(g_net.streamTitle, sizeof(g_net.streamTitle), "Now Playing: Simulated Stream Title");
    snprintf(g_net.codec, sizeof(g_net.codec), "mp3");
    g_net.bitrateKbps = 64;
    g_net.bufferKB = 24;
    g_net.bufferTotalKB = 32;
    g_net.bufferPct = 75;
    g_net.vuLeft = 100;
    g_net.vuRight = 68;
    g_net.playSeconds = 3725; /* 演示：01:02:05 */
    g_net.volume = 15;
    g_net.heapFree = 42000;
}

void uiNetClockStr(char *buf, unsigned n)
{
    /* 六修 §2.D：对齐真机 helper——注入 uiSimSetNetClock(false) 时回退 00:00:00
     * （真机未对时口径；原 stub 恒走时=未对时场景在 sim 出不来，互审 P1-6） */
    if (!g_netClockValid)
    {
        snprintf(buf, n, "00:00:00");
        return;
    }
    /* v2.14：走时钟（10:28:00 + uiMillis 秒数），sim 里可见秒位跳动 */
    uint32_t total = (10UL * 3600 + 28UL * 60) + uiMillis() / 1000;
    snprintf(buf, n, "%02u:%02u:%02u",
             (unsigned)((total / 3600) % 24),
             (unsigned)((total / 60) % 60),
             (unsigned)(total % 60));
}

static bool g_bgNet = false;      /* §30.2 前置：page_enter/stop 引用 */
static bool g_bgNetPref = false;  /* §30.2：后台偏好镜像（真机=NVS netradio/bg 键语义） */

extern "C" void netSimSetState(int wifi, int play, const char *title)
{
    netStubInit();
    g_net.wifiState = (uint8_t)wifi;
    g_net.playState = (uint8_t)play;
    if (title) snprintf(g_net.streamTitle, sizeof(g_net.streamTitle), "%s", title);
    /* wifi=3(失败) 模拟真机 doPlay 失败路径的 errInfo（播放页「网络错误」态用） */
    snprintf(g_net.errInfo, sizeof(g_net.errInfo), "%s", wifi == 3 ? "connect failed" : "");
}

/* 六修 §2.B/§4：过程态注入（启动中.../重试 n/5）——状态块/播放页过程态颜色出图用 */
extern "C" void netSimSetErr(const char *err)
{
    netStubInit();
    snprintf(g_net.errInfo, sizeof(g_net.errInfo), "%s", err ? err : "");
}

uint32_t netradio_cmd_page_enter(void)
{
    netStubInit();
    g_net.volume = volmap_get_net(); /* 对齐真机 PAGE_ENTER：进页从真源读同步（网收槽，分源方案） */
    g_bgNet = g_bgNetPref; /* §30.2：进页恢复用户后台偏好（对齐真机） */
    return 1;
}
void netradio_cmd_page_leave(uint32_t) { netStubInit(); }
void netradio_cmd_play(int cat, int idx)
{
    netStubInit();
    if (cat < 0) cat = g_curCat;
    if (idx < 0) idx = g_net.stationIdx;
    if (netSrcIsQtfmCat(cat))
    {
        /* QTFM 虚拟段分支（改绑方案 §9 假体缺口修复，互审 P1-4）：否则 120+ 播放请求被静默忽略 */
        int i = cat - (int)NRC_QTFM_CAT;
        if (i >= 0 && i < QTFM_CAT_N && idx >= 0 && idx < (int)QTFM_CATS[i].cnt)
        {
            g_curCat = cat;
            g_net.stationIdx = (int8_t)idx;
            snprintf(g_net.stationName, sizeof(g_net.stationName), "%s",
                     QTFM_STATIONS[QTFM_CATS[i].off + idx].name);
        }
        return;
    }
    if (netSrcIsPodCat(cat))
    {
        /* 播客虚拟段（160..，宣传视频 RSS 订阅演示）：节目名取 PodSub 假体 */
        int fi = cat - (int)NRC_POD_CAT;
        if (idx >= 0 && idx < podsub_feed_ep_count(fi))
        {
            g_curCat = cat;
            g_curStn = idx;
            g_net.catIdx = (int16_t)cat;
            g_net.stationIdx = (int8_t)idx;
            snprintf(g_net.stationName, sizeof(g_net.stationName), "%s", podsub_ep_name(fi, idx));
            g_net.playState = NP_PLAYING;
            g_net.errInfo[0] = 0;
        }
        return;
    }
    if (cat >= 0 && cat < NET_CAT_N && idx >= 0 && idx < NET_CATS[cat].count)
    {
        g_curCat = cat;
        g_net.catIdx = (int16_t)cat; /* int8 强转 QTFM 段（120+）溢出为负——NetRadioStatus.catIdx 本为 int16 */
        g_net.stationIdx = (int8_t)idx;
        snprintf(g_net.stationName, sizeof(g_net.stationName), "%s", NET_CATS[cat].stations[idx].name);
        /* 播放成功语义补齐（2026-10-27 需求7 VU 帽验证暴露的假体缺口）：真机 doPlay
         * 成功后回 PLAYING；旧桩被「受理即停」（stop_stream→IDLE）后 cmd_play 不恢复，
         * netlist/netplay 场景电平柱恒 0。置 PLAYING+清 err（连接失败态由 netSimSetState 演示） */
        g_net.playState = NP_PLAYING;
        g_net.errInfo[0] = 0;
    }
}
void netradio_get_levels(uint8_t *l, uint8_t *r)
{
    netStubInit();
    if (g_net.playState == NP_PLAYING)
    {
        double t = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        if (l) *l = (uint8_t)(64 + 40 * sin(t * 3.1));
        if (r) *r = (uint8_t)(72 + 34 * sin(t * 2.3 + 1.2));
    }
    else { if (l) *l = 0; if (r) *r = 0; }
}
void netradio_cmd_stop(void)
{
    netStubInit();
    g_net.playState = NP_IDLE;
    g_bgNet = false; /* v2.16：停止=终结后台（对齐真机 NCMD_STOP 语义；偏好不动，§30.2） */
}
/* 六修 §2.A T0：轻量停流假体（对齐真机 NCMD_STOP_STREAM：只停流不动 bg 偏好） */
void netradio_cmd_stop_stream(void)
{
    netStubInit();
    g_net.playState = NP_IDLE;
    g_net.errInfo[0] = 0;
}
/* v2.16 §18 + §30.2 后台播放假体 */
void netradio_cmd_bg_play(bool bg)
{
    netStubInit();
    g_bgNet = bg;
    g_bgNetPref = bg; /* §30.2：偏好镜像双写 */
    if (bg && g_net.playState == NP_IDLE)
        g_net.playState = NP_PLAYING; /* 演示：开后台时视作在播 */
}
bool netradio_bg_playing(void) { return g_bgNetPref; } /* §30.2：UI 值列=偏好镜像 */
bool netradio_audio_active(void)
{
    netStubInit();
    return g_net.playState == NP_PLAYING; /* 护栏数据源（sim 无真流） */
}
void netradio_cmd_playpause(void)
{
    netStubInit();
    g_net.playState = (g_net.playState == NP_PAUSED) ? NP_PLAYING : NP_PAUSED;
}
void netradio_cmd_play_ext_ex(const char *url, const char *title, uint8_t tag)
{
    (void)url;
    (void)tag;
    (void)title;
    /* 互审 P2-G3：对齐 netradio_cmd_play 桩置 PLAYING——否则 wdav 播放覆盖层
     * 状态字（已暂停/播放中）与暂停交互在 sim 恒错显。
     * §13：补 ext 元数据（0:11 / 19:08 / WMA）——六皮肤出图与 mockup 同观感（互审 F-3） */
    netStubInit();
    g_net.playState = NP_PLAYING;
    g_net.playSeconds = 11;
    g_net.extDurSec = 1148; /* 19:08 */
    g_net.bitrateKbps = 128;
    snprintf(g_net.codec, sizeof(g_net.codec), "%s", "WMA");
}
void netradio_cmd_volume(int v)
{
    netStubInit();
    if (v < 0) v = 0;
    if (v > 31) v = 31; /* 全局音量契约 0-31 */
    g_net.volume = (uint8_t)v;
    volmap_notify_net(g_net.volume); /* 对齐真机 NCMD_VOLUME：写回网收槽（分源方案） */
}
void netradio_cmd_mute(bool m) { netStubInit(); g_net.muted = m; }
void netradio_get_status(NetRadioStatus *out)
{
    netStubInit();
    if (out) *out = g_net;
    /* 演示：播放中时电平随时间摆动（PC 上可见丝滑动画） */
    if (g_net.playState == NP_PLAYING)
    {
        double t = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        g_net.vuLeft = (uint8_t)(64 + 40 * sin(t * 3.1));
        g_net.vuRight = (uint8_t)(72 + 34 * sin(t * 2.3 + 1.2));
    }
}
int netradio_cur_cat(void) { return g_curCat; } /* 原恒 0=分类星标断言必假（互审 P1-4） */
int netradio_cur_station(void) { return g_curStn; } /* 原恒 0（§11 假体缺口：兜底链序号解析用） */

/* 选中台注入（§11.1 互审 P1-4）：name=NULL→清空（冷启快照空串态）；cat/st 可 -1（真机冷态） */
extern "C" void netSimSetStation(const char *name, int cat, int st)
{
    netStubInit();
    g_curCat = cat;
    g_curStn = st;
    if (cat >= 0)
        g_net.catIdx = (int16_t)cat; /* 同步 status 快照：弹窗默认焦点读 st.catIdx（原假体
                                      * 缺口恒 0=呼出焦点落第 1 类，2026-11-05） */
    if (name)
        snprintf(g_net.stationName, sizeof(g_net.stationName), "%s", name);
    else
        g_net.stationName[0] = 0;
}
/* 播放页频谱假体：帧驱动确定性伪 FFT（24 段；headless 多帧出图可复现） */
static uint32_t s_fftTick = 0;
void netradio_get_spectrum(uint8_t *out, uint8_t n)
{
    netStubInit();
    if (!out) return;
    if (g_net.playState == NP_PLAYING) s_fftTick++;
    for (int i = 0; i < n; i++)
    {
        if (g_net.playState != NP_PLAYING) { out[i] = 0; continue; }
        float v = 128.f + 96.f * sinf(s_fftTick * 0.15f + i * 0.35f) + 36.f * sinf(s_fftTick * 0.41f + i * 0.87f);
        float env = 1.0f - (float)i * 0.018f; /* 高频略低，形似音乐频谱包络 */
        int x = (int)(v * env);
        out[i] = (uint8_t)(x < 0 ? 0 : (x > 255 ? 255 : x));
    }
}bool netradio_page_active(void) { return true; }
int netradio_wifi_ui_state(void) { return 2; }
int netradio_wifi_ui_level(void) { return 3; }
int netradio_cat_count(void) { return NET_CAT_N; }

/* ---- 播放源视图 + QTFM 虚拟类（docs/网络收音机播放源与QTFM方案.md §3.2/§8）----
 * QTFM 台数据用真生成表（QtfmStations.h 纯常量，出图真实）；sim 无订阅类
 * （isSub 全 false）：LOCAL=全部真实类，SUB=空（出"未同步"提示行），QTFM=虚拟类 */
static uint8_t g_src = NSRC_RADIO;
uint8_t netradio_get_src(void) { return g_src; }
void netradio_cmd_set_src(uint8_t src) { if (netSrcValid(src)) g_src = src; }
int netradio_src_cat_count(uint8_t src)
{
    if (src == NSRC_PODCAST) return podsub_feed_count(); /* 播客源=PodSub 主题数（对齐 NetRadio.cpp:3718） */
    bool sub[8] = {false};
    return netSrcViewCount(src, NET_CAT_N, sub);
}
int netradio_src_cat_at(uint8_t src, int viewIdx)
{
    if (src == NSRC_PODCAST)
    {
        int n = podsub_feed_count();
        return (viewIdx >= 0 && viewIdx < n) ? (int)NRC_POD_CAT + viewIdx : -1;
    }
    bool sub[8] = {false};
    return netSrcViewAt(src, NET_CAT_N, sub, viewIdx);
}
const char *netradio_cat_name(int cat)
{
    if (netSrcIsQtfmCat(cat))
    {
        int i = cat - (int)NRC_QTFM_CAT;
        return (i >= 0 && i < QTFM_CAT_N) ? QTFM_CATS[i].name : "";
    }
    if (netSrcIsPodCat(cat))
        return podsub_feed_name(cat - (int)NRC_POD_CAT); /* 播客虚拟类（160..） */
    return (cat >= 0 && cat < NET_CAT_N) ? NET_CATS[cat].name : "";
}
int netradio_station_count(int cat)
{
    if (netSrcIsQtfmCat(cat))
    {
        int i = cat - (int)NRC_QTFM_CAT;
        return (i >= 0 && i < QTFM_CAT_N) ? (int)QTFM_CATS[i].cnt : 0;
    }
    if (netSrcIsPodCat(cat))
        return podsub_feed_ep_count(cat - (int)NRC_POD_CAT); /* 播客：每主题节目数 */
    return (cat >= 0 && cat < NET_CAT_N) ? NET_CATS[cat].count : 0;
}
const char *netradio_station_name(int cat, int idx)
{
    if (netSrcIsQtfmCat(cat))
    {
        int i = cat - (int)NRC_QTFM_CAT;
        if (i >= 0 && i < QTFM_CAT_N && idx >= 0 && idx < (int)QTFM_CATS[i].cnt)
            return QTFM_STATIONS[QTFM_CATS[i].off + idx].name;
        return "";
    }
    if (netSrcIsPodCat(cat))
    {
        int fi = cat - (int)NRC_POD_CAT;
        if (idx >= 0 && idx < podsub_feed_ep_count(fi))
            return podsub_ep_name(fi, idx);
        return "";
    }
    return (cat >= 0 && cat < NET_CAT_N && idx >= 0 && idx < NET_CATS[cat].count)
               ? NET_CATS[cat].stations[idx].name : "";
}
uint32_t netradio_station_cid(int cat, int idx)
{
    (void)cat;
    (void)idx;
    return 339u; /* 非 0 假 cid：驱动 PlayUI 真实 request/ready/tile 链（台标图方案 §10） */
}

/* 收藏系统假体（物理按键与收藏方案 §9.2/§9.3）：QTFM 走真表（收藏种子 cid 与
 * lookup 闭环可验）；本地/订阅=catId/stnId 直接镜像 idx（sim 无 ConfigStore 目录） */
bool netradio_cur_ids(uint16_t *catId, uint32_t *stnId)
{
    if (!catId || !stnId || g_curCat < 0 || g_curStn < 0) return false;
    if (netSrcIsQtfmCat(g_curCat))
    {
        int i = g_curCat - (int)NRC_QTFM_CAT;
        if (i >= QTFM_CAT_N || g_curStn >= (int)QTFM_CATS[i].cnt) return false;
        *catId = (uint16_t)g_curCat;
        *stnId = QTFM_STATIONS[QTFM_CATS[i].off + g_curStn].cid;
        return true;
    }
    *catId = (uint16_t)g_curCat;
    *stnId = (uint32_t)g_curStn;
    return true;
}

bool netradio_row_ids(int cat, int idx, uint16_t *catId, uint32_t *stnId)
{
    /* 收藏功能补全三轮优化 #3 假体：行级 id=镜像 idx（与 cur_ids 同口径；
     * QTFM 走真表 cid——favdead/netlist 列表心形标可出图） */
    if (!catId || !stnId || cat < 0 || idx < 0) return false;
    if (netSrcIsQtfmCat(cat))
    {
        int i = cat - (int)NRC_QTFM_CAT;
        if (i >= QTFM_CAT_N || idx >= (int)QTFM_CATS[i].cnt) return false;
        *catId = (uint16_t)cat;
        *stnId = QTFM_STATIONS[QTFM_CATS[i].off + idx].cid;
        return true;
    }
    *catId = (uint16_t)cat;
    *stnId = (uint32_t)idx;
    return true;
}

bool netradio_qtfm_lookup_cid(uint32_t cid, int *catOut, int *idxOut)
{
    if (!catOut || !idxOut || cid == 0) return false;
    for (int i = 0; i < (int)QTFM_STN_N; i++)
        if (QTFM_STATIONS[i].cid == cid)
        {
            for (int c = 0; c < QTFM_CAT_N; c++)
                if (i >= (int)QTFM_CATS[c].off && i < (int)QTFM_CATS[c].off + (int)QTFM_CATS[c].cnt)
                {
                    *catOut = (int)NRC_QTFM_CAT + c;
                    *idxOut = i - (int)QTFM_CATS[c].off;
                    return true;
                }
            return false;
        }
    return false;
}

/* ---- 台标图假体（docs/网络收音机台标图方案.md §10）：注入式就绪/未就绪 + 渐变假瓦片 ---- */
static uint8_t g_logoReady = 0;
static uint16_t s_logoPix[NETLOGO_TILE_W * NETLOGO_TILE_H];
static bool s_logoPixInit = false;
static const uint16_t *logoFakePix(void)
{
    if (!s_logoPixInit)
    {
        for (int y = 0; y < NETLOGO_TILE_H; y++)
            for (int x = 0; x < NETLOGO_TILE_W; x++)
            {
                uint8_t r = (uint8_t)(40 + x * 3), g = (uint8_t)(60 + y * 2), b = (uint8_t)(120 + (x + y));
                s_logoPix[y * NETLOGO_TILE_W + x] = (uint16_t)((((uint16_t)r & 0xF8) << 8) | (((uint16_t)g & 0xFC) << 3) | ((uint16_t)b >> 3));
            }
        for (int x = 0; x < NETLOGO_TILE_W; x++) /* 白边框便于辨认边界 */
            s_logoPix[x] = s_logoPix[(NETLOGO_TILE_H - 1) * NETLOGO_TILE_W + x] = 0xFFFF;
        for (int y = 0; y < NETLOGO_TILE_H; y++)
            s_logoPix[y * NETLOGO_TILE_W] = s_logoPix[y * NETLOGO_TILE_W + NETLOGO_TILE_W - 1] = 0xFFFF;
        s_logoPixInit = true;
    }
    return s_logoPix;
}
static uint8_t g_specStyle = 0; /* 频谱风格内存态（真值在 NVS） */
uint8_t netradio_spec_style(void) { return g_specStyle; }
void netradio_cmd_spec_style(uint8_t st) { g_specStyle = netradioSpecStyleSanitize(st); }
static uint8_t g_uiPref = 0; /* 界面偏好内存态（真值在 NVS；界面与双击改绑方案 §2.2） */
uint8_t netradio_ui_pref(void) { return g_uiPref; }
void netradio_cmd_ui_pref(uint8_t v) { g_uiPref = netradioUiPrefSanitize(v); }
bool netradio_reconnecting(void) { return false; } /* 重连静默窗假体：sim 恒不在重连窗 */
bool netradio_wifi_idle(void) { return false; } /* §17.15 延时关网假体：sim 无 WiFi 域 */
void netradio_wifi_release_request(void) {}
void netlogo_init(void) {}
void netlogo_shutdown(void) {}
void netlogo_request(uint32_t key) { (void)key; }
bool netlogo_ready(uint32_t key) { (void)key; return g_logoReady != 0; }
const uint16_t *netlogo_tile(uint32_t key) { (void)key; return g_logoReady ? logoFakePix() : NULL; }
extern "C" void uiSimSetNetLogo(int ready) { g_logoReady = (uint8_t)(ready ? 1 : 0); }

/* Radio.h 新增：功放闸门/电源（sim 空实现） */
/* 互斥请求记录（§11.2 断言钩子；sim 无 radioTask 循环，仅记录最近请求值供场景验证） */
static int g_lastAmpHold = -1, g_lastPower = -1;
static uint8_t g_simAmpOn = 0; /* sim 功放实态镜像（radio_amp_is_on 数据源） */
void radio_cmd_amp_hold(bool hold) { g_lastAmpHold = hold ? 1 : 0; g_simAmpOn = hold ? 1 : 0; }
void radio_cmd_power(bool on) { g_lastPower = on ? 1 : 0; }
/* 功放 AB/D 模式假体（docs/功放AB-D模式控制方案.md v2；sim 无真机功放：
 * radio_amp_is_on 对齐 hold 镜像（无脉冲期），radio_diag_amp_pulses 空实现） */
bool radio_amp_is_on(void) { return g_simAmpOn != 0; }
void radio_diag_amp_pulses(uint8_t n) { (void)n; }
extern "C" void uiSimGetMutexReq(int *ampHold, int *power)
{
    if (ampHold) *ampHold = g_lastAmpHold;
    if (power) *power = g_lastPower;
}
/* v2.16 §18 + §30.2 后台播放假体（菜单值列出图）：运行位+偏好镜像双变量对齐真机语义 */
void radio_cmd_bg_play(bool bg) { g_bgRadio = bg; g_bgRadioPref = bg; }
bool radio_bg_play_get(void) { return g_bgRadioPref; }

/* ===== §28 广播地区假体（设置页弹窗场景用；真机 Radio.cpp regionApplyNow 链） ===== */
void radio_region_request(uint8_t regionId)
{
    if (regionId != 0xFF && (regionId < 1 || regionId >= 6))
        return;
    if (regionId == 0xFF)
        radioRegionReset();
    else
        radioRegionApply(regionId); /* sim 直接应用表（真机=radioTask 异步） */
    g_regionVal = regionId;
    g_regionVer++;
    /* 演示同步：快照 region/regionVer 同拍落（真机由 regionApplyNow 临界区落） */
    g.region = regionId;
    g.regionVer = g_regionVer;
    /* 预置越界演示清理（真机=掩码波段 clamp 四件套） */
    for (int b = 0; b < BAND_COUNT; b++)
    {
        if (b >= 20) break;
        for (int p = 0; p < RADIO_PRESET_N; p++)
            if (g_presets[b][p] != 0 && !radioBandFreqIn((uint8_t)b, g_presets[b][p]))
                g_presets[b][p] = 0;
    }
    /* 频率 RAM clamp（对齐真机 regionApplyNow 第 3 步：越界落 defaultKhz） */
    if (!radioBandFreqIn(g.band, g.freqKhz))
        g.freqKhz = RADIO_BANDS[g.band].defaultKhz;
}
uint8_t radio_region_get(void) { return g_regionVal; }

/* 门户集成假体（Radio.cpp 不进 sim） */
const char *radio_get_preset_name(uint8_t band, int idx) { (void)band; (void)idx; return ""; }
void radio_cmd_preset_reload(uint8_t band) { (void)band; }

bool radio_fmname_lookup(uint32_t freqKhz, char *out, size_t cap)
{
    (void)freqKhz;
    if (out && cap)
        out[0] = 0;
    return false;
}
bool radio_fmname_lookup_t(uint32_t freqKhz, char *out, size_t cap, uint32_t timeoutMs)
{
    (void)timeoutMs;
    return radio_fmname_lookup(freqKhz, out, cap);
}
void radio_cmd_fm_reload(void) {}
/* 2.26.49 频率别名（sim 无 ConfigStore/Radio 运行时；显示链走空别名） */
bool radio_freq_alias_lookup(uint32_t freqKhz, char *out, size_t cap)
{
    (void)freqKhz;
    if (out && cap)
        out[0] = 0;
    return false;
}
uint32_t radio_freq_alias_rev(void) { return 0; }
uint32_t radio_freq_alias_session(void) { return 0; }
bool radio_freq_alias_lookup_t(uint32_t freqKhz, char *out, size_t cap, uint32_t timeoutMs)
{
    (void)timeoutMs;
    return radio_freq_alias_lookup(freqKhz, out, cap);
}
uint32_t radio_freq_alias_rev_t(uint32_t timeoutMs) { (void)timeoutMs; return 0; }
uint32_t radio_freq_alias_session_t(uint32_t timeoutMs) { (void)timeoutMs; return 0; }
void radio_freq_alias_request_reload(void) {}

/* ===== 信号曲线 stub（真机实现在 Radio.cpp） ===== */

uint16_t radio_get_sig_history(uint8_t *rssiOut, uint8_t *snrOut, uint16_t cap)
{
    if (!rssiOut || !snrOut || cap == 0) return 0;
    uint16_t n = radioSigUnwrap(g_sigRssi, g_sigWr, g_sigCount, rssiOut, cap);
    radioSigUnwrap(g_sigSnr, g_sigWr, g_sigCount, snrOut, cap);
    return n;
}

/* ===== 信号瀑布 stub（真机实现在 Radio.cpp） ===== */
static void stubWfAlloc(void)
{
    if (!g_wfBuf) g_wfBuf = (uint8_t *)malloc((size_t)RADIO_WF_COLS * RADIO_WF_ROWS);
}

/* 伪瀑布行：4 个固定频率"台"（绝对频率映射窗口列，窗外丢弃；
 * 强度随行数正弦漂移）+噪声底+散点 */
static void stubWfRow(uint8_t *row)
{
    memset(row, 3, RADIO_WF_COLS); /* 噪声底 */
    static const uint32_t beatF[4] = {96800, 97100, 97400, 97900}; /* W1±1M 窗内 4 台 */
    int cnt = (g_wfHiKhz > g_wfLoKhz)
                  ? (int)((g_wfHiKhz - g_wfLoKhz) / (g.stepKhz ? g.stepKhz : 1)) + 1
                  : 1;
    int per = RADIO_WF_COLS / (cnt > 0 ? cnt : 1);
    for (int b = 0; b < 4; b++)
    {
        int w = 2 + b;
        int a = 34 + b * 13 + (int)(10.0 * sin((double)g_wfRows * 0.21 + b * 1.7));
        if (g_wfHiKhz <= g_wfLoKhz) break;
        int col = (int)((uint64_t)(beatF[b] - g_wfLoKhz) * RADIO_WF_COLS / (g_wfHiKhz - g_wfLoKhz));
        /* §23.9 视觉镜像：真机桶内线性插值 → 三角坡（半宽=台宽+半格距，从上圈峰值线性
         * 跌到噪声底；真机是「下坡到邻点值」，假数据邻点=底噪） */
        int tw = w + per / 2;
        if (col < -tw || col >= RADIO_WF_COLS + tw) continue;
        for (int x = col - tw; x <= col + tw; x++)
        {
            if (x < 0 || x >= RADIO_WF_COLS) continue;
            int d = (x > col) ? (x - col) : (col - x);
            int val = a - (a - 3) * d / (tw + 1);
            if (val < 3) val = 3;
            if (val > row[x]) row[x] = (uint8_t)val;
        }
    }
    for (int x = 0; x < RADIO_WF_COLS; x++)
        if ((x * 7 + (int)g_wfRows * 3) % 29 == 0 && row[x] < 12) row[x] = 18;
    /* 黄标最后统一染（§23.8 直黄段镜像 45+；40~44 段需 SNR 佐证，stub 无 SNR 假量不镜像） */
    for (int x = 0; x < RADIO_WF_COLS; x++)
        if (row[x] >= 45) row[x] |= 0x80;
}

static void stubWfCommit(void)
{
    stubWfAlloc();
    if (!g_wfBuf) return;
    stubWfRow(g_wfBuf + (size_t)g_wfWr * RADIO_WF_COLS);
    g_wfWr = (uint16_t)((g_wfWr + 1) % RADIO_WF_ROWS);
    if (g_wfRowsN < RADIO_WF_ROWS) g_wfRowsN++;
    g_wfRows++;
}

void radio_cmd_waterfall(uint8_t spanIdx)
{
    if (!g_pageActive) return;
    stubWfAlloc();
    if (!g_wfBuf) return;
    if (spanIdx >= RADIO_WF_SPAN_N) spanIdx = RADIO_WF_SPAN_N - 1;
    g_seekReqGen++;
    if (g_seekReqGen <= g_seekCancelGen) return; /* 滞留（真机同判定） */
    if (g_wfActive && g.seeking)
    {
        /* 原地换窗（真机 P0-2 同款；选频态切档=恢复扫描先清 pause） */
        g_wfPause = false;
        stubWfApplyWindow(spanIdx, true);
        g_wfTickInRow = 0;
        return;
    }
    if (g.seeking) return; /* 其他扫描在跑：不抢 */
    g_wfPendSpan = spanIdx;
    g_wfCenterKhz = 0; /* 新会话：中心=发起时频率 */
    g_wfPending = 2;
}

uint8_t radio_wf_ready(void) { stubWfAlloc(); return g_wfBuf ? 1 : 0; }
uint8_t radio_wf_paused(void) { return g_wfPause ? 1 : 0; }

void radio_cmd_wf_sel(int dir, int steps)
{
    if (!g_pageActive || !g_wfActive || !g.seeking) return;
    g_seekReqGen++;
    if (g_seekReqGen <= g_seekCancelGen) return;
    uint32_t loIdx; uint16_t n;
    uint32_t bandCount = radioCandidateCount(g.band, g.stepKhz);
    uint16_t span = RADIO_WF_SPANS[g_wfSpanIdx];
    if (span > bandCount) span = (uint16_t)bandCount;
    radioWfWindow(g.band, g.stepKhz, g_wfCenterKhz, span, &loIdx, &n);
    uint32_t selIdx;
    if (dir == 0)
    {
        if (g_wfPause) return;
        g_wfPause = true;
        selIdx = loIdx + n / 2; /* 窗口中心（首格仅进入不移动） */
    }
    else
    {
        if (!g_wfPause) return;
        if (steps < 1) steps = 1;
        uint32_t cur = radioFreqToIndex(g.band, g.stepKhz, g.freqKhz);
        int64_t ni = (int64_t)cur + (dir > 0 ? steps : -(int64_t)steps);
        if (ni < (int64_t)loIdx) ni = (int64_t)loIdx;
        if (ni > (int64_t)(loIdx + n - 1)) ni = (int64_t)(loIdx + n - 1);
        selIdx = (uint32_t)ni;
    }
    g.freqKhz = radioIndexToFreq(g.band, g.stepKhz, selIdx);
    g_wfScanIdx = selIdx;
}

int radio_wf_get_frame(uint8_t *out)
{
    stubWfAlloc();
    if (!out || !g_wfBuf) return 0;
    for (int r = 0; r < g_wfRowsN; r++)
    {
        uint16_t src = (uint16_t)((g_wfWr + RADIO_WF_ROWS - (uint16_t)r) % RADIO_WF_ROWS);
        memcpy(out + (size_t)r * RADIO_WF_COLS, g_wfBuf + (size_t)src * RADIO_WF_COLS, RADIO_WF_COLS);
    }
    return g_wfRowsN;
}

uint16_t radio_wf_row_ms(void) { return g_wfRowMs; }

void radio_wf_window(uint32_t *loKhz, uint32_t *hiKhz, uint32_t *centerKhz)
{
    if (loKhz) *loKhz = g_wfLoKhz;
    if (hiKhz) *hiKhz = g_wfHiKhz;
    if (centerKhz) *centerKhz = g_wfCenterKhz;
}

/* 场景预填曲线历史（sigfield/sigplot 出图：60s 正弦衰落+抖动） */
extern "C" void uiSimPrefillSig(int seconds, int rssiBase)
{
    int n = seconds * 10;
    if (n > 600) n = 600;
    for (int i = 0; i < n; i++)
    {
        int r = rssiBase + (int)(10.0 * sin(i * 6.28318 / 300.0)) - (i * 7 % 5);
        if (r < 0) r = 0;
        if (r > 127) r = 127;
        g_sigRssi[i] = (uint8_t)r;
        int s = r / 2 - (i * 3 % 4);
        g_sigSnr[i] = (uint8_t)(s < 0 ? 0 : s);
    }
    g_sigWr = (uint16_t)(n % 600);
    g_sigCount = (uint16_t)n;
}

/* 场景预填瀑布行（sigfall 出图：帧 3 注入，避开 radio_cmd_waterfall 的清帧） */
extern "C" void uiSimPrefillWf(int rows)
{
    stubWfAlloc();
    if (!g_wfBuf) return;
    for (int i = 0; i < rows; i++) stubWfCommit();
}

/* ===== AirPlay 门面 sim 桩（协议库 lib/AirPlay 本体不进 sim 链：lwip/mDNS/RTSP
 * 无桌面语义；AirPlayUI 只依赖类声明，静态成员与方法在此给空实现） ===== */
#include "AirPlay.h"

AirPlayState AirPlay::s_state = AirPlayState::IDLE;
AirPlay::StateCb AirPlay::s_cb = nullptr;
AirPlay::ArbitrateFn AirPlay::s_arbitrate = nullptr;

bool AirPlay::start(const char *deviceName)
{
    (void)deviceName;
    return false; /* sim 无网络栈，恒未启动 */
}

void AirPlay::stop() {}
void AirPlay::abortSession() {}
/* §7.25 sim：无 DACP 通道/切歌钩子实体 */
AirPlay::TrackCb AirPlay::s_trackCb = nullptr;
bool AirPlay::remotePlayPause() { return false; }
bool AirPlay::remoteNext() { return false; }
bool AirPlay::remotePrev() { return false; }
/* §7.24 P0-1 退净判据（sim：IDLE 且无 client 声明即视为退净） */
bool AirPlay::drained()
{
    return AirPlay::state() == AirPlayState::IDLE && !AirPlay::clientConnected();
}
void AirPlay::rtspEventSink(int ev) { (void)ev; } /* sim 无 RTSP 事件源 */
const char *AirPlay::metaTitle() { return AirPlay::state() == AirPlayState::STREAMING ? "晴天 Long Title Marquee Test" : ""; }
static const char *s_apDevName = "MyRadio-C3F9"; /* sim 演示名（待连接页对照行） */
const char *AirPlay::deviceName() { return s_apDevName; }
static bool s_apEn = true; /* sim：开关内存态 */
bool AirPlay::enabled() { return s_apEn; }
void AirPlay::setEnabled(bool en) { s_apEn = en; }
/* sim 无网络栈：start 恒败，用 WiFi 门卫同款 err 让状态行走「WiFi 未连接」分支
 * （2026-10-16 诊断链新增 lastStartErr/Stage，sim 渲染同一分支便于出图验收） */
static int s_apStartErr = 0x102; /* ESP_ERR_INVALID_STATE 码值 */
static const char *s_apStartStage = "wifi";
int AirPlay::lastStartErr() { return s_apStartErr; }
const char *AirPlay::lastStartStage() { return s_apStartStage; }
bool AirPlay::s_clientConnected = false; /* clientConnected() 内联在头（sim 无会话恒 false） */
/* sim 场景注态（sim/main.cpp cast 系场景）：0=IDLE 1=ADVERTISING 2=STREAMING */
/* CastUI 会话态单击（DLNA 暂停/续播）依赖；sim 桩 */
void netradio_cmd_pause_set(bool pause) { (void)pause; }
void netradio_cmd_seek_ext(uint32_t sec) { (void)sec; } /* §7.9 刀D stub：sim 无 Audio */
bool netradio_ext_seekable(void) { return false; }

void simAirPlaySetState(int st)
{
    AirPlay::simSetState((AirPlayState)st);
}

/* §13.6 真播位 sim 桩：STREAMING 且未注入「暂停」时为真（cast_ap_pause 场景演示
 * 暂停停转——真机=timing 引擎 RTSP PAUSE 翻假） */
static bool s_apTiming = true;
bool AirPlay::timingPlaying() { return AirPlay::state() == AirPlayState::STREAMING && s_apTiming; }
void simAirPlaySetTiming(bool playing) { s_apTiming = playing; }

void AirPlay::streamStats(uint32_t *recv, uint32_t *decoded, uint32_t *drop, uint32_t *underrun)
{
    if (recv) *recv = 0;
    if (decoded) *decoded = 0;
    if (drop) *drop = 0;
    if (underrun) *underrun = 0; /* sim 无协议栈，恒零 */
}
float AirPlay::protoVolumeDb() { return -20.0f; }
const char *AirPlay::metaArtist() { return "周杰伦"; }
const char *AirPlay::metaAlbum() { return "叶惠美"; }
uint32_t AirPlay::metaDurSec() { return 269; }
uint32_t AirPlay::metaPosSec() { return 92; }

/* ===== DLNA 门面 sim 桩（协议库 lib/Dlna 本体不进 sim 链：lwip/multicast/SOAP
 * 无桌面语义；DlnaUI 只依赖类声明，静态成员与方法在此给空实现/场景注态） ===== */
#include "Dlna.h"

bool Dlna::s_started = false;
volatile bool Dlna::s_stopFlag = false;
void *Dlna::s_taskHandle = nullptr;
std::atomic<bool> Dlna::s_taskExited{true};
std::atomic<bool> Dlna::s_ctxFreed{true};
std::atomic<bool> Dlna::s_zombie{false};
bool Dlna::s_stopping = false;
char Dlna::s_name[64] = "My4732Radio";
char Dlna::s_udn[48] = "";
char Dlna::s_location[96] = "";
char Dlna::s_title[96] = "";
char *Dlna::s_uri = nullptr; /* 内存批 1 B3：与 Dlna.cpp 同步指针化（sim 场景不触真分配；
                                s_nextUri 同款见文件尾） */
char Dlna::s_sid[48] = "";
bool Dlna::s_haveUri = false;
bool Dlna::s_enabled = true;
DlnaSsdp *Dlna::s_ssdp = nullptr;
DlnaHttp *Dlna::s_http = nullptr;
char *Dlna::s_scratchRaw = nullptr;
uint32_t Dlna::s_lastAliveMs = 0;
uint32_t Dlna::s_lastIp = 0;
uint8_t Dlna::s_dmrTransport = 0;
uint8_t Dlna::s_dmrStatus = 0;
Dlna::ArbitrateFn Dlna::s_arbFn = nullptr;
Dlna::StateCb Dlna::s_stateCb = nullptr;
const char *Dlna::s_startErr = "";
const char *Dlna::s_startStage = "";

void Dlna::soapHandler(DlnaHttpReq *, DlnaHttpResp *) {}
bool Dlna::handleSoap(DlnaHttpReq *, DlnaHttpResp *, DlnaService, DlnaAction) { return true; }
void Dlna::taskTramp(void *) {}
bool Dlna::refreshLocation() { return false; }
void Dlna::publishAlive(bool) {}

/* 场景注态（sim/main.cpp dlna 系场景）：0=ADVERTISING 1=PLAYING 2=PAUSED 3=CONNECTING */
static int s_dlnaFake = 0;
static char s_dlnaFakeTitle[96] = "";
void simDlnaSetState(int st, const char *title)
{
    s_dlnaFake = st;
    if (st != 0)
        Dlna::start(nullptr); /* 注态即视为服务已 start（桩：置 s_started；否则 state() 恒 IDLE） */
    snprintf(s_dlnaFakeTitle, sizeof(s_dlnaFakeTitle), "%s", title ? title : "");
}

bool Dlna::start(const char *deviceName)
{
    (void)deviceName;
    s_started = true; /* sim：立即进广播态（渲染「等待手机推送」分支） */
    return true;
}
void Dlna::stop() { s_started = false; }
/* §7.25 sim：无队列/历史，下一曲/上一曲恒 false；单击停播仅切本地桩态 */
Dlna::TrackCb Dlna::s_trackCb = nullptr;
char *Dlna::s_prevUri = nullptr; /* 内存批 1 B3 同步 */
char Dlna::s_prevTitle[96] = "";
bool Dlna::nextTrack() { return false; }
bool Dlna::prevTrack() { return false; }
void Dlna::togglePlayStop()
{
    if (s_dlnaFake == 1)
        s_dlnaFake = 0;
    else
        s_dlnaFake = 1;
}
/* §7.24 P0-1 退净判据（sim：未 started 且 ctx 已释放即退净） */
bool Dlna::drained() { return !s_started && s_ctxFreed.load(); }
Dlna::State Dlna::state()
{
    if (!s_started)
        return Dlna::State::IDLE;
    switch (s_dlnaFake)
    {
    case 1: return Dlna::State::PLAYING;
    case 2: return Dlna::State::PAUSED;
    case 3: return Dlna::State::CONNECTING;
    default: return Dlna::State::ADVERTISING;
    }
}
bool Dlna::streaming()
{
    Dlna::State s = state();
    return s == Dlna::State::CONNECTING || s == Dlna::State::PLAYING || s == Dlna::State::PAUSED;
}
const char *Dlna::metaTitle() { return s_dlnaFakeTitle; }
bool Dlna::enabled() { return s_enabled; }
const char *Dlna::metaArtist() { return s_dlnaFake == 1 || s_dlnaFake == 2 ? "周杰伦" : ""; }
const char *Dlna::metaAlbum() { return s_dlnaFake == 1 || s_dlnaFake == 2 ? "叶惠美" : ""; }
uint32_t Dlna::metaDurSec() { return (s_dlnaFake == 1 || s_dlnaFake == 2) ? 269 : 0; }
bool Dlna::lastError() { return false; }
void Dlna::setEnabled(bool en) { s_enabled = en; } /* sim：内存态（disable 即停广播语义由 stop 承担） */

/* 音频推送终极形态新增接口（CastUI 诊断视图/CastSvc 准入门依赖；sim 桩） */
Dlna::AdmitFn Dlna::s_admitFn = nullptr;
uint32_t Dlna::s_stackHwmBytes = 0;
uint32_t Dlna::stackHwmBytes() { return 8200; } /* sim 演示值（真机=任务内采样镜像） */
bool Dlna::canaryBroken() { return false; } /* sim：canary 恒好 */
/* lastStartErr/Stage=头内联（读 s_startErr/s_startStage，桩静态成员空串） */
void Dlna::canaryCheck(const char *) {}
void Dlna::tick() {}
bool Dlna::playUri(const char *, const char *) { return true; }
void Dlna::pause() {}
void Dlna::play() {}
void Dlna::stopStream() {}
void Dlna::setVolume100(int) {}
int Dlna::volume100() { return 50; }


/* ===== 2.25.0 subscription module sim stubs (ARDUINO-only bodies) ===== */
#include "RadioSub.h"
#include "PodSub.h"
extern "C" {
void radioSubInit(void) {}
bool radioSubGetUrl(char *buf, size_t cap) { if (buf && cap) buf[0] = 0; return false; }
bool radioSubSetUrl(const char *, char *, size_t) { return true; }
void radioSubRequestRefresh(void) {}
bool radioSubPending(void) { return false; }
bool radioSubRefreshing(void) { return false; }
bool radioSubSyncOnce(void) { return true; }
bool radioSubInfo(char *msg, size_t cap, int *cats, int *stns, bool *ok, uint32_t *at)
{
    if (msg && cap) snprintf(msg, cap, "%s", "unconfigured");
    if (cats) *cats = 0;
    if (stns) *stns = 0;
    if (ok) *ok = false;
    if (at) *at = 0;
    return false;
}
void podsub_init(void) {}
bool podsub_get_url(char *buf, size_t cap) { if (buf && cap) buf[0] = 0; return false; }
bool podsub_set_url(const char *, char *, size_t) { return true; }
bool podsub_get_local(char *buf, size_t cap) { if (buf && cap) buf[0] = 0; return false; }
bool podsub_set_local(const char *, char *, size_t) { return true; }
void podsub_request_refresh(void) {}
bool podsub_pending(void) { return false; }
uint32_t podsub_req_gen(void) { return 0; }
bool podsub_refreshing(void) { return false; }
bool podsub_sync_once(void) { return true; }
uint8_t podsub_get_mode(void) { return 0; } /* 2.26.49 B 方案：SettingsUI mode2 提示行调用 */
void podsub_set_mode(uint8_t) {}
/* ===== 播客订阅假体种子（宣传视频专用，2026-11-19）=====
 * 真机 PodSub 从 RSS 拉取；sim 无网络，注入 4 个主题/23 集固定数据，
 * 让「网收 → 播客源 → 主题 → 节目 → 播放」全链可在模拟器出图。
 * 数据仅存在于 sim 桩，不进固件；不影响既有订阅/QTFM 场景（源隔离）。 */
struct SimPodFeed
{
    const char *name;
    const char *eps[10];
    int n;
};
static const SimPodFeed kSimPod[] = {
    {"三体广播剧", {"第1集 科学边界", "第2集 红岸基地", "第3集 三体游戏", "第4集 古筝行动",
                    "第5集 面壁计划", "第6集 黑暗森林", "第7集 威慑纪元", "第8集 死神永生"}, 8},
    {"明朝那些事儿", {"001 开局一只碗", "002 投奔郭子兴", "003 高筑墙 广积粮", "004 鄱阳湖大战",
                      "005 永乐大帝", "006 土木堡之变"}, 6},
    {"声动早咖啡", {"Vol.1102 一周商业速览", "Vol.1101 AI 与工作", "Vol.1100 消费新趋势",
                    "Vol.1099 城市与年轻人", "Vol.1098 年终盘点"}, 5},
    {"观复嘟嘟", {"第1集 说玉", "第2集 说瓷", "第3集 说家具", "第4集 说文房"}, 4},
};
static const int kSimPodN = (int)(sizeof(kSimPod) / sizeof(kSimPod[0]));

bool podsub_info(char *msg, size_t cap, int *feeds, int *eps, bool *ok, uint32_t *at)
{
    int total = 0;
    for (int i = 0; i < kSimPodN; i++) total += kSimPod[i].n;
    if (msg && cap) snprintf(msg, cap, "%d 个主题 · %d 集", kSimPodN, total);
    if (feeds) *feeds = kSimPodN;
    if (eps) *eps = total;
    if (ok) *ok = true;
    if (at) *at = 0;
    return true;
}
int podsub_feed_count(void) { return kSimPodN; }
const char *podsub_feed_name(int i) { return (i >= 0 && i < kSimPodN) ? kSimPod[i].name : ""; }
int podsub_feed_ep_count(int i) { return (i >= 0 && i < kSimPodN) ? kSimPod[i].n : 0; }
const char *podsub_ep_name(int i, int e)
{
    return (i >= 0 && i < kSimPodN && e >= 0 && e < kSimPod[i].n) ? kSimPod[i].eps[e] : "";
}
bool podsub_ep_url(int i, int e, char *buf, size_t cap)
{
    if (!buf || cap == 0) return false;
    if (i < 0 || i >= kSimPodN || e < 0 || e >= kSimPod[i].n) { buf[0] = 0; return false; }
    snprintf(buf, cap, "http://sim.local/pod/f%02de%03d.m4a", i, e);
    return true;
}
bool podsub_preload_feed(int i) { return i >= 0 && i < kSimPodN; }

/* ===== 2.26.2 播放中强制刷新订阅：进度/恢复桩（SubSyncUI 场景出图用） ===== */
static RadioSubProgress s_simRadioProg = {SUB_STAGE_DOWNLOAD, 0, 0, SUB_OK, false};
static PodSubProgress s_simPodProg = {SUB_STAGE_DOWNLOAD, 0, 0, SUB_OK};
void radioSubProgressGet(RadioSubProgress *o) { if (o) *o = s_simRadioProg; }
void radioSubCancel(void) { s_simRadioProg.cancel = true; }
void radioSubForceSettle(bool, const char *) {}
void podsub_progress_get(PodSubProgress *o) { if (o) *o = s_simPodProg; }
void podsub_set_forced_budget(uint32_t) {}
void podsub_force_settle(bool, const char *, uint32_t) {}

extern "C" void radioSubSimProgress(uint8_t stage, int32_t got, int32_t total)
{
    s_simRadioProg.stage = stage;
    s_simRadioProg.got = got;
    s_simRadioProg.total = total;
}
extern "C" void podsubSimProgress(uint8_t stage, int32_t got, int32_t total)
{
    s_simPodProg.stage = stage;
    s_simPodProg.got = got;
    s_simPodProg.total = total;
}
uint32_t podsub_generation(void) { return 1; }
}

/* 2.26.2 NetRadio 页外恢复（C++ linkage，须在 extern "C" 块外） */
bool netradio_restore_session(void) { return true; }
void netradio_wifi_keep_rearm(void) {}

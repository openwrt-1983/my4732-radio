/**
 * @file wifi_prov_stub.cpp
 * @brief PC 模拟器假体：WiFi 凭据仓（RAM 镜像）+ 配网任务（脚本化状态机）
 *
 * 对齐 radio_stub/weather_stub 惯例：真机 lib/WifiCreds（NVS）与 lib/WifiProv（SoftAP/
 * WebServer）不进 sim，由本文件顶替（同签名 API，见 docs/WiFi配网方案.md §4）。
 * 场景注入 uiSimSetProvScene(kind)（sim/main.cpp prov* 场景用）：
 *   0=等待手机连接  1=正在连接  2=已连接成功  3=连接失败（密码错）
 */
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

#include "WifiCreds.h"
#include "WifiProv.h"
#include "ConfigStore.h" /* ConfigStore 假体类型 */

/* 背光活动打点假体（真机 lib/Brightness 不进 sim；v3.1 配网页常亮用）。
 * weak：radio_stub.cpp 同名强符号并存（两 stub 同链 sim.exe 时取强者，行为同） */
__attribute__((weak)) bool brightness_activity_ping(void) { return false; }

/* ===== 凭据仓（RAM 镜像） ===== */
static WifiStoreData s_store;
static bool s_inited = false;

void wifiStoreInit(void)
{
    if (!s_inited)
    {
        memset(&s_store, 0, sizeof(s_store));
        s_inited = true;
        /* sim 默认无凭据：可走"首次引导"页面流；needProv 由各 sim 主程序自行决定 */
    }
}

uint8_t wifiStoreCount(void) { return s_store.n; }

bool wifiStoreGet(uint8_t idx, char *ssid, size_t ssidCap, char *pass, size_t passCap)
{
    return wstoreGet(&s_store, idx, ssid, ssidCap, pass, passCap);
}

void wifiStorePut(const char *ssid, const char *pass)
{
    wstorePut(&s_store, ssid, pass);
    printf("[stub] wstore put %s (n=%u)\n", ssid, s_store.n);
}

void wifiStoreClear(void)
{
    wstoreClear(&s_store);
    printf("[stub] wstore cleared\n");
}

bool wifiStoreSkipGet(void) { return s_store.skip; }
void wifiStoreSetSkip(bool skip) { s_store.skip = skip; }

/* 仓版本号（真机 WifiCreds.cpp RAM 计数的 PC 镜像；WiFi设置方案 §8 D1） */
static uint8_t s_storeVer = 0;
uint8_t wifiStoreVer(void) { return s_storeVer; }

bool wifiStoreDel(uint8_t idx)
{
    bool ok = wstoreDel(&s_store, idx);
    if (ok)
    {
        s_storeVer++;
        printf("[stub] wstore del idx=%u (n=%u)\n", (unsigned)idx, s_store.n);
    }
    return ok;
}

bool wifiStoreTop(uint8_t idx)
{
    bool ok = wstoreTop(&s_store, idx);
    if (ok)
    {
        s_storeVer++;
        printf("[stub] wstore top idx=%u (n=%u)\n", (unsigned)idx, s_store.n);
    }
    return ok;
}

/* 已存网络种子注入（WiFi设置方案 §4.3）：仅 setsaved* 场景在进页前调用。
 * wstorePut 前插语义 ⇒ [0]=第 n 条注入项：故把演示主角「家里WiFi-5G」排在第 3 位
 * （n=3 默认场景 [0]=家里WiFi-5G）；firstboot 锚点判定发生在 inject 之前，不受污染 */
extern "C" void uiSimSeedWifiCreds(int n)
{
    static const char *SEED[] = {"手机热点", "备用WiFi", "家里WiFi-5G", "Office", "宿舍"};
    wstoreClear(&s_store);
    for (int i = 0; i < n && i < WSTORE_CAP; i++)
        wstorePut(&s_store, SEED[i], "12345678");
    printf("[stub] wstore seeded %d (n=%u)\n", n, s_store.n);
}

/* ===== g_wifiOwner（WifiCreds.cpp 不进 sim，单点定义在此） ===== */
volatile uint8_t g_wifiOwner = WIFI_OWNER_NONE;

/* ===== 配网任务假体（脚本化快照） ===== */
static int s_scene = 0;
static bool s_active = false;
static const char *SCEN_APSSID = "My4732Radio-A1B2";
static const char *SCEN_QR = "WIFI:T:nopass;S:My4732Radio-A1B2;;"; /* v1.1 开放热点 */

extern "C" void uiSimSetProvScene(int kind) { s_scene = kind; }

void wifiProvInit(void) {}

bool wifiProvStart(void)
{
    s_active = true;
    printf("[stub] prov start (scene=%d)\n", s_scene);
    return true;
}

int wifiProvStartRes(void) /* 附录 Q：UI 走结果码接口，stub 恒成功 */
{
    return wifiProvStart() ? WPROV_START_OK : WPROV_START_BUSY;
}

void wifiProvStop(void)
{
    s_active = false;
    printf("[stub] prov stop\n");
}

void wifiProvPoll(WifiProvSnap *out)
{
    memset(out, 0, sizeof(*out));
    if (!s_active)
        return;
    snprintf(out->apSsid, sizeof(out->apSsid), "%s", SCEN_APSSID);
    snprintf(out->qrPayload, sizeof(out->qrPayload), "%s", SCEN_QR);
    out->stationNum = 1; /* 场景默认"手机已连" */
    switch (s_scene)
    {
    case 1: /* 正在连接 */
        out->phase = WPROV_CONN;
        snprintf(out->staSsid, sizeof(out->staSsid), "Home-WiFi-5G");
        break;
    case 2: /* 已连接 */
        out->phase = WPROV_OK_CLOSING;
        snprintf(out->staSsid, sizeof(out->staSsid), "Home-WiFi-5G");
        snprintf(out->staIp, sizeof(out->staIp), "192.168.5.23");
        break;
    case 3: /* 失败（密码错） */
        out->phase = WPROV_AP_UP;
        out->result = WPROV_RES_FAIL;
        snprintf(out->err, sizeof(out->err), "密码错误或鉴权失败");
        break;
    case 4: /* 已联网进入配网页（2026-10-31 局域网配置 ④ 行）：IP 取长值压宽度边界 */
        out->phase = WPROV_AP_UP;
        out->stationNum = 0;
        snprintf(out->staIp, sizeof(out->staIp), "192.168.111.100");
        break;
    default: /* 0：等待手机连接 */
        out->phase = WPROV_AP_UP;
        out->stationNum = 0;
        break;
    }
}

static ConfigResult simRO()
{
    ConfigResult r = {false, (uint16_t)CFG_E_READONLY, "sim"};
    return r;
}

/* ===== ConfigStore 假体（sim 不编 ConfigStore.cpp；Radio/NetRadio sim 侧无目录功能） ===== */
void configStoreInit(void) {}
bool configStoreMounted(void) { return false; }
bool configStoreReadonly(void) { return true; }
ConfigVersion configNetVersion(void) { return {0, 0}; }
bool configGetRadioBand(uint8_t, RadioPresetSlot out[CFG_SLOTS], uint32_t *rev)
{
    for (int i = 0; i < CFG_SLOTS; i++) { out[i].freqKhz = 0; out[i].name[0] = 0; }
    if (rev) *rev = 0;
    return false;
}
ConfigResult configSetRadioSlot(uint8_t, uint8_t, uint32_t, const char *) { return simRO(); }
ConfigResult configSetRadioBand(uint8_t, const RadioPresetSlot *, uint32_t) { return simRO(); }
/* ===== 收藏功能补全（docs/收藏功能补全方案.md §5 行10）：ConfigStore 小目录假体 =====
 * 原三读接口恒 false → favPage 本地/订阅条目在 sim 全判死、无法出活/死两态图。
 * 2 类：id=1「新闻」3 台（id 1..3）/ id=2「音乐」2 台（id 11..12）；
 * 仅读接口落地（favResolveNet/失效校验消费），写接口仍 simRO。
 * 注意：NetRadio 视图走 radio_stub 自有 NET_CATS 表，不读本目录——本假体只服务
 * FavUI 的 id 反查/失效校验链，勿当网收视图数据源。 */
static bool simNetStation(uint16_t id, NetStationRec *o)
{
    if (!o) return false;
    memset(o, 0, sizeof(NetStationRec));
    if (id >= 1 && id <= 3)
        snprintf(o->name, sizeof(o->name), "新闻台%u", (unsigned)id);
    else if (id >= 11 && id <= 12)
        snprintf(o->name, sizeof(o->name), "音乐台%u", (unsigned)id);
    else
        return false;
    o->id = id;
    snprintf(o->url, sizeof(o->url), "http://sim.local/%u", (unsigned)id);
    o->status = 0;
    return true;
}
bool configGetNetIndex(NetCatEntry *out, int *count, ConfigVersion *ver)
{
    if (!out || !count) return false;
    memset(out, 0, sizeof(NetCatEntry) * 2);
    out[0].id = 1;
    snprintf(out[0].name, sizeof(out[0].name), "新闻");
    out[0].count = 3;
    out[1].id = 2;
    snprintf(out[1].name, sizeof(out[1].name), "音乐");
    out[1].count = 2;
    *count = 2;
    if (ver) { ver->epoch = 1; ver->gen = 1; }
    return true;
}
bool configGetNetStationPage(int catId, int startIdx, NetStationRec *out, int cap, int *n)
{
    if (!out || !n || catId <= 0 || startIdx < 0) return false;
    int lo = (catId == 1) ? 1 : (catId == 2 ? 11 : -1);
    int cnt = (catId == 1) ? 3 : (catId == 2 ? 2 : 0);
    if (lo < 0) return false;
    int got = 0;
    for (int i = startIdx; i < cnt && got < cap; i++)
        if (simNetStation((uint16_t)(lo + i), &out[got])) got++;
        else break;
    *n = got;
    return true;
}
bool configGetNetStationById(int catId, int stnId, NetStationRec *out)
{
    (void)catId; /* 台 id 全目录唯一（ConfigTypes.h 口径），类 id 不参判 */
    return simNetStation((uint16_t)stnId, out);
}
ConfigResult configSetNetStation(int, int, const NetStationRec *, ConfigVersion) { return simRO(); }
ConfigResult configDelNetStation(int, int, ConfigVersion) { return simRO(); }
ConfigResult configMoveNetStation(int, int, int, ConfigVersion) { return simRO(); }
ConfigResult configAddNetCat(const char *, int *, ConfigVersion) { return simRO(); }
ConfigResult configSetNetCatName(int, const char *, ConfigVersion) { return simRO(); }
ConfigResult configDelNetCat(int, bool, ConfigVersion) { return simRO(); }
ConfigResult configNetImportCat(int, const char *, const NetStationRec *, int, ConfigVersion, int *, ConfigVersion *) { return simRO(); }
void configStoreSetNetSource(const ConfigNetSource *) {}
ConfigResult configNetReseed(void) { return simRO(); }

/* ===== WifiConn 假体（v2.23.194 docs/WiFi状态统一与配置交互修复方案.md §2/§3；
 * 真机 lib/WifiConn（FreeRTOS/Arduino）不进 sim，本段同签名顶替。
 * kick→CONNECTING 后 ~800ms（lv_tick 时基）自动落 OK+固定 IP——页面 300ms 轮询
 * 恰好捕获在途与终态两拍（场景出图：正在连接 toast → 已连接 IP toast）；
 * uiSimSetWifiPrio 可强制任意相位（失败场景用）。 ===== */
#include "WifiConn.h"
#include <lvgl.h>

static WifiConnPhase s_prioPhase = WIFICONN_IDLE;
static uint32_t s_prioKickAt = 0;
static char s_prioIp[16] = "";
static bool s_linkUp = true;
static char s_linkSsid[33] = "SimHome-5G";
static char s_linkIp[16] = "192.168.1.88";

extern "C" void uiSimSetWifiPrio(int phase, const char *ip)
{
    s_prioPhase = (WifiConnPhase)phase;
    if (ip) snprintf(s_prioIp, sizeof(s_prioIp), "%s", ip);
}

extern "C" void uiSimSetWifiLink(int up, const char *ssid, const char *ip)
{
    s_linkUp = (up != 0);
    if (ssid) snprintf(s_linkSsid, sizeof(s_linkSsid), "%s", ssid);
    if (ip) snprintf(s_linkIp, sizeof(s_linkIp), "%s", ip);
}

bool wifiPrioKick(void)
{
    if (s_prioPhase == WIFICONN_CONNECTING)
        return true; /* 在途合并 */
    s_prioPhase = WIFICONN_CONNECTING;
    s_prioKickAt = lv_tick_get();
    return true;
}

WifiConnPhase wifiPrioPhase(void)
{
    if (s_prioPhase == WIFICONN_CONNECTING && lv_tick_get() - s_prioKickAt > 800)
    {
        s_prioPhase = WIFICONN_OK;
        snprintf(s_prioIp, sizeof(s_prioIp), "192.168.1.66");
    }
    return s_prioPhase;
}

void wifiPrioResultIp(char *buf, size_t n)
{
    if (!buf || !n) return;
    if (wifiPrioPhase() == WIFICONN_OK)
        snprintf(buf, n, "%s", s_prioIp);
    else
        buf[0] = 0;
}

void wifiLinkInfo(WifiLinkInfo *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->up = s_linkUp;
    if (!s_linkUp)
    {
        snprintf(out->ip, sizeof(out->ip), "0.0.0.0");
        return;
    }
    snprintf(out->ssid, sizeof(out->ssid), "%s", s_linkSsid);
    snprintf(out->ip, sizeof(out->ip), "%s", s_linkIp);
    snprintf(out->mask, sizeof(out->mask), "255.255.255.0");
    snprintf(out->gw, sizeof(out->gw), "192.168.1.1");
    snprintf(out->dns1, sizeof(out->dns1), "192.168.1.1");
    snprintf(out->dns2, sizeof(out->dns2), "223.5.5.5");
    out->rssi = -52;
    out->channel = 6;
    out->level = 3;
}

/* 无线功率应用空桩（真机 WifiCreds.cpp；sim 无射频硬件——docs/无线功率设置方案.md v1.1
 * 互审 P0-2：SettingsUI 调本符号，缺桩则双模拟器 undefined reference） */
bool wifiTxPowerApply(void) { return false; }

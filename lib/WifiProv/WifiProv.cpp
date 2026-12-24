/**
 * @file WifiProv.cpp
 * @brief WiFi 扫码配网任务层实现（docs/WiFi配网方案.md §6）
 *
 * 要点（复审修订已吸收）：
 *  - 主循环节奏 25ms：dns.processNextRequest()+server.handleClient() 每圈执行，
 *    门户探测响应慢会直接导致手机弹窗失败；状态机超时全部按时间戳判定。
 *  - 凭据仅在 STA 实际连上（WL_CONNECTED+IP）后写 NVS（wifiStorePut）。
 *  - OK_CLOSING 门户保持（六项优化方案 §C，取代原 ack 1s/兜底 15s 关流）：连上后热点
 *    保持，手机跳配置门户继续编辑；收尾=10 分钟无我方 API 请求（s_lastReqMs）或自成功
 *    起 20 分钟绝对上限，超时按 RES_OK 收尾（UI 跳 okPage）。设备短按=成功收尾。
 *  - owner 生命周期：START 用 __atomic CAS 取（NONE→PROV）；收尾固定
 *    停服务→关 WiFi→释放 owner，与既有"迟到断网"仲裁约定兼容。
 *  - WiFi 事件注册断连 reason（密码错/找不到网络），停止时 removeEvent 防迟到回调。
 *  - 扫描：/api/scan 无进行中且缓存陈旧(>10s)才起异步扫描，轮询绝不重启扫描。
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <esp_mac.h>
#include <esp_wifi.h>
#include <esp_heap_caps.h> /* 附录 Q：内存水位取证 */

#include "WifiProv.h"
#include "WifiProvLogic.h"
#include "../RemoteCtl/RcHttp.h" /* 门户优先让位（v7 定案①） */
#include "WifiCreds.h"
#include "ConfigStore.h"
#include "NetRadio.h" /* netradio_wifi_release_request（§17.15 owner 释放请求，v7 保留） */
#include "Weather.h"  /* weather_wifi_release_request（§17.15 owner 释放请求，v7 保留） */
#include "prov_page.h" /* gzip HTML（tools/gen_prov_page.py 生成） */
/* v7 注（2026-11-21 审查 nit）：配置段端点移交 RC 页后，Radio/RbSync/OtaAgent/OtaUrl/
 * RadioSub/PodSub/WebDavCfg/WebDavUI/LittleFS 等 include 已随处理器一并移除（首刀曾误删
 * NetRadio/Weather 两头——wifi_release_request 在 owner 释放请求路径仍用，编译器抓回）；
 * 配置读写权威 API 在各自模块（RC 页走 /api/rc/* 直调），门户不再中转。 */

/* ===== 会话状态（仅 wprov 任务上下文访问） ===== */
static QueueHandle_t s_cmdQ = NULL;
static SemaphoreHandle_t s_snapMu = NULL;
static WifiProvSnap s_snap;
static WebServer *s_server = NULL;
static DNSServer *s_dns = NULL;
static wifi_event_id_t s_evId = -1;
static volatile bool s_startReq = false; /* wifiProvStart 已受理未结束（UI 判定用） */
static volatile bool s_active = false;
/* 2026-11-02 互审 P1-2：本会话 STA 是否已连上并写仓（成功判定）。用独立标志而非
 * endSession 的 result——OK_CLOSING 期间用户手动退出走 RES_STOP，result 不是 OK，
 * 但配网其实已成功，收尾仍须踢醒 netSvc。 */
static bool s_provConnected = false;

/* ===== 附录 Q：任务按需化生命周期（16K 栈从「开机常驻」改「按需+停泊 30s 自灭」） =====
 * s_taskHandle/s_parked 的写者=UI 线程（start 建任务）与任务自身（自灭），全部判定在
 * s_lifeMu 内；lost-start 以 s_dieSem 唤醒消除（互审 A-P1-1）：START 先入队后 give，
 * 任务从停泊 take 醒来回循环消费队列，两条时序（give 先于/后于 take）都不丢命令。 */
static TaskHandle_t s_taskHandle = NULL;    /* NULL=任务不存在（自灭后/未创建） */
static SemaphoreHandle_t s_lifeMu = NULL;   /* 生命周期互斥 */
static SemaphoreHandle_t s_dieSem = NULL;   /* 停泊唤醒（外部 START 已入队） */
static volatile bool s_parked = false;      /* 任务空闲停泊中（等 START 或超时自灭） */
#define WPROV_PARK_TIMEOUT_MS 30000         /* 停泊窗：无 START 请求 30s 自灭回收 16K */

#define TAG "[wprov] " /* 打印前缀（字面量宏，便于 printf 直拼） */

/* ---- 定时常量 ---- */
#define WPROV_TICK_MS 25
#define WPROV_CONN_TIMEOUT_MS 15000      /* CONN 试连上限 */
/* 门户保持（六项优化方案 §C）：连上后热点不再秒关——手机跳配置门户继续编辑；
 * 收尾=10 分钟无我方 API 请求（s_lastReqMs，前端跳转前轮询/跳转后门户页请求均刷新）
 * 或自成功起 20 分钟绝对上限（防永久开放热点） */
#define WPROV_OK_KEEP_IDLE_MS (10UL * 60UL * 1000UL)
#define WPROV_OK_KEEP_ABS_MS (20UL * 60UL * 1000UL)
#define WPROV_SESSION_TIMEOUT_MS (5UL * 60UL * 1000UL) /* 无活动上限（任一 /api 请求刷新） */
#define WPROV_ABS_TIMEOUT_MS (20UL * 60UL * 1000UL)    /* 门户会话绝对上限（防永久开放） */
#define WPROV_WRITE_GAP_MS 500                          /* 配置写间隔（429） */
#define WPROV_SCAN_STALE_MS 10000        /* 扫描缓存陈旧判定 */

/* ---- 试连/收尾运行态 ---- */
static char s_connSsid[WSTORE_SSID_MAX + 1];
static char s_connPass[WSTORE_PASS_MAX + 1];
static uint32_t s_connStartMs = 0;
static uint32_t s_okAtMs = 0;
static uint32_t s_ackedAtMs = 0;
static bool s_acked = false;
static uint32_t s_sessionWaitMs = 0; /* AP_UP 阶段累计（CONN/OK 不计入） */
static volatile uint8_t s_discReason = 0; /* WiFi 事件上下文写入（uint8 原子） */

/* ---- 扫描运行态 ---- */
static bool s_scanActive = false;
static uint32_t s_scanStartMs = 0;
static String s_scanJson;  /* [{"s","r","l"},...]（scanComplete 后重建） */
static uint32_t s_scanDoneMs = 0;

/* ---- 门户运行态（限流；v3 用户修订：去配对码/令牌/恢复 nonce） ---- */
static uint32_t s_lastReqMs = 0; /* 任一 /api 请求时间（活动刷新） */
static uint32_t s_absStartMs = 0;/* 会话绝对起点 */
static uint32_t s_lastWriteMs = 0;

/* ===== 快照写小工具（锁内字段级更新） ===== */
static void snapSetPhase(uint8_t phase)
{
    xSemaphoreTake(s_snapMu, portMAX_DELAY);
    s_snap.phase = phase;
    xSemaphoreGive(s_snapMu);
}

static void snapSetFail(const char *err)
{
    xSemaphoreTake(s_snapMu, portMAX_DELAY);
    s_snap.phase = WPROV_AP_UP;
    s_snap.result = WPROV_RES_FAIL;
    snprintf(s_snap.err, sizeof(s_snap.err), "%s", err);
    xSemaphoreGive(s_snapMu);
}

/* ===== WiFi 事件（WiFi 任务上下文：只写 u8） ===== */
static void onWifiEvent(WiFiEvent_t event, WiFiEventInfo_t info)
{
    if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED)
        s_discReason = (uint8_t)info.wifi_sta_disconnected.reason;
}

/* ===== HTTP 接口（handleClient 与状态机同在 wprov 任务上下文，无需互斥） ===== */

static void hIndex()
{
    s_lastReqMs = millis();

    s_server->sendHeader("Content-Encoding", "gzip");
    s_server->sendHeader("Cache-Control", "no-cache");
    s_server->send_P(200, "text/html", (const char *)PROV_PAGE_GZ, PROV_PAGE_GZ_LEN);
}

static void hScan()
{
    s_lastReqMs = millis();

    uint32_t now = millis();
    bool stale = (now - s_scanDoneMs > WPROV_SCAN_STALE_MS);
    if (!s_scanActive && (s_scanJson.length() == 0 || stale))
    {
        /* 只在无进行中扫描且缓存缺失/陈旧时起扫（复审修正：轮询绝不重启扫描） */
        WiFi.scanNetworks(true /*async*/, true /*show_hidden*/);
        s_scanActive = true;
        s_scanStartMs = now;
        LOG_PRINTLN(TAG " async scan started");
    }
    const char *ph = s_scanActive ? "running" : (s_scanJson.length() ? "ready" : "idle");
    String out = String("{\"phase\":\"") + ph + "\",\"age\":" +
                 (s_scanJson.length() ? (now - s_scanDoneMs) / 1000 : -1) +
                 ",\"list\":" + (s_scanJson.length() ? s_scanJson : String("[]")) + "}"; /* 修复(2026-09-29)：s_scanJson 已是序列化数组，原再包 [ ] 成双层嵌套，
                  * 页面 JS 渲染抛异常被静默吞 → "扫描中…"永挂（真机实锤） */
    s_server->send(200, "application/json", out);
}

static void hSave()
{
    s_lastReqMs = millis();

    String body = s_server->arg("plain");
    if (body.length() > 1024)
    { /* 恶意超长体拒绝（复审补充项）；WebServer 收包上限另见方案 §12 说明 */
        s_server->send(413, "application/json", "{\"ok\":false,\"err\":\"too large\"}");
        return;
    }
    JsonDocument doc; /* ArduinoJson v7（对齐 WeatherParse 惯用法） */
    if (deserializeJson(doc, body) != DeserializationError::Ok)
    {
        s_server->send(400, "application/json", "{\"ok\":false,\"err\":\"bad json\"}");
        return;
    }
    const char *ssid = doc["s"] | "";
    const char *pass = doc["p"] | "";
    int v = wprovValidateCreds(ssid, pass);
    if (v == 1)
    {
        s_server->send(400, "application/json", "{\"ok\":false,\"err\":\"bad ssid\"}");
        return;
    }
    if (v == 2)
    {
        s_server->send(400, "application/json", "{\"ok\":false,\"err\":\"bad pass\"}");
        return;
    }

    uint8_t phase;
    xSemaphoreTake(s_snapMu, portMAX_DELAY);
    phase = s_snap.phase;
    xSemaphoreGive(s_snapMu);
    if (phase == WPROV_OK_CLOSING)
    { /* 已连上收尾中：不再接受新的试连请求 */
        s_server->send(409, "application/json", "{\"ok\":false,\"err\":\"busy\"}");
        return;
    }

    snprintf(s_connSsid, sizeof(s_connSsid), "%s", ssid);
    snprintf(s_connPass, sizeof(s_connPass), "%s", pass);
    s_discReason = 0;
    s_connStartMs = millis();
    xSemaphoreTake(s_snapMu, portMAX_DELAY);
    s_snap.phase = WPROV_CONN;
    s_snap.result = WPROV_RES_NONE;
    s_snap.err[0] = 0;
    snprintf(s_snap.staSsid, sizeof(s_snap.staSsid), "%s", s_connSsid);
    xSemaphoreGive(s_snapMu);
    if (s_connPass[0])
        WiFi.begin(s_connSsid, s_connPass);
    else
        WiFi.begin(s_connSsid); /* 开放网络 */
    wifiTxPowerApply(); /* 无线功率（方案 v1.1 §3.3 #3）：配网页试连后按档位设置 */
    LOG_PRINTF(TAG "save: %s\n", s_connSsid);
    s_server->send(200, "application/json", "{\"ok\":true}");
}

static void hStatus()
{
    s_lastReqMs = millis();

    uint8_t phase, result;
    char staSsid[33], staIp[16], err[48];
    xSemaphoreTake(s_snapMu, portMAX_DELAY);
    phase = s_snap.phase;
    result = s_snap.result;
    snprintf(staSsid, sizeof(staSsid), "%s", s_snap.staSsid);
    snprintf(staIp, sizeof(staIp), "%s", s_snap.staIp);
    snprintf(err, sizeof(err), "%s", s_snap.err);
    xSemaphoreGive(s_snapMu);

    const char *st = "wait";
    if (phase == WPROV_CONN)
        st = "conn";
    else if (phase == WPROV_OK_CLOSING)
        st = "ok";
    else if (phase == WPROV_AP_UP && result == WPROV_RES_FAIL)
        st = "fail";

    if (st[0] == 'o')
    { /* 手机首次拉到 ok 打点（取证用；门户保持期收尾已改 §C 超时闸，不再驱动关流） */
        if (!s_acked)
        {
            s_acked = true;
            s_ackedAtMs = millis();
        }
    }

    /* err 为中文 UTF-8 直出（浏览器按 UTF-8 解）；ssid/ip 走 ArduinoJson 转义 */
    JsonDocument doc;
    doc["st"] = st;
    doc["s"] = staSsid;
    doc["ip"] = staIp;
    doc["err"] = err;
    String out;
    serializeJson(doc, out);
    s_server->send(200, "application/json", out);
}

static void hNotFound()
{
    /* 强制门户核心：一切未知路径（含 iOS/Android 探测 URL）302 回配置页 */
    s_server->sendHeader("Location", String("http://") + WiFi.softAPIP().toString() + "/", true);
    s_server->send(302, "text/plain", "");
}

/* ===== 门户服务端（限流/只读 503/全键 CAS；v3 用户修订：去配对码令牌） ===== */

static void sendJson(int code, const String &body)
{
    s_server->send(code, "application/json", body);
}
static void sendErr(uint16_t code, const char *msg)
{
    String b = "{\"err\":\"";
    b += msg;
    b += "\"}";
    sendJson(code, b);
}

/* 写接口公共门卫：限流 + 只读（v3 用户修订：去配对码/令牌；防误删靠页面二次确认）。
 * needStorage=false：凭据类操作（NVS 仓，与 ConfigStore 无关）跳过存储前置。 */
static bool apiWriteGuard(bool needStorage = true)
{
    s_lastReqMs = millis();
    if (needStorage && !configStoreMounted())
    {
        sendErr(503, "storage absent");
        return false;
    }
    if (needStorage && configStoreReadonly())
    {
        sendErr(503, "storage readonly");
        return false;
    }
    uint32_t now = millis();
    if (s_lastWriteMs && now - s_lastWriteMs < WPROV_WRITE_GAP_MS)
    {
        sendErr(429, "rate limited");
        return false;
    }
    s_lastWriteMs = now;
    return true;
}

static void hWifiList()
{
    s_lastReqMs = millis();
    JsonDocument doc;
    JsonArray arr = doc.to<JsonArray>();
    char ssid[33], pass[64];
    uint8_t n = wifiStoreCount();
    for (uint8_t i = 0; i < n; i++)
    {
        if (!wifiStoreGet(i, ssid, sizeof(ssid), pass, sizeof(pass)))
            break;
        JsonObject o = arr.add<JsonObject>();
        o["i"] = i;
        o["s"] = ssid;
        o["hasP"] = pass[0] != 0; /* 密码永不返回（仅掩码标记） */
    }
    String out;
    serializeJson(doc, out);
    sendJson(200, out);
}

static void hWifiSet()
{
    if (!apiWriteGuard(false))
        return; /* 凭据在 NVS，不依赖 ConfigStore */
    String body = s_server->arg("plain");
    if (body.length() > 1024)
    {
        sendErr(413, "too large");
        return;
    }
    JsonDocument doc;
    if (deserializeJson(doc, body) != DeserializationError::Ok)
    {
        sendErr(400, "bad json");
        return;
    }
    const char *ssid = doc["s"] | "";
    const char *pass = doc["p"] | "";
    if (!ssid[0] || strlen(ssid) > WSTORE_SSID_MAX || strlen(pass) > WSTORE_PASS_MAX ||
        (pass[0] && strlen(pass) < 8))
    {
        sendErr(422, "ssid/pass invalid");
        return;
    }
    if (doc["i"].is<int>())
    {
        int di = doc["i"].as<int>();
        if (di >= 0 && (unsigned)di >= wifiStoreCount())
        { /* 越界显式 404（附录 P：原 uint8 强转回绕，i=256 会误删 idx0） */
            sendErr(404, "idx not found");
            return;
        }
        if (di >= 0 && !wifiStoreDel((uint8_t)di))
        {
            sendErr(404, "idx not found");
            return;
        }
    }
    wifiStorePut(ssid, pass[0] ? pass : "");
    sendJson(200, "{\"ok\":true}");
}

static void hWifiDel()
{
    if (!apiWriteGuard(false))
        return; /* 凭据在 NVS，不依赖 ConfigStore */
    String body = s_server->arg("plain");
    JsonDocument doc;
    if (deserializeJson(doc, body) != DeserializationError::Ok || !doc["i"].is<int>())
    {
        sendErr(400, "bad json");
        return;
    }
    int di = doc["i"].as<int>();
    if (di < 0 || (unsigned)di >= wifiStoreCount())
    { /* 越界显式 404（附录 P：原 uint8 强转回绕） */
        sendErr(404, "idx not found");
        return;
    }
    if (!wifiStoreDel((uint8_t)di))
    {
        sendErr(404, "idx not found");
        return;
    }
    sendJson(200, "{\"ok\":true}");
}

static void hWifiTop()
{
    if (!apiWriteGuard(false))
        return; /* 凭据在 NVS，不依赖 ConfigStore */
    String body = s_server->arg("plain");
    JsonDocument doc;
    if (deserializeJson(doc, body) != DeserializationError::Ok || !doc["i"].is<int>())
    {
        sendErr(400, "bad json");
        return;
    }
    int ti = doc["i"].as<int>();
    if (ti < 0 || (unsigned)ti >= wifiStoreCount())
    { /* 越界显式 404（附录 P：原 uint8 强转回绕） */
        sendErr(404, "idx not found");
        return;
    }
    if (!wifiStoreTop((uint8_t)ti))
    {
        sendErr(404, "idx not found");
        return;
    }
    sendJson(200, "{\"ok\":true}");
}

static void hSysReboot()
{
    /* 门户「保存并重启」（2026-10-27 iOS 兼容批）：不依赖存储态，吃 500ms 写限流
     * 防连点；响应先行回程，短延后自重启（保存流程全部成功才走到这里）。 */
    if (!apiWriteGuard(false))
        return;
    sendJson(200, "{\"ok\":true}");
    LOG_PRINTF(TAG "portal reboot requested, restarting\n");
    delay(300); /* 让响应出网 */
    ESP.restart();
}

/* ===== 会话启停 ===== */

static void endSession(uint8_t result); /* 前向（QR 失败分支统一收尾，附录 Q） */

static void beginSession()
{
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    char tail[5];
    snprintf(tail, sizeof(tail), "%02X%02X", mac[4], mac[5]);

    char ssid[33], qr[WPROV_QR_CAP];
    wprovMakeApName(tail, ssid, sizeof(ssid));
    /* v1.1（用户确认）：热点开放无密码，QR 走 nopass 分支——配网会话瞬态（5min
     * 上限+用户主动进入），开放热点换取扫码零输入；安全代价见方案附录 B */
    if (!wprovBuildQrPayload(ssid, "", qr, sizeof(qr)))
    {
        LOG_PRINTLN(TAG "QR payload build failed");
        /* 附录 Q（互审 A-P0-2-1）：统一走 endSession 收尾——原「只归还 owner 就 return」
         * 漏清 s_startReq（粘滞第二源）且快照滞留旧态。此时无任何资源已起，endSession
         * 各步对未起状态幂等（server/dns/evId 均空），UI 拿 IDLE+FAIL 正常收页。 */
        endSession(WPROV_RES_FAIL);
        return;
    }

    xSemaphoreTake(s_snapMu, portMAX_DELAY);
    memset(&s_snap, 0, sizeof(s_snap));
    s_snap.phase = WPROV_AP_UP;
    s_snap.result = WPROV_RES_NONE;
    snprintf(s_snap.apSsid, sizeof(s_snap.apSsid), "%s", ssid);
    snprintf(s_snap.qrPayload, sizeof(s_snap.qrPayload), "%s", qr);
    /* 局域网配置入口（2026-10-31 用户需求）：起会话时 STA 已联网则抓局域网 IP，
     * 配网页显示「④ 或访问 <ip>」——同 WiFi 免连热点直达门户（仅会话存活期有效，
     * 与热点路线 ③ 并列）；未联网首配场景 staIp 空=④ 行不显示，页面同旧观感 */
    if (WiFi.status() == WL_CONNECTED)
    {
        IPAddress lanIp = WiFi.localIP();
        snprintf(s_snap.staIp, sizeof(s_snap.staIp), "%u.%u.%u.%u", lanIp[0], lanIp[1], lanIp[2], lanIp[3]);
    }
    xSemaphoreGive(s_snapMu);

    rcHttpEntrySuppress(true); /* 门户优先（2026-11-21 v7 定案①）：入口口 80 让位+hold，归门户；endSession 解除 */
    WiFi.mode(WIFI_AP_STA);
    esp_wifi_set_country_code("CN", false); /* 12/13 频道可见（方案 §3；mode 后调用，wifi 已初始化） */
    WiFi.softAPConfig(IPAddress(192, 168, 4, 1), IPAddress(192, 168, 4, 1), IPAddress(255, 255, 255, 0));
    WiFi.softAP(ssid, NULL /*开放网络*/, 6 /*channel*/, 0, 4);
    wifiTxPowerApply(); /* 无线功率（方案 v1.1 §3.3 #4）：softAP 后设置；**必须排在国家码之后**——max_tx_power
                         * 映射进 wifi_country_t，esp_wifi_set_country_code 会覆盖（互审 P1-3 硬约束） */
    s_dns = new DNSServer();
    s_dns->start(53, "*", WiFi.softAPIP());
    s_server = new WebServer(80);
    s_server->on("/", HTTP_GET, hIndex);
    s_server->on("/api/scan", HTTP_GET, hScan);
    s_server->on("/api/save", HTTP_POST, hSave);
    s_server->on("/api/status", HTTP_GET, hStatus);
    /* 门户 v2 */
    s_server->on("/api/wifi/list", HTTP_GET, hWifiList);
    s_server->on("/api/wifi/set", HTTP_POST, hWifiSet);
    s_server->on("/api/wifi/del", HTTP_POST, hWifiDel);
    s_server->on("/api/wifi/top", HTTP_POST, hWifiTop);
    s_server->on("/api/sys/reboot", HTTP_POST, hSysReboot);
    s_server->onNotFound(hNotFound);
    /* core3（IDF5）竞态修复（2026-09-28 真机实测）：WiFi.mode() 异步生效，
     * WebServer::begin() 若抢在 AP netif 就绪前监听，TCP 监听器静默死亡
     * （症状：门户所有 API 请求无应答=扫描/手动添加全失败）。begin 后自连
     * 自检，失败则重挂（最多 5×200ms）。 */
    s_server->begin();
    s_evId = WiFi.onEvent(onWifiEvent);

    s_lastReqMs = millis();
    s_absStartMs = millis();
    s_lastWriteMs = 0;
    s_scanActive = false;
    s_scanJson = "";
    s_scanDoneMs = 0;
    s_sessionWaitMs = 0;
    s_acked = false;
    s_active = true;
    s_provConnected = false; /* 新会话：成功标志复位（2026-11-02 互审 P1-2） */
    LOG_PRINTF(TAG "AP up: %s (open) heap=%u\n", ssid,
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}

/* 收尾固定三步：停服务 → 关 WiFi → 释放 owner（方案 §6.1，防迟到断网掐他方会话） */
static WifiProvDoneFn s_doneHook = NULL; /* 2026-11-02：成功收尾后的踢醒回调（netSvc） */

void wifiProvSetDoneHook(WifiProvDoneFn fn)
{
    s_doneHook = fn;
}

static void endSession(uint8_t result)
{
    if (s_server)
    {
        s_server->stop();
        delete s_server;
        s_server = NULL;
    }
    if (s_dns)
    {
        s_dns->stop();
        delete s_dns;
        s_dns = NULL;
    }
    if (s_evId >= 0)
    {
        WiFi.removeEvent(s_evId); /* 防停止后迟到事件（复审补充项） */
        s_evId = -1;
    }
    WiFi.scanDelete();
    WiFi.softAPdisconnect(true);
    WiFi.disconnect(true /*wifioff 语义随 mode*/);
    WiFi.mode(WIFI_OFF);
    rcHttpEntrySuppress(false); /* 会话收尾：解除 hold，RC 入口口在 WiFi 回来后自动拿回 80 */
    g_wifiOwner = WIFI_OWNER_NONE;

    xSemaphoreTake(s_snapMu, portMAX_DELAY);
    s_snap.phase = WPROV_IDLE;
    s_snap.result = result;
    s_snap.stationNum = 0;
    xSemaphoreGive(s_snapMu);
    s_active = false;
    s_startReq = false;
    s_scanJson = ""; /* 附录 Q（互审 A-P1-5）：跨会话残留扫描 JSON 置空 */
    LOG_PRINTF(TAG " session end (result=%u)\n", result);
    /* 2026-11-02：本会话已成功连上并落仓 → 通知 main 踢醒 netSvc（此时 owner 已释放、
     * WiFi 已关，由 netSvc 用新凭据重建会话；时间已同步时原本要等 6h 周期）。
     * 用 s_provConnected 判定覆盖两种收尾：RES_OK（保活超时）与 OK_CLOSING 期间
     * 用户手动退出（走 wifiProvStop→CMD_STOP→RES_STOP）。互审 P1-2。 */
    bool connOk = s_provConnected;
    s_provConnected = false;
    if (connOk && s_doneHook)
        s_doneHook();
}

/* ===== 状态机（25ms 节拍；全部按时间戳判定） ===== */

static void requestConnDone()
{
    /* STA 连上：凭据此时才写仓（复审修正：提交不落盘，错密码不污染凭据仓） */
    wifiStorePut(s_connSsid, s_connPass);
    s_provConnected = true; /* 成功标志（收尾时据此踢 netSvc，见 endSession） */
    s_okAtMs = millis();
    s_acked = false;
    xSemaphoreTake(s_snapMu, portMAX_DELAY);
    s_snap.phase = WPROV_OK_CLOSING;
    s_snap.result = WPROV_RES_OK;
    s_snap.err[0] = 0;
    IPAddress ip = WiFi.localIP();
    snprintf(s_snap.staIp, sizeof(s_snap.staIp), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
    xSemaphoreGive(s_snapMu);
    LOG_PRINTF(TAG " connected: %s (%s)\n", s_connSsid, WiFi.localIP().toString().c_str());
}

static void stateMachine(uint32_t now)
{
    if (!s_active)
        return;

    /* 扫描收割（AP_UP/CONN 期间均可） */
    if (s_scanActive)
    {
        int8_t n = WiFi.scanComplete();
        if (n >= 0)
        {
            JsonDocument doc; /* v7：按需伸缩（最多 20 台） */
            JsonArray arr = doc.to<JsonArray>();
            int cnt = n > 20 ? 20 : n; /* 上限 20：JSON 体积与页面滚动都可控 */
            for (int i = 0; i < cnt; i++)
            {
                JsonObject o = arr.add<JsonObject>();
                o["s"] = WiFi.SSID(i);
                o["r"] = WiFi.RSSI(i);
                o["l"] = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
            }
            String out;
            serializeJson(arr, out);
            s_scanJson = out;
            s_scanDoneMs = now;
            s_scanActive = false;
            WiFi.scanDelete();
            LOG_PRINTF(TAG " scan done: %d aps\n", n);
        }
        else if (n == WIFI_SCAN_FAILED)
        {
            s_scanActive = false; /* 起扫失败：下次轮询满足条件再试 */
        }
    }

    uint8_t phase;
    xSemaphoreTake(s_snapMu, portMAX_DELAY);
    phase = s_snap.phase;
    xSemaphoreGive(s_snapMu);

    if (phase == WPROV_AP_UP)
    {
        /* 无活动上限（活动刷新）+ 会话绝对上限（不因手机在线而永久开放热点） */
        if (millis() - s_lastReqMs > WPROV_SESSION_TIMEOUT_MS ||
            millis() - s_absStartMs > WPROV_ABS_TIMEOUT_MS)
        {
            endSession(WPROV_RES_TIMEOUT);
            return;
        }
        uint8_t st = WiFi.softAPgetStationNum();
        xSemaphoreTake(s_snapMu, portMAX_DELAY);
        s_snap.stationNum = st > 9 ? 9 : st;
        xSemaphoreGive(s_snapMu);
    }
    else if (phase == WPROV_CONN)
    {
        if (WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress(0, 0, 0, 0))
        {
            requestConnDone();
        }
        else if (now - s_connStartMs > WPROV_CONN_TIMEOUT_MS)
        {
            WiFi.disconnect();
            snapSetFail(wprovErrFromReason(s_discReason)); /* 回 AP_UP 等重选重输 */
            LOG_PRINTF(TAG " conn timeout/fail reason=%u\n", s_discReason);
        }
    }
    else if (phase == WPROV_OK_CLOSING)
    {
        /* 门户保持（六项优化方案 §C，取代原 ack 1s/3s 兜底关流）：超时收尾走
         * WPROV_RES_OK——UI 见 IDLE+OK 自动跳 okPage（日历天气），语义不变 */
        if (now - s_lastReqMs > WPROV_OK_KEEP_IDLE_MS ||
            now - s_okAtMs > WPROV_OK_KEEP_ABS_MS)
            endSession(WPROV_RES_OK);
    }
}

/* ===== 任务与对外 API ===== */

struct ProvCmd
{
    uint8_t id;
};
enum
{
    CMD_START = 1,
    CMD_STOP = 2
};

static void provTask(void *)
{
    ProvCmd c;
    for (;;)
    {
        if (xQueueReceive(s_cmdQ, &c, pdMS_TO_TICKS(WPROV_TICK_MS)) == pdTRUE)
        {
            if (c.id == CMD_START && !s_active)
                beginSession();
            else if (c.id == CMD_STOP && s_active)
                endSession(WPROV_RES_STOP);
        }
        if (s_active)
        {
            s_dns->processNextRequest();
            s_server->handleClient();
            stateMachine(millis());
            continue; /* 会话中不停泊 */
        }
        /* §29 F3：原附录 K J.3 的 clearPend 补做循环已删除——其读位图快照后跑 ms 级
         * FS 写，与 radioTask 存台存在「清掉新台」竞态且零日志；现收敛 radioTask
         * presetPendRetry 单写者补做（RAM 空才清盘，非空转回写），本任务不再触碰位图 */
        /* 附录 Q 停泊段：空闲 30s 无 START 请求即自灭回收 16K 栈。自灭先在锁内清句柄
         * 再 vTaskDelete(NULL)（自删任务不能死后清自己的句柄，互审 A-P1-1）；give 后
         * vTaskDelete 前的微秒窗若恰有新建并发=瞬时双 16K 理论窗，失败有 NOMEM 兜底
         * 可重试（记档接受）。唤醒路径由 wifiProvStartRes 在锁内 give(s_dieSem)。 */
        xSemaphoreTake(s_lifeMu, portMAX_DELAY);
        s_parked = true;
        xSemaphoreGive(s_lifeMu);
        if (xSemaphoreTake(s_dieSem, pdMS_TO_TICKS(WPROV_PARK_TIMEOUT_MS)) == pdTRUE)
            continue; /* 外部 START 已入队：回循环消费 */
        xSemaphoreTake(s_lifeMu, portMAX_DELAY);
        s_parked = false;
        s_taskHandle = NULL;
        xSemaphoreGive(s_lifeMu);
        LOG_PRINTF(TAG " task parked-out (16K released, internal free=%u largest=%u)\n",
                      (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        vTaskDelete(NULL);
    }
}

/* 按需建任务（须持 s_lifeMu）。已存在（含停泊）=成功；失败置 NULL 并返回 false。 */
static bool wprovEnsureTaskLocked(void)
{
    if (s_taskHandle)
        return true;
    if (xTaskCreate(provTask, "wprov", 16384, NULL, 2, &s_taskHandle) != pdTRUE)
    {
        s_taskHandle = NULL;
        LOG_PRINTF(TAG " task create FAIL (internal largest=%u)\n",
                      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        return false;
    }
    return true;
}

void wifiProvInit(void)
{
    if (s_cmdQ)
        return;
    memset(&s_snap, 0, sizeof(s_snap));
    s_snapMu = xSemaphoreCreateMutex();
    s_cmdQ = xQueueCreate(4, sizeof(ProvCmd));
    s_lifeMu = xSemaphoreCreateMutex();
    s_dieSem = xSemaphoreCreateBinary();
    /* 附录 Q：任务不再开机创建（16K 栈 BSS 常驻→按需+停泊 30s 自灭，稳态回收）。
     * 8192→16384 的爆栈教训不变（附录 J.2），栈深维持不降档。 */
    LOG_PRINTF(TAG " init (lazy task; internal free=%u largest=%u)\n",
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
}

int wifiProvStartRes(void)
{
    if (s_startReq || s_active)
    {
        /* 收尾过渡窗（互审 A-P1-3：endSession 已入、s_active 未清时 start 被吞=
         * 「刚进配网页被踢回」）：snap 已 IDLE 说明会话实质结束，短等收尾完成后重走。
         * 正常活跃会话（phase!=IDLE）保持原「重复进页=成功」语义。 */
        xSemaphoreTake(s_snapMu, portMAX_DELAY);
        uint8_t ph = s_snap.phase;
        xSemaphoreGive(s_snapMu);
        if (ph != WPROV_IDLE)
            return WPROV_START_OK; /* 会话进行中（重复进入页面） */
        uint32_t t0 = millis();
        while ((s_active || s_startReq) && millis() - t0 < 600)
            vTaskDelay(pdMS_TO_TICKS(25));
        if (s_active || s_startReq)
            return WPROV_START_OK; /* 迟迟未清：按在途处理，不重复发起 */
    }
    /* owner CAS：仅 NONE→PROV（方案 §6.1；被网收/天气占用则拒绝起 AP）。
     * §17.15：退页后 2min 保关联窗内 owner 是空闲假持有——先请求该模块立即释放，
     * 再 ≤1s 轮询 CAS（门户窗口期不再被硬拒，互审 P1-2；典型 <300ms 落地，
     * UI 过场动画期内可接受）。真占用（bg 播放/页活动）释放请求任务侧 no-op，
     * 超时走原拒绝路径 */
    for (int tries = 0; tries < 2; tries++)
    {
        uint8_t none = WIFI_OWNER_NONE;
        if (__atomic_compare_exchange_n((volatile uint8_t *)&g_wifiOwner, &none,
                                         (uint8_t)WIFI_OWNER_PROV, false, 0, 0))
        {
            /* 附录 Q（互审 A-P0-1/A-P0-2）：任务就绪+START 入队成功后才置 s_startReq；
             * 任一失败必须归还 owner（否则网收/OTA/推送被 owner 门拒到重启）。
             * 停泊任务先入队后 give(s_dieSem)（dieSem 计数语义：give 先于 take 也保留）。 */
            xSemaphoreTake(s_lifeMu, portMAX_DELAY);
            bool ok = wprovEnsureTaskLocked();
            if (ok)
            {
                ProvCmd c = {CMD_START};
                if (xQueueSend(s_cmdQ, &c, 0) != pdTRUE)
                {
                    LOG_PRINTLN(TAG " start send fail (queue full)");
                    ok = false; /* 队列满=资源异常，按 NOMEM 回滚 */
                }
            }
            if (ok && s_parked)
                xSemaphoreGive(s_dieSem); /* 唤醒停泊任务消费 START */
            xSemaphoreGive(s_lifeMu);
            if (!ok)
            {
                g_wifiOwner = WIFI_OWNER_NONE; /* 归还（本函数刚 CAS 到手） */
                return WPROV_START_NOMEM;
            }
            s_startReq = true;
            return WPROV_START_OK;
        }
        if (tries == 0)
        {
            /* 只对空闲窗口假持有者发释放请求（防误拆 OTA/PROV 会话连接） */
            if (g_wifiOwner == WIFI_OWNER_NETRADIO)
                netradio_wifi_release_request();
            else if (g_wifiOwner == WIFI_OWNER_WEATHER)
                weather_wifi_release_request();
            else
                break; /* OTA/PROV 真占用：不值得等，直接拒绝 */
            uint32_t t0 = millis();
            while (g_wifiOwner != WIFI_OWNER_NONE && millis() - t0 < 1000)
                vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
    LOG_PRINTLN(TAG " start refused: wifi busy");
    return WPROV_START_BUSY;
}

bool wifiProvStart(void)
{
    return wifiProvStartRes() == WPROV_START_OK;
}

void wifiProvStop(void)
{
    xSemaphoreTake(s_lifeMu, portMAX_DELAY);
    bool noTask = (s_taskHandle == NULL) || s_parked;
    xSemaphoreGive(s_lifeMu);
    s_startReq = false;
    if (noTask)
        return; /* 附录 Q（互审 A-P1-2）：任务不存在/停泊中=无会话可停，不向无人消费的
                 * 队列堆积 STOP（堆积 4 条会让下次 START 入队失败）。极端竞态残留：
                 * 与并发 START 交错时热点最长 5min 超时兜底自灭（记档接受） */
    ProvCmd c = {CMD_STOP};
    if (xQueueSend(s_cmdQ, &c, 0) != pdTRUE)
        LOG_PRINTLN(TAG " stop send fail (queue full)");
}

void wifiProvPoll(WifiProvSnap *out)
{
    if (!out)
        return;
    xSemaphoreTake(s_snapMu, portMAX_DELAY);
    *out = s_snap;
    xSemaphoreGive(s_snapMu);
}

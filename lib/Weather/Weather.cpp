/**
 * @file Weather.cpp
 * @brief 日历天气任务层实现（docs/日历天气方案.md v1.2 §3）
 *
 * 仅在固件环境编译（sim/native 走显式清单）。架构对齐 lib/NetRadio：
 *   - 命令队列 + 状态快照（s_statusMutex），UI 绝不直接碰 WiFi/HTTP；
 *   - 懒启动：首次 page_enter 建任务（栈 8192，方案 §6），离页断 WiFi 回收，
 *     任务保留待重用；
 *   - WiFi 归属仲裁（lib/WifiCreds g_wifiOwner）：迟到的他方离页断网不掐本会话，
 *     本方离页仅在 owner==WEATHER 时 WIFI_OFF（方案 §3.3）；
 *   - 时间源：NTP（configTzTime CST-8，NetRadio 亦会配，重复调用无害）→
 *     itboy 响应 date/updateTime 兜底（解析器产出 dataEpoch）→ 未对时
 *     timeValid=false（方案 §3.4，绝不渲染 1970）；
 *   - NVS（"wx" 命名空间）：wifi 凭证序号记忆 + 快照缓存（内容变化才写，P2-19）。
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "Weather.h"
#include "WeatherParse.h"
#include "WeatherConfig.h"
#include "WeatherRegion.h" /* 地区运行时配置（门户方案） */
#include "FwVersion.h"     /* User-Agent 版本号（OTA 方案 §3.1） */
#include "WifiCreds.h"     /* wifiHoldRcActive：RC 在持不挂 modem sleep（2026-11-15 加载慢根修） */
#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <time.h>
#include <sys/time.h>
#include <string.h>
#include <atomic>
#include "WifiCreds.h"
#include "WifiCloseDelay.h" /* §17.15 延时关网纯核（挂臂/tick 判定；IO 只在本任务上下文） */

/* ===== 命令协议 ===== */
enum WeatherCmdId : uint8_t
{
    WCMD_PAGE_ENTER, WCMD_PAGE_LEAVE, WCMD_REFRESH,
    WCMD_WIFI_FORCE_OFF /* §17.15 空闲窗口立即释放（netSvc/门户） */
};
struct WeatherCmd
{
    WeatherCmdId id;
    uint32_t gen; /* page_leave 代际校验 */
};
#define WX_CMD_QUEUE_LEN 4
#define WX_TASK_STACK 8192  /* 方案 §6：itboy 主线 8K；openmeteo(TLS) 建议 12-16K */
#define WX_TASK_PRIO 2
#define WX_WIFI_TIMEOUT_MS 15000
#define WX_WIFI_RETRY_MAX 4
#define WX_WIFI_RETRY_GAP_MS 2000
#define WX_FETCH_TIMEOUT_MS 12000
#define WX_AUTO_REFRESH_MS (30UL * 60UL * 1000UL) /* 页内 30min 自动刷新（方案 §1） */
#define WX_FAIL_RETRY_MS 30000UL                  /* 失败后 30s 快速重试（bug ⑥：30min 死区） */
#define WX_MANUAL_THROTTLE_MS 60000UL             /* 手动刷新 60s 节流（方案 §4.2） */
#define WX_TIME_MIN_EPOCH 1700000000L             /* 2023-11：有效下界（方案 §3.4） */
#define WX_TIME_MAX_EPOCH 2000000000L             /* 2033-05：上界。勿用 2100（4102444800 溢出
                                                     * 32 位 time_t 回绕为负 → 恒 false——真机
                                                     * "等待网络对时"总根因；sim 64 位不可见） */

/* ===== 共享状态 ===== */
static SemaphoreHandle_t s_statusMutex = NULL;
static QueueHandle_t s_cmdQueue = NULL;
static WeatherStatus s_status = {};
static std::atomic<uint32_t> s_pageGen{0};
static std::atomic<bool> s_pageActive{false};
static volatile bool s_taskRunning = false;

/* ===== 任务私有 ===== */
static bool s_wifiWant = false;
static WifiKeep s_wifiKeep = {false, 0}; /* §17.15 延时关网锚（判定核在 WifiCloseDelay.h） */
static uint8_t s_wifiIdx = 0;      /* 候选凭证序号（NVS 记忆上次成功） */
static uint8_t s_retryCount = 0;
static bool s_wifiGaveUp = false; /* give-up 一次性锁存（2026-11-02 互审：防失败分支在
                                     100ms 循环里反复释放/打日志） */
static uint32_t s_wifiStartMs = 0;
static uint32_t s_nextRetryMs = 0;
static bool s_sntpDone = false;    /* 每次启动只配一次 SNTP */
static bool s_pendingFetch = false;
static uint32_t s_lastFetchMs = 0; /* 上次发起拉取（节流基准） */
static uint32_t s_lastOkMs = 0;    /* 上次成功（自动刷新基准） */
static Preferences s_prefs;
static bool s_prefsOpen = false;

/* NVS 缓存（快照 blob；加载时洗涤状态字段） */
static void snapSanitize(WeatherStatus *st)
{
    st->wifiState = WW_OFF;
    st->fetchState = WF_IDLE;
    st->err = WERR_NONE;
    st->dataAgeMin = 0;
    st->hasCache = st->city[0] != 0;
    st->timeValid = false;
    st->timeFromItboy = false;
}

static void nvsLoad(void)
{
    s_prefsOpen = s_prefs.begin("wx", false);
    if (!s_prefsOpen)
        return;
    s_wifiIdx = s_prefs.getUChar("wifi", 0);
    if (s_wifiIdx >= wifiStoreCount()) /* v2 凭据仓（运行时容量，docs/WiFi配网方案.md §5） */
        s_wifiIdx = 0;
    WeatherStatus st = {};
    if (s_prefs.getBytesLength("snap") == sizeof(st) &&
        s_prefs.getBytes("snap", &st, sizeof(st)) == sizeof(st) && st.city[0])
    {
        snapSanitize(&st);
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        WeatherStatus cur = s_status;
        (void)cur;
        s_status = st;
        xSemaphoreGive(s_statusMutex);
        LOG_PRINTF("[weather] NVS 缓存载入：%s %s %.1f℃（%lu）\n", st.city, st.textNow,
                      st.tempNow / 10.0, (unsigned long)st.dataEpoch);
    }
}

static void nvsSave(const WeatherStatus &st)
{
    if (!s_prefsOpen || !st.hasCache)
        return;
    /* 变化才写（P2-19）：对比数据段（跳过 wifi/fetch/err/age/time 等运行态字段） */
    static WeatherStatus s_lastSaved = {};
    WeatherStatus a = st, b = s_lastSaved;
    snapSanitize(&a);
    snapSanitize(&b);
    if (memcmp(&a, &b, sizeof(a)) == 0)
        return;
    s_lastSaved = a;
    s_prefs.putBytes("snap", &a, sizeof(a));
    s_prefs.putUChar("wifi", s_wifiIdx);
}

/* ===== 快照更新小工具（锁内） ===== */
static void snapWifi(uint8_t ws)
{
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_status.wifiState = ws;
    xSemaphoreGive(s_statusMutex);
}

static void snapFetch(uint8_t fs, uint8_t err)
{
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_status.fetchState = fs;
    s_status.err = err;
    xSemaphoreGive(s_statusMutex);
}

static bool timeValidNow(void)
{
    long t = (long)time(nullptr); /* 32 位平台安全比较（见 WX_TIME_MAX_EPOCH 注释） */
    return t > WX_TIME_MIN_EPOCH && t < WX_TIME_MAX_EPOCH;
}

/* 日夜图标（小时 6~18 为日，19~5 为夜；粗粒度即可） */
static bool isNightHour(void)
{
    time_t t = time(nullptr);
    if (t < (time_t)WX_TIME_MIN_EPOCH)
        return false;
    struct tm lt;
    localtime_r(&t, &lt);
    return lt.tm_hour < 6 || lt.tm_hour >= 19;
}

/* ===== WiFi（对齐 NetRadio 模式；owner 归属仲裁） ===== */
/* §17.15 空闲窗口真关断（仅任务上下文调用）：完整拆除+消费锚（语义对齐 NetRadio.wifiIdleCloseNow） */
static void wxWifiIdleClose(const char *why)
{
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF); /* 释放射频与 lwIP 内存（原 PAGE_LEAVE 语义） */
    if (g_wifiOwner == WIFI_OWNER_WEATHER)
        g_wifiOwner = WIFI_OWNER_NONE;
    wifiKeepCancel(s_wifiKeep);
    snapWifi(WW_OFF);
    LOG_PRINTF("[weather] wifi idle close (%s)\n", why);
}

static void wifiBegin(void)
{
    if (g_wifiOwner != WIFI_OWNER_NONE && g_wifiOwner != WIFI_OWNER_WEATHER)
    {
        /* v2.16 借用三修（§18.6 P1-3）：他方（bg 网收）持网/连接中——不抢归属，
         * 快速离线显缓存；对方重连成功后 wifiMachine 经 nowConnected 借用自愈 */
        snapWifi(WW_FAILED);
        LOG_PRINTLN("[weather] wifiBegin: owner busy (bg netradio?), offline");
        return;
    }
    char ssid[WSTORE_SSID_MAX + 1], pass[WSTORE_PASS_MAX + 1];
    if (!wifiStoreGet(s_wifiIdx, ssid, sizeof(ssid), pass, sizeof(pass)))
    {
        LOG_PRINTLN("[weather] wifiBegin: 凭据仓为空（首次引导未配网）");
        snapWifi(WW_FAILED);
        return;
    }
    /* 2.23.134：内部堆水位门（低水位 WiFi begin=phy init NO_MEM abort 死机，
     * 与 NetRadio/AirPlay/netsvc 同款） */
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < 25000) {
        LOG_PRINTLN("[weather] wifiBegin deferred: low mem");
        return;
    }
    g_wifiOwner = WIFI_OWNER_WEATHER; /* 归属声明：迟到的他方离页断网不得掐断本会话 */
    s_wifiGaveUp = false;             /* 显式发起即解除停摆（重进页/手动刷新/重试路径） */
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    LOG_PRINTF("[weather] wifiBegin: %s\n", ssid);
    /* 2026-11-02：统一换网入口（断开+沉降+begin 重试）。false=本次没真正发起：
     * 置失败并释放 owner（免空等 15s，也让推送服务有机会拉网）。 */
    if (!wifiCredsBeginAt(s_wifiIdx))
    {
        snapWifi(WW_FAILED);
        if (g_wifiOwner == WIFI_OWNER_WEATHER)
            g_wifiOwner = WIFI_OWNER_NONE;
        s_nextRetryMs = millis() + WX_WIFI_RETRY_GAP_MS;
        return;
    }
    s_wifiStartMs = millis();
    snapWifi(WW_CONNECTING);
}

static void wifiMachine(void)
{
    wl_status_t st = WiFi.status();
    bool nowConnected = (st == WL_CONNECTED);

    if (!s_wifiWant)
        return;
    if (nowConnected)
    {
        if (!s_sntpDone)
        {
            s_sntpDone = true;
            /* 无条件配 SNTP（对齐 NetRadio；此前"时间有效则跳过"系误诊回退——真凶是
             * WX_TIME_MAX_EPOCH 的 32 位溢出，见该宏注释）；"当时钟清零"现象实为
             * timeValidNow 恒 false 的表现而非 configTzTime 副作用 */
            configTzTime("CST-8", WEATHER_NTP_HOST, "ntp1.aliyun.com", "cn.pool.ntp.org");
            LOG_PRINTLN("[weather] SNTP configured (CST-8)");
        }
        if (s_status.wifiState != WW_CONNECTED)
        {
            snapWifi(WW_CONNECTED);
            wifiStoreSetLastGood(s_wifiIdx); /* 2026-11-02：共享记忆供 netSvc/推送起步 */
            s_retryCount = 0;
            LOG_PRINTF("[weather] WiFi connected (heap=%u)\n",
                          (unsigned)ESP.getFreeHeap());
        }
        return;
    }

    switch (s_status.wifiState)
    {
    case WW_OFF:
        wifiBegin();
        break;
    case WW_CONNECTED:
        /* v2.16 借用三修：已连态链路掉了（原 default 空转会永久卡错误态）——
         * 转 FAILED 重试；若属 bg 网收重连中，本页重试被 begin-guard 快速失败，
         * 待对方连上后经 nowConnected 分支借用恢复 */
        snapWifi(WW_FAILED);
        s_nextRetryMs = millis() + WX_WIFI_RETRY_GAP_MS;
        LOG_PRINTLN("[weather] connected-link lost -> retry");
        break;
    case WW_CONNECTING:
    {
        /* 2026-11-02 快速失败（与网收同款：以终态断开事件 reason 为准） */
        uint32_t tm = wifiRetryLastTerminalMs();
        bool fastFail = wrFailFastDueSince(tm, s_wifiStartMs, millis(),
                                           WR_FAILFAST_SETTLE_MS, WR_FAILFAST_HOLD_MS);
        if (fastFail || millis() - s_wifiStartMs > WX_WIFI_TIMEOUT_MS)
        {
            snapWifi(WW_FAILED);
            WiFi.disconnect();
            s_nextRetryMs = millis() + WX_WIFI_RETRY_GAP_MS;
            if (fastFail)
                LOG_PRINTF("[weather] wifi fast-fail (reason=%u, %ums ago)\n",
                              (unsigned)wifiRetryLastTerminalReason(),
                              (unsigned)(millis() - tm));
            else
                LOG_PRINTLN("[weather] wifi timeout");
        }
        break;
    }
    case WW_FAILED:
        if (s_wifiGaveUp)
            break; /* 一次性锁存：放弃后停在 WW_FAILED，等手动刷新/重进页（wifiBegin 清旗） */
        if (millis() >= s_nextRetryMs)
        {
            if (s_retryCount < WX_WIFI_RETRY_MAX)
            {
                s_retryCount++;
                uint8_t n = wifiStoreCount();
                if (n)
                    s_wifiIdx = (s_wifiIdx + 1) % n; /* 轮换候选凭证（v2 凭据仓） */
                wifiBegin();
            }
            else
            {
                /* 放弃后停在 WW_FAILED；手动刷新会再给一次机会。
                 * 2026-11-02（互审 P1-1）：必须释放 owner——原实现失败后 owner 仍挂
                 * WEATHER，推送服务的 castWifiEnsure 见他方持网就永久避让，
                 * 「天气页开着 + WiFi 断开」会把推送首连饿死。 */
                s_wifiGaveUp = true; /* 互审新 P2：锁存，防 100ms 循环反复释放/打日志 */
                if (g_wifiOwner == WIFI_OWNER_WEATHER)
                    g_wifiOwner = WIFI_OWNER_NONE;
                LOG_PRINTF("[weather] wifi give up (%u attempts)\n",
                              (unsigned)WX_WIFI_RETRY_MAX + 1);
            }
        }
        break;
    default:
        break;
    }
}

/* ===== HTTP 拉取 + 解析（itboy 主线；openmeteo 编译期可选） ===== */
static void doFetch(void)
{
    snapFetch(WF_UPDATING, WERR_NONE);
    s_pendingFetch = false;
    s_lastFetchMs = millis();
    LOG_PRINTF("[weather] fetch begin (heap=%u maxblk=%u)\n",
                  (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());

    HTTPClient http;
#ifdef WEATHER_PROVIDER_OPENMETEO
    /* HTTPS：无 PSRAM 顾虑（方案 v1.2 §6），证书校验放 v2（CA 证书内置） */
    static WiFiClientSecure tls;
    tls.setInsecure();
    tls.setTimeout(WX_FETCH_TIMEOUT_MS / 1000);
    http.begin(tls, WEATHER_URL);
#else
    /* 运行时地区：NVS rcity 覆盖编译期默认（门户"天气"标签；空=默认城市） */
    char url[96];
    char rcCity[WX_REGION_CODE_MAX + 1] = {0};
    if (s_prefsOpen && s_prefs.getString("rcity", rcCity, sizeof(rcCity)) && rcCity[0])
        snprintf(url, sizeof(url), "http://t.weather.itboy.net/api/weather/city/%s", rcCity);
    else
        snprintf(url, sizeof(url), "%s", WEATHER_URL);
    LOG_PRINTF("[weather] url: %s\n", url);
    http.begin(url);
#endif
    http.setConnectTimeout(WX_FETCH_TIMEOUT_MS);
    http.setTimeout(WX_FETCH_TIMEOUT_MS);
    const char *wxHeaders[] = {"Content-Encoding"};
    http.collectHeaders(wxHeaders, 1);
    http.addHeader("User-Agent", "My4732Radio/" FW_VERSION_STRING);

    int code = http.GET();
    if (code != HTTP_CODE_OK)
    {
        LOG_PRINTF("[weather] HTTP %d（net 层）\n", code);
        snapFetch(WF_FAIL, (code < 0) ? WERR_NET : WERR_HTTP);
        http.end();
        return;
    }
    String enc = http.header("Content-Encoding");
    if (enc.length() && enc != "identity")
    {
        LOG_PRINTF("[weather] Content-Encoding=%s（core 2.0.17 不解压，判失败）\n", enc.c_str());
        snapFetch(WF_FAIL, WERR_GZIP);
        http.end();
        return;
    }

    String body = http.getString();
    size_t len = body.length();
    LOG_PRINTF("[weather] body %uB (heap=%u)\n", (unsigned)len, (unsigned)ESP.getFreeHeap());
    http.end();

    WeatherStatus st = {};
    int rc;
#ifdef WEATHER_PROVIDER_OPENMETEO
    rc = weather_parse_openmeteo(body.c_str(), len, &st);
#else
    rc = weather_parse_itboy(body.c_str(), len, &st);
#endif
    if (rc != WPARSE_OK)
    {
        uint8_t err = (rc == WPARSE_BAD_JSON) ? WERR_NOTJSON : WERR_FIELDS;
        LOG_PRINTF("[weather] parse rc=%d → err=%u\n", rc, err);
        snapFetch(WF_FAIL, err);
        return;
    }

    /* 成功：合并进快照（保留原 dataEpoch 兜底语义：解析器给 0 则用当前时刻） */
    bool night = isNightHour();
    st.iconNow = weather_icon_from_type(st.textNow, night);
    if (st.dataEpoch == 0)
        st.dataEpoch = (uint32_t)time(nullptr);
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    WeatherStatus old = s_status;
    (void)old;
    s_status = st;
    s_status.wifiState = old.wifiState;
    s_status.hasCache = true;
    s_status.fetchState = WF_OK;
    s_status.err = WERR_NONE;
    xSemaphoreGive(s_statusMutex);
    s_lastOkMs = millis();
    nvsSave(s_status);

    /* itboy 时间兜底：NTP 未果时用响应时间（方案 §3.4） */
    if (!timeValidNow() && st.dataEpoch > WX_TIME_MIN_EPOCH)
    {
        struct timeval tv = {(time_t)st.dataEpoch, 0};
        settimeofday(&tv, NULL);
        LOG_PRINTLN("[weather] 时间兜底：采用 itboy 响应时间");
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        s_status.timeFromItboy = true;
        xSemaphoreGive(s_statusMutex);
    }
    LOG_PRINTF("[weather] OK %s %s %.1f℃ 3日：%s/%s/%s (heap=%u)\n", st.city, st.textNow,
                  st.tempNow / 10.0, st.days[0].text, st.days[1].text, st.days[2].text,
                  (unsigned)ESP.getFreeHeap());
}

/* ===== 命令消费 ===== */
static void handleCmd(const WeatherCmd &c)
{
    switch (c.id)
    {
    case WCMD_PAGE_ENTER:
        LOG_PRINTLN("[weather] cmd PAGE_ENTER");
        wifiKeepCancel(s_wifiKeep); /* §17.15：窗口期重进页=无条件取消延时关断 */
        s_wifiWant = true;
        s_retryCount = 0;
        if (WiFi.status() != WL_CONNECTED)
            wifiBegin();
        else
        {
            /* v2.16 借用三修：无主才接管归属；bg 网收持网时借用不抢（其 STOP/离页
             * 按 owner==self 收尾的语义不被本页污染） */
            if (g_wifiOwner == WIFI_OWNER_NONE)
                g_wifiOwner = WIFI_OWNER_WEATHER;
            snapWifi(WW_CONNECTED);
        }
        /* 缓存龄 >30min（或无缓存）才拉，否则先显缓存（方案 §3 缓存策略） */
        {
            xSemaphoreTake(s_statusMutex, portMAX_DELAY);
            uint32_t dep = s_status.dataEpoch;
            bool has = s_status.hasCache;
            xSemaphoreGive(s_statusMutex);
            bool stale = true;
            if (has && dep > WX_TIME_MIN_EPOCH)
            {
                time_t now = time(nullptr);
                if (now > (time_t)WX_TIME_MIN_EPOCH)
                    stale = (uint32_t)now > dep + WX_AUTO_REFRESH_MS / 1000UL;
            }
            if (stale)
                s_pendingFetch = true;
        }
        break;

    case WCMD_PAGE_LEAVE:
        if (c.gen != s_pageGen.load())
            break; /* 迟到命令丢弃（对齐 NetRadio 协议） */
        LOG_PRINTLN("[weather] cmd PAGE_LEAVE (keep window)");
        s_wifiWant = false;
        s_pendingFetch = false;
        if (g_wifiOwner == WIFI_OWNER_WEATHER && WiFi.status() == WL_CONNECTED)
        {
            /* §17.15：退页不立即断网——保关联 WIFI_IDLE_KEEP_MS（modem sleep 省电）；
             * 窗口内重进页=秒连；到期或他方请求释放才真关（wxWifiIdleClose）。
             * RC 远程在持不挂 modem sleep（DTIM 节奏把 RC 响应拖到秒级）。 */
            if (!wifiHoldRcActive())
                WiFi.setSleep(true);
            wifiKeepArm(s_wifiKeep, millis());
            LOG_PRINTLN("[weather] PAGE_LEAVE: wifi keep window armed");
        }
        else if (g_wifiOwner == WIFI_OWNER_WEATHER)
        {
            WiFi.disconnect(true); /* 未关联：无窗口可保，直接拆除（原行为） */
            WiFi.mode(WIFI_OFF);
            g_wifiOwner = WIFI_OWNER_NONE;
        }
        else
            LOG_PRINTLN("[weather] skip WIFI_OFF (owner != weather)");
        snapWifi(WW_OFF);
        snapFetch(WF_IDLE, WERR_NONE);
        s_pageActive.store(false);
        break;

    case WCMD_REFRESH:
        if (!s_pageActive.load())
            break;
        if (s_lastFetchMs && millis() - s_lastFetchMs < WX_MANUAL_THROTTLE_MS)
        {
            LOG_PRINTLN("[weather] refresh 节流（60s 内）");
            break;
        }
        s_pendingFetch = true;
        if (s_wifiWant && WiFi.status() != WL_CONNECTED && s_status.wifiState >= WW_FAILED)
        {
            s_retryCount = 0;
            wifiBegin(); /* 放弃后再给一次机会 */
        }
        break;

    case WCMD_WIFI_FORCE_OFF:
        /* §17.15：空闲窗口立即释放（netSvc OTA 会话/门户入口请求）。双门：
         * owner 必须归自己（防误拆他方会话）+ 页不活动/未借位——否则 no-op，
         * 请求方超时回落原借用逻辑 */
        if (g_wifiOwner != WIFI_OWNER_WEATHER ||
            s_wifiWant || s_pageActive.load() || wifiHoldActive())
        {
            LOG_PRINTLN("[weather] FORCE_OFF: busy, noop");
            break;
        }
        wxWifiIdleClose("force release");
        break;
    }
}

/* ===== 任务主循环 ===== */
static void weatherTask(void *)
{
    LOG_PRINTLN("[weather] task start");
    uint32_t hbMs = 0;
    for (;;)
    {
        /* 离页兜底（§17.15 P1-4，对齐 NetRadio 范式）：WCMD_PAGE_LEAVE 可能被满队
         * 丢弃——页面侧已原子先行清 pageActive，这里发现"页已走会话还在"就补一次
         * 收尾（挂臂/关闭由 handleCmd 内条件决定），owner/WiFi 不得泄漏 */
        if (!s_pageActive.load() && s_wifiWant)
            handleCmd(WeatherCmd{WCMD_PAGE_LEAVE, s_pageGen.load()});

        WeatherCmd c;
        while (s_cmdQueue && xQueueReceive(s_cmdQueue, &c, 0) == pdTRUE)
            handleCmd(c);

        wifiMachine();

        /* §17.15 延时关网判定（100ms tick）：到期且无人用→真关；条件缺→KEEP 滑窗；
         * 归属被他方（网收进页）接管→CANCEL 交把关责任 */
        if (s_wifiKeep.armed)
        {
            WifiKeepConds kc = {s_wifiWant, false, false,
                                g_wifiOwner == WIFI_OWNER_WEATHER};
            if (wifiKeepTick(s_wifiKeep, millis(), kc) == WKA_CLOSE)
                wxWifiIdleClose("window expired");
        }

        /* §17.15 借位标志连续维护（互审 P0-1 修订）：天气页借用网收持网连接期间
         * 置位（覆盖进页借用与 nowConnected 自愈借用两条路径）；页走/链断/归属
         * 变更自动清位。网收窗口 fire 读它做 KEEP 滑窗——借位方在用时绝不真关 */
        g_wifiBorrowed = (s_pageActive.load() && s_wifiWant &&
                          g_wifiOwner == WIFI_OWNER_NETRADIO &&
                          WiFi.status() == WL_CONNECTED)
                             ? 1
                             : 0;

        /* 心跳打点（诊断"等待网络对时卡死"用；全门控变量可见） */
        if (millis() - hbMs > 15000)
        {
            hbMs = millis();
            LOG_PRINTF("[weather] hb act=%d wifi=%d want=%d pend=%d lastF=%lu lastOk=%lu t=%ld\n",
                          (int)s_pageActive.load(), (int)(WiFi.status() == WL_CONNECTED),
                          (int)s_wifiWant, (int)s_pendingFetch,
                          (unsigned long)s_lastFetchMs, (unsigned long)s_lastOkMs,
                          (long)time(nullptr));
        }

        /* 拉取调度：页内 + 已连网 +（待拉 || 自动）；自动间隔分档——上次成功后 30min，
         * 上次失败后 30s 快速重试（否则一次网络抖动=30 分钟死区，"等待网络对时"卡死同源） */
        if (s_pageActive.load() && WiFi.status() == WL_CONNECTED)
        {
            /* 时间看门狗（bug ⑥ 终修）：在页内且时间无效 → 强制安排拉取（成功自带
             * itboy 时间兜底）。不依赖进页时的 stale 判断——软复位后 RTC 残留时间
             * 会让 stale 误判"无需拉取"，而 WiFi 起来后时间又被打失效，NTP 慢时即卡死 */
            if (!s_pendingFetch && !timeValidNow() &&
                (!s_lastFetchMs || millis() - s_lastFetchMs > WX_FAIL_RETRY_MS))
                s_pendingFetch = true;

            uint32_t base = s_lastOkMs > s_lastFetchMs ? s_lastOkMs : s_lastFetchMs;
            uint32_t dueMs = (s_lastOkMs >= s_lastFetchMs) ? WX_AUTO_REFRESH_MS : WX_FAIL_RETRY_MS;
            bool autoDue = base && millis() - base > dueMs;
            bool gate = !s_lastFetchMs || millis() - s_lastFetchMs > 5000;
            if ((s_pendingFetch || autoDue) && gate)
                doFetch();
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

/* ===== 公共入口（UI 调用；对齐 netradio_* 模式） ===== */
static bool postCmd(const WeatherCmd &c)
{
    return s_cmdQueue && xQueueSend(s_cmdQueue, &c, 0) == pdTRUE;
}

void weather_init(void)
{
    if (s_cmdQueue)
        return; /* 幂等 */
    s_statusMutex = xSemaphoreCreateMutex();
    s_cmdQueue = xQueueCreate(WX_CMD_QUEUE_LEN, sizeof(WeatherCmd));
    memset(&s_status, 0, sizeof(s_status));
    s_status.wifiState = WW_OFF;
    s_status.fetchState = WF_IDLE;
    s_status.feelsLike = -32768;
    s_status.humidity = 255;
    s_status.pm25 = -1;
    nvsLoad();
}

uint32_t weather_cmd_page_enter(void)
{
    if (!s_cmdQueue)
        weather_init();
    if (!s_taskRunning)
    {
        if (xTaskCreatePinnedToCore(weatherTask, "weather", WX_TASK_STACK,
                                    NULL, WX_TASK_PRIO, NULL, 0) == pdPASS)
            s_taskRunning = true;
        else
        {
            LOG_PRINTLN("[weather] task create fail");
            return 0;
        }
    }
    uint32_t gen = s_pageGen.load() + 1;
    s_pageGen.store(gen);
    s_pageActive.store(true);
    WeatherCmd c{WCMD_PAGE_ENTER, gen};
    postCmd(c);
    return gen;
}

void weather_cmd_page_leave(uint32_t expectedGen)
{
    if (!s_cmdQueue)
        return;
    /* 原子标志先行（§17.15 P1-4）：WCMD_PAGE_LEAVE 满队丢弃时任务循环离页兜底补
     * 收尾；借位标志随下个循环自清，owner 不得滞留 */
    s_pageActive.store(false);
    WeatherCmd c{WCMD_PAGE_LEAVE, expectedGen};
    postCmd(c); /* 代际不符由任务侧丢弃 */
}

void weather_cmd_refresh(void)
{
    if (!s_cmdQueue)
        return;
    WeatherCmd c{WCMD_REFRESH, 0};
    postCmd(c);
}

/* ===== 延时关网（§17.15）：空闲窗口查询 + 立即释放请求（任意上下文；非阻塞） ===== */
bool weather_wifi_idle(void)
{
    return !s_pageActive.load() && !s_wifiWant;
}

void weather_wifi_release_request(void)
{
    if (!s_cmdQueue)
        return;
    WeatherCmd c{WCMD_WIFI_FORCE_OFF, 0};
    postCmd(c); /* 忙时任务侧 no-op */
}

void weather_get_status(WeatherStatus *out)
{
    if (!out || !s_statusMutex)
        return;
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    *out = s_status;
    xSemaphoreGive(s_statusMutex);
    /* 动态字段：时间有效性 + 数据龄（锁外算，秒级时效足够） */
    out->timeValid = timeValidNow();
    if (out->hasCache && out->dataEpoch > 0)
    {
        time_t now = time(nullptr);
        if (now > (time_t)WX_TIME_MIN_EPOCH && (uint32_t)now > out->dataEpoch)
            out->dataAgeMin = (uint16_t)(((uint32_t)now - out->dataEpoch) / 60);
        else
            out->dataAgeMin = 0;
    }
}

/* ===== 天气地区运行时配置（门户方案；NVS "wx"/rcity） ===== */
bool weather_get_region(char *cityCode, size_t cap)
{
    if (!cityCode || cap == 0)
        return false;
    if (!s_prefsOpen)
        return false;
    return s_prefs.getString("rcity", cityCode, cap) > 0 && cityCode[0] != 0;
}

bool weather_set_region(const char *cityCode)
{
    if (!s_prefsOpen && !(s_prefsOpen = s_prefs.begin("wx", false)))
        return false;
    /* 空串=清空自定义地区，恢复编译期默认（附录 O；doFetch 对 rcity 缺失/空本就回退默认）。
     * 幂等写法：Preferences.remove 对不存在 key 返回 false（ESP_ERR_NVS_NOT_FOUND），
     * 不加 isKey 前置会把"恢复导入前配置"等重复清空打成伪失败 */
    if (!cityCode || !cityCode[0])
    {
        if (!s_prefs.isKey("rcity"))
            return true; /* 已是默认态 */
        return s_prefs.remove("rcity");
    }
    if (!wxRegionValidCode(cityCode))
        return false;
    return s_prefs.putString("rcity", cityCode) > 0;
}

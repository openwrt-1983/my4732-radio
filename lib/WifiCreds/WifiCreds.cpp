/**
 * @file WifiCreds.cpp
 * @brief WiFi 凭据仓 NVS 实现 + g_wifiOwner 单点定义（说明见 WifiCreds.h）
 *
 * NVS 布局（namespace "wificreds"）：ver/u8=1（布局版本，迁移预留）、n/u8、
 * ssid0..2/pass0..2/string、skip/u8。RAM 持镜像，写操作同步落盘
 * （Preferences commit 原子：掉电最多丢最后一次写，不损旧数据）。
 * 读写互斥：wifiStorePut（配网任务成功路径）与 wifiStoreGet（NetRadio/Weather/NTP 任务）并发。
 * v3.1 修复（真机"配网成功但重启回配网页"根因）：写路径不得以 wifiStoreInit 的
 * 只读探测结果（s_prefsOk）为前提——全新 NVS 上命名空间不存在 → 探测失败 →
 * 写路径被整体跳过且永远无法自愈（只读打开不建命名空间）。读写方式（false）
 * nvs_open 会在命名空间不存在时自动创建，故写操作只看各自 begin 的返回值。
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "WifiCreds.h"
#include "WifiStoreLogic.h" /* wstoreFilterPresent/wstoreClipUtf8（在场过滤，方案 v1.1 §2.1） */

#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include <esp_wifi.h> /* wifiTxPowerApply：WiFi.h 只带 esp_wifi_types.h，set_max_tx_power 声明在此（互审 P1-4） */
#include <freertos/semphr.h>
#include "Brightness.h" /* disp_wifipwr（无线功率档位 NVS，docs/无线功率设置方案.md v1.1） */

volatile uint8_t g_wifiOwner = WIFI_OWNER_NONE;
volatile uint8_t g_wifiBorrowed = 0; /* 延时关网借位标志（§17.15；语义见 WifiCreds.h） */
volatile uint8_t g_wifiHoldBits = 0; /* 网保持位图（2.23.127；语义见 WifiCreds.h） */

static WifiStoreData s_store;   /* RAM 镜像（唯一真源=Preferences） */
static SemaphoreHandle_t s_mu = NULL;
static bool s_prefsOk = false;
static uint8_t s_storeVer = 0;  /* 仓版本号（写路径自增，RAM 计数不落盘；WiFi设置方案 §8 D1） */
static uint8_t s_lastGood = 0;  /* 上次成功连接下标（2026-11-02；语义见 WifiCreds.h） */
static volatile uint32_t s_lastTermMs = 0; /* 最近一次「合格」终态断开事件时刻 */
static volatile uint8_t s_lastTermReason = 0;
static volatile uint32_t s_lastTermAnyMs = 0; /* 最近一次终态事件（含未达标的软失败） */
static volatile uint8_t s_softStreak = 0;     /* 5s 窗内连续软失败次数 */

/* 全局 STA 断开事件：只记录「短期不可能成功」的终态原因时刻，供各连接管线快速失败。
 * 不改变任何既有 handler（cast/网收各自另有 onEvent，多个 handler 并存是 Arduino 允许的）。
 * 2026-11-02 互审 P1-4：201/202 首次即认；203/15/204 弱信号下可能只是首次握手超时，
 * 须 5s 内连续 2 次才认定（避免把「信号弱但能连」的网络误判为死网）。 */
static void wifiRetryEvtCb(WiFiEvent_t ev, WiFiEventInfo_t info)
{
    /* 2026-11-02 互审新 P2：连上即清软失败连击——否则「软失败→连上→再软失败」会
     * 跨一次成功凑成「连续 2 次」，把本来能连的网络判死 */
    if (ev == ARDUINO_EVENT_WIFI_STA_CONNECTED || ev == ARDUINO_EVENT_WIFI_STA_GOT_IP)
    {
        s_softStreak = 0;
        s_lastTermAnyMs = 0;
        return;
    }
    if (ev != ARDUINO_EVENT_WIFI_STA_DISCONNECTED)
        return;
    uint8_t reason = info.wifi_sta_disconnected.reason;
    if (!wrReasonTerminal(reason))
        return;
    uint32_t now = millis() ? millis() : 1u;
    if (wrReasonHard(reason))
    {
        s_lastTermReason = reason;
        s_lastTermMs = now;
        s_softStreak = 0;
    }
    else
    {
        s_softStreak = wrSoftStreakNext(s_softStreak, s_lastTermAnyMs, now, WR_SOFT_WINDOW_MS);
        if (s_softStreak >= 2)
        {
            s_lastTermReason = reason;
            s_lastTermMs = now;
        }
    }
    s_lastTermAnyMs = now;
}

void wifiStoreInit(void)
{
    if (!s_mu)
        s_mu = xSemaphoreCreateMutex();
    memset(&s_store, 0, sizeof(s_store));
    WiFi.onEvent(wifiRetryEvtCb); /* 终态断开事件登记（2026-11-02 快速失败；init 只调一次） */
    /* 2026-11-02 真机实锤（NVS 满）：WiFi 驱动默认 WIFI_STORAGE_FLASH，每次 begin/eraseap
     * 都往 NVS 写 STA 配置；NVS 无空页时 set_config 报 0x1105 ESP_ERR_NVS_NOT_ENOUGH_SPACE
     * → begin 恒失败、设备永远连不上。凭据真源是本仓 NVS，驱动侧配置无需持久化：
     * 改 RAM 存储（等价 WiFi.persistent(false)），从根上不依赖 NVS 空页。 */
    WiFi.persistent(false);

    Preferences prefs;
    s_prefsOk = prefs.begin("wificreds", true); /* 只读开：不存在时返回 false（首次引导态） */
    if (s_prefsOk)
    {
        if (prefs.getUChar("ver", 0) == 1)
        {
            xSemaphoreTake(s_mu, portMAX_DELAY);
            s_store.n = prefs.getUChar("n", 0);
            if (s_store.n > WSTORE_CAP)
                s_store.n = WSTORE_CAP;
            for (uint8_t i = 0; i < s_store.n; i++)
            {
                char key[8];
                snprintf(key, sizeof(key), "ssid%u", i);
                prefs.getString(key, s_store.rec[i].ssid, sizeof(s_store.rec[i].ssid));
                snprintf(key, sizeof(key), "pass%u", i);
                prefs.getString(key, s_store.rec[i].pass, sizeof(s_store.rec[i].pass));
            }
            s_store.skip = prefs.getUChar("skip", 0) != 0;
            s_lastGood = prefs.getUChar("last", 0);
            if (s_lastGood >= s_store.n)
                s_lastGood = 0;
            xSemaphoreGive(s_mu);
            LOG_PRINTF("[wstore] NVS 载入 %u 组凭据 (skip=%d last=%u)\n",
                          s_store.n, (int)s_store.skip, (unsigned)s_lastGood);
        }
        else
        {
            LOG_PRINTLN("[wstore] NVS 布局版本不符，视为空仓");
        }
        prefs.end();
    }
    else
    {
        /* 只读打开失败=命名空间未建（全新 NVS）：正常首启态，首次配网写入时创建 */
        LOG_PRINTLN("[wstore] NVS 空仓（命名空间未建，首次配网时创建）");
    }
}

uint8_t wifiStoreCount(void)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    uint8_t n = s_store.n;
    xSemaphoreGive(s_mu);
    return n;
}

bool wifiStoreGet(uint8_t idx, char *ssid, size_t ssidCap, char *pass, size_t passCap)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    bool ok = wstoreGet(&s_store, idx, ssid, ssidCap, pass, passCap);
    xSemaphoreGive(s_mu);
    return ok;
}

void wifiStorePut(const char *ssid, const char *pass)
{
    if (!s_mu)
        return;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    if (wstorePut(&s_store, ssid, pass) == 0)
    {
        s_storeVer++;
        s_lastGood = 0; /* 顺序已变（新网络置顶）：索引语义重置，见 WifiCreds.h */
        Preferences prefs;
        if (prefs.begin("wificreds", false))
        {
            prefs.putUChar("ver", 1);
            prefs.putUChar("n", s_store.n);
            prefs.putUChar("last", 0);
            for (uint8_t i = 0; i < s_store.n; i++)
            {
                char key[8];
                snprintf(key, sizeof(key), "ssid%u", i);
                prefs.putString(key, s_store.rec[i].ssid);
                snprintf(key, sizeof(key), "pass%u", i);
                prefs.putString(key, s_store.rec[i].pass);
            }
            prefs.end();
        }
    }
    xSemaphoreGive(s_mu);
    LOG_PRINTF("[wstore] put %s（现 %u 组）\n", ssid, s_store.n);
}

void wifiStoreClear(void)
{
    if (!s_mu)
        return;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    wstoreClear(&s_store);
    s_storeVer++;
    s_lastGood = 0; /* 清空后无「上次成功」语义 */
    {
        Preferences prefs;
        if (prefs.begin("wificreds", false))
        {
            prefs.clear(); /* 连 skip 一起清：重启即回首次引导 */
            prefs.end();
        }
    }
    xSemaphoreGive(s_mu);
    LOG_PRINTLN("[wstore] 已清空（重启后进首次引导配网）");
}

bool wifiStoreDel(uint8_t idx)
{
    if (!s_mu)
        return false;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    bool ok = wstoreDel(&s_store, idx);
    if (ok)
    {
        s_storeVer++;
        s_lastGood = 0; /* 后组前移，旧下标失效 */
        Preferences prefs;
        if (prefs.begin("wificreds", false))
        {
            prefs.putUChar("ver", 1);
            prefs.putUChar("n", s_store.n);
            prefs.putUChar("last", 0);
            for (uint8_t i = 0; i < s_store.n; i++)
            {
                char key[8];
                snprintf(key, sizeof(key), "ssid%u", i);
                prefs.putString(key, s_store.rec[i].ssid);
                snprintf(key, sizeof(key), "pass%u", i);
                prefs.putString(key, s_store.rec[i].pass);
            }
            prefs.end();
        }
    }
    xSemaphoreGive(s_mu);
    return ok;
}

bool wifiStoreTop(uint8_t idx)
{
    if (!s_mu)
        return false;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    bool ok = wstoreTop(&s_store, idx);
    if (ok)
    {
        s_storeVer++;
        s_lastGood = 0; /* 置顶后 [0]=新优先网络 */
        Preferences prefs;
        if (prefs.begin("wificreds", false))
        {
            prefs.putUChar("last", 0);
            for (uint8_t i = 0; i < s_store.n; i++)
            {
                char key[8];
                snprintf(key, sizeof(key), "ssid%u", i);
                prefs.putString(key, s_store.rec[i].ssid);
                snprintf(key, sizeof(key), "pass%u", i);
                prefs.putString(key, s_store.rec[i].pass);
            }
            prefs.end();
        }
    }
    xSemaphoreGive(s_mu);
    return ok;
}

bool wifiStoreSkipGet(void)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    bool skip = s_store.skip;
    xSemaphoreGive(s_mu);
    return skip;
}

uint8_t wifiStoreVer(void)
{
    return s_storeVer; /* u8 读天然原子，不加锁（写侧已在锁内自增） */
}

uint8_t wifiStoreLastGood(void)
{
    if (!s_mu)
        return 0;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    uint8_t idx = (s_lastGood < s_store.n) ? s_lastGood : 0;
    xSemaphoreGive(s_mu);
    return idx;
}

void wifiStoreSetLastGood(uint8_t idx)
{
    if (!s_mu)
        return;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    if (idx >= s_store.n)
        idx = 0;
    if (idx == s_lastGood || s_store.n == 0)
    {
        xSemaphoreGive(s_mu);
        return;
    }
    /* 2026-11-02 互审 P2-1：只认「当前真连着的 SSID == 该条凭据」。共享事件/共享连接
     * 下会出现他方管线先连上、本地 idx 还停在旧值的场景（网收 give-up 后 netSvc 连上
     * cred[1]，网收的 nowConnected 分支却按本地 idx=0 写 lastGood）——盲写会把共享记忆
     * 写坏、抵消优化目的。校验放在 setter 里，所有调用点一次收口。 */
    if (WiFi.status() != WL_CONNECTED ||
        strcmp(WiFi.SSID().c_str(), s_store.rec[idx].ssid) != 0)
    {
        xSemaphoreGive(s_mu);
        return;
    }
    s_lastGood = idx;
    Preferences prefs;
    if (prefs.begin("wificreds", false))
    {
        prefs.putUChar("last", idx);
        prefs.end();
    }
    xSemaphoreGive(s_mu);
    LOG_PRINTF("[wstore] last-good=%u\n", (unsigned)idx);
}

uint32_t wifiRetryLastTerminalMs(void)
{
    return s_lastTermMs; /* 32 位对齐读原子，不加锁 */
}

uint8_t wifiRetryLastTerminalReason(void)
{
    return s_lastTermReason;
}

volatile bool g_wifiScanBusy = false;
static bool s_scanMine = false; /* 本模块在途扫描（busy 位的持有者标记） */
static uint32_t s_scanVer = 0;

uint8_t wifiCredsScanKick(uint32_t ver)
{
    if (g_wifiScanBusy)
        return 1; /* 他方扫描在途（门户 softAP；P1-5 单点互斥） */
    if (WiFi.status() != WL_DISCONNECTED && WiFi.status() != WL_CONNECTION_LOST)
        return 1; /* 已连/在途 begin：扫描会打断连接（互审 P1-2） */
    if (wifiStoreCount() == 0 || wifiStoreVer() != ver)
        return 1; /* 仓空/版本已漂（调用方重取 ver 再来） */
    WiFi.setAutoReconnect(false); /* 扫描窗关驱动自连循环（P0-2：NO_AP_FOUND
                                   * 后 STA.cpp 立刻 connect 会打断扫描） */
    WiFi.scanNetworks(true /*async*/, false /*hidden：隐藏 SSID 天然落不在场=盲轮兜底*/);
    g_wifiScanBusy = true;
    s_scanMine = true;
    s_scanVer = ver;
    LOG_PRINTLN("[wificreds] scan kick (async)");
    return 0;
}

int8_t wifiCredsScanCollect(uint32_t ver, uint8_t *kept, uint8_t cap)
{
    if (!s_scanMine)
        return -3; /* 非本方（busy 位他方持有/已 Abort） */
    int8_t st = (int8_t)WiFi.scanComplete();
    if (st == WIFI_SCAN_RUNNING)
        return 0; /* 进行中 */
    s_scanMine = false;
    g_wifiScanBusy = false;
    WiFi.setAutoReconnect(true); /* 恢复驱动自连（2.11-02 既有依赖） */
    if (st == WIFI_SCAN_FAILED)
    {
        WiFi.scanDelete(); /* 清残留位（P0-2：SCANNING 卡位防永久 RUNNING） */
        LOG_PRINTLN("[wificreds] scan FAILED -> abort");
        return -1;
    }
    if (st < 0)
    {
        WiFi.scanDelete();
        return -1;
    }
    WiFi.scanDelete(); /* 结果已取（下方构建表），释放 calloc 集（P2-4：3-6KB） */
    if (wifiStoreVer() != s_scanVer || ver != s_scanVer)
    {
        LOG_PRINTLN("[wificreds] scan result dropped (store ver changed)");
        return -2; /* SCANNING 中删/置顶 AP=idx 漂移（P1-4） */
    }
    /* 构建扫描 SSID 表 → 纯函数在场过滤（仓序保持；方案 §2.1） */
    WifiStoreData snap = s_store; /* 镜像快照（锁内拷贝更严谨，仓写路径少且 ver 已比对） */
    static char (*ssids)[WSTORE_SSID_MAX + 1] = NULL;
    static uint8_t ssidsCap = 0;
    if (ssidsCap < (uint8_t)st)
    {
        free(ssids);
        ssidsCap = (uint8_t)st;
        ssids = (char (*)[WSTORE_SSID_MAX + 1])malloc((size_t)ssidsCap * (WSTORE_SSID_MAX + 1));
    }
    if (!ssids)
        return -1;
    for (int8_t i = 0; i < st; i++)
    {
        String sn = WiFi.SSID(i);
        wstoreClipUtf8(ssids[i], WSTORE_SSID_MAX + 1, sn.c_str());
    }
    uint8_t k = wstoreFilterPresent(&snap, ssids, (uint8_t)st, kept, cap);
    LOG_PRINTF("[wificreds] scan done: %d aps, present=%u\n", st, (unsigned)k);
    return k ? (int8_t)k : -4; /* -4=本方完成但无匹配（可写负缓存；-3 不可写，P1-5） */
}

void wifiCredsScanAbort(void)
{
    if (s_scanMine)
    {
        s_scanMine = false;
        g_wifiScanBusy = false;
        WiFi.setAutoReconnect(true);
    }
    WiFi.scanDelete(); /* 幂等清位（P0-2 卡位防永久 RUNNING） */
}

bool wifiCredsBeginTry(uint8_t idx)
{
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < 25000)
        return false;
    char ssid[WSTORE_SSID_MAX + 1], pass[WSTORE_PASS_MAX + 1];
    if (!wifiStoreGet(idx, ssid, sizeof(ssid), pass, sizeof(pass)))
        return false;
    WiFi.mode(WIFI_STA); /* 先模式后断开：未初始化时 disconnect 会打 ESP_ERR_WIFI_NOT_INIT 噪声 */
    WiFi.disconnect(false, false); /* eraseap=false：擦配置要写 NVS，满时 0x1105 直接失败 */
    WiFi.setSleep(false);
    wl_status_t st = pass[0] ? WiFi.begin(ssid, pass) : WiFi.begin(ssid);
    if (st == WL_CONNECT_FAILED)
        return false; /* 驱动仍在 connecting：本次没发起，调用方下拍再试 */
    wifiTxPowerApply(); /* 无线功率（方案 v1.1 §3.3 #1）：begin 后必设（WIFI_OFF→deinit 会丢） */
    LOG_PRINTF("[wstore] connect cred[%u] %s\n", (unsigned)idx, ssid);
    return true;
}

bool wifiCredsBeginAt(uint8_t idx)
{
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < 25000)
        return false; /* 低水位 begin=phy init NO_MEM abort（2.23.133 各管线同款门） */
    char ssid[WSTORE_SSID_MAX + 1], pass[WSTORE_PASS_MAX + 1];
    if (!wifiStoreGet(idx, ssid, sizeof(ssid), pass, sizeof(pass)))
        return false;
    /* 换凭据前先终止在途尝试并让状态机落地。真机 T4b 实锤：150ms 不够——驱动仍处
     * "connecting" 时 set_config 被拒（E wifi: sta is connecting, cannot set config /
     * connect(): STA clear config failed 0x3006），本次 begin 等于没发生。用 begin
     * 返回值判真伪，最多重试 10×120ms。 */
    for (int attempt = 0; attempt < 10; attempt++)
    {
        WiFi.mode(WIFI_STA); /* 先模式后断开：未初始化时 disconnect 会打 ESP_ERR_WIFI_NOT_INIT 噪声 */
        WiFi.disconnect(false, false); /* eraseap=false：擦配置要写 NVS，满时 0x1105 直接失败 */
        vTaskDelay(pdMS_TO_TICKS(120));
        WiFi.setSleep(false);
        wl_status_t st = pass[0] ? WiFi.begin(ssid, pass) : WiFi.begin(ssid); /* 空密码=开放网络 */
        if (st != WL_CONNECT_FAILED)
        {
            wifiTxPowerApply(); /* 无线功率（方案 v1.1 §3.3 #2）：begin 后必设 */
            LOG_PRINTF("[wstore] connect cred[%u] %s\n", (unsigned)idx, ssid);
            return true;
        }
    }
    LOG_PRINTF("[wstore] connect cred[%u] busy (begin rejected x10)\n", (unsigned)idx);
    return false;
}

bool wifiTxPowerApply(void)
{
    /* 无线功率应用（docs/无线功率设置方案.md v1.1）：读 NVS 档位 → IDF 量化精确档写入。
     * 调用约束见 WifiCreds.h 声明注释（国家码之后 / 每次 begin 后必设 / 0xFF 不干预）。 */
    uint8_t v = disp_wifipwr();
    if (v == 0xFF)
    {
        static uint32_t s_dbgFfAt = 0; /* 取证：NVS 0xFF 静默路径可见（2026-11-03 真机首验排障） */
        if (s_dbgFfAt == 0 || millis() - s_dbgFfAt > 5000) /* sentinel=首次必打印（旧写法 0 基准会吞开机 <5s 首次） */
        {
            s_dbgFfAt = millis() ? millis() : 1;
            LOG_PRINTLN("[wifi] txpower skip: nvs 0xFF");
        }
        return false; /* NVS 读失败=不干预：保持 IDF 默认 20dBm（互审 P1-5） */
    }
    if (WiFi.getMode() == WIFI_MODE_NULL)
    {
        static uint32_t s_dbgNmAt = 0;
        if (s_dbgNmAt == 0 || millis() - s_dbgNmAt > 5000)
        {
            s_dbgNmAt = millis() ? millis() : 1;
            LOG_PRINTLN("[wifi] txpower skip: wifi not started");
        }
        return false; /* WiFi 未 started：下次 begin 兜底（set_max_tx_power 要求 WIFI_STARTED） */
    }
    static const int8_t kPower[3] = {60, 44, 28}; /* 高15dBm / 中11dBm / 低7dBm（IDF 量化精确档） */
    int8_t val = kPower[v > 2 ? 0 : v];
    esp_err_t err = esp_wifi_set_max_tx_power(val);
    if (err != ESP_OK)
    {
        static uint32_t s_errAt = 0;
        if (s_errAt == 0 || millis() - s_errAt > 5000) /* 限频：begin 重试/多管线并发不刷屏；sentinel=首次必打印 */
        {
            s_errAt = millis() ? millis() : 1;
            LOG_PRINTF("[wifi] txpower set fail 0x%x\n", (int)err);
        }
        return false; /* 功率设置失败不阻塞连接 */
    }
    static uint32_t s_logAt = 0;
    if (s_logAt == 0 || millis() - s_logAt > 5000) /* sentinel：首次必打印（2026-11-03 首验踩坑——开机 <5s 首调被 0 基准限频吞掉） */
    {
        s_logAt = millis() ? millis() : 1;
        int8_t rb = -1;
        esp_wifi_get_max_tx_power(&rb);
        LOG_PRINTF("[wifi] txpower %s/%ddBm set=%d readback=%d\n",
                      v == 0 ? "high" : v == 1 ? "mid" : "low", (int)(val / 4), (int)val, (int)rb);
    }
    return true;
}

void wifiStoreSetSkip(bool skip)
{
    if (!s_mu)
        return;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    s_store.skip = skip;
    {
        Preferences prefs;
        if (prefs.begin("wificreds", false))
        {
            prefs.putUChar("ver", 1);
            prefs.putUChar("skip", skip ? 1 : 0);
            prefs.end();
        }
    }
    xSemaphoreGive(s_mu);
}

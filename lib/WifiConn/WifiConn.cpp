/**
 * @file WifiConn.cpp
 * @brief 优先连接任务 + 链路信息实现（固件专属；sim 走 wifi_prov_stub 假体）
 *
 * 任务形态（§7.13.5 纪律）：常驻单任务惰性创建，静态栈+静态 TCB+静态信号量，
 * xTaskCreateStaticPinnedToCore(core0)——不删不重建，无 TCB 复用问题；kick 用
 * 静态二值信号量，任务体 while(1){take; 连接流程;}。
 *
 * 连接流程复用 netSvcConnect 全部教训（main.cpp:890-923）：
 *  - 内部堆水位门 ≥25KB（§7.30⑤：低水位 begin=phy init NO_MEM abort）
 *  - 换凭据前 WiFi.disconnect(false,true)+150ms 落地（背靠背 begin 被底层拒绝铁证）
 *  - ≤12s 轮询 200ms；owner 被抢（网收覆写等）→ 只置 FAIL，不断网不碰 owner
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "WifiConn.h"
#include <string.h>
#include <stdio.h>

#include <Arduino.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>

#include "WifiCreds.h"     /* g_wifiOwner / 凭据仓 */
#include "CastService.h"   /* cast_*_session_active（占用门）*/
#include "OtaAgent.h"      /* ota_busy（占用门）*/
#include "NetRadio.h"      /* netradio_wifi_idle（占用门）*/
#include "Weather.h"       /* weather_wifi_idle（占用门）*/

#define WCONN_TIMEOUT_MS 12000
#define WCONN_POLL_MS 200
#define WCONN_MEM_GATE 25000 /* 与 main.cpp wifiBeginMemOk 同款 */

/* ---- 静态任务资产（对齐 NetRadio §7.13.5/§7.13.7：Xtensa StackType_t=uint8 字节
 * 数组，不除 4；16 对齐）---- */
static StackType_t s_stack[4096] __attribute__((aligned(16)));
static StaticTask_t s_tcb;
static TaskHandle_t s_task = NULL;
static StaticSemaphore_t s_kickSemBuf;
static SemaphoreHandle_t s_kickSem = NULL;
static StaticSemaphore_t s_mtxBuf;
static SemaphoreHandle_t s_mtx = NULL;

/* ---- 结果快照（互斥锁护；互审 P1-3：先写 IP 后发相位）---- */
static WifiConnPhase s_phase = WIFICONN_IDLE;
static char s_resultIp[16] = "";

static void snapLock(void) { xSemaphoreTake(s_mtx, portMAX_DELAY); }
static void snapUnlock(void) { xSemaphoreGive(s_mtx); }

static void wconnTask(void *arg);

/* 惰性建任务+信号量（首次 kick；静态资产零堆分配，无失败路径） */
static void ensureTask(void)
{
    if (!s_mtx)
        s_mtx = xSemaphoreCreateMutexStatic(&s_mtxBuf);
    if (!s_kickSem)
        s_kickSem = xSemaphoreCreateBinaryStatic(&s_kickSemBuf);
    if (!s_task)
        s_task = xTaskCreateStaticPinnedToCore(
            wconnTask, "wificonn", sizeof(s_stack) / sizeof(StackType_t),
            NULL, 5, s_stack, &s_tcb, 0);
}

/* ---- 结算三式（互审 P0-2：仅 owner==SETTING 才有副作用）---- */
static void settleOk(void)
{
    if (g_wifiOwner == WIFI_OWNER_SETTING)
    {
        snapLock();
        strlcpy(s_resultIp, WiFi.localIP().toString().c_str(), sizeof(s_resultIp));
        s_phase = WIFICONN_OK;
        snapUnlock();
        g_wifiOwner = WIFI_OWNER_NONE; /* 归还；连接保持（图标转绿直至他方收网）*/
    }
    else
    {
        snapLock();
        s_phase = WIFICONN_FAIL;
        snapUnlock();
        LOG_PRINTLN("[wificonn] fail: owner lost (at settle)");
    }
    LOG_PRINTF("[wificonn] ok ip=%s hwm=%u\n",
                  WiFi.localIP().toString().c_str(),
                  (unsigned)uxTaskGetStackHighWaterMark(NULL));
}

static void settleFail(const char *reason)
{
    if (g_wifiOwner == WIFI_OWNER_SETTING)
    {
        WiFi.disconnect(false, true); /* 止损：停止重试（凭据不擦）*/
        g_wifiOwner = WIFI_OWNER_NONE;
    }
    snapLock();
    s_phase = WIFICONN_FAIL;
    snapUnlock();
    LOG_PRINTF("[wificonn] fail: %s hwm=%u\n",
                  reason, (unsigned)uxTaskGetStackHighWaterMark(NULL));
}

static void abortStolen(void)
{
    /* owner 已被高优先级方覆写（如进网收页）：只结束自身，不动网络/owner */
    snapLock();
    s_phase = WIFICONN_FAIL;
    snapUnlock();
    LOG_PRINTLN("[wificonn] fail: owner lost");
}

static void wconnTask(void *arg)
{
    (void)arg;
    for (;;)
    {
        xSemaphoreTake(s_kickSem, portMAX_DELAY);

        if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < WCONN_MEM_GATE)
        {
            settleFail("low mem");
            continue;
        }
        char ssid[WSTORE_SSID_MAX + 1], pass[WSTORE_PASS_MAX + 1];
        if (!wifiStoreGet(0, ssid, sizeof(ssid), pass, sizeof(pass)))
        {
            settleFail("no creds");
            continue;
        }
        /* 已连同一 SSID：直取 IP 判 OK（WiFi.SSID() 未连时返回空串，不误判）*/
        if (WiFi.status() == WL_CONNECTED && strcmp(WiFi.SSID().c_str(), ssid) == 0)
        {
            settleOk();
            continue;
        }
        /* 换网统一走 wifiCredsBeginAt（内部 disconnect+120ms 重试；旧直连段删掉，
         * 2026-11-02 互审 P3：原来 150ms+120ms 双等待纯冗余） */
        if (g_wifiOwner != WIFI_OWNER_SETTING)
        {
            abortStolen();
            continue;
        }
        LOG_PRINTF("[wificonn] begin: %s\n", ssid);
        if (!wifiCredsBeginAt(0))
        {
            settleFail("begin busy");
            continue;
        }
        uint32_t t0 = millis();
        for (;;)
        {
            if (WiFi.status() == WL_CONNECTED)
            {
                wifiStoreSetLastGood(0); /* 2026-11-02：共享「上次成功」记忆 */
                settleOk();
                break;
            }
            if (g_wifiOwner != WIFI_OWNER_SETTING)
            {
                abortStolen();
                break;
            }
            /* 2026-11-02 快速失败：终态断开事件（AP 不在/密码错）落在沉降窗之后 → 收尾 */
            {
                uint32_t tm = wifiRetryLastTerminalMs();
                if (wrFailFastDueSince(tm, t0, millis(),
                                       WR_FAILFAST_SETTLE_MS, WR_FAILFAST_HOLD_MS))
                {
                    settleFail("no ap / auth");
                    break;
                }
            }
            if (millis() - t0 > WCONN_TIMEOUT_MS)
            {
                settleFail("timeout");
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(WCONN_POLL_MS));
        }
    }
}

bool wifiPrioKick(void)
{
    if (!s_mtx)
        ; /* ensureTask 兜底建 */
    ensureTask();

    /* 在途合并：不重复起 */
    snapLock();
    bool connecting = (s_phase == WIFICONN_CONNECTING);
    snapUnlock();
    if (connecting)
    {
        LOG_PRINTLN("[wificonn] merge");
        return true;
    }
    /* 占用门（互审定稿：有活动会话/他方持网才拒；推送空闲侦听放行）*/
    if (g_wifiOwner != WIFI_OWNER_NONE || ota_busy() ||
        cast_airplay_session_active() || cast_dlna_session_active() ||
        !netradio_wifi_idle() || !weather_wifi_idle())
    {
        LOG_PRINTF("[wificonn] busy (owner=%u ota=%d ap=%d dl=%d nrIdle=%d wxIdle=%d)\n",
                      (unsigned)g_wifiOwner, (int)ota_busy(),
                      (int)cast_airplay_session_active(), (int)cast_dlna_session_active(),
                      (int)netradio_wifi_idle(), (int)weather_wifi_idle());
        return false;
    }
    /* 查门与收权同线程零窗口（互审 P0-1 收口；任务侧写点对他方呈现「有人持有」）*/
    g_wifiOwner = WIFI_OWNER_SETTING;
    snapLock();
    s_resultIp[0] = 0;
    s_phase = WIFICONN_CONNECTING;
    snapUnlock();
    LOG_PRINTLN("[wificonn] kick");
    xSemaphoreGive(s_kickSem);
    return true;
}

WifiConnPhase wifiPrioPhase(void)
{
    if (!s_mtx)
        return WIFICONN_IDLE;
    snapLock();
    WifiConnPhase p = s_phase;
    snapUnlock();
    return p;
}

void wifiPrioResultIp(char *buf, size_t n)
{
    if (!buf || !n)
        return;
    buf[0] = 0;
    if (!s_mtx)
        return;
    snapLock();
    if (s_phase == WIFICONN_OK)
        strlcpy(buf, s_resultIp, n);
    snapUnlock();
}

void wifiLinkInfo(WifiLinkInfo *out)
{
    if (!out)
        return;
    memset(out, 0, sizeof(*out));
    bool up = (WiFi.getMode() != WIFI_MODE_NULL && WiFi.status() == WL_CONNECTED);
    out->up = up;
    strlcpy(out->ip, WiFi.localIP().toString().c_str(), sizeof(out->ip));
    strlcpy(out->mask, WiFi.subnetMask().toString().c_str(), sizeof(out->mask));
    strlcpy(out->gw, WiFi.gatewayIP().toString().c_str(), sizeof(out->gw));
    strlcpy(out->dns1, WiFi.dnsIP(0).toString().c_str(), sizeof(out->dns1));
    strlcpy(out->dns2, WiFi.dnsIP(1).toString().c_str(), sizeof(out->dns2));
    if (up)
    {
        strlcpy(out->ssid, WiFi.SSID().c_str(), sizeof(out->ssid));
        out->rssi = (int8_t)WiFi.RSSI();
        out->channel = WiFi.channel();
        /* 与 uiWifiLevelGlobal 同口径：0/正=无效哨兵，负值三档 */
        if (out->rssi < 0)
            out->level = (out->rssi >= -60) ? 3 : (out->rssi >= -70) ? 2 : 1;
    }
}

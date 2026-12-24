/* LogGate.cpp —— 全局日志输出门实现（docs/全局日志门方案.md，2.26.13）
 * 非 ARDUINO（SIM_BUILD/native）为空 TU：宏与 API 走 LogGate.h stub。 */
#include "LogGate.h"

#if defined(ARDUINO)

#include <Preferences.h>

volatile bool g_logOutOn = false; /* 默认关（2026-11-12 用户拍板） */

static logGateTagRefreshFn s_refresher = nullptr;

/* esp_log 侧应用：门关="*" 压 ERROR（sdkconfig 默认即 ERROR，幂等；保错误级取证
 * 底线）+ 已注册 TAG 群跟随；门开="*" 不动（不抬高现状默认级），TAG 群恢复提级值 */
static void logGateApplyEspLog(bool on)
{
    if (!on)
        esp_log_level_set("*", ESP_LOG_ERROR);
    if (s_refresher)
        s_refresher(on ? ESP_LOG_INFO : ESP_LOG_ERROR);
}

void logGateBegin(void)
{
    Preferences p;
    if (p.begin("loggate", true)) /* 只读；namespace 不存在=默认关 */
    {
        g_logOutOn = p.getUChar("on", 0) != 0;
        p.end();
    }
    logGateApplyEspLog(g_logOutOn);
}

void logGateSet(bool on)
{
    g_logOutOn = on;
    Preferences p;
    if (p.begin("loggate", false))
    {
        p.putUChar("on", on ? 1 : 0);
        p.end();
    }
    else
    {
        /* NVS 近满/初始化失败：留痕不静默丢（Brightness 2026-11-02 NVS 实锤同款；
         * 裸 Serial=异常通道，门态不影响本条可见性） */
        Serial.printf("[LOG] NVS write fail, gate=%d (session only)\n", (int)on);
    }
    logGateApplyEspLog(on);
}

void logGateSetTagRefresher(logGateTagRefreshFn fn)
{
    s_refresher = fn;
    logGateApplyEspLog(g_logOutOn); /* 注册即按当前门态应用（AirPlay.start 时序） */
}

#endif /* ARDUINO */

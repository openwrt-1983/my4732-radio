/**
 * @file weather_stub.cpp
 * @brief PC 模拟器 Weather 任务层假体（真机 lib/Weather 在 sim 不编译，出图专用）
 *
 * 与 radio_stub 同款约定：内存态假数据 + uiSimSet* 注入器，UI 走真实代码路径。
 * 时间：走宿主真实墙钟（time(nullptr)），月历自动渲染"今天"；
 * 未对时场景由 timeValid=false 注入（§3.4 占位态验证）。
 */
#include "Weather.h"
#include "WeatherUI.h"
#include <string.h>
#include <time.h>

static WeatherStatus s_sim = {};
static int s_scene = 0; /* 0=有数据 1=拉取中 2=未对时无数据 3=刷新失败 */

extern "C" void uiSimSetWeatherScene(int kind) { s_scene = kind; }

static void fill_normal(void)
{
    memset(&s_sim, 0, sizeof(s_sim));
    s_sim.hasCache = true;
    s_sim.dataEpoch = (uint32_t)time(nullptr) - 600; /* 10 分钟前的数据 */
    s_sim.dataAgeMin = 10;
    strcpy(s_sim.city, "廊坊市");
    s_sim.tempNow = 267; /* 26.7℃ */
    s_sim.humidity = 43;
    s_sim.pm25 = 6;
    strcpy(s_sim.quality, "优");
    strcpy(s_sim.windFx, "西北风");
    s_sim.windFl = 1;
    strcpy(s_sim.textNow, "多云");
    s_sim.iconNow = WICON_PARTLY_CLOUDY_DAY;
    time_t now = time(nullptr);
    struct tm *lt = localtime(&now); /* MinGW 无 localtime_r；sim 单线程安全 */
    for (int i = 0; i < WX_DAY_N; i++)
    {
        time_t d = now + (time_t)i * 86400;
        struct tm *dm = localtime(&d);
        s_sim.days[i].dateY = dm->tm_year + 1900;
        s_sim.days[i].dateM = dm->tm_mon + 1;
        s_sim.days[i].dateD = dm->tm_mday;
        s_sim.days[i].week = dm->tm_wday;
        s_sim.days[i].tMax = (int16_t)(270 - i * 15);
        s_sim.days[i].tMin = (int16_t)(160 - i * 10);
        s_sim.days[i].icon = (i == 2) ? WICON_RAIN : WICON_PARTLY_CLOUDY_DAY;
        strcpy(s_sim.days[i].text, i == 2 ? "小雨" : "多云");
    }
    s_sim.days[1].icon = WICON_CLEAR_DAY;
    strcpy(s_sim.days[1].text, "晴");
}

extern "C" void weather_init(void) {}

extern "C" uint32_t weather_cmd_page_enter(void) { return 1; }
extern "C" void weather_cmd_page_leave(uint32_t) {}
extern "C" void weather_cmd_refresh(void) {}
extern "C" bool weather_wifi_idle(void) { return false; } /* §17.15 延时关网假体 */
extern "C" void weather_wifi_release_request(void) {}

extern "C" void weather_get_status(WeatherStatus *out)
{
    if (!out)
        return;
    if (s_scene == 0)
    {
        fill_normal();
        s_sim.wifiState = WW_CONNECTED;
        s_sim.fetchState = WF_OK;
        s_sim.err = WERR_NONE;
        s_sim.timeValid = true;
    }
    else if (s_scene == 1)
    {
        fill_normal();
        s_sim.wifiState = WW_CONNECTED;
        s_sim.fetchState = WF_UPDATING;
        s_sim.timeValid = true;
    }
    else if (s_scene == 2)
    {
        memset(&s_sim, 0, sizeof(s_sim));
        s_sim.wifiState = WW_CONNECTING;
        s_sim.fetchState = WF_IDLE;
        s_sim.timeValid = false;
    }
    else
    {
        fill_normal();
        s_sim.wifiState = WW_CONNECTED;
        s_sim.fetchState = WF_FAIL;
        s_sim.err = WERR_NET;
        s_sim.timeValid = true;
    }
    *out = s_sim;
}

/**
 * @file RadioUiHw.h
 * @brief RadioUI 硬件抽象层：板载（ARDUINO）与 PC 模拟（native）双实现
 *
 * 目的：让 RadioUI.cpp 同一份代码既能跑在板子上，也能在 PC 上用 LVGL 软件渲染
 * 管线离屏出图（脱机模拟），像素级预览 UI 效果后再烧真机。
 * 板载：直调 millis/digitalRead/Radio API；
 * 模拟：链接 sim/radio_stub.cpp（内存态 SI4732 假体 + 虚拟时钟/按键）。
 */
#pragma once
#include <stdint.h>
#include "DialEncoder.h" /* DialEvent 枚举（纯逻辑，两端通用） */
#include "Radio.h"       /* RadioStatus/命令 API（无 Arduino 依赖，native 由 stub 实现） */

/* ===== WiFi 状态（v2.3 顶栏图标；UI 预留+模拟，真实 WiFi 随网络收音机另行开发） ===== */
enum UiWifiState
{
    WIFI_ST_OFF = 0,          /* WiFi 功能关闭：图标暗灰 */
    WIFI_ST_DISCONNECTED,     /* 已开启未连接：图标暗青 */
    WIFI_ST_CONNECTED,        /* 已连接：黑图标 + 强度角标 1~3 */
    WIFI_ST_AP                /* AP 模式：黑图标 + 客户端数角标（封顶 9+） */
};

#ifdef ARDUINO
#include <Arduino.h>
#include <WiFi.h>            /* 主菜单全局 WiFi 口径（标题栏方案 P0-2：显式引入，勿依赖间接包含） */
#include <esp_heap_caps.h>   /* 主菜单资源栏（内部 RAM/PSRAM 剩余） */
#include "Pins.h"
#include "Battery.h"
#include "Brightness.h"
#include "NetRadio.h" /* 顶栏 WiFi 真实状态（网络收音机会话内） */


static inline uint32_t uiMillis(void) { return millis(); }
/* BOOT/POWER 键（音量±）已于 2026-10-23 下线：GPIO0 改作物理键3
 * （docs/物理按键与全场景绑定方案.md §3.2），音量入口保留拨轮按住旋转。 */
static inline int uiBatteryPct(void) { return (int)battery_pct(); }
/* 顶栏时钟（网络收音机页；对时后有效。六修 §2.D：对时前回退 00:00:00——原 "--:--:--"
 * 的 '-' 不在 Logisoso22 字形集（range 0x20,0x30-0x3A）→ LVGL 占位方块（用户报障⑤）；
 * 且 FM 页护栏（uiNetClockValid 恒显 00:00:00）与网收页不一致。00:00:00 兑现 v2.14 规则） */
static inline void uiNetClockStr(char *buf, unsigned n)
{
    struct tm t;
    if (getLocalTime(&t, 0))
        snprintf(buf, n, "%02d:%02d:%02d", t.tm_hour, t.tm_min, t.tm_sec);
    else
        snprintf(buf, n, "00:00:00");
}
static inline bool uiBatteryCharging(void) { return battery_charging(); } /* 充电软判定（阈值+趋势），非"未接电池"检测 */
/* 亮度/自动熄屏（交互方案 v2 菜单「亮度」项；板载直调 Brightness 模块） */
static inline void uiBrightnessSet(uint8_t pct) { brightness_set(pct); }
static inline uint8_t uiAnimFx(void) { return disp_animfx(); }           /* 刻度尺动画效果（v2.12） */
static inline void uiAnimFxSet(uint8_t fx) { disp_set_animfx(fx); }
static inline uint8_t uiMenuIcons(void) { return disp_menuicons(); }     /* 主菜单图标风格（v2.23：0=字体 1=彩色） */
static inline uint8_t uiNetRadioEnabled(void) { return disp_netradio(); } /* 网收功能开关（六项优化方案 §B） */
static inline void uiMenuIconsSet(uint8_t style) { disp_set_menuicons(style); }
static inline uint8_t uiFreqFont(void) { return disp_freqfont(); }       /* 频率大字风格（v2.17b：0=经典 1=数码） */
static inline void uiFreqFontSet(uint8_t f) { disp_set_freqfont(f); }
static inline uint8_t uiSimpleView(void) { return disp_simpleview(); }  /* §31 简约播放页（0=完整 1=简约） */
static inline void uiSimpleViewSet(uint8_t v) { disp_set_simpleview(v); }
/* 拨轮格数即时生效（docs/设置菜单扩展与全局音量方案.md §拨轮格数）：非 inline——
 * 实现于 src/main.cpp（s_dial 实例属主，v=0 15格(4计数/格)/1 30格(2计数/格)）；
 * PC 端见 sim/radio_stub.cpp（sim 不跑解码链，仅日志） */
void uiDialDetSet(uint8_t v);
static inline uint8_t uiBrightnessGet(void) { return brightness_get(); }
static inline uint16_t uiBrightnessAutooff(void) { return brightness_get_autooff(); }
static inline void uiBrightnessAutooffSet(uint16_t seconds) { brightness_set_autooff(seconds); }

/* 顶栏 WiFi 状态：网络收音机会话外=OFF；会话内按 NetRadio 实际状态映射
 * （off/failed→暗青 DISCONNECTED、connecting→暗青、connected→黑图标+强度） */
static inline uint8_t uiWifiState(void)
{
    switch (netradio_wifi_ui_state())
    {
    case 2: return WIFI_ST_CONNECTED;
    case 1:
    case 3: return WIFI_ST_DISCONNECTED;
    default: return WIFI_ST_OFF;
    }
}
static inline uint8_t uiWifiLevel(void) { return (uint8_t)netradio_wifi_ui_level(); }
static inline uint8_t uiWifiClients(void) { return 0; }   /* AP 客户端数（无 AP 模式） */

/* ===== 主菜单全局口径（标题栏方案 §C.5）：与上列网收会话口径并行新增、互不影响 ===== */
/* WiFi 三态：关（mode=NULL）=OFF 暗灰 / 开未连=DISCONNECTED 暗青 / 已连=CONNECTED+角标；
 * 配网期 AP_STA 落「暗青未连接」档（主菜单配网期不可见，方案 §C.2 注记） */
static inline uint8_t uiWifiStateGlobal(void)
{
    if (WiFi.getMode() == WIFI_MODE_NULL)
        return WIFI_ST_OFF;
    if (WiFi.status() != WL_CONNECTED)
        return WIFI_ST_DISCONNECTED;
    return WIFI_ST_CONNECTED;
}
static inline uint8_t uiWifiLevelGlobal(void)
{
    if (WiFi.getMode() == WIFI_MODE_NULL || WiFi.status() != WL_CONNECTED)
        return 0;
    int rssi = WiFi.RSSI();
    if (rssi >= 0) return 0; /* 0/正=无效读数哨兵（v2.23.194 修：旧 rssi<=0 把一切合法
                                * 负 dBm 判 0 档=角标永不显示，互审 P1-1）*/
    if (rssi >= -60) return 3;
    if (rssi >= -70) return 2;
    return 1;
}
/* 资源栏：内部 RAM / PSRAM 剩余 KB（main.cpp [MEM] 同源同代价） */
static inline uint32_t uiMemInternalK(void) { return (uint32_t)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024); }
static inline uint32_t uiMemPsramK(void) { return (uint32_t)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024); }
/* 电池有效位（battery_mv()==0=未采样）与 USB 悬浮（五组件充电形态合并判据） */
static inline bool uiBatteryValid(void) { return battery_mv() != 0; }
static inline bool uiBatteryOnUsb(void) { return battery_on_usb(); }

/* v2.14 顶栏时钟 NTP 规则：已存凭据 && SNTP 已同步 → uiNetClockStr 为真实时间，否则 00:00:00
 * （六修 §2.D：对时前统一 00:00:00，helper 失败分支同口径——两页一致无方块） */
static inline bool uiWifiCredsStored(void) { return wifiStoreCount() > 0; } /* v2 凭据仓（docs/WiFi配网方案.md §5） */
/* 主菜单右下角设备 IP（2026-11-15 用户需求）：已连=STA IP 文本（手机访问远程控制页入口）；
 * 未连/无效=空串（页面隐藏）。sim 侧 stub 注入（wifimenu 已连场景带 IP） */
static inline void uiWifiIpGlobal(char *out, int cap)
{
    if (WiFi.status() != WL_CONNECTED || WiFi.localIP() == IPAddress(0, 0, 0, 0))
    {
        out[0] = '\0';
        return;
    }
    snprintf(out, (size_t)cap, "%s", WiFi.localIP().toString().c_str());
}
static inline bool uiNetClockValid(void)
{
    struct tm t;
    return getLocalTime(&t, 0);
}
#else
/* 模拟侧实现见 sim/radio_stub.cpp */
uint32_t uiMillis(void);
int uiBatteryPct(void);
bool uiBatteryCharging(void);
void uiNetClockStr(char *buf, unsigned n);
bool uiWifiCredsStored(void);
bool uiNetClockValid(void);
void uiBrightnessSet(uint8_t pct);
uint8_t uiBrightnessGet(void);
uint16_t uiBrightnessAutooff(void);
void uiBrightnessAutooffSet(uint16_t seconds);
uint8_t uiAnimFx(void);
void uiAnimFxSet(uint8_t fx);
uint8_t uiMenuIcons(void);
void uiMenuIconsSet(uint8_t style);
uint8_t uiNetRadioEnabled(void); /* 网收功能开关（stub 内存镜像，六项优化方案 §B） */
uint8_t uiFreqFont(void); /* v2.17b 频率大字风格（stub 实现） */
void uiFreqFontSet(uint8_t f);
uint8_t uiSimpleView(void); /* §31 简约播放页（stub 实现） */
void uiSimpleViewSet(uint8_t v);
void uiDialDetSet(uint8_t v); /* 拨轮格数即时生效（stub 实现：仅日志，sim 不跑解码链） */
uint8_t uiWifiState(void);
uint8_t uiWifiLevel(void);
uint8_t uiWifiClients(void);
uint8_t uiWifiStateGlobal(void); /* 主菜单全局口径（标题栏方案，stub 注入 uiSimSetWifiGlobal） */
uint8_t uiWifiLevelGlobal(void);
void uiWifiIpGlobal(char *out, int cap); /* 主菜单右下角设备 IP（stub 注入，2026-11-15） */
uint32_t uiMemInternalK(void);
uint32_t uiMemPsramK(void);
bool uiBatteryValid(void);
bool uiBatteryOnUsb(void);
#endif

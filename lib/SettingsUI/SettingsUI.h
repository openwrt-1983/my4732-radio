/**
 * @file SettingsUI.h
 * @brief 设置页（docs/设置菜单扩展与全局音量方案.md §3.1-3.4，v3 定稿）：
 *        settingsPage（一级：Wi-Fi 设置/亮度设置/休眠设置/响度设置/闹钟设置/图标风格/
 *        固件升级/关于本机/返回；响度设置行见 docs/网收响度对齐方案.md §4.5）
 *        wifiSettingsPage（WiFi二级：扫码配网/已保存的网络/清除/返回，WiFi设置方案 §3.2）
 *        lightSettingsPage（亮度二级：当前亮度设置/熄屏 关·3·5·10·15·60s/返回）
 *        sleepSettingsPage（休眠二级：取消休眠/1·2·3 小时休眠/返回）
 *        otaSettingsPage（固件升级二级：当前版本/检查更新/立即升级/升级模式/返回）
 *        otaProgressPage（升级进度全屏页：锁输入，完成/失败后短按返回）
 *        aboutPage（关于本机：固定三行文案）
 */
#pragma once
#include "AppUI.h"

extern const AppPage settingsPage;        /* 一级：设置（11 行，菜单排序方案 v1.1） */
extern const AppPage appearanceSettingsPage; /* 二级：外观主题（颜色主题/图标风格/字体大小） */
extern const AppPage skinPickPage;        /* 三级：颜色主题选择（9 肤列表，短按即换即存；docs/设置亮度值显示与颜色主题二级菜单方案.md） */
extern const AppPage paramSettingsPage;   /* 二级：设备参数（拨轮格数/广播地区/网收功能/物理按键） */
extern const AppPage keySettingsPage;     /* 三级：物理按键绑定（12 事件位；物理按键与收藏方案 §7.2） */
extern const AppPage keySelPage;          /* 四级：功能选择（星标；含吞键钩子） */
extern const AppPage wifiSettingsPage;    /* 二级：WiFi设置（扫码配网+已存网络管理+清除） */
extern const AppPage savedNetPage;        /* 三级：已保存的网络（WiFi设置方案 §3.3；短按=设为优先+触发连接） */
extern const AppPage wifiInfoPage;        /* 三级：连接信息（SSID/IP/掩码/网关/DNS/信号；v2.23.194 §3） */
extern const AppPage lightSettingsPage;   /* 二级：亮度设置（当前亮度+熄屏档位） */
extern const AppPage sleepSettingsPage;   /* 二级：休眠设置（定时深度休眠） */
extern const AppPage alarmSettingsPage;   /* 二级：闹钟设置（docs/闹钟SSB与在线电台目录方案.md §2.2.1） */
extern const AppPage bootSettingsPage;    /* 二级：开机默认（docs/开机默认方案.md） */
extern const AppPage otaSettingsPage;     /* 二级：固件升级（docs/OTA与心跳上报方案.md §7） */
extern const AppPage otaProgressPage;     /* 全屏：升级进度（锁输入） */
extern const AppPage aboutPage;           /* 关于本机（版权与声明；双击=重启记录） */
extern const AppPage restartPage;         /* §17.8 重启记录（崩溃取证详情页） */

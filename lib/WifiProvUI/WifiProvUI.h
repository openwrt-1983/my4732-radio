/**
 * @file WifiProvUI.h
 * @brief WiFi 配网页（wifiProvPage）：QR + 热点信息 + 状态行（docs/WiFi配网方案.md §8.1）
 */
#pragma once
#include "AppUI.h"

extern const AppPage wifiProvPage;

/* 退出目的地注入（docs/WiFi配网方案.md §8.4 首次引导陷阱）：
 * 设备侧 main.cpp 设为 &menuPage——首次引导时 home 即本页，退出须把首页复位为菜单；
 * 缺省不设=直接 go_home（PC 模拟器 home 是各自的起始页，无需拖入 MainMenu 依赖）。 */
void wifiProvUI_setExitPage(const AppPage *page);

/* 成功收尾目的地注入（v3.1）：设备侧 main.cpp 设为 &weatherPage——配网成功后
 * 自动跳日历天气页（凭据已入库，进页即连 WiFi/对时/拉天气）；首页仍是菜单。
 * 缺省不设=成功也回首页（模拟器不注入，免拖 WeatherUI 依赖）。 */
void wifiProvUI_setOkPage(const AppPage *page);

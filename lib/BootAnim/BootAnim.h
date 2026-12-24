/**
 * @file BootAnim.h
 * @brief 启动动画页：频谱扫描主题（24 柱 FFT 生长律动 + 黄标扫过 + 标题定格）
 *
 * 约 2.4 秒，按压拨轮（PRESS_DOWN）立即跳过；结束自动回开机默认页（未设则主菜单）。
 * 页面以 AppPage 常量实例提供（extern const AppPage bootPage），
 * 由 main.cpp 装配：app_ui_set_home(&menuPage); app_ui_init(&bootPage);
 */
#pragma once
#include "AppUI.h"

/* 启动动画页（AppUI 第一屏） */
extern const AppPage bootPage;

/* 开机默认页出口（docs/开机默认方案.md §4.1）：main.cpp 装配段按 NVS bootpage 设置
 * （wifiProvUI_setExitPage 同款惯例）；未设（NULL）时 boot_finish 回 home（主菜单）。
 * 只收 AppPage 指针，BootAnim 不依赖具体功能页模块 */
void bootanim_set_exit_page(const AppPage *page);

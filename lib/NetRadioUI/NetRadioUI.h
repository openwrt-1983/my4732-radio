/**
 * @file NetRadioUI.h
 * @brief 网络收音机页面（AppPage 协议；docs/网络收音机方案.md §3）
 *
 * 布局横屏 320×170，风格对齐 RadioUI（顶栏圆角色块 + 中文大字 + 音量条）。
 * 拨轮五态：NORMAL（音量/静音/长按菜单）→ MENU（音量/波段/亮度/主页）→ SUB（亮度
 * 二级：亮度调整+熄屏档位，RadioUI 同构）→ ADJ（调整弹窗）→ LIST（选台）/WHEEL（波段轮盘）。
 * 200ms lv_timer 轮询 NetRadio 快照；LV_EVENT_DELETE 清定时器 + 功放闸门交还 + 离页。
 */
#pragma once
#include "AppUI.h"

extern const AppPage netRadioPage;
void netUiFocusPending(int cat, int idx); /* 收藏跳转落位：目标 (真实类, 台 idx) 挂起，netCreate 消费一次（收藏功能补全三轮优化 #4） */

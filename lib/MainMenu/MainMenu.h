/**
 * @file MainMenu.h
 * @brief 菜单首页：2×2 网格卡片（日历天气/收音机/网络收音机/设置）+ 顶部状态栏
 *
 * 拨轮交互：顺时针=下一个（Z 序回绕）、逆时针=上一个、按住旋转=快速移动、
 * 短按=进入（当前全部为"开发中"占位页，功能后续逐个接入）。
 * 状态栏 500ms 自刷（电池/USB），screen 删除时经 LV_EVENT_DELETE 清理定时器。
 */
#pragma once
#include "AppUI.h"

/* 菜单首页（AppUI 的 home 页） */
extern const AppPage menuPage;

/* 彩色位图图标注入（可选）：传入 8 个图标描述符
 * {收藏, 日历天气, 时钟, 收音机, 网络收音机, 音频推送, 设置, 关于本机}，替换默认
 * montserrat 字体符号。NULL=回退字体符号（真机默认态）；须在 app_ui_init 前调用。
 * 前置条件：菜单页尚未创建（页面创建时读取，运行中切换下一轮进页生效）。 */
void menu_set_icons(const lv_image_dsc_t *const set[9]);

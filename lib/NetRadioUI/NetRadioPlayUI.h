/**
 * @file NetRadioPlayUI.h
 * @brief 网络收音机 · 当前频道播放页（同页全屏覆盖层，方案 docs/网络收音机播放页方案.md）
 *
 * 架构（互审 P0 修正）：不做独立 AppPage（会触发离页契约停流断网），
 * 而是在 netRadioPage 屏上动态创建覆盖层（先例：波段轮盘层），
 * 显隐零会话副作用。手势路由与生命周期归 NetRadioUI，本模块只做视图。
 */
#pragma once
#include <lvgl.h>

/** 打开覆盖层（已打开则仅前置刷新）；须由 NetRadioUI 置 NU_PLAY 态 */
void netPlayUI_open(void);
/** 关闭并销毁覆盖层（幂等） */
void netPlayUI_close(void);
/** 覆盖层是否打开 */
bool netPlayUI_isOpen(void);
/** 页面销毁钩子（netDeleteCb 调用，防悬垂指针） */
void netPlayUI_destroy(void);
/** 30ms 渲染：24 段频谱柱 + 峰值帽 + 缓冲线插值（NetRadioUI fastTimerCb 调用） */
void netPlayUI_tick(void);
/** 200ms 全量刷新：台标/台名/节目信息/状态/缓冲文字（NetRadioUI refreshTimerCb 调用） */
void netPlayUI_refresh(void);
/** 焦点台名预览（旋转选台停转窗口内即时显示；传 NULL 清除，回落真实播放台名） */
void netPlayUI_setPreviewName(const char *name);
/** 焦点台序号预览（台标下 [n/总]；-1=清除，回落真实播放序号） */
void netPlayUI_setPreviewIdx(int idx);

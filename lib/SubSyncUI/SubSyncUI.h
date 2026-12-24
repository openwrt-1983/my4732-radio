/**
 * @file SubSyncUI.h
 * @brief 订阅强制刷新进度弹窗（docs/播放中刷新订阅方案.md §4.5）
 *
 * 入口：网收源类弹层「刷新」行、设置→OTA 页两行。弹窗挂 lv_layer_top 全屏 320×170
 * （'Ql' 读屏可合成），150ms 轮询 SubSyncState + RadioSub/PodSub 进度；结束停留
 * 2.5s 自动关闭并回调 onDone（仅当发起页仍活跃）。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 启动刷新并显示弹窗。kind=SUB_KIND_*。返回 false=已有弹窗/请求未被受理
 * （未受理时仍会短暂显示失败原因，给用户明确反馈）。 */
bool subSyncUI_start(uint8_t kind, void (*onDone)(bool ok));
bool subSyncUI_isOpen(void);

#ifdef __cplusplus
}
#endif

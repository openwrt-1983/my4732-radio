/**
 * @file CrashLog.h
 * @brief 崩溃取证（docs/半圆波段轮盘方案.md §17.1 免串口三通道）
 *
 * 通道 1：链接期 -Wl,--wrap=esp_panic_handler（platformio.ini）——panic 上下文把
 *         故障 PC/异常类/核号写 RTC NOINIT（软重启保留、上电垃圾由 magic 识别）；
 * 通道 2：设置页「关于」显示「上次重启：…」（crashlog_desc，屏上直接读）；
 * 通道 3：心跳 /hb 追加 &rs=<reason>（OtaAgent；NAS nginx access_log 留痕）。
 * 另：60s 水位信标（crashlog_beacon）——重启后 RTC 残留=崩溃前最后高水位，
 *     低水位=lvgl_task(8K) 栈溢出实锤。
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void crashlog_init(void);   /* setup 早期一次：读 RTC 残留+复位原因，清残留开新会话 */
void crashlog_beacon(void); /* 15s 周期（lvgl_task 循环调用）：水位/uptime 入 RTC（§17.10） */
void crashlog_note_wheel_open(uint32_t freeKb, uint32_t largestKb); /* §17.10：轮盘呼起时点堆快照入 RTC（内存假说验证） */
void crashlog_desc(char *out, size_t cap);   /* 一行中文快照（关于页摘要；GB2312 一级字） */
void crashlog_report(char *out, size_t cap); /* 多行 \n 分隔详情（重启记录页 §17.8） */
const char *crashlog_rs_param(void);         /* "rs=XXX[.PC]" 心跳片段（恒非 NULL；带 PC=addr2line 锚点） */

#ifdef __cplusplus
}
#endif

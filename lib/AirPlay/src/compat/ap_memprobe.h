/* ap_memprobe.h —— AirPlay 会话期内存水位插桩（2026-11-06 互审 P1-14 账闭合专用）
 *
 * 批4 探针终局遗留问题：accept 前三值与 RECORD 期三值来自不同次运行，且与代码级
 * 逐任务对账（会话期新增 ≈31.7K，docs/AirPlay会话式按需开启方案.md 互审 P0-1）
 * 不闭合。本头提供两支一行桩，用于单次闭环运行逐分配点回填：
 *   APMEM(tag)        —— 分配点水位：内部堆 free/largest 三值打印；
 *   APMEM_HWM(tag)    —— 任务退出高水位（栈真实用量），配合各创建点定右尺寸。
 * 正式版保留零成本（一行 printf，1Hz 内打点数次），不动行为。 */
#pragma once
#include "LogGate.h" /* 2.26.13 global log gate */
#include <stdio.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#define APMEM(tag)                                                         \
  do {                                                                     \
    LOG_CPRINTF("[AP-MEM] %s free=%lu largest=%lu\n", (tag),                    \
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),    \
           (unsigned long)heap_caps_get_largest_free_block(                \
               MALLOC_CAP_INTERNAL));                                      \
  } while (0)
#define APMEM_HWM(tag)                                                     \
  do {                                                                     \
    LOG_CPRINTF("[AP-MEM] %s exit hwm=%u\n", (tag),                             \
           (unsigned)uxTaskGetStackHighWaterMark(NULL));                   \
  } while (0)
#else
#define APMEM(tag) do { (void)(tag); } while (0)
#define APMEM_HWM(tag) do { (void)(tag); } while (0)
#endif

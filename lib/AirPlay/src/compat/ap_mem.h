/* ap_mem.h —— 会话期数据缓冲 PSRAM 优先分配助手
 *
 * 只用于**数据**缓冲（请求/响应/索引簿记/重采样浮点），不得用于任务栈：
 * flash 操作关 cache 窗口内 PSRAM 不可达，栈入 PSRAM 会踩 esp_task_stack_is_sane
 * 断言（compat/spiram_task.h 注记，2026-10-19 评估定案：数据可搬/栈不可搬）。
 * 数据缓冲无窗口问题——flash 操作期间全部任务停摆，LVGL 池入 PSRAM 同款先例。 */
#pragma once
#include <stdlib.h>
#include <stddef.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
static inline void *ap_psram_malloc(size_t n) {
  void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return p ? p : malloc(n); /* PSRAM 失败回退内部（宁可用也不拒） */
}
#else
static inline void *ap_psram_malloc(size_t n) { return malloc(n); }
#endif

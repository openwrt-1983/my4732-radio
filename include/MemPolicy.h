/**
 * @file MemPolicy.h
 * @brief 内部堆 / PSRAM 分配策略（2.25.13 用户定案：能把内部 RAM 让出去的都让出去）
 *
 * `heap_caps_malloc_extmem_enable(N)`：**大于 N 字节**的 malloc 一律落 PSRAM。
 * 默认 4096（sdkconfig CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=4096）会把 1~4KB 的
 * 小对象全部塞进内部堆——切碎内部堆、压低 largest，正是推送准入门
 * （free≥36K 且 largest≥9216）被拒的根因。
 *
 * 512 = 项目既定安全下限（PATCHES v2-24）：LittleFS cache / NVS 页块 512B 贴线，
 * 再低会把 flash 写源缓冲搬进 PSRAM（写窗关 cache 时不可读）。显式 cap 分配
 * （MALLOC_CAP_INTERNAL / DMA）不受本阈值影响。
 */
#pragma once

#define APP_EXTMEM_THRESHOLD 512

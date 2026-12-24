/*
 * wma_mem.h — WMA 解码器 PSRAM arena 分配器
 *
 * 互审 P0-2 对策（docs/WebDAV订阅播放方案.md §2.3）：Rockbox libwma 的 ~190KB
 * 文件级 static 缓冲若原样编译全部落内部 BSS（sdkconfig 未开
 * SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY，实测确认）——内部静态 98KB+190KB 会
 * 复刻 v2.23.36 网络全废事故。改造：全部改指针，首次 wma_arena_init 时
 * 单块 PSRAM 分配（heap_caps_malloc MALLOC_CAP_SPIRAM），统一 free。
 * native 测试形态（WMADEC_NATIVE）退化为普通 malloc。
 */
#ifndef WMADEC_WMA_MEM_H
#define WMADEC_WMA_MEM_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 初始化 arena：单块分配全部解码工作内存；成功返回切分后的块数（>0），
 * 重复调用返回 0（幂等），分配失败返回 -1 */
int wma_arena_init(void);

/* 释放 arena（关停/回收路径） */
void wma_arena_free(void);

/* arena 是否已初始化 */
int wma_arena_ready(void);

/* 从 arena 切一块（内部使用；调用方不得 free） */
void *wma_arena_take(size_t bytes);

/* 诊断：金丝哨兵全扫（前块越界写踩后块头哨兵） */
void wma_arena_verify(void);

#ifdef __cplusplus
}
#endif
#endif

/* wma_mem.cpp — PSRAM arena 实现（详见 wma_mem.h）
 *
 * v3.1 诊断形态（2026-10-30 WMA 堆踩踏定位）：每块头 4B 金丝哨兵 0xDEADC0DE，
 * wma_arena_verify() 全扫——前块越界写必踩后块哨兵，立即定位踩踏块。
 * 定位完成后可整体回退为无哨兵形态（占位差 4B/块）。
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "wma_mem.h"

#if defined(WMADEC_NATIVE) || defined(SIM_BUILD)
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#else
#include <Arduino.h>
#include <esp_heap_caps.h>
#endif

/* arena 总量：wmadeci.c 各改造缓冲合计 ~105KB + 噪声表副本 32KB + 余量。
 * 全部条目在 wma_arena_init 内一次性 take，越界即断言（编译期算不来，运行期兜） */
#define WMA_ARENA_SIZE (192 * 1024)

static uint8_t *s_arena = NULL;
static size_t s_off = 0;

/* 金丝哨兵登记 */
#define WMA_CANARY_MAX 48
static void *s_blkPtr[WMA_CANARY_MAX];
static size_t s_blkSize[WMA_CANARY_MAX];
static int s_blkN = 0;
#define WMA_CANARY_WORD 0xDEADC0DEu

extern "C" void wmaBitfault(const char *kind, int index, int size_in_bits)
{
#if defined(WMADEC_NATIVE) || defined(SIM_BUILD)
    /* 调试期：落盘现场后终止（exit 66）；真机形态改为静默计数由调用方弃帧 */
    {
        FILE *g = fopen("wma_bitfault.txt", "w");
        if (g)
        {
            fprintf(g, "%s index=%d size=%d\n", kind, index, size_in_bits);
            fclose(g);
        }
    }
    exit(66);
#endif
}

extern "C" void wma_arena_verify(void)
{
    if (!s_arena)
        return;
    for (int i = 0; i < s_blkN; ++i)
    {
        unsigned int c = *(const unsigned int *)s_blkPtr[i];
        if (c != WMA_CANARY_WORD)
        {
#if defined(WMADEC_NATIVE) || defined(SIM_BUILD)
            fprintf(stderr, "[canary] block %d (sz=%d) smashed: %08x\n", i, (int)s_blkSize[i], c);
#else
            LOG_PRINTF("[canary] block %d (sz=%d) smashed: %08x\n", i, (int)s_blkSize[i], c);
#endif
        }
    }
}

extern "C" int wma_arena_init(void)
{
    if (s_arena)
        return 0; /* 幂等 */
    s_off = 0;
    s_blkN = 0;
#if defined(WMADEC_NATIVE) || defined(SIM_BUILD)
    s_arena = (uint8_t *)malloc(WMA_ARENA_SIZE);
#else
    s_arena = (uint8_t *)heap_caps_malloc(WMA_ARENA_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
    if (!s_arena)
        return -1;
#if !defined(WMADEC_NATIVE) && !defined(SIM_BUILD)
    LOG_PRINTF("[wdav-map] arena=%p..%p\n", (void *)s_arena, (void *)(s_arena + WMA_ARENA_SIZE));
#endif
    return 1;
}

extern "C" void wma_arena_free(void)
{
    if (s_arena)
    {
#if defined(WMADEC_NATIVE) || defined(SIM_BUILD)
        free(s_arena);
#else
        heap_caps_free(s_arena);
#endif
        s_arena = NULL;
        s_off = 0;
    }
}

extern "C" int wma_arena_ready(void)
{
    return s_arena != NULL;
}

extern "C" void *wma_arena_take(size_t bytes)
{
    if (!s_arena)
        return NULL;
    /* 4 字节对齐 + 4 字节头哨兵（返回 p+4 保持对齐；前块越界写必踩本块哨兵） */
    size_t aligned = ((bytes + 3u) & ~(size_t)3u) + 4u;
    if (s_off + aligned > WMA_ARENA_SIZE)
        return NULL; /* 布局越界=编译期估算错误，禁止继续 */
    void *p = s_arena + s_off;
    s_off += aligned;
    memset(p, 0, aligned);
    ((unsigned int *)p)[0] = WMA_CANARY_WORD;
    if (s_blkN < WMA_CANARY_MAX)
    {
        s_blkPtr[s_blkN] = p;
        s_blkSize[s_blkN] = aligned;
        s_blkN++;
    }
    return (uint8_t *)p + 4;
}

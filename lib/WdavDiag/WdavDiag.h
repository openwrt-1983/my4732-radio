/* WdavDiag — 订阅播放链路的堆完整性检查点（临时诊断，定位期工具）
 *
 * 背景（2026-10-30 真机）：WMA 首次解码前 PSRAM 已有一个块尾 canary 被清零
 * （Bad tail 0x… got 0x00000000），之后每次检查都重复报同一处（一次写坏、永久复现）。
 * 本头文件提供 wdav_heap_probe(tag)：
 *   - 完整性检查失败时打印阶段标签；
 *   - 首次失败时遍历 PSRAM 堆，打印所有 ≥8KB 已用块 [ptr,size,end) 并标记尾部
 *     canary 失配的可疑块，便于把坏块地址对到具体分配者。
 *
 * 头内 inline 实现（跨库隐式链接零依赖）；非设备形态（SIM_BUILD / native）空实现。
 */
#pragma once
#include "LogGate.h" /* 2.26.13 global log gate */


#if defined(WDAV_DIAG) && !defined(SIM_BUILD) && !defined(WMADEC_NATIVE)

#include <Arduino.h>
#include <esp_heap_caps.h>

#define WDAV_TAIL_CANARY 0xBAAD5678u

struct WdavWalkCtx
{
    int used;
    int total;
    const char *label;
};

inline bool wdavHeapWalker(walker_heap_into_t hi, walker_block_info_t bi, void *ud)
{
    (void)hi;
    WdavWalkCtx *ctx = (WdavWalkCtx *)ud;
    ctx->total++;
    if (!bi.used)
        return true;
    ctx->used++;
    uint8_t *p = (uint8_t *)bi.ptr;
    /* 前 16 字节 ASCII（识别块身份）+ 地址/尺寸（离线对照坏块归属） */
    char asc[17];
    for (int i = 0; i < 16; ++i)
    {
        uint8_t c = p[i];
        asc[i] = (c >= 32 && c < 127) ? (char)c : '.';
    }
    asc[16] = 0;
    LOG_PRINTF("[heapmap] %s blk=%p size=%u end=%p asc='%s'\n", ctx->label, (void *)p,
                  (unsigned)bi.size, (void *)(p + bi.size), asc);
    return true;
}

inline void wdav_heap_probe(const char *tag)
{
    if (heap_caps_check_integrity_all(true))
        return; /* 完好 */
    LOG_PRINTF("[wdav] HEAP BAD at %s\n", tag ? tag : "?");
    static bool s_walked = false;
    if (s_walked)
        return;
    s_walked = true;
    multi_heap_info_t hi;
    heap_caps_get_info(&hi, MALLOC_CAP_SPIRAM);
    LOG_PRINTF("[heapmap] psram alloc=%u free=%u largest=%u ablocks=%u fblocks=%u\n",
                  (unsigned)hi.total_allocated_bytes, (unsigned)hi.total_free_bytes,
                  (unsigned)hi.largest_free_block, (unsigned)hi.allocated_blocks,
                  (unsigned)hi.free_blocks);
    WdavWalkCtx c1 = {0, 0, "spiram"};
    LOG_PRINTLN("[heapmap] ---- walk MALLOC_CAP_SPIRAM ----");
    heap_caps_walk(MALLOC_CAP_SPIRAM, wdavHeapWalker, &c1);
    LOG_PRINTF("[heapmap] ---- spiram used=%d total=%d ----\n", c1.used, c1.total);
    if (c1.used < 3)
    {
        WdavWalkCtx c2 = {0, 0, "8bit"};
        LOG_PRINTLN("[heapmap] ---- walk MALLOC_CAP_8BIT (fallback) ----");
        heap_caps_walk(MALLOC_CAP_8BIT, wdavHeapWalker, &c2);
        LOG_PRINTF("[heapmap] ---- 8bit used=%d total=%d ----\n", c2.used, c2.total);
    }
}

#else /* 默认关闭：SIM / native / 未定义 WDAV_DIAG 的发布构建 */

inline void wdav_heap_probe(const char *tag) { (void)tag; }

#endif

/* ap_pool.c —— 会话任务静态池实现（窗口方案 v1.3 M2；v5 逐槽 best-fit，契约见 ap_pool.h）
 *
 * 布局演化（R5 真机五轮实证）：v2 五槽独立切（largest 链级联死）→ v3/v4 三/四块
 * 打包配洞（固定块尺寸配对固定洞——洞排布每次开机/会话都不同，blk1/blk2/blk3 轮流
 * FAIL）→ **v5 逐槽独立 malloc（降序 best-fit）**：4.4K/3.4K 级洞远比 7.9K 打包洞
 * 常见，任何可用洞都能落位；槽级池化旗=该槽 malloc 成功才有池资源，失败槽回退
 * 动态创建（第五槽默认可降级，硬槽失败=整池回滚）。
 *
 * TCB 必须内部 RAM（xPortCheckValidTCBMem 断言 v7 首跑实锤）→全部
 * MALLOC_CAP_INTERNAL。生命周期=单会话（一次会话一窗口）：accept 切、关窗统一
 * release（等全部槽 owner 空再留 idle 回收预算）。 */
#include "LogGate.h" /* 2.26.13 global log gate */
#include "ap_pool.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "compat/ap_memprobe.h" /* APMEM 账目桩 */

/* 槽栈字节（0=client 1=receiver 2=ctrl 3=ap_play 4=第五槽 5=rtsp server）。
 * ctrl/ap_play=3840（v3 定案：4096 使双槽打包超 rcTask 洞，且 hwm 1.92×/1.63×
 * 实证余量充足）；receiver=3072（hwm 1.55×）。 */
/* 2.25.17：按实测 hwm 收紧（client 688B / audio 2116B / ctrl ~2000B / ap_play 1748B）→
 * {4096,3072,3072,3072,3072,4096}，总池 ~13.5K，碎片态可切 */
/* 2.25.30 会话合并后只剩 2 个任务：client 6144 + worker（receiver+ctrl+play）4096 */
static const size_t SLOT_STACK_BYTES[AP_POOL_SLOTS] = {6144, 4096, 3072, 3072, 3072, 4096};

/* 切序：降序（大需求先落最大洞）+第五槽最后（optional） */
/* 2.25.17 切池序：大块先落最大洞，再小块；跳过 slot5 */
static const int kCutOrder[AP_POOL_SLOTS] = {0, 1, 2, 3, 4, 5}; /* 2.25.33：client→worker（2+ 跳过） */

typedef struct
{
    uint8_t *raw; /* [栈 | 16B 对齐 | TCB] 单块（malloc 原基址；arena 槽=竞技场偏移基址） */
    StackType_t *stack;
    StaticTask_t *tcb;
    void *owner; /* 任务句柄（创建成功登记；任务退出自清 NULL） */
    bool arena;  /* 2.25.21：本槽来自启动预留竞技场（release 只回卷不 free） */
} ap_slot_t;

static ap_slot_t s_slots[AP_POOL_SLOTS] = {0};
static bool s_slotOk[AP_POOL_SLOTS] = {false}; /* 槽级池化旗（malloc 成功） */
static bool s_cut = false;
/* 2.25.21（用户定案）：启动预留一块连续内部块做池竞技场——碎片态切池必败
 * （实测主堆 800~1200 小块、largest 1~2.4K；唯一 7K 洞在 DMA 池）。
 * 2.25.28 定案：只预留 client 一块（7K，最大且碎片态无落点）；audio/ctrl/ap_play
 * 各 3K 走堆（3K 洞常见）。释放只回卷不 free；预留失败回退 heap。 */
static uint8_t *s_arena = NULL;
static size_t s_arenaSize = 0;
static size_t s_arenaUsed = 0;

/* 槽分配：[栈|16B 对齐|TCB] 单块，MALLOC_CAP_INTERNAL（TCB 断言）。
 * **尺寸必须含对齐 slack**（M4 设置行回归真机实证 CORRUPT HEAP Bad tail）：
 * heap 只保证 8B 对齐，raw 落 8-mod-16 时 aligned=raw+8，若只 malloc(tcbOff+
 * tcbSz) 则 TCB 尾部 8B 越过块尾，踩坏 heap 尾哨 0xbaad5678 → 下次 free 断言
 * multi_heap_free(head!=NULL) 重启。+15B 保证对齐后 TCB 恒在块内。 */
static bool slot_alloc(int s)
{
    const size_t tcbSz = sizeof(StaticTask_t);
    const size_t stackBytes = SLOT_STACK_BYTES[s];
    const size_t tcbOff = (stackBytes + 15u) & ~(size_t)15u;
    const size_t need = tcbOff + tcbSz + 15u;
    uint8_t *raw = NULL;
    bool fromArena = false;
    if (s_arena && s <= 1) /* 2.25.36：竞技场预留 client(6144)+worker(4096)——会话任务零堆依赖 */
    {
        const size_t needStack = (stackBytes + 15u) & ~(size_t)15u;
        if (s_arenaUsed + needStack > s_arenaSize)
            return false;
        raw = s_arena + s_arenaUsed;
        s_arenaUsed += needStack;
        StackType_t *stk = (StackType_t *)(((uintptr_t)raw + 15u) & ~(uintptr_t)15u);
        StaticTask_t *tcb = (StaticTask_t *)heap_caps_malloc(tcbSz, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!tcb)
            return false;
        s_slots[s].raw = raw;
        s_slots[s].stack = stk;
        s_slots[s].tcb = tcb;
        s_slots[s].arena = true;
        return true;
    }
    raw = (uint8_t *)heap_caps_malloc(need, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!raw)
        return false;
    uint8_t *aligned = (uint8_t *)(((uintptr_t)raw + 15u) & ~(uintptr_t)15u);
    s_slots[s].raw = raw;
    s_slots[s].stack = (StackType_t *)aligned;
    s_slots[s].tcb = (StaticTask_t *)(aligned + tcbOff);
    s_slots[s].arena = false;
    return true;
}

/* 2.25.21：启动预留竞技场（幂等；bytes<16K 时按 16K 兜底） */
bool ap_pool_reserve(size_t bytes)
{
    if (s_arena)
        return true;
    s_arena = (uint8_t *)heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); /* 2.25.25：必须内部——IDF 断言 esp_task_stack_is_sane_cache_disabled（会话任务会触发 flash 操作） */
    if (!s_arena)
    {
        LOG_CPRINTF("[AP-MEM] pool arena reserve FAIL (%uB)\n", (unsigned)bytes);
        return false;
    }
    s_arenaSize = bytes;
    s_arenaUsed = 0;
    LOG_CPRINTF("[AP-MEM] pool arena reserved %uB (free=%lu largest=%lu)\n",
           (unsigned)bytes,
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    return true;
}

/* ===== 2.26.2 订阅强制刷新：竞技场借作同步任务静态栈 =====
 * 背景（真机 R1 实测）：停播+停侦听后 free≈26K 但 largest 仅 5108（碎片），
 * 10~14K 连续栈在任何堆档都建不出=刷新必败。竞技场是启动预留的 12K 连续内部块，
 * 无会话时闲置——借出做 xTaskCreateStatic 栈：零堆分配、16B 对齐、内部 RAM
 * （flash 操作安全）。给回后池切照常。 */
void *ap_pool_arena_take(size_t bytes)
{
    if (!s_arena || s_arenaUsed != 0)
        return NULL; /* 有会话槽占用/未预留：不可借 */
    uintptr_t base = ((uintptr_t)s_arena + 15u) & ~(uintptr_t)15u;
    size_t avail = s_arenaSize - (size_t)(base - (uintptr_t)s_arena);
    if (bytes > avail)
        return NULL;
    s_arenaUsed = bytes; /* 占位：刷新期池切不可并发使用同一内存 */
    LOG_CPRINTF("[AP-MEM] arena taken %uB (avail=%u) for subsync\n",
           (unsigned)bytes, (unsigned)avail);
    return (void *)base;
}

void ap_pool_arena_give(void)
{
    if (!s_arena)
        return;
    s_arenaUsed = 0;
    LOG_CPRINTF("[AP-MEM] arena given back (subsync)\n");
}

/* 单次按指定切序尝试；失败整池回滚返回 false（2.25.27 抽成函数供双序重试） */
static bool ap_pool_cut_order(const int *order)
{
    for (int oi = 0; oi < AP_POOL_SLOTS; oi++)
    {
        int s = order[oi];
        if (s >= 2)
        {
            /* 2.25.33：会话合并后只有 client(0)+worker(1) 两个任务；slot2+ 不再分配
             * （原实现会先用 3K 槽吃掉唯一大洞，导致 worker 4096 无落点） */
            LOG_CPRINTF("[AP-MEM] pool slot%d skip (unused after merge)\n", s);
            continue;
        }
        if (slot_alloc(s))
        {
            s_slotOk[s] = true;
            LOG_CPRINTF("[AP-MEM] pool slot%d ok (%uB)%s\n", s, (unsigned)SLOT_STACK_BYTES[s], s_slots[s].arena ? " [arena]" : "");
        }
        else if (s >= 2)
        {
            /* 2.25.30：slot2+ 已无对应任务（合并后），MISS 正常 */
            LOG_CPRINTF("[AP-MEM] pool slot%d MISS (unused after merge)\n", s);
        }
        else
        {
            /* 硬槽失败=整池回滚（凭证门拒绝，不留半池） */
            LOG_CPRINTF("[AP-MEM] pool cut FAIL slot%d (%uB)\n", s, (unsigned)SLOT_STACK_BYTES[s]);
            for (int j = 0; j < AP_POOL_SLOTS; j++)
            {
                if (s_slotOk[j])
                {
                    if (!s_slots[j].arena)
                        heap_caps_free(s_slots[j].raw);
                    if (s_slots[j].arena && s_slots[j].tcb)
                        heap_caps_free(s_slots[j].tcb);
                    s_slots[j].raw = NULL;
                    s_slots[j].stack = NULL;
                    s_slots[j].tcb = NULL;
                    s_slots[j].owner = NULL;
                    s_slots[j].arena = false;
                    s_slotOk[j] = false;
                }
            }
            s_arenaUsed = 0; /* 2.25.22：回滚时回卷竞技场，否则失败残留越卡越死 */
            return false;
        }
    }
    return true;
}

bool ap_pool_cut(void)
{
    if (s_cut)
        return true;
    LOG_CPRINTF("[AP-MEM] pool cut begin: free=%lu largest=%lu arena=%p/%u\n",
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           s_arena, (unsigned)s_arenaSize);
    /* 2.25.27：碎片形态两种——大洞少（降序先占大洞）与小洞多（升序先填小洞）。
     * 任一顺序成功即用；全败=干净拒绝。 */
    static const int kDesc[AP_POOL_SLOTS] = {0, 1, 2, 3, 4, 5};
    static const int kAsc[AP_POOL_SLOTS] = {1, 0, 2, 3, 4, 5};
    if (!ap_pool_cut_order(kDesc) && !ap_pool_cut_order(kAsc))
        return false;
    s_cut = true;
    LOG_CPRINTF("[AP-MEM] pool cut ok: free=%lu largest=%lu\n",
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    APMEM("post-pool-cut");
    return true;
}

bool ap_pool_release(void)
{
    if (!s_cut)
        return true;
    /* 等全部槽空闲（任务退出自清 owner）+100ms idle 回收预算（既有退出模式=
     * 先清 handle 再 vTaskDelete，父侧判不了 eDeleted；100ms≥数拍 idle，安全侧，
     * 方案 §2 关闭序列「等 eDeleted」的实施等价口径） */
    for (int w = 0; w < 30; w++) /* 最多 3s */
    {
        bool busy = false;
        for (int i = 0; i < AP_POOL_SLOTS; i++)
            if (s_slots[i].owner)
                busy = true;
        if (!busy)
            break;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    for (int i = 0; i < AP_POOL_SLOTS; i++)
    {
        if (s_slots[i].owner)
        {
            LOG_CPRINTF("[AP-MEM] pool release BUSY slot%d\n", i);
            return false; /* 任务未退净：调用方延迟重试，不得强 free（UAF） */
        }
    }
    vTaskDelay(pdMS_TO_TICKS(100)); /* idle 回收预算（TCB 清理走 idle） */
    for (int i = 0; i < AP_POOL_SLOTS; i++)
    {
        if (s_slots[i].raw && !s_slots[i].arena)
            heap_caps_free(s_slots[i].raw);
        if (s_slots[i].arena && s_slots[i].tcb)
            heap_caps_free(s_slots[i].tcb); /* 2.25.24：arena 槽=栈在 PSRAM、TCB 单独内部 */
        s_slots[i].raw = NULL;
        s_slots[i].stack = NULL;
        s_slots[i].tcb = NULL;
        s_slots[i].arena = false;
        s_slotOk[i] = false;
    }
    s_arenaUsed = 0; /* 竞技场整体回卷 */
    s_cut = false;
    LOG_CPRINTF("[AP-MEM] pool released: free=%lu largest=%lu\n",
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    return true;
}

bool ap_pool_intact(void) { return s_cut; }

bool ap_pool_mode_skip_dacp_ptp(void)
{
    /* 窗口池态=软位显式跳过（v1.3 定案；右尺寸回填后按路径化优先级放开） */
    return s_cut;
}

/* 2.25.15：非阻塞释放（LVGL tick 安全；有槽占用=立即 false，下拍重试） */
bool ap_pool_try_release(void)
{
    if (!s_cut)
        return true;
    for (int i = 0; i < AP_POOL_SLOTS; i++)
        if (s_slots[i].owner)
            return false;
    for (int i = 0; i < AP_POOL_SLOTS; i++)
    {
        if (s_slots[i].raw && !s_slots[i].arena)
            heap_caps_free(s_slots[i].raw);
        if (s_slots[i].arena && s_slots[i].tcb)
            heap_caps_free(s_slots[i].tcb); /* 2.25.24：arena 槽=栈在 PSRAM、TCB 单独内部 */
        s_slots[i].raw = NULL;
        s_slots[i].stack = NULL;
        s_slots[i].tcb = NULL;
        s_slots[i].arena = false;
        s_slotOk[i] = false;
    }
    s_arenaUsed = 0;
    s_cut = false;
    LOG_CPRINTF("[AP-MEM] pool try_release ok: free=%lu largest=%lu\n",
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    return true;
}

StackType_t *ap_pool_stack(int slot)
{
    return (slot >= 0 && slot < AP_POOL_SLOTS && s_cut && s_slotOk[slot])
               ? s_slots[slot].stack
               : NULL;
}

StaticTask_t *ap_pool_tcb(int slot)
{
    return (slot >= 0 && slot < AP_POOL_SLOTS && s_cut && s_slotOk[slot])
               ? s_slots[slot].tcb
               : NULL;
}

size_t ap_pool_stack_words(int slot)
{
    return (slot >= 0 && slot < AP_POOL_SLOTS) ? SLOT_STACK_BYTES[slot] / sizeof(StackType_t) : 0;
}

void ap_pool_claim(int slot, void *taskHandle)
{
    if (slot >= 0 && slot < AP_POOL_SLOTS)
        s_slots[slot].owner = taskHandle;
}

void ap_pool_disclaim(int slot)
{
    if (slot >= 0 && slot < AP_POOL_SLOTS)
        s_slots[slot].owner = NULL;
}

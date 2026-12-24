/* ap_pool.h —— AirPlay 会话任务静态池（窗口方案 v1.3 M2，docs/AirPlay会话式按需开启方案.md §3.2/3.4）
 *
 * 批4 v6/v7b 探针实锤：会话期每个 xTaskCreate 从内部堆 largest 切一块（client 6.5K
 * → DACP 5.2K → …级联），free 全程够但 largest 崩到 2.9K=receiver/ctrl/ap_play 排队
 * 建不出。解法=窗口开启后 accept 时一次性切出打包块（MALLOC_CAP_INTERNAL），任务全部
 * xTaskCreateStatic——会话期零大块切，碎片维免疫。
 *
 * **打包布局（R5 真机两轮实证定案）**：窗口等待态 largest≈7.4~10.2K 且 ≥4K 洞只有
 * 2 个——五槽独立 malloc 切到第 4 刀必败（slot3 FAIL 两次实测）。改为**三块打包
 * malloc，块内线性布槽**（洞需求 5→3）：
 *   blk0 6,496B = slot0 rtsp_client [栈 6144|TCB]
 *   blk1 8,192B = slot2 ctrl_recv [4096|TCB] + slot3 ap_play [4096|TCB]
 *   blk2 6,656B = slot1 audio_recv [3072|TCB] + slot4 通用第五槽 [3072|TCB]
 * 三洞来源：rcTask 空闲退出洞（~8K，rcSuppress）+ netsvc 窗口抑制洞（~8K）+
 * 堆原生 largest（7.4K+）。TCB 必须内部 RAM（xPortCheckValidTCBMem 断言 v7 首跑
 * 实锤，禁落 PSRAM）。
 *
 * 软位（DACP 4.2K/PTP 4.4K）**不进池**：windowPoolMode 显式策略=窗口态早退跳过
 * （ap_pool_mode_skip_dacp_ptp()），不用 OOM 当功能开关（三审 P1）。
 *
 * 生命周期=单会话（一次会话一窗口，互审二轮 P0-4）：accept 切、关窗统一 release；
 * release 前等全部槽 owner 空再留 idle 回收预算（既有退出模式=任务先清 handle 再
 * vTaskDelete，父侧判不了 eDeleted——100ms ≥ 数拍 idle，安全侧）。
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h" /* StackType_t/StaticTask_t（静态任务创建资源） */
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define AP_POOL_SLOTS 6 /* 0=client 1=receiver 2=ctrl 3=ap_play 4=第五槽(event/ntp) 5=rtsp server */

/* accept 时切池（幂等：已切=直接 true）。三块打包 MALLOC_CAP_INTERNAL，任一块
 * 失败=全量回滚返回 false（调用方=凭证门拒绝本次连接，iPhone 可重试）。 */
bool ap_pool_cut(void);

/* 2.25.21：启动预留连续内部竞技场（切池从竞技场 bump 分配，碎片免疫） */
bool ap_pool_reserve(size_t bytes);

/* 2.26.2 订阅强制刷新：把**空闲**竞技场借给同步任务做静态栈（碎片态 largest<10K
 * 时唯一可靠的大块来源）。前提=无池会话占用（s_arenaUsed==0；有推送会话先 tier2
 * 停会话 + ap_pool_try_release）。返回 16B 对齐栈指针；give 归还后池可正常切。 */
void *ap_pool_arena_take(size_t bytes);
void ap_pool_arena_give(void);


/* 关窗回收：等全部槽 owner 空闲（任务已退出）+100ms idle 预算后 free 全部块。
 * 返回 false=有槽仍被占用（任务未退净，调用方应延迟重试，不得强 free）。 */
bool ap_pool_release(void);

/* 2.25.15：非阻塞释放（tick 上下文安全；占用中=立即 false） */
bool ap_pool_try_release(void);


/* 凭证门判据：池已切且未被回收（§3.4：pool_intact=切池成功的结果） */
bool ap_pool_intact(void);

/* windowPoolMode（三审 P1）：窗口池态下 DACP/PTP 软位显式跳过——调用方在
 * dacp_ensure_started / ptp_clock_init 首行早退。非窗口态（池不在）恒 false=
 * 原动态行为保持。 */
bool ap_pool_mode_skip_dacp_ptp(void);

/* 静态任务创建资源（xTaskCreateStatic(PinnedToCore) 用；slot 越界返回 NULL） */
StackType_t *ap_pool_stack(int slot);
StaticTask_t *ap_pool_tcb(int slot);
size_t ap_pool_stack_words(int slot); /* xTaskCreateStatic 参数=字数非字节 */

/* 槽占用登记（创建成功记 handle，任务退出清 NULL——与既有退出模式一致）；
 * release 的「全部空闲」判据用 */
void ap_pool_claim(int slot, void *taskHandle);
void ap_pool_disclaim(int slot);

#ifdef __cplusplus
}
#endif

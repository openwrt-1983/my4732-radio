/**
 * @file CastServiceLogic.h
 * @brief 音频推送服务纯逻辑核（水位判据/抢页例外/重试节流）——native 单测与
 *        CastService.cpp 共用（项目成规：纯逻辑下沉 .h，test/ 直接 include）
 *
 * 音频推送终极形态方案.md §7.1/§4.2/§3.2 的判定内核；本文件不得 include 任何
 * Arduino/LVGL/IDF 头（native 环境可编译）。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* ===== 会话准入门（方案 §7.1）=====
 * 三门校准（2026-10-19 修订，2.23.156 真机+互审复核）：
 *  - 初值 60K/40K 按「页面附属模型」时代口径反推，常驻服务模型首日即失准：
 *    2.23.156 真机开机稳态 internal free≈76K/最大块<40K，旧门恒拒=时序死锁
 *    （释放内存的仲裁接管在 PLAYING，被门挡在 PLAYING 之前）；
 *  - 预接管（accept→SETUP/RECORD，早于 PLAYING 接管）须完成的连续分配：
 *    rtsp client 栈 ≤8192（梯 8192/6144/5120/4096）+ audio_recv 栈 ≥8192
 *    （梯 12288/9216/8192/4096，末档 2.23.156 互审补；12K 栈 HWM 实测仅用
 *    ~1.7K）+ event task 3072 等 ≈28-32K——largest 门 9216=保首笔 8192+边，
 *    后续顺序分配靠双梯 4096 末档跨块落位（2.23.111/131 实证最大块<8K 可
 *    全程；16384「保两笔同块」口径在两梯补末档后过严，2.23.159 终态全收
 *    战役随 14.3K 任务栈归还块（<16K）再校准）；
 *  - 历史可用包线（2.23.111/131 真机）：free≈37K+最大块<8K 靠栈梯降档成立；
 *    free 门 36000=实测贴线+小余量。
 * 语义=空闲量下限（宁拒不崩）：过门不承诺会话必成——协商期分配失败走库内
 * 干净错误路径（任务创建失败 ESP_FAIL/HTTP 错误码），不会崩机。 */
#define CAST_ADMIT_INT_FREE_MIN 16000UL /* 2.25.35：合并+预留后会话需求小；free 门 16K（实测预占后 16.7K） */
#define CAST_ADMIT_INT_LARGEST_MIN 4096UL /* 2.25.21：任务全竞技场化，连续块门 9216→4096 */
#define CAST_ADMIT_PSRAM_FREE_MIN (512UL * 1024UL)

/* ===== 轻量准入门（§7.1 补；2026-10-20 §7.6 v2 窄化）=====
 * 仅「ext 音频管线已装载且任务在位」时可用：管线/任务内存已花费，DLNA 新会话
 * 边际分配只有 socket+SOAP 等 KB 级散块——largest 判据对散块场景是误伤
 * （23096/3316 采样来自重门日志；轻门真实输入待门点标签实测回填），撤；
 * 「任务在位」前提由调用点补
 * netradio_task_running()（任务不在时 12K 放行会让 ext_enter 建不出 14.3K
 * 任务=受理后无声，互审 P1-4）。PSRAM 门同重门。 */
#define CAST_ADMIT_LT_INT_FREE_MIN 12000UL
static inline bool cast_mem_admit_calc_light(uint32_t intFree, uint32_t psramFree)
{
    return intFree >= CAST_ADMIT_LT_INT_FREE_MIN &&
           psramFree >= CAST_ADMIT_PSRAM_FREE_MIN;
}

static inline bool cast_mem_admit_calc(uint32_t intFree, uint32_t intLargest,
                                       uint32_t psramFree)
{
    return intFree >= CAST_ADMIT_INT_FREE_MIN &&
           intLargest >= CAST_ADMIT_INT_LARGEST_MIN &&
           psramFree >= CAST_ADMIT_PSRAM_FREE_MIN;
}

/* ===== AP 抢占-收敛门（2.26.1）=====
 * 背景（2026-11-11 v4 全场景真机取证）：网收在播（尤其 https/TLS 台）内部堆被
 * 切碎，preempt 拆除网收后 free 回到 20.8K，但 largest 只有 3188（< 通用 4096）
 * → preempt-settled 恒拒 → 手机推流被拒=「三源互抢」的网收→AP 方向不可靠
 * （v4 S3/S4 复现：gate reject intLargest=1652→preempt→3188 仍拒）。
 * AP 会话的任务栈已全部走 12K 预占竞技场（ap_pool），accept 后其余内部堆分配
 * 实测只有亚 KB 级散块（post-data-socket -424B 采样）；连续块门对 AP 方向降到
 * 2816（=lwIP 2.4K 级 pbuf 上限+余量）。会话若仍中途分配失败，§7.24 P0-4 硬失败
 * 收口（首帧 4s 无证据→拆输出面+归还静音+release），不会半会话挂死。
 * DL 方向边际需求更大（ext 任务/管线），仍用通用 4096 不放松。 */
#define CAST_ADMIT_AP_LARGEST_MIN 2816UL
static inline bool cast_mem_admit_calc_ap_settled(uint32_t intFree, uint32_t intLargest,
                                                  uint32_t psramFree)
{
    return intFree >= CAST_ADMIT_INT_FREE_MIN &&
           intLargest >= CAST_ADMIT_AP_LARGEST_MIN &&
           psramFree >= CAST_ADMIT_PSRAM_FREE_MIN;
}

/* ===== 服务可见性门（§7.7.3 C6；2026-10-20 互审 v2 修订）=====
 * DLNA 服务启动（SSDP 广播=控制点可见性）与会话准入（重门）解耦：可见性是会话
 * 的前置——服务起不来则推送入口不存在，挂在 Play 上的抢占永不触发（结构性死锁：
 * AirPlay 服务先起占 30-45K → 重门 36K 恒拒 DLNA start → 手机搜不到 → 唯一出路
 * 手动关 AirPlay）。前提=DLNA ctx 大缓冲 PSRAM 化（§7.7.3 C6'：DlnaHttp 13.9K/
 * DlnaSsdp 1.5K 落 PSRAM），服务常驻内部堆 ≈12.5K（dlna_srv 栈 8192+TCB+scratch
 * 3800+壳）——free 20000=12.5K+7.5K 余量；largest 8192=保 dlna_srv 首档栈一次成
 * （互审 P1-2：降档 6144/5120 低于 SOAP 链 >6K 实测需求=「成功创建的定时炸弹」，
 * 初稿漏 largest 判据已堵）；PSRAM 门同重门（ctx 大缓冲落点）。AP 起栈另设独立
 * 侦听门（见下，2026-11-05 起 AP/DL 各用各的门，不再共用本门）。 */
#define CAST_VISIBLE_INT_FREE_MIN 16000UL /* 2.26.0：dlna_srv 栈已迁 PSRAM，内部只剩 ctx/壳；网收在播 free 27K 可过 */
#define CAST_VISIBLE_INT_LARGEST_MIN 4096UL /* 2.26.0：原 8192 卡死（网收在播 largest≈5.1K），栈在 PSRAM 后只需小连续块 */
static inline bool cast_mem_admit_calc_visible(uint32_t intFree, uint32_t intLargest,
                                               uint32_t psramFree)
{
    return intFree >= CAST_VISIBLE_INT_FREE_MIN &&
           intLargest >= CAST_VISIBLE_INT_LARGEST_MIN &&
           psramFree >= CAST_ADMIT_PSRAM_FREE_MIN;
}

/* ===== AirPlay 侦听栈起栈门（2026-11-05；互审 v2 定案，替代旧重门 36K/9.2K）=====
 * 2026-11-05 COM44 真机取证：稳态 intFree=31,236~33,744 < 36,000 → 旧重门对
 * AirPlay tick 起栈**结构性永拒**（`ap=DEAD`、`gate[tick] reject` 循环、手机永搜
 * 不到=用户报障「AirPlay 完全不可用」）。且唯一失败维=free（largest 14324、
 * psram 8.2M 全过）——阈值已与当代固件稳态脱节。
 * 预算推导：侦听栈驻留实测 **22,044B**（stop memory 11636→33680；历史口径
 * 24.8K）→ 门=22K+4K 起栈余量=26K；largest 8192=保 rtsp/mDNS 大块一次成（同
 * DLNA C6 口径）；PSRAM 门同重门。**会话准入重门（36K/9.2K）不动**——会话缓冲
 * 是真内存需求且有 castPreemptFor 抢占兜底；accept/起播插桩回填数据后另行校准
 * （互审 P0-1 段二）。
 * 与 DLNA 可见门**不共用**：预算口径不同（DLNA 栈 12.5K vs AP 栈 22K），且
 * 互审 P2-1 要求分阀值独立函数防「继承 DLNA 预算注释/共享限频静态」。 */
#define CAST_AP_VISIBLE_INT_FREE_MIN 26000UL
#define CAST_AP_VISIBLE_INT_LARGEST_MIN 8192UL
static inline bool cast_mem_admit_calc_ap_visible(uint32_t intFree, uint32_t intLargest,
                                                  uint32_t psramFree)
{
    return intFree >= CAST_AP_VISIBLE_INT_FREE_MIN &&
           intLargest >= CAST_AP_VISIBLE_INT_LARGEST_MIN &&
           psramFree >= CAST_ADMIT_PSRAM_FREE_MIN;
}

/* ===== DLNA ext 会话准入门（2026-11-06 校准；重门 36K→30K）=====
 * 2026-11-06 COM44 实测：待机稳态 intFree=33,704/intLargest=14,836 → 旧 36K 会话
 * 门恒拒（`[dlna] Play rejected: admit gate`，与 AirPlay「完全不可用」同根因=固件
 * 稳态堆已低于历史校准线）。校准依据：=248 后 Audio 对象开机预热常驻+adopt 认领
 * （ext 会话不再整体建 Audio），DLNA ctx 大缓冲已 PSRAM 化（C6'），会话边际成本=
 * netradio 任务栈 14.3K（largest 门 9216 保留保首档）+socket 散块；free 阈 30K=
 * 36K-6K（被实测拒绝点证明冗余），post-start free/hwm 由插桩回填，失败/贴线再
 * 上调。AirPlay 会话门不动：accept 实测 free 仅 13.7K（侦听栈驻留 22K 后）<
 * 会话真实成本 15-23K（互审 P0-1），36K 干净拒绝优于半会话（轻量化为二期）。 */
#define CAST_DL_SESSION_INT_FREE_MIN 30000UL
#define CAST_DL_SESSION_INT_LARGEST_MIN 9216UL
static inline bool cast_mem_admit_calc_dl_session(uint32_t intFree, uint32_t intLargest,
                                                  uint32_t psramFree)
{
    return intFree >= CAST_DL_SESSION_INT_FREE_MIN &&
           intLargest >= CAST_DL_SESSION_INT_LARGEST_MIN &&
           psramFree >= CAST_ADMIT_PSRAM_FREE_MIN;
}

/* ===== AirPlay 信号名解析（§7.7.1 C2；纯函数 native 可测）=====
 * 优先序=NVS 自定义名 > MAC 后缀名。NVS 值恰为默认名 "MyRadio"（历史写入存量）
 * 视同无自定义走后缀名——防存量钉死裸名（settings_set_device_name 现无调用者，
 * 纯防御；用户故意取名 "MyRadio" 场景无 UI 入口，行为可接受）。 */
static inline const char *cast_ap_resolve_name(char *out, unsigned outCap,
                                               bool nvsValid, const char *nvsVal,
                                               const char *macSuffixName)
{
    if (nvsValid && nvsVal && nvsVal[0] && strcmp(nvsVal, "MyRadio") != 0)
        snprintf(out, outCap, "%s", nvsVal);
    else
        snprintf(out, outCap, "%s", macSuffixName);
    return out;
}

/* ===== 抢页例外判定（方案 §4.2 表；D1 默认案）=====
 * 页枚举只取例外面（其余页一律立即抢）；熄屏不亮屏出声、OTA/闹钟照常出声不抢页。
 * 返回 false=挂起（保留旗，解除沿 tick 自愈补跳——四观察点收敛一处，零侵入）。 */
enum CastPageId : uint8_t
{
    CAST_PAGE_OTHER = 0,
    CAST_PAGE_PORTAL = 1, /* 配网门户/已配网管理页（API 断链保护） */
    CAST_PAGE_BOOT = 2,   /* 开机动画（首帧期切页竞态） */
};

static inline bool cast_takeover_allowed(uint8_t pageId, bool screenOff,
                                         bool otaBusy, bool alarmRinging)
{
    if (screenOff || otaBusy || alarmRinging)
        return false;
    return pageId != CAST_PAGE_PORTAL && pageId != CAST_PAGE_BOOT;
}

/* ===== 推送结束自动回页（docs/推送结束自动回页方案.md v1.1 §2.0）=====
 * 宽限窗 3s：断开后不立即回——FM/网收页 create 会 cast_arb_take(RADIO/NET) 拆掉
 * 正在协商的重连会话+布防 5s 拒推窗（互审 P0-1：回页反杀重连=用户主诉加重器）。
 * 到点由调用方复核 cast_session_live()（会话活=取消）。 */
#define CAST_RETURN_GRACE_MS 3000u

/* 回页判定（纯函数；native 组合用例）。返回 true=执行回页；false=条件不满足。
 * 取消/挂起语义由调用方按中间量分流：会话活/已离页=取消；熄屏=挂起顺延；
 * OTA/闹钟/近输入=取消。 */
static inline bool cast_return_decide(uint32_t nowMs, uint32_t dueMs,
                                      bool sessionLive, bool onCastPage,
                                      bool targetOk, bool screenOff,
                                      bool otaBusy, bool alarmRinging,
                                      bool recentInput)
{
    if (dueMs == 0 || (int32_t)(nowMs - dueMs) < 0)
        return false; /* 宽限中/无窗（有符号差防回绕） */
    if (sessionLive || !onCastPage)
        return false; /* 会话活/已离页=调用方取消 */
    if (targetOk && !screenOff && !otaBusy && !alarmRinging && !recentInput)
        return true;
    return false;
}

/* ===== 启动重试节流（方案 §3.2：WiFi 就绪沿立即+失败每 3s 周期）=====
 * wifiEdge=WiFi 刚连上上升沿（立即放行）；否则按 lastTryMs 节流。 */
static inline bool cast_retry_due(uint32_t nowMs, uint32_t lastTryMs, bool wifiEdge)
{
    if (wifiEdge)
        return true;
    return lastTryMs == 0 || nowMs - lastTryMs >= 3000;
}

/* ===== 交接超时兜底判据（方案 §6.3：take 后 2s 未进播放态=强制 release）===== */
#define CAST_TAKE_BUDGET_MS 2000u
static inline bool cast_take_timeout(uint32_t nowMs, uint32_t takeMs, bool playing)
{
    return !playing && takeMs != 0 && nowMs - takeMs >= CAST_TAKE_BUDGET_MS;
}

/* ===== 终态全收判定（§7.5/§7.6 v2 刀3；互审四轮 P0-4 抽纯函数——本轮最核心
 * 安全逻辑，native 组合用例覆盖）===== */
/* 收集 busy：任一为真=Audio 对象正被会话使用/新会话即将建立，本次收集放弃
 * （请求保留，下拍重试；会话终结路径会重新置位）。页活动不算 busy——音频
 * 对象 13K 正是要收的东西（页内重播走 ensureAudio 重建）。 */
static inline bool cast_collect_busy(bool audioUnloading, bool audioRunning, bool paused,
                                     bool extMode, bool pendingPlay, bool playReqActive,
                                     bool extIntentValid)
{
    return audioUnloading || audioRunning || paused || extMode ||
           pendingPlay || playReqActive || extIntentValid;
}

/* 任务退栈受阻：任一为真=会话/页/音频仍在，任务须留存（audioPresent 前置=
 * 防 s_audio 13K 孤儿——收集 busy 延迟时不退栈，互审四轮 P0-4） */
static inline bool cast_task_exit_blocked(bool extMode, bool pageActive, bool bgPlay,
                                          bool audioPresent, bool extIntentValid)
{
    return extMode || pageActive || bgPlay || audioPresent || extIntentValid;
}

/* ===== 播放请求槽打包（§7.9 刀C2；互审 P1-1）=====
 * ms[63:32] + cat[31:16] + idx[15:0] 单 64 位原子——原 cat/时间戳两次独立 store
 * 与 NCMD_STOP 清槽交错可误清刚提交的本地播放意图（TOCTOU），打包后单 store 不可分。
 * pack==0=空槽（cat 解码为 -2 哨兵，与旧 s_playReqCat=-2 语义对齐）。 */
static inline uint64_t cast_play_pack(uint32_t ms, int32_t cat, int32_t idx)
{
    return ((uint64_t)ms << 32) |
           ((uint64_t)(uint16_t)(int16_t)cat << 16) |
           (uint64_t)(uint16_t)(int16_t)idx;
}
static inline int32_t cast_play_cat(uint64_t p)
{
    return p ? (int32_t)(int16_t)(uint16_t)(p >> 16) : -2;
}
static inline int32_t cast_play_idx(uint64_t p)
{
    return (int32_t)(int16_t)(uint16_t)(p & 0xFFFF);
}
static inline uint32_t cast_play_ms(uint64_t p)
{
    return (uint32_t)(p >> 32);
}
/* STOP 清槽判据：播放意图比停止意图新（含同毫秒——同 ms 的 stop/play 极罕见且
 * 误放一次无害，误杀一次=用户选台无声）。有符号差防 49.7 天 millis 回绕。 */
static inline bool cast_play_survives_stop(uint64_t p, uint32_t stopMs)
{
    return p != 0 && (int32_t)(cast_play_ms(p) - stopMs) >= 0;
}

/* ===== 低水位强制抢占预算（方案 §7.3；2026-10-19 用户定案）=====
 * 门不过 且 对侧推送会话在持（占着内部堆）→ accept/Play 钩子内先拆对方再复测
 * （seize-then-gate）。前提=不拆就建不成会话：DLNA ext 播放态实测 free 14K/
 * largest 2.2K（2.23.157 真机），连首个会话任务栈都分不出，而释放内存的互拆
 * 在 PLAYING 才触发=协议间时序死锁。代价=打断对侧（重推可恢复），点名要此行为。 */
#define CAST_PREEMPT_POLL_N 30   /* 拆解异步落地，复测轮询次数 */
#define CAST_PREEMPT_POLL_MS 100 /* 轮询间隔；总预算 3s（accept 循环等得起，先例 15s） */

/* ===== §7.24 推送协议设置页循环（纯逻辑，native 可测） =====
 * attempt 值域 0=关 1=AirPlay 2=DLNA 3=都打开（UI 占位，拒绝）。
 * 选 3 时保持当前生效值不变，但候选位继续前进到 0——保证不会卡在拒绝档。 */
static inline uint8_t cast_push_cycle_next(uint8_t attempt)
{
    return (uint8_t)((attempt + 1) & 3);
}
static inline bool cast_push_cycle_accept(uint8_t attempt)
{
    return attempt <= 2;
}
static inline uint8_t cast_push_cycle_apply(uint8_t cur, uint8_t attempt)
{
    return cast_push_cycle_accept(attempt) ? attempt : cur;
}
/* 旧固件双键迁移裁决：双开→AirPlay（1，用户主力 iPhone）；单开沿用；全关=0 */
static inline uint8_t cast_push_migrate_choice(bool apOn, bool dlOn)
{
    if (apOn)
        return 1;
    if (dlOn)
        return 2;
    return 0;
}

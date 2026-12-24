/**
 * @file NetLogo.cpp
 * @brief 台标图取图实现（方案 docs/网络收音机台标图方案.md v1.2；仅固件编译，sim 走 radio_stub）
 *
 * 线程模型：netlogoTask（prio1/core0，懒创建于首次 request）单飞行；LVGL 线程只读
 * ready/tile（spinlock 微临界区）；netlogo_init/shutdown 仅 netRadioTask 调用（方案 §4）。
 * 内存：LRU 瓦片池 + 64KB 下载缓冲 + 盒滤波累加器全 PSRAM（LRU 同寿命，失败降级链：
 * 容量减半重试 → 禁用）；TJpgDec workbench 优先 PSRAM（2026-10-05：v2.23 系列后播放中
 * 内部堆碎片化最大连续块仅 ~2.5K，原内部 RAM 分配被水位门恒拦 → 取图全灭，见 §实现状态）。
 * DNS：lwIP 内建缓存（HTTPClient hostname 形式 begin；rapi 走 apisix 网关必须保 Host 头，
 * 手工 IP 直连会破虚拟主机路由——方案 §4"IP 缓存"由 lwIP 层等效实现，2026-10-03 实施注记）。
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "NetLogo.h"
#include "NetLogoLogic.h"

#if ARDUINO /* 固件侧实现；sim 侧 radio_stub 假体、native 只测 Logic */

#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <WiFiClient.h>
#include <HTTPClient.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/idf_additions.h> /* xTaskCreateWithCaps：任务栈入 PSRAM（真机内部空闲仅 15~20K） */
#include <atomic>
#include "WifiCreds.h"   /* g_wifiOwner：归属门（方案 §4 P0-5） */
#include "NetRadio.h"    /* netradio_reconnecting()：重连静默窗判据（断流死机加固 §2.3） */
#include "esp_heap_caps.h"
#include "src/libs/tjpgd/tjpgd.h" /* LVGL vendor TJpgDec（lv_conf LV_USE_TJPGD=1 时编译进库） */

/* ===== 调参（2026-10-03 真机实测回填：播放中内部空闲仅 15~20K —— [MEM] 口径） ===== */
#define NL_CAP_TARGET 64          /* LRU 目标容量（台） */
#define NL_DL_MAX (64 * 1024)     /* 图下载硬上限（超限/无 CL 拒收） */
#define NL_META_MAX 4096          /* rapi JSON 上限（实测 ~1.3KB；复用 s_dlBuf 前段） */
#define NL_CONNECT_TIMEOUT_MS 3000 /* 连接超时（DNS 首查+TCP；1s 真机过紧） */
#define NL_HTTP_TIMEOUT_MS 1000   /* 读超时（按间隙计；46KB 连续流不受影响） */
#define NL_NEG_TTL_MS 60000       /* 负缓存 TTL（会话级，方案 §4 P1-6） */
#define NL_NEG_N 8                /* 负缓存条目 */
#define NL_BADHOST_KILL 5         /* 非白名单 host 计数 → kill switch（域级变更启发） */
#define NL_KILL_TRANSPORT_N 2     /* 连续传输类失败 → kill switch（单次抖动不杀会话） */
#define NL_TASK_STACK 8192
#define NL_TASK_PRIO 1            /* 严禁与音频/网收（prio2/core0）同优（方案 §7 复核 P1-4） */
#define NL_TASK_CORE 0
#define NL_JOIN_MS 4000           /* shutdown join 上限（≥ 连接超时 + 余量） */
/* 水位门（2026-10-05 回填：v2.23 系列后播放中内部堆碎片化——free 仍 ~26K 但最大连续块
 * 仅 ~2.5K；workbench 已下放 PSRAM 后内部瞬态 ≈ HTTP/字符串 ~2K + lwIP PCB ~1K，
 * blk 门只护这类小分配） */
#define NL_MIN_FREE (12 * 1024)   /* 内部总空闲下限 */
#define NL_MIN_BLOCK (2 * 1024)   /* 最大连续块下限 */

#define NL_TILE_PX (NL_TILE_W * NL_TILE_H)

/* ===== 状态 ===== */
struct NlSlot
{
    uint32_t key;
    uint32_t use; /* LRU 时戳（millis） */
    uint8_t ready;
};

static portMUX_TYPE s_mu = portMUX_INITIALIZER_UNLOCKED;
static std::atomic<uint32_t> s_wantKey{NETLOGO_KEY_NONE}; /* 覆盖意愿（单飞行） */
static std::atomic<bool> s_shutdownWant{false};
static std::atomic<bool> s_taskAlive{false};
static std::atomic<bool> s_invalid{false}; /* 瓦片失效旗：shutdown 置位，ready() 恒 false */
static std::atomic<bool> s_kill{false};    /* 会话级 kill switch（传输类异常） */

static TaskHandle_t s_task = NULL;
static bool s_taskCaps = false; /* true=栈在 PSRAM（WithCaps 创建）；reaper 按此选删除 API */
static int s_tpFailN = 0;       /* 连续传输类失败计数（任一成功清零；≥NL_KILL_TRANSPORT_N 杀会话） */
static int s_ownerLogN = 0;     /* 归属门拦截一次性日志 */
static uint32_t s_fetchKey = 0;       /* 当前在途 key（ctx 抢占判定用） */
static uint32_t s_fetchStartMs = 0;   /* fetch 起点（dt 计时日志） */

/* LRU（s_mu 保护；瓦片池/累加器/下载缓冲 PSRAM，槽表内部 RAM） */
static uint16_t *s_pix = NULL;  /* 容量 × 2304 × 2B */
static uint32_t *s_acc = NULL;  /* 盒滤波累加器 2304×3×4B（解码期） */
static uint16_t *s_cnt = NULL;  /* 盒滤波计数 2304×2B（解码期） */
static uint8_t *s_dlBuf = NULL; /* 64KB 下载缓冲（LRU 同寿命一次分配，防碎片） */
static NlSlot *s_slot = NULL;
static int s_cap = 0;
static bool s_lruDead = false; /* 分配链全败：会话内禁用（恒首字块） */

/* 负缓存（s_mu 保护） */
static uint32_t s_negKey[NL_NEG_N];
static uint32_t s_negAt[NL_NEG_N];
static int s_negN = 0;
static int s_badHostN = 0;

/* ===== 小工具 ===== */
static inline uint32_t nlNow(void) { return millis(); }

static void nlLock(void) { portENTER_CRITICAL(&s_mu); }
static void nlUnlock(void) { portEXIT_CRITICAL(&s_mu); }

static void negResetLocked(void) { s_negN = 0; }

static bool negHitLocked(uint32_t key, uint32_t now)
{
    for (int i = 0; i < s_negN; i++)
        if (s_negKey[i] == key && (uint32_t)(now - s_negAt[i]) < NL_NEG_TTL_MS)
            return true;
    return false;
}

static void negPutLocked(uint32_t key)
{
    for (int i = 0; i < s_negN; i++) /* 同 key 刷新时戳 */
        if (s_negKey[i] == key)
        {
            s_negAt[i] = nlNow();
            return;
        }
    int w = (s_negN < NL_NEG_N) ? s_negN++ : 0; /* 满：轮转覆盖 */
    s_negKey[w] = key;
    s_negAt[w] = nlNow();
}

static int slotFindLocked(uint32_t key)
{
    for (int i = 0; i < s_cap; i++)
        if (s_slot[i].ready && s_slot[i].key == key)
            return i;
    return -1;
}

/* 取可写槽：空槽优先，否则最旧槽（显示中槽每 200ms 被摸，MRU 天然免遭殃） */
static int slotTakeLocked(uint32_t key)
{
    (void)key;
    int victim = -1;
    for (int i = 0; i < s_cap; i++)
    {
        if (!s_slot[i].ready)
            return i;
        if (victim < 0 || (int32_t)(s_slot[i].use - s_slot[victim].use) < 0)
            victim = i;
    }
    if (victim >= 0)
        s_slot[victim].ready = 0; /* 先摘牌再改写（防 UI 读到混合数据） */
    return victim;
}

static void nlCanaryInit(void); /* fwd：定义在 lruEnsure 段（2.23.89 canary） */
static void nlCanaryFini(void);
static void nlCanaryCheck(const char *tag);

/* LRU 释放（仅 init 在失效标记下调；此时无任务、无 UI 持指针） */
static void lruRelease(void)
{
    if (s_pix) { heap_caps_free(s_pix); s_pix = NULL; }
    if (s_acc) { heap_caps_free(s_acc); s_acc = NULL; }
    if (s_cnt) { heap_caps_free(s_cnt); s_cnt = NULL; }
    if (s_dlBuf) { heap_caps_free(s_dlBuf); s_dlBuf = NULL; }
    if (s_slot) { free(s_slot); s_slot = NULL; }
    nlCanaryFini(); /* 2.23.89：canary 与池同寿命 */
    s_cap = 0;
}

/* LRU 建池：容量减半降级链，全败 = s_lruDead（恒首字块 + 日志；方案 §4 P1-9） */
/* ===== 2.23.89 写入端 canary（真机 87/88 三崩取证：野指针全为 0xCC~0xCE 段流数据
 * 形态=瓦片像素/样本值，真凶嫌疑=本模块三块 PSRAM 缓冲越界写。每块尾后跟独立
 * 16B 魔数块，fetch/decode 关键点校验，破损即实锤到具体缓冲+现场值） ===== */
#define NL_CANARY_WORD 0xC2A5A9E1u
#define NL_CANARY_WORDS 4
static uint32_t *s_canAcc = NULL, *s_canCnt = NULL, *s_canDl = NULL;
static uint32_t *s_canPix = NULL; /* s_pix 池尾（LVGL canvas 零拷贝直读瓦片，写端若有越界在此现形） */

static void nlCanaryInit(void)
{
    static const uint32_t fill[NL_CANARY_WORDS] = {NL_CANARY_WORD, NL_CANARY_WORD, NL_CANARY_WORD, NL_CANARY_WORD};
    s_canAcc = (uint32_t *)heap_caps_malloc(NL_CANARY_WORDS * 4, MALLOC_CAP_SPIRAM);
    s_canCnt = (uint32_t *)heap_caps_malloc(NL_CANARY_WORDS * 4, MALLOC_CAP_SPIRAM);
    s_canDl = (uint32_t *)heap_caps_malloc(NL_CANARY_WORDS * 4, MALLOC_CAP_SPIRAM);
    if (s_canAcc) memcpy(s_canAcc, fill, sizeof(fill));
    if (s_canCnt) memcpy(s_canCnt, fill, sizeof(fill));
    if (s_canDl) memcpy(s_canDl, fill, sizeof(fill));
    s_canPix = (uint32_t *)heap_caps_malloc(NL_CANARY_WORDS * 4, MALLOC_CAP_SPIRAM);
    if (s_canPix) memcpy(s_canPix, fill, sizeof(fill));
}

static void nlCanaryFini(void)
{
    if (s_canAcc) { heap_caps_free(s_canAcc); s_canAcc = NULL; }
    if (s_canCnt) { heap_caps_free(s_canCnt); s_canCnt = NULL; }
    if (s_canDl) { heap_caps_free(s_canDl); s_canDl = NULL; }
    if (s_canPix) { heap_caps_free(s_canPix); s_canPix = NULL; }
}

/* 破损=实锤越界写：打现场值（哪个缓冲/覆写字面量）后仍返回（让流程走完采集更多证据） */
static void nlCanaryCheck(const char *tag)
{
    const uint32_t expect = NL_CANARY_WORD;
    if (s_canAcc && (s_canAcc[0] != expect || s_canAcc[NL_CANARY_WORDS - 1] != expect))
        LOG_PRINTF("[netlogo] CANARY BROKEN acc tag=%s v0=%08X v3=%08X\n", tag,
                      (unsigned)s_canAcc[0], (unsigned)s_canAcc[NL_CANARY_WORDS - 1]);
    if (s_canCnt && (s_canCnt[0] != expect || s_canCnt[NL_CANARY_WORDS - 1] != expect))
        LOG_PRINTF("[netlogo] CANARY BROKEN cnt tag=%s v0=%08X v3=%08X\n", tag,
                      (unsigned)s_canCnt[0], (unsigned)s_canCnt[NL_CANARY_WORDS - 1]);
    if (s_canDl && (s_canDl[0] != expect || s_canDl[NL_CANARY_WORDS - 1] != expect))
        LOG_PRINTF("[netlogo] CANARY BROKEN dl tag=%s v0=%08X v3=%08X\n", tag,
                      (unsigned)s_canDl[0], (unsigned)s_canDl[NL_CANARY_WORDS - 1]);
    if (s_canPix && (s_canPix[0] != expect || s_canPix[NL_CANARY_WORDS - 1] != expect))
        LOG_PRINTF("[netlogo] CANARY BROKEN pixpool tag=%s v0=%08X v3=%08X\n", tag,
                      (unsigned)s_canPix[0], (unsigned)s_canPix[NL_CANARY_WORDS - 1]);
}

static bool lruEnsure(void)
{
    if (s_pix || s_lruDead)
        return !s_lruDead;
    for (int cap = NL_CAP_TARGET; cap >= 2; cap /= 2)
    {
        s_pix = (uint16_t *)heap_caps_malloc((size_t)cap * NL_TILE_PX * 2, MALLOC_CAP_SPIRAM);
        if (!s_pix)
            continue;
        s_slot = (NlSlot *)malloc(sizeof(NlSlot) * cap);
        s_acc = (uint32_t *)heap_caps_malloc((size_t)NL_TILE_PX * 3 * 4, MALLOC_CAP_SPIRAM);
        s_cnt = (uint16_t *)heap_caps_malloc((size_t)NL_TILE_PX * 2, MALLOC_CAP_SPIRAM);
        s_dlBuf = (uint8_t *)heap_caps_malloc(NL_DL_MAX, MALLOC_CAP_SPIRAM);
        if (s_slot && s_acc && s_cnt && s_dlBuf)
        {
            memset(s_slot, 0, sizeof(NlSlot) * cap);
            s_cap = cap;
            nlCanaryInit(); /* 2.23.89：写入端 canary 与池同寿命 */
            LOG_PRINTF("[netlogo] lru cap=%d pool=%uKB\n", cap,
                          (unsigned)((size_t)cap * NL_TILE_PX * 2 / 1024));
            return true;
        }
        if (s_slot) { free(s_slot); s_slot = NULL; } /* 半配置失败：整套释放降容重试 */
        if (s_acc) { heap_caps_free(s_acc); s_acc = NULL; }
        if (s_cnt) { heap_caps_free(s_cnt); s_cnt = NULL; }
        if (s_dlBuf) { heap_caps_free(s_dlBuf); s_dlBuf = NULL; }
        heap_caps_free(s_pix);
        s_pix = NULL;
    }
    s_lruDead = true;
    LOG_PRINTF("[netlogo] lru alloc fail, disabled (largest psram blk=%u)\n",
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    return false;
}

/* ===== TJpgDec 流式解码（scale=0，outfunc 即时盒滤波降采样） ===== */

/* 中止判定（v2.21.5 可抢占预取）：shutdown，或新目标到来让位在途（同键重发不算——
 * 完成后被 ready 幂等吸收）。预取管道的优先级根基：焦点台 request 永远打断邻台在途 */
static inline bool nlPaused(void); /* fwd：定义在 nlPreempted 后（重连静默窗，断流死机加固 §2.3） */

static inline bool nlStop(const std::atomic<bool> *shutdownAbort, uint32_t key)
{
    if (shutdownAbort->load())
        return true;
    if (nlPaused())
        return true; /* v2.23.12：重连静默窗让位（在途下载/解码中止走暂停路径不计数） */
    uint32_t w = s_wantKey.load();
    return w != NETLOGO_KEY_NONE && w != key;
}
/* 在途被抢占：静默放弃（不记负缓存/不计传输失败——台没问题，只是用户移开了） */
static inline bool nlPreempted(uint32_t key)
{
    uint32_t w = s_wantKey.load();
    return w != NETLOGO_KEY_NONE && w != key;
}

/* 静默窗暂停谓词（断流死机加固 §2.3）：网收重连窗内暂停取图——DNS/HTTP 与重连并发
 * 是死机主嫌疑面；暂停≠失败：不进负缓存/不记传输失败/不杀 kill switch */
static inline bool nlPaused(void)
{
    return netradio_reconnecting();
}

struct NlInCtx
{
    const uint8_t *data;
    size_t len;
    size_t pos;
    uint32_t key;                   /* 在途 key（抢占判定用） */
    const std::atomic<bool> *abort; /* abort 双点之一（方案 §4 P1-8） */
};

static size_t nlInFunc(JDEC *jd, uint8_t *buff, size_t nbyte)
{
    NlInCtx *c = (NlInCtx *)jd->device;
    if (nlStop(c->abort, c->key))
        return 0; /* 断流 → JDR_INP，外层按取消处理 */
    size_t avail = c->len - c->pos;
    if (nbyte > avail)
        nbyte = avail;
    if (buff)
        memcpy(buff, c->data + c->pos, nbyte); /* buff=NULL 为跳过语义 */
    c->pos += nbyte;
    return nbyte;
}

/* 输出回调：RGB888 紧凑 rect（全尺寸坐标）→ 盒滤波累加进 NL_TILE（方案 §2.3，P0-1/2/3 闭环）
 * 2.23.88 rect clamp（真机 87 双崩防御——堆被踩治本防线）：k=(y*48/H)*48+x*48/W 的
 * 界内性完全依赖 TJpgDec 给出的 rect 不超图像边界；损坏 JPEG 下该前提不可靠，一旦
 * rect 越界 s_acc/s_cnt（PSRAM）越界写踩邻块（LVGL 池/其他）=漂移崩家族真凶形态
 * （87 两次野指针 0xCCE504E2/0xCE393040=流数据覆写邻块实锤）。clamp 只作用于累加，
 * src 推进保持与原始 rect 逐像素对齐（行紧致语义不变） */
static int nlOutFunc(JDEC *jd, void *bitmap, JRECT *rect)
{
    NlInCtx *c = (NlInCtx *)jd->device;
    if (nlStop(c->abort, c->key))
        return 0; /* JDR_INTR */
    const uint8_t *src = (const uint8_t *)bitmap; /* 行紧致（rect 宽=数据行宽），跨行连续推进 */
    const int W = jd->width, H = jd->height;
    if (W <= 0 || H <= 0)
        return 1; /* 坏头防御：k 映射除零/负界 */
    for (int y = rect->top; y <= (int)rect->bottom; y++)
    {
        bool rowIn = (y >= 0 && y < H);
        int tyBase = (int)((int32_t)y * NL_TILE_H / H) * NL_TILE_W;
        for (int x = rect->left; x <= (int)rect->right; x++)
        {
            if (rowIn && x >= 0 && x < W)
            {
                int tx = (int)((int32_t)x * NL_TILE_W / W);
                int k = tyBase + tx;
                s_acc[k * 3 + 0] += src[0];
                s_acc[k * 3 + 1] += src[1];
                s_acc[k * 3 + 2] += src[2];
                s_cnt[k]++;
            }
            src += 3;
        }
    }
    return 1;
}

/* 解码到 dest 瓦片；workbench 内部 RAM 按需分配（JDR_MEM1 时 4K→8K 重试一次）
 * 2026-10-25 P0 堆腐蚀加固（回归 S8 实锤 assert search_suitable_block=TLSF free 链
 * 被踩、lv_draw_sw_fill 分配时延迟暴露；四池 canary 未破=写手在带 canary 之外）：
 * work 尾随 16B canary——任何越过整个 tjpgd 池（=踩 PSRAM 堆邻块）的越界写在
 * 本图解码收尾即刻暴露并拒图，不再延迟数秒到 LVGL malloc 断言崩机。tjpgd 池内
 * 设计性借用（RGB 输出 768B 借 mcubuf 头）在池内（4K）不触尾 canary。 */
static bool decodeTile(const uint8_t *jpg, size_t len, uint16_t *dest, const std::atomic<bool> *abort)
{
    memset(s_acc, 0, (size_t)NL_TILE_PX * 3 * 4);
    memset(s_cnt, 0, (size_t)NL_TILE_PX * 2);
    for (size_t wsz = 4096; wsz <= 8192; wsz <<= 1)
    {
        /* workbench 优先 PSRAM（2026-10-05：播放中内部最大连续块 ~2.5K 凑不出 4K，
         * PSRAM 6.5M 富余；8K 工作区随机访问开销毫秒级，网络 dt 1~2s 面前无感） */
        uint8_t *raw = (uint8_t *)heap_caps_malloc(wsz + 16, MALLOC_CAP_SPIRAM);
        if (!raw)
            raw = (uint8_t *)malloc(wsz + 16); /* PSRAM 分配失败回退内部（老路径兜底） */
        if (!raw)
        {
            LOG_PRINTLN("[netlogo] workbench malloc fail");
            return false;
        }
        uint8_t *work = raw; /* jd 只见前 wsz 字节，raw[wsz..wsz+15]=canary */
        memset(raw + wsz, 0xA5, 16);
        NlInCtx ctx = {jpg, len, 0, s_fetchKey, abort};
        JDEC jd;
        JRESULT r = jd_prepare(&jd, nlInFunc, work, wsz, &ctx);
        if (r == JDR_OK)
        {
            r = jd_decomp(&jd, nlOutFunc, 0); /* scale=0：vendor JD_USE_SCALE=0 非 0 即 JDR_PAR（P0-1） */
            if (r == JDR_OK)
            {
                for (int i = 0; i < NL_TILE_PX; i++)
                {
                    uint16_t c = s_cnt[i] ? s_cnt[i] : 1;
                    uint32_t b = (uint32_t)i * 3;
                    dest[i] = nlRgb565((uint8_t)(s_acc[b + 0] / c),
                                       (uint8_t)(s_acc[b + 1] / c),
                                       (uint8_t)(s_acc[b + 2] / c));
                }
            }
            else if (r == JDR_FMT3)
                LOG_PRINTLN("[netlogo] progressive jpeg, skip"); /* 渐进式：回落首字块（方案 §8） */
            for (int i = 0; i < 16; i++)
                if (raw[wsz + i] != 0xA5)
                {
                    LOG_PRINTF("[netlogo] WORK CANARY BROKEN off=%d v=%02X key=%u (tjpgd pool overrun -> reject)\n",
                                  i, raw[wsz + i], (unsigned)s_fetchKey);
                    r = JDR_FMT1; /* 越界写实锤：拒图（调用方负缓存），不再让污染扩散 */
                    break;
                }
            free(raw);
            if (r != JDR_OK)
                LOG_PRINTF("[netlogo] jd_decomp %d\n", (int)r);
            return r == JDR_OK;
        }
        for (int i = 0; i < 16; i++)
            if (raw[wsz + i] != 0xA5)
            {
                LOG_PRINTF("[netlogo] WORK CANARY BROKEN (prepare) off=%d v=%02X key=%u\n",
                              i, raw[wsz + i], (unsigned)s_fetchKey);
                r = JDR_FMT1;
                break;
            }
        free(raw);
        if (r != JDR_MEM1)
        {
            LOG_PRINTF("[netlogo] jd_prepare %d\n", (int)r);
            return false;
        } /* MEM1 → 加大池重试 */
    }
    return false;
}

/* HTTP GET → 缓冲（CL 校验/abort/超时）；返回字节数，<0=传输类失败，0=内容类失败 */
static int httpGetBuf(const char *url, uint8_t *buf, int maxLen, const std::atomic<bool> *abort, uint32_t key)
{
    HTTPClient http;
    WiFiClient wc;
    http.begin(wc, url); /* hostname 形式：Host 头正确（apisix 网关），DNS 走 lwIP 缓存 */
    http.setConnectTimeout(NL_CONNECT_TIMEOUT_MS); /* DNS 首查+TCP（1s 真机过紧，2026-10-03 实测回填） */
    http.setTimeout(NL_HTTP_TIMEOUT_MS);
    int code = http.GET();
    if (code != HTTP_CODE_OK)
    {
        LOG_PRINTF("[netlogo] GET %s -> %d\n", url, code);
        http.end();
        return -1;
    }
    int len = http.getSize();
    if (!nlClOk(len, maxLen))
    {
        LOG_PRINTF("[netlogo] bad CL %d (%s)\n", len, url);
        http.end();
        return 0;
    }
    WiFiClient *st = http.getStreamPtr();
    int got = 0;
    while (got < len)
    {
        if (nlStop(abort, key)) /* shutdown 或新目标抢占：让位 */
        {
            http.end();
            return -1;
        }
        int want = (len - got > 2048) ? 2048 : len - got;
        int n = st->readBytes(buf + got, want); /* 受 client 1s 超时约束 */
        if (n <= 0)
        {
            LOG_PRINTF("[netlogo] read stall @%d (%s)\n", got, url);
            http.end();
            return -1;
        }
        got += n;
    }
    http.end();
    return got;
}

/* 失败登记：内容类=负缓存；传输类=负缓存+连续 2 次 → 会话 kill switch（单次抖动不杀，2026-10-03 实测回填） */
static void nlFail(uint32_t key, bool transport, const char *why)
{
    nlLock();
    negPutLocked(key);
    nlUnlock();
    LOG_PRINTF("[netlogo] fail key=%u %s\n", (unsigned)key, why);
    if (transport)
    {
        s_tpFailN++;
        LOG_PRINTF("[netlogo] transport fail #%d\n", s_tpFailN);
        if (s_tpFailN >= NL_KILL_TRANSPORT_N)
        {
            s_kill = true;
            LOG_PRINTLN("[netlogo] kill switch ON (transport x2)");
        }
    }
}

/* 单台取图全链（方案 §4 步骤 0-4） */
static void fetchOne(uint32_t key)
{
    if (s_kill.load() || s_invalid.load() || s_shutdownWant.load())
        return;
    if (nlPaused())
        return; /* 静默窗：请求留在 wantKey 不消费，重连结束自动续取（§2.3） */
    nlLock();
    bool neg = negHitLocked(key, nlNow());
    nlUnlock();
    if (neg)
        return;
    if (netlogo_ready(key)) /* 竞态兜底：request 后他人已完成 */
        return;

    /* 0) 归属门 + 水位门（跳过不计负缓存：内存恢复/归属回归后自愈） */
    if (g_wifiOwner != WIFI_OWNER_NETRADIO)
    {
        if (s_ownerLogN++ == 0)
            LOG_PRINTLN("[netlogo] skip: wifi owner not netradio");
        return;
    }
    size_t iFree = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t iBlk = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (iFree < NL_MIN_FREE || iBlk < NL_MIN_BLOCK)
    {
        LOG_PRINTF("[netlogo] water gate skip (free=%u blk=%u)\n", (unsigned)iFree, (unsigned)iBlk);
        return;
    }
    if (!lruEnsure())
        return;

    /* fetch 起点（v2.21.5 计时日志：串口可直接量预取/显示时序） */
    s_fetchKey = key;
    s_fetchStartMs = nlNow();
    LOG_PRINTF("[netlogo] fetch key=%u\n", (unsigned)key);
    nlCanaryCheck("begin"); /* 2.23.89：入程校验（探上轮/他写者遗留破坏） */

    /* 1) rapi 元数据 → cover URL（复用 s_dlBuf 前段：省 4KB 静态内部 RAM） */
    char url[96];
    snprintf(url, sizeof(url), "http://rapi.qingting.fm/channels/%u", (unsigned)key);
    int mlen = httpGetBuf(url, s_dlBuf, NL_META_MAX, &s_shutdownWant, key);
    nlCanaryCheck("meta-dl");
    if (mlen <= 0)
    {
        if (!nlPreempted(key) && !nlPaused()) /* 抢占/静默窗让位：均静默不记失败 */
            nlFail(key, mlen < 0, "meta");
        return;
    }
    s_dlBuf[mlen] = 0; /* nlExtractCover 需要以长度为界的字符串视图 */
    char cover[192];
    if (!nlExtractCover((const char *)s_dlBuf, (size_t)mlen, cover, sizeof(cover)))
    {
        nlFail(key, false, "meta cover field");
        return;
    }
    if (!nlCoverUrlOk(cover))
    {
        nlLock();
        negPutLocked(key);
        s_badHostN++;
        bool domKill = (s_badHostN >= NL_BADHOST_KILL);
        nlUnlock();
        LOG_PRINTF("[netlogo] cover host rejected (%s)\n", cover);
        if (domKill)
        {
            s_kill = true; /* 域级变更启发：连续多台非白名单 → 会话禁用 */
            LOG_PRINTLN("[netlogo] kill switch ON (cover host)");
        }
        return;
    }

    /* 2) 取可写槽（先摘牌） */
    nlLock();
    int slot = slotTakeLocked(key);
    if (slot >= 0)
        s_slot[slot].key = key;
    nlUnlock();
    if (slot < 0)
        return;

    /* 3) 下载图 → 4) 解码入槽 → 5) 发布（写完 → spinlock 出口屏障 → ready 置位，复核 P2-5） */
    int plen = httpGetBuf(cover, s_dlBuf, NL_DL_MAX, &s_shutdownWant, key);
    nlCanaryCheck("pic-dl"); /* 2.23.89：图下载写端校验（64KB dlBuf 尾 canary） */
    if (plen <= 0)
    {
        nlLock();
        s_slot[slot].ready = 0;
        if (!nlPreempted(key))
            negPutLocked(key);
        nlUnlock();
        if (plen < 0)
        {
            if (!nlPreempted(key))
                nlFail(key, true, "pic"); /* 连续 2 次传输失败才杀会话（nlFail 内计数） */
        }
        else
            LOG_PRINTF("[netlogo] fail key=%u pic content\n", (unsigned)key);
        return;
    }
    s_tpFailN = 0; /* 任一成功清零传输失败计数 */
    uint16_t *dest = s_pix + (size_t)slot * NL_TILE_PX;
    bool decOk = decodeTile(s_dlBuf, (size_t)plen, dest, &s_shutdownWant);
    nlCanaryCheck("decode"); /* 2.23.89：TJpgDec 输出链校验（s_acc/s_cnt 尾 canary） */
    if (!decOk)
    {
        nlLock();
        s_slot[slot].ready = 0;
        if (!nlPreempted(key))
            negPutLocked(key);
        nlUnlock();
        return;
    }
    nlLock();
    s_slot[slot].key = key;
    s_slot[slot].use = nlNow();
    s_slot[slot].ready = 1;
    nlUnlock();
    LOG_PRINTF("[netlogo] tile ok key=%u len=%d dt=%lums stkHWM=%u free=%u\n", (unsigned)key, plen,
                  (unsigned long)(nlNow() - s_fetchStartMs),
                  (unsigned)uxTaskGetStackHighWaterMark(NULL), (unsigned)iFree);
}

/* WithCaps 任务禁自删（栈内存归 caps 分配器）——退出走挂起，reaper 回收 */
static void nlTask(void *);
static void nlReapTask(void)
{
    if (s_task && !s_taskAlive.load())
    {
        if (s_taskCaps)
            vTaskDeleteWithCaps(s_task);
        else
            vTaskDelete(s_task);
        s_task = NULL;
    }
}

static bool nlSpawnTask(void)
{
    nlReapTask(); /* 上一个已退出的任务先回收 */
    if (xTaskCreateWithCaps(nlTask, "netlogo", NL_TASK_STACK, NULL, NL_TASK_PRIO,
                            &s_task, MALLOC_CAP_SPIRAM) == pdPASS)
    {
        s_taskCaps = true;
        LOG_PRINTLN("[netlogo] task spawned (psram stack)");
        return true;
    }
    LOG_PRINTLN("[netlogo] psram stack spawn fail, fallback internal");
    if (xTaskCreatePinnedToCore(nlTask, "netlogo", NL_TASK_STACK, NULL, NL_TASK_PRIO, &s_task, NL_TASK_CORE) == pdPASS)
    {
        s_taskCaps = false;
        LOG_PRINTLN("[netlogo] task spawned (internal stack)");
        return true;
    }
    LOG_PRINTLN("[netlogo] task spawn fail");
    return false;
}

static void nlTask(void *)
{
    s_taskAlive = true;
    for (;;)
    {
        if (s_shutdownWant.load())
            break;
        uint32_t key = s_wantKey.exchange(NETLOGO_KEY_NONE);
        if (key == NETLOGO_KEY_NONE)
        {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        fetchOne(key);
    }
    s_taskAlive = false;
    vTaskSuspend(NULL); /* 挂起等 reaper（shutdown/下次 spawn 时回收） */
}

/* ===== 公共 API ===== */

void netlogo_init(void)
{
    if (s_invalid.load())
        lruRelease(); /* 上会话失效 LRU 在此延后释放（UI 已随旧屏销毁） */
    s_invalid = false;
    nlLock();
    negResetLocked();
    nlUnlock();
    s_kill = false;
    s_badHostN = 0;
    s_tpFailN = 0;
    s_ownerLogN = 0;
}

void netlogo_shutdown(void)
{
    if (!s_taskAlive.load())
    {
        nlReapTask();
        s_invalid = true;
        return;
    }
    s_shutdownWant = true; /* abort 双点：outfunc/下载循环（方案 §4） */
    uint32_t t0 = nlNow();
    while (s_taskAlive.load() && (uint32_t)(nlNow() - t0) < NL_JOIN_MS)
        vTaskDelay(pdMS_TO_TICKS(10));
    if (s_taskAlive.load())
        LOG_PRINTLN("[netlogo] shutdown join timeout"); /* 残余窗口 ≤ 一次连接/读超时 */
    s_shutdownWant = false;
    s_wantKey = NETLOGO_KEY_NONE;
    nlReapTask();
    s_invalid = true; /* 瓦片失效旗先行；LRU 保留到下次 init（复核新 P1-2） */
}

/* ===== 2.23.89 排查开关（NVS netlogo/en，默认开；串口 'L' 钩子切换） =====
 * 关=台标全链停用（request 直拒，UI 自然回落首字块）——真机 87/88 三崩二分用：
 * 关台标跑一天不崩=真凶在 netlogo 链；仍崩=在音频/WiFi/其他 */
static int8_t s_enCache = -1; /* -1=未读 */
bool netlogo_enabled(void)
{
    if (s_enCache < 0)
    {
        Preferences p;
        p.begin("netlogo", true);
        s_enCache = p.getUChar("en", 1) ? 1 : 0;
        p.end();
    }
    return s_enCache != 0;
}

void netlogo_set_enabled(bool en)
{
    s_enCache = en ? 1 : 0;
    Preferences p;
    p.begin("netlogo", false);
    p.putUChar("en", s_enCache);
    p.end();
    LOG_PRINTF("[netlogo] enabled=%d (reboot or session restart applies fully)\n", s_enCache);
}

void netlogo_request(uint32_t key)
{
    if (key == NETLOGO_KEY_NONE || s_invalid.load() || s_kill.load())
        return;
    if (!netlogo_enabled()) /* 2.23.89：排查开关=全链停用（任务不 spawn 不 fetch 不 decode） */
        return;
    if (netlogo_ready(key))
        return; /* 幂等 */
    nlLock();
    bool neg = negHitLocked(key, nlNow());
    nlUnlock();
    if (neg)
        return;
    s_wantKey = key;
    if (!s_taskAlive.load() && !s_shutdownWant.load() && !nlSpawnTask())
        LOG_PRINTLN("[netlogo] request dropped (no task)");
}

bool netlogo_ready(uint32_t key)
{
    if (key == NETLOGO_KEY_NONE || s_invalid.load())
        return false;
    bool r = false;
    nlLock();
    int i = slotFindLocked(key);
    if (i >= 0 && s_slot[i].ready)
    {
        r = true;
        s_slot[i].use = nlNow(); /* 显示中槽 MRU 保鲜 */
    }
    nlUnlock();
    return r;
}

const uint16_t *netlogo_tile(uint32_t key)
{
    if (key == NETLOGO_KEY_NONE || s_invalid.load())
        return NULL;
    const uint16_t *p = NULL;
    nlLock();
    int i = slotFindLocked(key);
    if (i >= 0 && s_slot[i].ready)
    {
        s_slot[i].use = nlNow();
        p = s_pix + (size_t)i * NL_TILE_PX;
    }
    nlUnlock();
    return p;
}

#endif /* ARDUINO */

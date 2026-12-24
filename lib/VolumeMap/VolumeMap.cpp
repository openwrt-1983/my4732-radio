/**
 * @file VolumeMap.cpp
 * @brief 音量真源实现（NVS "volmap" namespace；FreeRTOS 互斥 + 1.5s 防抖软定时器）
 *
 * 分源独立控制（docs/音量分源独立控制方案.md）：统一（gvol 单真源）/独立（volr/voln 双槽）
 * 两模式；统一模式下槽 API 退化=gvol，与旧单值行为逐比特一致（需求 R1）。
 */
#include "VolumeMap.h"
#include "VolumeMapLogic.h"
#include <Arduino.h>
#include <Preferences.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/timers.h>

static const uint32_t FLUSH_DELAY_MS = 1500;

static Preferences s_prefs;
static SemaphoreHandle_t s_mutex = NULL;
static TimerHandle_t s_flushTimer = NULL;
static uint8_t s_gvol = 15;   /* 统一真源缓存（init 后=真源） */
static bool s_dirty = false;
static bool s_ready = false;
/* 网收响度 trim（docs/网收响度对齐方案.md §4.2）：volatile——raw 读口（弹窗）与 eff 读口
 * （音频每 tick）均无锁直读（P1-3），写口持锁；独立脏标记，与 gvol 互不阻塞 */
static volatile int8_t s_netTrim = VOLMAP_NET_TRIM_DB;
static bool s_dirtyNet = false;

/* 分源独立控制（方案 §3.1）：模式无锁读口在 eff trim（音频每 tick），volatile 单字节；
 * 双槽+播种标志仅持锁路径读写 */
static volatile uint8_t s_mode = VOLMAP_MODE_UNIFIED;
static bool s_dirtyMode = false;
static uint8_t s_volr = 15;
static uint8_t s_voln = 15;
static bool s_dirtyR = false;
static bool s_dirtyN = false;
static uint8_t s_seeded = 0;
static bool s_dirtySeed = false;

/* 持锁落盘：各键独立置脏独立清脏，任一键写失败只保持自己的脏，不早退不阻塞其他键
 * （互审 P2-1 先例；写序契约=槽→播种标志→模式最后，中断半写安全——方案 §3.1） */
static void flushLocked(void)
{
    if (s_dirty)
    {
        if (s_prefs.putUChar("gvol", s_gvol) != 0)
            s_dirty = false;
    }
    if (s_dirtyNet)
    {
        if (s_prefs.putChar("nettrim", s_netTrim) != 0)
            s_dirtyNet = false;
    }
    if (s_dirtyR)
    {
        if (s_prefs.putUChar("volr", s_volr) != 0)
            s_dirtyR = false;
    }
    if (s_dirtyN)
    {
        if (s_prefs.putUChar("voln", s_voln) != 0)
            s_dirtyN = false;
    }
    if (s_dirtySeed)
    {
        if (s_prefs.putUChar("vsplit", s_seeded) != 0)
            s_dirtySeed = false;
    }
    if (s_dirtyMode) /* vmode 最后落盘（写序契约 §3.1） */
    {
        if (s_prefs.putUChar("vmode", s_mode) != 0)
            s_dirtyMode = false;
    }
}

static void flushTimerCb(TimerHandle_t t)
{
    (void)t;
    if (!s_mutex || !s_ready) return;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) != pdTRUE) return;
    flushLocked();
    xSemaphoreGive(s_mutex);
}

void volmap_init(void)
{
    if (s_mutex && s_ready) return; /* 幂等 */
    if (!s_mutex)
        s_mutex = xSemaphoreCreateMutex();
    if (!s_prefs.begin("volmap", false))
    {
        /* NVS 初始化失败：内存缓存用默认值，写路径全部空转（get 仍可用）；
         * trim/模式必须显式回缺省——静态初值虽已是缺省，此分支防未来初值改动被漏
         * （响度方案互审 P2-1 先例） */
        s_gvol = 15;
        s_netTrim = VOLMAP_NET_TRIM_DB;
        s_mode = VOLMAP_MODE_UNIFIED;
        s_volr = 15;
        s_voln = 15;
        s_seeded = 0;
        s_ready = true;
        return;
    }
    s_flushTimer = xTimerCreate("volmap", pdMS_TO_TICKS(FLUSH_DELAY_MS), pdFALSE, NULL, flushTimerCb);

    if (s_prefs.getUChar("ver", 0) == 1)
    {
        uint8_t v = s_prefs.getUChar("gvol", 15);
        s_gvol = volmap_clamp(v);
    }
    else
    {
        /* 一次性迁移（全局音量方案 §3.7）：以传统收音机旧档为基准（用户已确认）。
         * 顺序=先写 gvol 并回读校验、成功才写 ver=1，防迁移中断半态。
         * radio/vol 缺失（新设备）取默认 30 → 反算 15，即出厂默认，殊途同归。 */
        uint8_t old63 = 30;
        {
            Preferences radioPrefs;
            if (radioPrefs.begin("radio", true)) /* 只读；此刻 radio 任务尚未启动（init 先于 radio_init） */
            {
                old63 = radioPrefs.getUChar("vol", 30);
                radioPrefs.end();
            }
        }
        uint8_t g = volmap_from_radio63(old63);
        s_gvol = g;
        if (s_prefs.putUChar("gvol", g) != 0 && s_prefs.getUChar("gvol", 0xFF) == g)
            s_prefs.putUChar("ver", 1);
    }
    /* 响度 trim 装载（响度对齐方案 §4.2）：键缺失（老存档/新设备）取出厂缺省；ver 不参与
     * 守门，装载后钳位兜底 */
    s_netTrim = volmap_clamp_trim_db(s_prefs.getChar("nettrim", VOLMAP_NET_TRIM_DB));
    /* 分源新键装载（方案 §3.1）：缺键=统一模式（老存档零迁移）；sanitize 沿
     * netradioSpecStyleSanitize 先例（互审 P2-4） */
    uint8_t m = s_prefs.getUChar("vmode", VOLMAP_MODE_UNIFIED);
    s_mode = (m == VOLMAP_MODE_SPLIT) ? VOLMAP_MODE_SPLIT : VOLMAP_MODE_UNIFIED;
    s_volr = volmap_clamp(s_prefs.getUChar("volr", 15));
    s_voln = volmap_clamp(s_prefs.getUChar("voln", 15));
    s_seeded = s_prefs.getUChar("vsplit", 0) != 0 ? 1 : 0;
    /* 半写一致性自愈（方案 §3.1，互审 P1-2）：vmode=1 而 vsplit=0 → 就地补播种置脏，
     * 1.5s 防抖落盘（此刻写路径已可用） */
    uint8_t md = s_mode, sd = s_seeded, vr = s_volr, vn = s_voln;
    if (volmap_reconcile(&md, &sd, s_gvol, s_netTrim, &vr, &vn))
    {
        s_mode = md;
        s_seeded = sd;
        s_volr = vr;
        s_voln = vn;
        s_dirtyR = s_dirtyN = s_dirtySeed = true;
        if (s_flushTimer)
            xTimerReset(s_flushTimer, 0);
    }
    s_ready = true;
}

uint8_t volmap_mode(void)
{
    if (!s_ready) volmap_init();
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(50)) != pdTRUE)
        return s_mode; /* 超时兜底返回缓存（volatile 直读） */
    uint8_t m = s_mode;
    xSemaphoreGive(s_mutex);
    return m;
}

/* 槽位取值（持锁读内联；mode=0 时两槽语义=gvol，方案 §3.2 R1 等价性） */
static uint8_t getRadioLocked(void) { return (s_mode == VOLMAP_MODE_SPLIT) ? s_volr : s_gvol; }
static uint8_t getNetLocked(void) { return (s_mode == VOLMAP_MODE_SPLIT) ? s_voln : s_gvol; }

uint8_t volmap_get_radio(void)
{
    if (!s_ready) volmap_init();
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(50)) != pdTRUE)
        return (s_mode == VOLMAP_MODE_SPLIT) ? s_volr : s_gvol; /* 超时兜底按槽位（互审 P3-2） */
    uint8_t v = getRadioLocked();
    xSemaphoreGive(s_mutex);
    return v;
}

uint8_t volmap_get_net(void)
{
    if (!s_ready) volmap_init();
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(50)) != pdTRUE)
        return (s_mode == VOLMAP_MODE_SPLIT) ? s_voln : s_gvol;
    uint8_t v = getNetLocked();
    xSemaphoreGive(s_mutex);
    return v;
}

/* gvol 写（值未变化不置脏不写=写放大控制，沿旧 setLocked 契约） */
static void setGvolLocked(uint8_t g)
{
    g = volmap_clamp(g);
    if (g == s_gvol) return;
    s_gvol = g;
    s_dirty = true;
    if (s_flushTimer)
        xTimerReset(s_flushTimer, 0); /* 一次性定时器重臂：停手 1.5s 后落盘 */
}

/* 槽写（同写放大契约；split 模式专用，unified 走 gvol） */
static void setSlotLocked(uint8_t *slot, bool *dirty, uint8_t v)
{
    v = volmap_clamp(v);
    if (v == *slot) return;
    *slot = v;
    *dirty = true;
    if (s_flushTimer)
        xTimerReset(s_flushTimer, 0);
}

void volmap_set_mode(uint8_t m)
{
    if (!s_ready) volmap_init();
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) != pdTRUE) return;
    m = (m == VOLMAP_MODE_SPLIT) ? VOLMAP_MODE_SPLIT : VOLMAP_MODE_UNIFIED;
    if (m == s_mode) /* 幂等契约（互审 P3-1）：值未变化不置脏不播种（防 HOLD 连发重复） */
    {
        xSemaphoreGive(s_mutex);
        return;
    }
    if (m == VOLMAP_MODE_SPLIT && s_seeded == 0)
    {
        /* 首拆播种（方案 §3.3，互审 P0-1）：收音机槽等值、网收槽等效响度折算
         * （切换经库内 gain_ramp 平滑防暴音）；写序由 flushLocked 契约保证 */
        s_volr = s_gvol;
        s_voln = volmap_split_seed_net(s_gvol, s_netTrim);
        s_seeded = 1;
        s_dirtyR = s_dirtyN = s_dirtySeed = true;
    }
    s_mode = m;
    s_dirtyMode = true;
    if (s_flushTimer)
        xTimerReset(s_flushTimer, 0);
    xSemaphoreGive(s_mutex);
}

void volmap_notify_radio(uint8_t v)
{
    if (!s_ready) volmap_init();
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) != pdTRUE) return;
    if (s_mode == VOLMAP_MODE_SPLIT)
        setSlotLocked(&s_volr, &s_dirtyR, v);
    else
        setGvolLocked(v); /* 统一模式=旧单值行为逐比特等价（R1） */
    xSemaphoreGive(s_mutex);
}

void volmap_notify_net(uint8_t v)
{
    if (!s_ready) volmap_init();
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) != pdTRUE) return;
    if (s_mode == VOLMAP_MODE_SPLIT)
        setSlotLocked(&s_voln, &s_dirtyN, v);
    else
        setGvolLocked(v);
    xSemaphoreGive(s_mutex);
}

/* ===== 网收响度 trim（docs/网收响度对齐方案.md §4.2；eff 口径见方案 §3.2）===== */

int8_t volmap_net_trim(void)
{
    /* 无锁直读（P1-3）：音频任务/UI 每 tick 调用，不触发 init 不取锁；
     * init 前返回静态缺省值，语义正确（缺省=出厂值） */
    return s_netTrim;
}

float volmap_net_trim_eff_db(void)
{
    /* 无锁：s_mode/s_netTrim 两 volatile 单字节读；撕裂只落"统一=raw/独立=0"两合法态
     * （互审核验第 7 条） */
    return volmap_eff_trim_db(s_mode, (float)s_netTrim);
}

void volmap_set_net_trim(int8_t db)
{
    if (!s_ready) volmap_init();
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) != pdTRUE) return;
    db = volmap_clamp_trim_db(db);
    if (db != s_netTrim) /* 值未变化不置脏不重臂（写放大控制，沿 gvol 先例） */
    {
        s_netTrim = db;
        s_dirtyNet = true;
        if (s_flushTimer)
            xTimerReset(s_flushTimer, 0); /* 停手 1.5s 后与各键一并落盘 */
    }
    xSemaphoreGive(s_mutex);
}

void volmap_flush(void)
{
    if (!s_ready || !s_mutex) return;
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(200)) != pdTRUE) return;
    flushLocked();
    xSemaphoreGive(s_mutex);
}

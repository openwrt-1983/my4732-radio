/* 闹钟收音机实现（docs/闹钟SSB与在线电台目录方案.md §2.2；互审 P0-3/P1-1/P1-3/P2-2/P2-6 已并入）
 * 依赖：Preferences(NVS)、time()、Radio(ring vol)、SleepTimer(deep sleep)。
 * 无 LVGL——UI 感知全走轮询（alarm_ring_active），手势分流在 RadioUI。
 * PC 模拟器走 sim/alarm_stub.cpp 假体——native 全量跑时 LDF 卷入本库，
 * 无 ARDUINO 宏编为空 TU（对齐 OtaAgent/lib_ignore=ConfigStore 分层惯例）。 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "AlarmClock.h"

#if ARDUINO /* ===== 固件侧实现（native/sim 不编） ===== */

#include <Arduino.h>
#include <Preferences.h>
#include <time.h>
#include "VolumeMap.h"
#include "Radio.h"
#include "SleepTimer.h"

static Preferences s_prefs;
static AlarmCfg s_cfg = {};
static bool s_open = false;

/* 响铃运行态 */
static bool s_ringActive = false;
static bool s_fromDeepSleep = false;
static uint32_t s_ringStartMs = 0;   /* 响铃起点（millis） */
static uint32_t s_snoozeUntilMs = 0; /* 兜底贪睡：到点再响（运行时，不深睡） */
static bool s_snoozePending = false;
static bool s_stopRung = false;      /* 防超时自动停与手动停止竞态重复写 */

static uint8_t s_tzReady = 0;        /* setup 早期 setenv TZ 后置 1（P1-4） */

/* ===== 本地时间辅助 ===== */
static bool localNow(uint32_t *epoch, uint32_t *secOfDay, int *wday)
{
    time_t now = time(NULL);
    struct tm tmv;
    if (!localtime_r(&now, &tmv)) return false;
    if (epoch) *epoch = (uint32_t)now;
    if (secOfDay) *secOfDay = (uint32_t)tmv.tm_hour * 3600UL + (uint32_t)tmv.tm_min * 60UL + tmv.tm_sec;
    if (wday) *wday = tmv.tm_wday;
    return true;
}

/* 今天本地 0 点 epoch */
static uint32_t midnightOf(uint32_t nowEpoch, uint32_t secOfDay)
{
    return nowEpoch - secOfDay;
}

/* ===== NVS ===== */
void alarm_init(void)
{
    if (s_open) return;
    if (!s_prefs.begin("alarm", false))
    {
        LOG_PRINTLN("[alarm] NVS open fail");
        return;
    }
    s_open = true;
    uint8_t ver = s_prefs.getUChar("ver", 0);
    if (ver != 1)
    {
        /* 首启/版本迁移：写默认 */
        s_prefs.clear();
        s_prefs.putUChar("ver", 1);
        s_prefs.putUChar("en", 0);
        s_prefs.putUChar("hh", 7);
        s_prefs.putUChar("mm", 0);
        s_prefs.putUChar("days", 0x7F);
        s_prefs.putUChar("vol", 18);
        s_prefs.putUChar("snooze", 1); /* 档位 idx=1（5 分钟） */
        s_prefs.putULong("lastfire", 0);
    }
    s_cfg.en = s_prefs.getUChar("en", 0);
    s_cfg.hh = s_prefs.getUChar("hh", 7);
    s_cfg.mm = s_prefs.getUChar("mm", 0);
    s_cfg.days = s_prefs.getUChar("days", 0x7F);
    s_cfg.vol = s_prefs.getUChar("vol", 18);
    s_cfg.snooze = s_prefs.getUChar("snooze", 1);
    s_cfg.lastFireTs = (uint32_t)s_prefs.getULong("lastfire", 0);
    if (s_cfg.vol > 31) s_cfg.vol = 18;
    if (s_cfg.snooze >= ALARM_SNOOZE_N) s_cfg.snooze = 1;
    LOG_PRINTF("[alarm] init en=%u %02u:%02u days=0x%02X vol=%u snooze=%u last=%lu\n",
                  s_cfg.en, s_cfg.hh, s_cfg.mm, s_cfg.days, s_cfg.vol, s_cfg.snooze,
                  (unsigned long)s_cfg.lastFireTs);
}

bool alarm_get_cfg(AlarmCfg *out)
{
    if (!out) return s_open;
    *out = s_cfg;
    return s_open;
}

void alarm_set_en(bool on)
{
    s_cfg.en = on ? 1 : 0;
    if (s_open) s_prefs.putUChar("en", s_cfg.en);
}
void alarm_set_hhmm(uint8_t hh, uint8_t mm)
{
    if (hh > 23 || mm > 59) return;
    s_cfg.hh = hh;
    s_cfg.mm = mm;
    if (s_open)
    {
        s_prefs.putUChar("hh", hh);
        s_prefs.putUChar("mm", mm);
    }
}
void alarm_set_days(uint8_t days) { s_cfg.days = days; if (s_open) s_prefs.putUChar("days", days); }
void alarm_set_vol(uint8_t vol)
{
    if (vol > 31) vol = 31;
    s_cfg.vol = vol;
    if (s_open) s_prefs.putUChar("vol", vol);
}
void alarm_set_snooze_idx(uint8_t idx)
{
    if (idx >= ALARM_SNOOZE_N) idx = 1;
    s_cfg.snooze = idx;
    if (s_open) s_prefs.putUChar("snooze", idx);
}

/* ===== 臂期计算 ===== */
bool alarm_time_valid_now(void)
{
    uint32_t epoch, secOfDay;
    int wday;
    if (!localNow(&epoch, &secOfDay, &wday)) return false;
    return alarmTimeValid(epoch, s_tzReady);
}

uint32_t alarm_arm_calc(void)
{
    if (!s_cfg.en) return 0;
    uint32_t epoch, secOfDay;
    int wday;
    if (!localNow(&epoch, &secOfDay, &wday)) return 0;
    uint32_t next = alarmNextTrigger(s_cfg.hh, s_cfg.mm, s_cfg.days,
                                     midnightOf(epoch, secOfDay), secOfDay, wday,
                                     s_tzReady, s_cfg.lastFireTs);
    if (next == 0) return 0;
    uint32_t now = epoch;
    return (next > now) ? (next - now) : 0;
}

/* ===== 响铃态机 ===== */
static void ringBegin(bool fromDeepSleep)
{
    if (s_ringActive) return;
    s_ringActive = true;
    s_fromDeepSleep = fromDeepSleep;
    s_stopRung = false;
    s_ringStartMs = millis();
    /* 写触发标记（P0-3：时刻比较用；贪睡重臂靠 next>last+60 放行） */
    uint32_t epoch, secOfDay;
    int wday;
    if (localNow(&epoch, &secOfDay, &wday))
    {
        s_cfg.lastFireTs = epoch;
        if (s_open) s_prefs.putULong("lastfire", epoch);
    }
    LOG_PRINTF("[alarm] ring begin (deep=%d)\n", (int)fromDeepSleep);
}

void alarm_boot_wakeup(void)
{
    /* TIMER 唤醒即视为闹钟触发（timer 仅在闹钟臂上时启用，P2-2 disable 分支兜底） */
    ringBegin(true);
}

bool alarm_ring_active(void) { return s_ringActive; }
bool alarm_from_deep_sleep(void) { return s_ringActive && s_fromDeepSleep; }

void alarm_ring_stop(void)
{
    if (!s_ringActive || s_stopRung) return;
    s_stopRung = true;
    s_ringActive = false;
    s_snoozePending = false;
    radio_cmd_ring_vol(-1); /* ring 覆盖撤销 → 恢复 volmap 真源（P1-1） */
    LOG_PRINTLN("[alarm] ring stop");
}

void alarm_ring_snooze(void)
{
    if (!s_ringActive) return;
    uint8_t minutes = alarmSnoozeMinAt(s_cfg.snooze);
    s_ringActive = false;
    radio_cmd_ring_vol(-1);
    if (s_fromDeepSleep)
    {
        /* 深睡来路：重入深睡 timer 贪睡（P1-3 门内；失败由 SleepTimer 拒绝→保持开机，5s 后由兜底 tick 再试） */
        LOG_PRINTF("[alarm] snooze -> deep sleep %umin\n", minutes);
        sleep_timer_deep_sleep_after((uint32_t)minutes * 60UL);
        return;
    }
    /* 兜底来路：运行时贪睡（不深睡不打断使用） */
    s_snoozePending = true;
    s_snoozeUntilMs = millis() + (uint32_t)minutes * 60000UL;
    LOG_PRINTF("[alarm] snooze (runtime) %umin\n", minutes);
}

/* 兜底触发判定：开机态到点（P2-6） */
static void bootTickCheck(uint32_t nowMs)
{
    if (!s_cfg.en || s_ringActive || s_snoozePending) return;
    uint32_t epoch, secOfDay;
    int wday;
    if (!localNow(&epoch, &secOfDay, &wday)) return;
    if (!alarmTimeValid(epoch, s_tzReady)) return;
    uint32_t targetHm = (uint32_t)s_cfg.hh * 3600UL + (uint32_t)s_cfg.mm * 60UL;
    /* 本分钟内且该时刻未触发过（60s 窗口防重复触发） */
    if (secOfDay >= targetHm && secOfDay < targetHm + 60 &&
        (s_cfg.lastFireTs == 0 || epoch > s_cfg.lastFireTs + 60))
    {
        LOG_PRINTLN("[alarm] boot-tick ring");
        ringBegin(false);
        (void)nowMs;
    }
}

void alarm_sys_tick(void)
{
    uint32_t nowMs = millis();

    /* 兜底贪睡到点再响 */
    if (s_snoozePending && !s_ringActive && (int32_t)(nowMs - s_snoozeUntilMs) >= 0)
    {
        s_snoozePending = false;
        ringBegin(false);
    }

    bootTickCheck(nowMs);

    if (!s_ringActive) return;

    /* 音量斜坡（P1-1：独立 ring 通道不进 volmap；步进 1s < 1.5s 防抖窗） */
    uint32_t el = (nowMs - s_ringStartMs) / 1000UL;
    uint32_t ramp = s_fromDeepSleep ? ALARM_RING_RAMP_SEC : 10; /* 贪睡轮/兜底 10s 渐强（P2-12b） */
    int lvl = (int)((uint32_t)s_cfg.vol * (el < ramp ? el : ramp) / ramp);
    radio_cmd_ring_vol(lvl);

    /* 超时自动停（P0-3 修订：不写"今日不再"——臂期由 lastFireTs 时刻比较天然放行跨日） */
    if (el >= ALARM_RING_MAX_SEC)
    {
        LOG_PRINTLN("[alarm] ring timeout -> auto stop");
        bool wasDeep = s_fromDeepSleep;
        alarm_ring_stop();
        if (wasDeep)
            sleep_timer_deep_sleep_after(alarm_arm_calc()); /* 回深睡（次日闹钟仍臂上） */
    }
}

/* TZ 就绪标记（main.cpp setup 早期 setenv TZ 后调用） */
void alarm_tz_ready(void) { s_tzReady = 1; }

#endif /* ARDUINO */

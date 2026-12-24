/* sim 闹钟/在线目录假体（docs/闹钟SSB与在线电台目录方案.md §2/§3）
 * AlarmClock.cpp/RbSync.cpp 依赖 Arduino（Preferences/HTTPClient）不入 sim 编译，
 * 本 stub 提供同签名 API；响铃态经 uiSimSetAlarmRing 注入供场景出图。 */
#include "AlarmClock.h"
#include "RbSync.h"
#include <cstdio>

static AlarmCfg g_alarm = {0, 7, 0, 0x7F, 18, 1, 0};
static bool g_ring = false;
static bool g_fromDeep = false;
static bool g_rbPending = false;

extern "C" void uiSimSetAlarmRing(bool on)
{
    g_ring = on;
    if (on) g_fromDeep = true;
}

extern "C" void uiSimSetAlarmCfg(uint8_t en, uint8_t hh, uint8_t mm, uint8_t vol)
{
    g_alarm.en = en;
    g_alarm.hh = hh;
    g_alarm.mm = mm;
    g_alarm.vol = vol;
}

void alarm_init(void) {}
void alarm_tz_ready(void) {}
void alarm_boot_wakeup(void) { g_ring = true; g_fromDeep = true; }
bool alarm_get_cfg(AlarmCfg *out)
{
    if (out) *out = g_alarm;
    return true;
}
void alarm_set_en(bool on) { g_alarm.en = on ? 1 : 0; }
void alarm_set_hhmm(uint8_t hh, uint8_t mm) { g_alarm.hh = hh; g_alarm.mm = mm; }
void alarm_set_days(uint8_t days) { g_alarm.days = days; }
void alarm_set_vol(uint8_t vol) { g_alarm.vol = vol; }
void alarm_set_snooze_idx(uint8_t idx) { g_alarm.snooze = idx; }
uint32_t alarm_arm_calc(void) { return 0; }
bool alarm_time_valid_now(void) { return true; }
bool alarm_ring_active(void) { return g_ring; }
bool alarm_from_deep_sleep(void) { return g_ring && g_fromDeep; }
void alarm_ring_stop(void) { g_ring = false; }
void alarm_ring_snooze(void) { g_ring = false; } /* sim 不真深睡，即视为响应 */
void alarm_sys_tick(void) {}

bool rb_sync_once(void) { return false; }
bool rb_get_dir_url(char *buf, size_t cap)
{
  if (!buf || cap == 0) return false;
  buf[0] = 0;
  return false; /* sim：未配置（跟随态） */
}
bool rb_set_dir_url(const char *url) { (void)url; return true; }
void rb_sync_request(void) { g_rbPending = true; }
bool rb_sync_pending(void) { return g_rbPending; }
bool rb_sync_info(char *verOut, int verCap, int *countOut, bool *lastOkOut)
{
    if (verOut && verCap > 0)
        snprintf(verOut, verCap, "%s", g_rbPending ? "" : "20261002");
    if (countOut)
        *countOut = g_rbPending ? 0 : 240;
    if (lastOkOut)
        *lastOkOut = true;
    return true;
}

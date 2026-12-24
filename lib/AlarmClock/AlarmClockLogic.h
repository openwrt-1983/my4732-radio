/* 闹钟纯逻辑（docs/闹钟SSB与在线电台目录方案.md §2.2）——无依赖，native/sim 可测。
 * 天数掩码：bit0=周日 … bit6=周六（struct tm tm_wday 口径）；0=仅一次（触发即 en=0）。
 * lastFireTs 守卫（互审 P0-3）：时刻比较而非日期比较——"每天"跨日有效。
 * 时区无关性：midnight/nowSecOfDay 由运行层用 localtime 拆好传入，本层不做 TZ 假设。 */
#pragma once
#include <stdint.h>

#define ALARM_RING_MAX_SEC 600  /* 响铃无人管自动停（10 分钟） */
#define ALARM_RING_RAMP_SEC 30  /* 音量渐强时长 */
#define ALARM_SNOOZE_N 3        /* 贪睡档位数 */

typedef struct AlarmCfg
{
    uint8_t en;      /* 总开关 */
    uint8_t hh;      /* 0~23 */
    uint8_t mm;      /* 0~59 */
    uint8_t days;    /* 7 位掩码（0x7F=每天）/ 0=仅一次 */
    uint8_t vol;     /* 响铃目标音量 0~31 */
    uint8_t snooze;  /* 贪睡分钟（档位表 {1,5,10}） */
    uint32_t lastFireTs; /* 上次实际触发时刻（epoch 秒；0=从未） */
} AlarmCfg;

static const uint8_t ALARM_SNOOZE_MIN[ALARM_SNOOZE_N] = {1, 5, 10};

/* 计算下次触发时刻（epoch 秒）。
 * midnightEpoch：今天本地 0 点的 epoch（运行层 localtime 拆算）；
 * nowSecOfDay：当前本地时刻的当日已过秒；nowWday：今天星期（0=周日）；
 * tzReady：时区已显式设置。
 * 返回 0 = 不臂（tz 未设 / 掩码 7 天内无命中 / next<=lastFireTs+60）。 */
uint32_t alarmNextTrigger(uint8_t hh, uint8_t mm, uint8_t days,
                          uint32_t midnightEpoch, uint32_t nowSecOfDay, int nowWday,
                          uint8_t tzReady, uint32_t lastFireTs);

/* 时间有效性（P1-4）：epoch 在合理区间（2019-01-01 ~ 2099-12-31）且 TZ 已设置 */
bool alarmTimeValid(uint32_t nowEpoch, uint8_t tzReady);

/* 贪睡档位取值（idx 越界回 1=5 分钟） */
uint8_t alarmSnoozeMinAt(uint8_t idx);

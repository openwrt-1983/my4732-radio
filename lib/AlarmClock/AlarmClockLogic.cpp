/* 闹钟纯逻辑实现（docs/闹钟SSB与在线电台目录方案.md §2.2） */
#include "AlarmClockLogic.h"

static const uint32_t DAY_SEC = 86400UL;
/* 2019-01-01 00:00:00 UTC = 1546300800；2099-12-31 ≈ 4102444800（与天气 timeValidNow 同量级口径） */
static const uint32_t EPOCH_MIN = 1546300800UL;
static const uint32_t EPOCH_MAX = 4102444800UL;

bool alarmTimeValid(uint32_t nowEpoch, uint8_t tzReady)
{
    return tzReady != 0 && nowEpoch >= EPOCH_MIN && nowEpoch <= EPOCH_MAX;
}

static uint32_t atHm(uint32_t midnightEpoch, uint8_t hh, uint8_t mm)
{
    return midnightEpoch + (uint32_t)hh * 3600UL + (uint32_t)mm * 60UL;
}

uint32_t alarmNextTrigger(uint8_t hh, uint8_t mm, uint8_t days,
                          uint32_t midnightEpoch, uint32_t nowSecOfDay, int nowWday,
                          uint8_t tzReady, uint32_t lastFireTs)
{
    if (hh > 23 || mm > 59) return 0;
    if (!alarmTimeValid(midnightEpoch + nowSecOfDay, tzReady)) return 0;

    uint32_t targetHm = (uint32_t)hh * 3600UL + (uint32_t)mm * 60UL;

    if (days == 0)
    { /* 仅一次：今天未过用今天，已过用明天（en 清零由触发路径负责） */
        uint32_t next = atHm(midnightEpoch, hh, mm) + (nowSecOfDay >= targetHm ? DAY_SEC : 0);
        if (lastFireTs != 0 && next <= lastFireTs + 60) return 0;
        return next;
    }

    /* 掩码模式：从今天起 7 天内找第一个 (days>>wday)&1 且时刻未过的日子 */
    for (int i = 0; i < 7; i++)
    {
        int wd = (nowWday + i) % 7;
        if (!((days >> wd) & 1)) continue;
        if (i == 0 && nowSecOfDay >= targetHm) continue; /* 今天已过点 */
        uint32_t next = atHm(midnightEpoch, hh, mm) + (uint32_t)i * DAY_SEC;
        if (lastFireTs != 0 && next <= lastFireTs + 60) continue; /* 该时刻已触发过（P0-3） */
        return next;
    }
    return 0;
}

uint8_t alarmSnoozeMinAt(uint8_t idx)
{
    return ALARM_SNOOZE_MIN[idx < ALARM_SNOOZE_N ? idx : 1];
}

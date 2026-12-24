/**
 * @file Battery.cpp 电池采样适配层（16 连采均值+分压还原 → BatteryLogic 状态机 + NVS 锚点仓）
 *
 * 全部可测逻辑在 BatteryLogic.h（docs/电池电量自校准方案.md v1.2：21 点曲线查表 +
 * 满充锚点自学习，互审 2 轮）。本文件只做三件事：
 *   1) ADC 采样与还原：core3 起用 eFuse 校准的 analogReadMilliVolts()（esp_adc_cal 旧
 *      组件与 IDF5 新 ADC 驱动互斥，boot 即 abort，2026-09-28 迁移）；板载分压实测非
 *      精确 1/2，系数 1907/1000（2026-09-26 按 TP4056 恒压 4.2V 单点标定）；
 *   2) NVS 锚点仓：namespace "bat" 键 full（u16 mV），battery_init 读回并钳位
 *      （异常值回默认 4200，防比例校正除零/曲线失真，方案 §3.5）；学习事件按
 *      ≥15mV 才写盘（防写放大），写后下次上电生效（本会话不改比例因子）；
 *   3) 500ms 节拍推进状态机（main.cpp bat_timer_cb）。
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "Battery.h"
#include <Arduino.h>
#include <Preferences.h>
#include "Pins.h"
#include "BatteryLogic.h"

static bool s_ready = false;
static uint32_t s_mv = 0;
static Batlg s_L;
static Preferences s_prefs;
static bool s_prefsOk = false;
static uint16_t s_fullNvs = BATLG_FULL_DEF; /* NVS 现值镜像（写盘对比） */

void battery_init(void)
{
    analogSetPinAttenuation(PIN_BAT_VOLT, ADC_11db); /* 0~3.3V 量程（官方同款 11dB） */

    uint16_t full = BATLG_FULL_DEF;
    s_prefsOk = s_prefs.begin("bat", true);
    if (s_prefsOk)
    {
        uint16_t v = s_prefs.getUShort("full", BATLG_FULL_DEF);
        s_prefs.end();
        if (v >= BATLG_FULL_MIN && v <= BATLG_FULL_MAX)
        {
            full = v;
            s_fullNvs = v;
        }
        /* 域外值按无键处理（begin 失败同路径，仅跳过读写不降级） */
    }
    batlg_reset(&s_L, full);
    s_ready = true;
}

void battery_sample(void)
{
    if (!s_ready) return;
    uint32_t mv = 0;
    for (int i = 0; i < 16; i++)
        mv += analogReadMilliVolts(PIN_BAT_VOLT); /* core3：eFuse 校准直接出 mV */
    uint32_t avg = mv / 16;
    /* 分压还原：×2.000（板载分压理论比；2026-10-09 用户 14 点万用表实测标定，
     * 干净点比例 1.98~2.05 聚 2.0——旧系数 1.907 系 2026-09-26"USB 在位满压"单点
     * 标定混入悬浮效应的污染值，导致显示电压低估 4.1~7%、充电阈值判入与锚点学习
     * 在真机从未触发；方案 docs/电池电量自校准方案.md §10） */
    s_mv = avg * 2;

    uint16_t learned = batlg_tick(&s_L, s_mv);
    if (learned != 0 && s_prefsOk)
    {
        int32_t d = (int32_t)learned - (int32_t)s_fullNvs;
        if (d < 0) d = -d;
        if (d >= BATLG_WRITE_MV)
        {
            if (s_prefs.begin("bat", false))
            {
                s_prefs.putUShort("full", learned);
                s_prefs.end();
            }
            s_fullNvs = learned;
            LOG_PRINTF("[BAT] 学习满充锚点 %u mV（下次上电生效）\n", learned);
        }
    }
}

uint32_t battery_mv(void) { return s_mv; }

int32_t battery_pct(void) { return batlg_pct(&s_L); }

/* 未接电池判定（USB 供电悬浮电压）：校正后悬浮实读 ≈4293mV（4500×0.954），
 * 阈值取 4250 与充电恒压段（≤4240）拉开 */
bool battery_on_usb(void) { return s_mv > BATLG_USB_MV; }

bool battery_charging(void) { return s_L.charging; }

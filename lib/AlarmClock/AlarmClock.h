/* 闹钟收音机（docs/闹钟SSB与在线电台目录方案.md §2.2）
 * 职责：NVS "alarm" 存储 + 触发臂期计算 + 响铃态机（渐强/贪睡/停止）。
 * 依赖方向：AlarmClock → Radio(ring vol)/SleepTimer(深睡)；UI 侧经轮询/手势分流（无回调环）。
 * 响铃两种来路：深睡 timer 唤醒（g_alarmBoot，贪睡=重深睡）/ 开机态兜底 tick
 * （贪睡=运行时定时器，不打断使用——横幅在收音机页可见，方案 §2.2.4）。 */
#pragma once
#include <stdint.h>
#include "AlarmClockLogic.h"

/* ===== 生命周期 ===== */
void alarm_init(void);       /* NVS 读入（main.cpp setup，晚于 configStore） */
void alarm_tz_ready(void);   /* setup 早期 setenv("TZ")+tzset 后调用（P1-4 时区有效性） */
void alarm_boot_wakeup(void); /* setup 判定 TIMER 唤醒后调用：标记闹钟来路并进入响铃态 */

/* ===== 设置（SettingsUI 用；写 NVS 即时提交） ===== */
bool alarm_get_cfg(AlarmCfg *out);
void alarm_set_en(bool on);       /* 开启时时间无效由 SettingsUI 先校验拒绝 */
void alarm_set_hhmm(uint8_t hh, uint8_t mm);
void alarm_set_days(uint8_t days);
void alarm_set_vol(uint8_t vol);  /* 0~31 */
void alarm_set_snooze_idx(uint8_t idx);

/* ===== 臂期（SleepTimer 深睡入口调用；radio 任务外的轻量 time 读） =====
 * 返回下次触发秒数；0=不臂（时间无效/已触发过/未开启）。 */
uint32_t alarm_arm_calc(void);

/* 系统时间+时区是否有效（设置页开启闹钟前校验用，P1-4） */
bool alarm_time_valid_now(void);

/* ===== 响铃态（RadioUI 轮询 + 手势分流；AlarmClock 内部 tick 驱动） ===== */
bool alarm_ring_active(void);
bool alarm_from_deep_sleep(void); /* 本次响铃来路：深睡 timer 唤醒（贪睡=重深睡） */
void alarm_ring_stop(void);       /* 停止：清响铃态 + ring vol 撤销 */
void alarm_ring_snooze(void);     /* 贪睡：深睡来路=deep_sleep_after(300)；兜底=运行时再响 */
void alarm_sys_tick(void);        /* 1s 级：兜底到点检查 + 响铃斜坡推进 + 超时自动停 */

/* 开机态兜底由 main.cpp 建 1s lv_timer 调 alarm_sys_tick() */

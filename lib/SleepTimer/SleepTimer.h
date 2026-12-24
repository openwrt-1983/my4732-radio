/**
 * @file SleepTimer.h
 * @brief 定时休眠（sleep timer）：N 小时后整机深度休眠，拨轮按压/BOOT 键唤醒重新开机
 *
 * 语义（方案 §3.3，用户已确认深度休眠）：
 *   - 「N 小时休眠」= 从选择时刻倒计时 N 小时，到点走 prepareForSleep 屏障后断电深睡；
 *   - 「取消休眠」= 解除倒计时（默认态）；倒计时不持久化（重启回未设态）；
 *   - 屏障（§3.3.1）：停网收流（轮询 NP_IDLE）→ 收配网会话（轮询 WPROV_IDLE）→
 *     静音收音机 → volmap_flush 落盘；任一步超时取消本次休眠（连续 3 次失败自动取消）；
 *   - 断电序（§3.3.2）：硬件 MUTE 拉高 → 功放/DAC/电源轨拉低 → 背光灭 →
 *     RTC pad hold 钉电平 → ext1（PIN_BTN_1|PIN_ENC_PUSH，ANY_LOW）唤醒 → esp_deep_sleep_start；
 *   - 唤醒恢复：main.cpp setup 最顶部按唤醒原因释放全部 hold（先于 POWER_ON 拉高）。
 * PC 模拟：本 .cpp 不入 sim 编译，sim/radio_stub.cpp 提供同签名 stub。
 */
#pragma once
#include <stdint.h>

void sleep_timer_init(void);                     /* main setup 调（清零态） */
void sleep_timer_set_minutes(uint16_t minutes);  /* 0=取消；否则 armed（锚点=当下） */
void sleep_timer_cancel(void);
bool sleep_timer_armed(void);
uint16_t sleep_timer_minutes(void);              /* 当前档位原值（0=未设；星标用，勿靠剩余秒数反推） */
uint32_t sleep_timer_remaining_sec(void);        /* 剩余秒（向上取整；未设返回 0） */
void sleep_timer_tick(void);                     /* main loop 调（brightness_autooff_tick 邻位） */

/* 统一深睡入口（方案 §2.2.2，互审 P1-3/P2-1）：闹钟贪睡/超时回睡与定时休眠共用。
 * ota_busy 或屏障进行中拒绝（返回 false，调用方重试/保持现状）；否则走完整屏障 +
 * 断电序，timerSec>0 时臂 esp_sleep_enable_timer_wakeup（与 ext1 共存），==0 时显式
 * disable timer 源（清残留目标防意外开机，P2-2）。成功不返回（深睡）。 */
bool sleep_timer_deep_sleep_after(uint32_t timerSec);

/* 状态事件流（互审 P1-3：屏障超时重试/连续失败自动取消对用户可见）。
 * seq 变化 = 有新事件；text 为中文短文案（toast 用，须在字体子集内）。
 * 同在 main loop 上下文产生与消费（UI 轮询），无跨线程问题 */
uint32_t sleep_timer_event_seq(void);
const char *sleep_timer_event_text(void);

/* 调试接口（仅串口钩子 'Y'/'Z' 调用，生产 UI 不触碰） */
void sleep_timer_debug_set_seconds(uint16_t seconds); /* 秒级短档（>0 归整为分钟档≥1） */
void sleep_timer_debug_enter_now(void);               /* 立即走屏障+休眠 */

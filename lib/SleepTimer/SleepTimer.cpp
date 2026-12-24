/**
 * @file SleepTimer.cpp
 * @brief 定时休眠实现：到点屏障（异步命令等确认）→ 断电序 + pad hold → ext1 深睡
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "SleepTimer.h"
#include "SleepTimerLogic.h"
#include <Arduino.h>
#include "Pins.h"
#include "Radio.h"
#include "NetRadio.h"
#include "WifiProv.h"
#include "VolumeMap.h"
#include "Brightness.h"
#include "OtaAgent.h"   /* deep_sleep_after 的 ota_busy 门（互审 P1-3） */
#include "AlarmClock.h" /* 定时休眠到点挂闹钟臂期（alarm_arm_calc；头层面无环） */
#include <esp_sleep.h>
#include <driver/rtc_io.h>
#include <freertos/FreeRTOS.h> /* portMUX（远程控制并发防线） */
#include <lvgl.h> /* 屏障期让步刷新（barrierDelay 内 lv_timer_handler，互审 P2-10） */

/* ===== 运行态 ===== */
static bool s_armed = false;
static uint16_t s_minutes = 0; /* 0=未设 */
static uint32_t s_startMs = 0;
static uint8_t s_barrierFails = 0; /* 连续屏障失败计数（≥3 自动取消，防 toast 循环） */
static bool s_inBarrier = false;   /* 屏障进行中（tick 重入保护） */
/* 远程控制并发防线（docs/远程控制方案.md §5.3）：rcTask 写 set_minutes/cancel 与
 * main loop tick/remaining 读并发——短临界段自旋锁（互审 P2-4 收口） */
static portMUX_TYPE s_mu = portMUX_INITIALIZER_UNLOCKED;

/* 状态事件流（互审 P1-3）：产生与消费均在 main loop 上下文，无并发 */
static volatile uint32_t s_evtSeq = 0;
static char s_evtText[32] = "";
static void pushEvent(const char *txt)
{
    snprintf(s_evtText, sizeof(s_evtText), "%s", txt);
    s_evtSeq++;
}

uint32_t sleep_timer_event_seq(void) { return s_evtSeq; }
const char *sleep_timer_event_text(void) { return s_evtText; }

/* ===== 屏障（方案 §3.3.1：已投递 ≠ 已完成，逐项等确认；超时取消本次休眠） ===== */

/* 屏障期让步刷新（互审 P2-10）：等待轮询里继续跑 lv_timer_handler，
 * 主循环不冻结（此处在 loop() 的 sleep_timer_tick 内，lv_timer_handler 未在执行，可重入调用） */
static void barrierDelay(uint32_t ms)
{
    uint32_t t0 = millis();
    while (millis() - t0 < ms)
    {
        lv_timer_handler();
        delay(10);
    }
}

/* 等网收停流：playState==NP_IDLE */
static bool barrierNetIdle(uint32_t timeoutMs)
{
    NetRadioStatus st;
    netradio_get_status(&st);
    if (st.playState == NP_IDLE) return true;
    netradio_cmd_stop();
    uint32_t t0 = millis();
    while (millis() - t0 < timeoutMs)
    {
        barrierDelay(20);
        netradio_get_status(&st);
        if (st.playState == NP_IDLE) return true;
    }
    LOG_PRINTLN("[SLEEP] barrier timeout: netradio idle");
    return false;
}

/* 等配网会话收尾（复用 NetRadioUI netCreate 范式：stop+轮询 IDLE） */
static bool barrierProvIdle(uint32_t timeoutMs)
{
    WifiProvSnap snap;
    wifiProvPoll(&snap);
    if (snap.phase == WPROV_IDLE) return true;
    wifiProvStop();
    uint32_t t0 = millis();
    while (millis() - t0 < timeoutMs)
    {
        barrierDelay(20);
        wifiProvPoll(&snap);
        if (snap.phase == WPROV_IDLE) return true;
    }
    LOG_PRINTLN("[SLEEP] barrier timeout: wprov idle");
    return false;
}

static bool prepareForSleep(void)
{
    s_inBarrier = true;
    bool ok = barrierNetIdle(2000);
    if (ok) ok = barrierProvIdle(3000);
    /* 静音收音机 + 两台落盘兜底（RCMD_MUTE 无 pageActive 校验，非收音机页也会执行；
     * 物理静音另有断电序兜底：功放/电源轨断电） */
    if (ok)
    {
        radio_cmd_mute(true);
        volmap_flush();      /* 音量真源强制落盘（§3.7.1 防抖窗口外的兜底） */
        netradio_cmd_flush(); /* 网收台位记忆强制落盘（互审 P2-9） */
        /* §17.15：退页保关联窗立即释放（互审 F 定稿：保留 stop，追加 FORCE；
         * 深睡断电兜底，命令未被消费也无害） */
        netradio_wifi_release_request();
        barrierDelay(250); /* 命令队列/软定时器消化窗口 */
    }
    s_inBarrier = false;
    return ok;
}

/* ===== 断电序 + pad hold（方案 §3.3.2） =====
 * deep sleep 中普通 digitalWrite 会回高阻，断电脚必须 RTC pad hold 钉住；
 * 10/14/15 均 RTC IO（≤21）走 rtc_gpio_*；GPIO38 背光非 RTC 走
 * gpio_hold_en + gpio_deep_sleep_hold_en。唤醒侧释放见 main.cpp setup 顶部。
 * GPIO3（SI4732_MUTE）**不做 hold**（互审 P2-7）：它是 S3 的 JTAG 源选择 strapping，
 * 深睡钉高会被唤醒复位重新采样 → 内部 USB-Serial/JTAG 失联（COM3 烧录工作流不可接受）；
 * 功放/收音机电源轨已断，MUTE 悬空无副作用。 */
static void enterDeepSleep(uint32_t timerSec)
{
    LOG_PRINTF("[SLEEP] enter deep sleep (timer=%lus)\n", (unsigned long)timerSec);

    /* 1) 物理静音/断电（MUTE 脚高=静音，运行态临时拉高；功放随轨断电，无需 hold） */
    digitalWrite(PIN_SYS_MUTE, HIGH);
    const gpio_num_t powerPins[] = {(gpio_num_t)PIN_AMP_EN, (gpio_num_t)PIN_PCM5102_EN,
                                    (gpio_num_t)PIN_RADIO_EN};
    for (gpio_num_t p : powerPins)
    {
        rtc_gpio_init(p);
        rtc_gpio_set_direction(p, RTC_GPIO_MODE_OUTPUT_ONLY);
        rtc_gpio_set_level(p, 0);
        rtc_gpio_pullup_dis(p);
        rtc_gpio_pulldown_dis(p);
    }

    /* 2) 背光灭（LEDC 输出深睡即停，改数字输出拉低再 hold）。
     *    走 brightness_apply 喉咙（§11.2：收口+顺带清渐变/三态防状态泄漏；
     *    apply 写 s_pct=0 的副作用由 ext1 失败回退链的 brightness_init 重载兜底，
     *    勿改回 ledcWrite 直写） */
    brightness_apply(0);
    ledcDetach(PIN_LCD_BL);
    pinMode(PIN_LCD_BL, OUTPUT);
    digitalWrite(PIN_LCD_BL, LOW);
    gpio_hold_en((gpio_num_t)PIN_LCD_BL);
    gpio_deep_sleep_hold_en();

    /* 3) RTC pad hold 钉住断电电平（深睡期间保持，防回高阻漏电/误上电）；
     *    GPIO3 不 hold（strapping，见函数头注释） */
    for (gpio_num_t p : powerPins)
    {
        rtc_gpio_set_level(p, 0);
        rtc_gpio_hold_en(p);
    }

    /* 4) 唤醒源：拨轮按压 / BOOT 键（低有效+内部上拉），ANY_LOW；A/B 相不入掩码 */
    const gpio_num_t wakePins[] = {(gpio_num_t)PIN_BTN_1, (gpio_num_t)PIN_ENC_PUSH};
    uint64_t mask = 0;
    for (gpio_num_t p : wakePins)
    {
        rtc_gpio_init(p);
        rtc_gpio_set_direction(p, RTC_GPIO_MODE_INPUT_ONLY);
        rtc_gpio_pullup_en(p);
        rtc_gpio_pulldown_dis(p);
        mask |= (1ULL << p);
    }
    esp_err_t err = esp_sleep_enable_ext1_wakeup_io(mask, ESP_EXT1_WAKEUP_ANY_LOW);
    if (err == ESP_OK)
    {
        /* timer 唤醒源（P2-2）：臂则设定目标；不臂则显式清除残留（防旧目标意外开机） */
        if (timerSec > 0)
            esp_sleep_enable_timer_wakeup((uint64_t)timerSec * 1000000ULL);
        else
            esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    }
    if (err != ESP_OK)
    {
        /* 唤醒源配置失败：完整回退（互审 P2-6）——逐脚 hold_dis + rtc deinit 回普通
         * GPIO，恢复电源轨工作电平（POWER_ON/PCM5102_EN 高、AMP_EN 低=Radio 惯例）、
         * MUTE 回低（Pins.h：初始化后保持低），重挂 LEDC 并恢复记忆亮度 */
        LOG_PRINTF("[SLEEP] ext1 config fail: %d, abort\n", (int)err);
        for (gpio_num_t p : powerPins)
        {
            rtc_gpio_hold_dis(p);
            rtc_gpio_deinit(p);
        }
        for (gpio_num_t p : wakePins)
            rtc_gpio_deinit(p);
        gpio_hold_dis((gpio_num_t)PIN_LCD_BL);
        gpio_deep_sleep_hold_dis();
        if (!radio_extmute_mute_held()) /* 统一谓词（互审 P2）：重启回退态两窗天然为零，
                                           谓词恒真——防御未来时序变化 */
            digitalWrite(PIN_SYS_MUTE, LOW);
        pinMode(PIN_RADIO_EN, OUTPUT);
        digitalWrite(PIN_RADIO_EN, HIGH);
        pinMode(PIN_PCM5102_EN, OUTPUT);
        digitalWrite(PIN_PCM5102_EN, LOW); /* 附录 F 会话化：回退=无会话低功耗态（起播链拉高时自带 100ms 稳定窗） */
        pinMode(PIN_AMP_EN, OUTPUT);
        digitalWrite(PIN_AMP_EN, LOW); /* 功放闸门单一 owner 在 Radio，保持非收音机页惯例 */
        brightness_init();             /* 重新附着 LEDC（前面 ledcDetach 过）并恢复 NVS 亮度 */
        brightness_apply(brightness_get());
        return;
    }
    esp_deep_sleep_start(); /* 唤醒=复位重启（main setup 顶部先释放 hold） */
}

/* ===== 公开 API ===== */
void sleep_timer_init(void)
{
    s_armed = false;
    s_minutes = 0;
    s_barrierFails = 0;
    s_inBarrier = false;
}

void sleep_timer_set_minutes(uint16_t minutes)
{
    if (minutes == 0)
    {
        sleep_timer_cancel();
        return;
    }
    portENTER_CRITICAL(&s_mu);
    s_armed = true;
    s_minutes = minutes;
    s_startMs = millis();
    s_barrierFails = 0;
    portEXIT_CRITICAL(&s_mu);
    LOG_PRINTF("[SLEEP] armed: %u min\n", (unsigned)minutes);
}

void sleep_timer_cancel(void)
{
    bool was = false;
    portENTER_CRITICAL(&s_mu);
    was = s_armed;
    s_armed = false;
    s_minutes = 0;
    s_barrierFails = 0;
    portEXIT_CRITICAL(&s_mu);
    if (was) LOG_PRINTLN("[SLEEP] cancelled");
}

bool sleep_timer_armed(void)
{
    portENTER_CRITICAL(&s_mu);
    bool a = s_armed;
    portEXIT_CRITICAL(&s_mu);
    return a;
}
uint16_t sleep_timer_minutes(void)
{
    portENTER_CRITICAL(&s_mu);
    uint16_t m = s_minutes;
    portEXIT_CRITICAL(&s_mu);
    return m;
}

uint32_t sleep_timer_remaining_sec(void)
{
    bool armed;
    uint16_t min;
    uint32_t start;
    portENTER_CRITICAL(&s_mu);
    armed = s_armed;
    min = s_minutes;
    start = s_startMs;
    portEXIT_CRITICAL(&s_mu);
    if (!armed || min == 0) return 0;
    uint32_t elapsed = millis() - start;
    uint32_t total = (uint32_t)min * 60000u;
    if (elapsed >= total) return 0;
    return (total - elapsed + 999u) / 1000u; /* 向上取整 */
}

void sleep_timer_tick(void)
{
    bool armed;
    uint16_t min;
    uint32_t start;
    portENTER_CRITICAL(&s_mu);
    armed = s_armed;
    min = s_minutes;
    start = s_startMs;
    portEXIT_CRITICAL(&s_mu);
    if (!armed || s_inBarrier) return;
    if (!sleep_should_fire(armed, start, millis(), min)) return;
    if (prepareForSleep())
    {
        enterDeepSleep(alarm_arm_calc()); /* 成功不返回；闹钟臂期随本次深睡挂上 */
        return;
    }
    /* 屏障超时：取消本次到点，重臂锚点 60s 后再试；连续 3 次失败自动取消。
     * 事件推送（互审 P1-3）：休眠页轮询刷新星标 + toast，用户可见 */
    s_barrierFails++;
    if (s_barrierFails >= 3)
    {
        LOG_PRINTLN("[SLEEP] barrier failed x3, auto cancel");
        sleep_timer_cancel();
        pushEvent("休眠已取消(未就绪)");
        return;
    }
    s_startMs = millis() - ((uint32_t)s_minutes * 60000u - 60000u); /* 60s 后重试 */
    LOG_PRINTLN("[SLEEP] barrier timeout, retry in 60s");
    pushEvent("休眠未就绪,60s后重试");
}

void sleep_timer_debug_set_seconds(uint16_t seconds)
{
    if (seconds == 0)
    {
        sleep_timer_cancel();
        return;
    }
    /* 秒级短档归整为分钟档（内部分钟粒度；60s 档=1 分钟） */
    sleep_timer_set_minutes((uint16_t)((seconds + 59999u) / 60000u));
}

void sleep_timer_debug_enter_now(void)
{
    if (!s_armed)
    {
        s_armed = true; /* 'Z' 允许未设档立即休眠（真机快速验证） */
        s_minutes = 1;
    }
    if (prepareForSleep())
        enterDeepSleep(alarm_arm_calc());
    else
        LOG_PRINTLN("[SLEEP] enter now: barrier not ready");
}

bool sleep_timer_deep_sleep_after(uint32_t timerSec)
{
    /* 互审 P1-3：OTA/屏障期拒绝（贪睡路径遇此保持响铃，调用方 5s 重试） */
    if (s_inBarrier || ota_busy())
    {
        LOG_PRINTF("[SLEEP] deep_sleep_after(%lus) rejected (ota/barrier)\n",
                      (unsigned long)timerSec);
        return false;
    }
    if (!prepareForSleep())
        return false;
    enterDeepSleep(timerSec); /* 成功不返回 */
    return true;
}

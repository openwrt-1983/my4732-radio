/**
 * @file ap_output.c
 * @brief audio_output 强符号后端（本机版，案 c：会话期自建 I2S 通道）
 *
 * 上游独占模型=服务级常驻 playback_task；本机三音源共享 I2S 引脚（IO11/12/13→
 * PCM5102），改为**会话级**：PLAYING 建 I2S 通道+playback task，DISCONNECTED 拆
 * （引脚 GPIO matrix 释放，网收下次 connecttohost 的 setPinout 抢回）。I2S port
 * I2S_NUM_AUTO 取空闲（网收 AudioI2S 常驻另一 port），互斥由三源仲裁保证（AirPlay.cpp）。
 * PCM=16bit 交错立体声 44.1k（PHILIPS，PCM5102 位宽自动侦测）；音量=上游
 * airplay_get_volume_q15+每帧斜坡（防 zipper，逻辑抄上游 apply_volume）。
 * DAC 电源（IO14）不在此层——归门面仲裁（对齐 netDacPower 语义）。
 */
#include "LogGate.h" /* 2.26.13 global log gate */
#include "audio_output.h"
#include "audio_receiver.h"
#include "rtsp_server.h"
#include "ap_pool.h" /* 窗口池 slot3（v1.3 M2） */
#include "compat/ap_memprobe.h" /* 批4 v6 账闭合插桩 */
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "driver/i2s_std.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "Pins.h"
#include <string.h>
#include <stdatomic.h>

static const char *TAG = "ap_output";

#define AP_FRAME_SAMPLES 1024         /* 2.23.123：对齐 V2 AAC 帧尺寸（1024 采样/帧）——
  原 352（V1 ALAC 帧）导致 timing_read 每次整帧消费 1024 却只回 353 采样=3 倍速
  过度消费→2s 缓冲 0.7s 掏空→持续欠载+晚期丢帧=「出声但很卡」（122 真机实锤
  under=1633 万）；V1 ALAC 352 帧在 1024 容量下正常整帧返回 */
#define AP_TASK_PRIO 9                /* 上游 AUDIO_PLAYBACK_TASK_PRIORITY */
#define AP_TASK_STACK 4096            /* 上游同款（内部栈，贴线预算见方案 §6.2） */
/* 2.25.29（ap_play/I2S 抢占死锁根修）：I2S 写禁止 portMAX_DELAY——抢占会把共享
 * 通道停车（disable）或在网收侧重配，写入永不返回 → task_wdt(ap_play)。
 * 改为 100ms 有界写；连续停顿 ≥800ms 视为通道已非本会话所有 → 自行退出。 */
#define AP_I2S_WRITE_TO_MS 100
#define AP_I2S_STALL_EXIT_MS 800
#define AP_TASK_CORE 1                /* 本机音频核（上游双核=PLAYBACK_CORE 1） */
/* 2.23.126：DMA 环参数与硬件延迟模型（对齐上游）——环=8 描述符 × 240 帧/描述符
 * （IDF5 默认 dma_frame_num=240，下方 chan_cfg 显式化）；硬件延迟取「中点模型」
 * (2×DESC−1)×FRAME/2 帧（写点在环内振荡于 DESC_NUM−1~DESC_NUM 段之间，取中点
 * 防全环估值把每帧推向迟到侧——上游同款注释）。原写死 12000us 比真实中点少
 * ~29ms → compute_early_us 的目标系统性偏早 ~29ms → 播放位置悬在迟到判决线
 * 附近=边界帧成批丢弃（卡顿）+位置伺服持续追赶（语速变化）。 */
#define I2S_DMA_DESC_NUM 8
#define I2S_DMA_FRAME_NUM 240
#define AP_HW_LATENCY_US \
    ((uint32_t)((2 * I2S_DMA_DESC_NUM - 1) * I2S_DMA_FRAME_NUM / 2) * 1000000ULL / 44100)

static i2s_chan_handle_t s_tx = NULL;
static TaskHandle_t s_task = NULL;
static atomic_bool s_running = false;
static bool s_started = false; /* 2.25.30：输出已建立（泵由 receiver 驱动，无独立任务） */
static atomic_uint s_underruns = 0;
static atomic_ullong s_submittedFrames = 0;
static uint32_t s_hwRate = 44100;
static int64_t s_lastSubmitUs = 0;
/* §7.30：实际 DMA 环参数（认领的通道可能来自网收降档梯，desc/frame 与本侧
 * 默认不同）——停车元数据与硬件延迟模型都按实值算，不写死 */
static uint16_t s_adDescs = I2S_DMA_DESC_NUM;
static uint16_t s_adFrame = I2S_DMA_FRAME_NUM;

/* —— 音量：上游 q15 增益 + 每帧指数趋近（防 zipper；抄上游 apply_volume 语义） —— */
static int32_t s_curQ15 = -1;

static void ap_apply_volume(int16_t *buf, size_t stereoFrames)
{
    int32_t target = airplay_get_volume_q15();
    if (s_curQ15 < 0) s_curQ15 = target; /* 首帧静默跳变（无音频在播） */
    for (size_t i = 0; i < stereoFrames; i++)
    {
        int32_t step = (target - s_curQ15) / 256;
        if (step == 0 && target != s_curQ15) step = (target > s_curQ15) ? 1 : -1;
        s_curQ15 += step;
        int32_t g = s_curQ15;
        buf[i * 2] = (int16_t)(((int32_t)buf[i * 2] * g) >> 15);
        buf[i * 2 + 1] = (int16_t)(((int32_t)buf[i * 2 + 1] * g) >> 15);
    }
}

/* 2.25.30（会话任务合并）：原 ap_play 独立任务并入 receiver_task——本函数由
 * receiver 循环每次迭代调用一次（非阻塞、单帧），完成「读环→调音量→I2S 有界写」。
 * 收益：会话任务 4→2（client + worker），池块数不够的碎片态可切；且不再有独立
 * 任务在抢占停车时卡死（原 portMAX_DELAY 死锁的根修在此保留：100ms 有界写 +
 * 连续停顿 800ms 自退 → 调用方 receiver 循环随之退出）。 */
static int16_t *s_pumpPcm = NULL;
static int16_t *s_pumpSilence = NULL;
static uint32_t s_pumpStallMs = 0;
static uint64_t s_pumpWReq = 0, s_pumpWGot = 0;
static uint32_t s_pumpDry = 0;

bool audio_output_pump(void)
{
    if (!s_started)
        return true; /* 2.25.30：输出尚未建立（receiver 先于 audio_output_start）——不退出，下轮再试 */
    if (!atomic_load(&s_running) || !s_tx)
        return false;
    if (!s_pumpPcm)
    {
        s_pumpPcm = (int16_t *)heap_caps_malloc(
            (size_t)(AP_FRAME_SAMPLES + 1) * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM);
        s_pumpSilence = (int16_t *)heap_caps_calloc(
            (size_t)AP_FRAME_SAMPLES * 2, sizeof(int16_t), MALLOC_CAP_SPIRAM);
        if (!s_pumpPcm || !s_pumpSilence)
        {
            ESP_LOGE(TAG, "playback buffers OOM");
            return false;
        }
    }
    size_t written = 0;
    size_t samples = audio_receiver_read(s_pumpPcm, AP_FRAME_SAMPLES + 1);
    if (samples == 0)
        s_pumpDry++;
    /* 1Hz 内容电平表（沿用原任务口径；读空段 peak=-1 不消失） */
    {
        static int64_t s_lastLvlUs = 0;
        int64_t nowUs = esp_timer_get_time();
        if (nowUs - s_lastLvlUs >= 1000000)
        {
            s_lastLvlUs = nowUs;
            int16_t peak = -1;
            if (samples > 0)
            {
                peak = 0;
                for (size_t i = 0; i < samples * 2; i++)
                {
                    int16_t v = s_pumpPcm[i];
                    if (v < 0) v = (int16_t)(-v);
                    if (v > peak) peak = v;
                }
            }
            LOG_CPRINTF("[out] gain=%d peak=%d frames=%llu und=%u w=%llu/%llu dry=%u\n",
                   (int)airplay_get_volume_q15(), (int)peak,
                   (unsigned long long)atomic_load(&s_submittedFrames),
                   (unsigned)atomic_load(&s_underruns),
                   (unsigned long long)s_pumpWReq, (unsigned long long)s_pumpWGot,
                   (unsigned)s_pumpDry);
            s_pumpWReq = s_pumpWGot = 0;
            s_pumpDry = 0;
        }
    }
    if (samples > 0)
    {
        ap_apply_volume(s_pumpPcm, samples);
        size_t reqBytes = samples * 2 * sizeof(int16_t);
        esp_err_t wr = i2s_channel_write(s_tx, s_pumpPcm, reqBytes, &written,
                                         pdMS_TO_TICKS(AP_I2S_WRITE_TO_MS));
        if (wr == ESP_OK)
        {
            s_pumpWReq += reqBytes;
            s_pumpWGot += written;
            atomic_fetch_add(&s_submittedFrames, written / (2 * sizeof(int16_t)));
            s_lastSubmitUs = esp_timer_get_time();
            s_pumpStallMs = 0;
            static bool s_firstWrite = false;
            if (!s_firstWrite)
            {
                s_firstWrite = true;
                LOG_CPRINTF("[AirPlay] first I2S write: samples=%u\n", (unsigned)samples);
            }
        }
        else
        {
            s_pumpStallMs += AP_I2S_WRITE_TO_MS;
            if (s_pumpStallMs >= AP_I2S_STALL_EXIT_MS || !atomic_load(&s_running))
            {
                LOG_CPRINTF("[AirPlay] i2s write stall %ums (err=%d) -> exit\n",
                       (unsigned)s_pumpStallMs, (int)wr);
                return false;
            }
        }
    }
    else
    {
        if (audio_receiver_stream_playing())
            atomic_fetch_add(&s_underruns, 1);
        esp_err_t wr2 = i2s_channel_write(s_tx, s_pumpSilence,
                                          (size_t)AP_FRAME_SAMPLES * 2 * sizeof(int16_t),
                                          &written, pdMS_TO_TICKS(AP_I2S_WRITE_TO_MS));
        if (wr2 == ESP_OK)
            s_pumpStallMs = 0;
        else
        {
            s_pumpStallMs += AP_I2S_WRITE_TO_MS;
            if (s_pumpStallMs >= AP_I2S_STALL_EXIT_MS || !atomic_load(&s_running))
            {
                LOG_CPRINTF("[AirPlay] i2s silence stall %ums (err=%d) -> exit\n",
                       (unsigned)s_pumpStallMs, (int)wr2);
                return false;
            }
        }
    }
    return true;
}

esp_err_t audio_output_init(void) { return ESP_OK; } /* 通道在会话起时建（案 c） */

bool audio_output_is_started(void) { return s_started; }

/* §7.29 刀一：I2S 通道常驻单例（AudioI2S 侧同款）——网收/AirPlay 是同一块
 * I2S 硬件的先后任（仲裁保证不同时播），共用停车/认领，会话拆建不再进出
 * 16K 连续 DMA 块。§7.30 互审修订：停车通道停 READY 态，认领重配必须走
 * reconfig_std_*（init_std 仅 REGISTERED 态合法——真机 259 实锤=无头会话根
 * 因）；任一步失败真拆走新建梯子，不再把坏通道停回（无头会话死循环根因）。 */
extern void* audioI2sChanPark(void* h, unsigned short descs, unsigned short frames);
extern void* audioI2sChanAdopt(unsigned short* descsOut, unsigned short* framesOut);

/* §7.30 硬件延迟模型按实际环参数算（原宏写死 8×240；认领降档通道后失真） */
static uint32_t ap_hw_latency_us(void)
{
    /* 中点模型 (2×desc−1)×frame/2 帧 → us（对齐 2.23.126 注释的整数序） */
    uint32_t d = s_adDescs ? s_adDescs : I2S_DMA_DESC_NUM;
    uint32_t f = s_adFrame ? s_adFrame : I2S_DMA_FRAME_NUM;
    return (uint32_t)(((2 * d - 1) * f / 2) * 1000000ULL / 44100);
}

bool audio_output_start(void)
{
    if (s_started) return true; /* 已在跑（2.25.30：无独立任务，泵由 receiver 驱动） */
    LOG_CPRINTF("[AirPlay-mem] output-start: intFree=%lu intLargest=%lu\n",
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)); /* 批4 审计 */
    s_adDescs = I2S_DMA_DESC_NUM;
    s_adFrame = I2S_DMA_FRAME_NUM;

    /* 建 I2S 通道（案 c：AUTO 拿空闲 port；16bit PHILIPS 44.1k；引脚抢夺=后建者赢）。
     * §7.29 刀一：先认领常驻通道，认领不到才新建 */
    unsigned short ad = 0, af = 0;
    void* parked = audioI2sChanAdopt(&ad, &af);
    if (parked)
    {
        s_tx = (i2s_chan_handle_t)parked;
        if (ad && af)
        {
            s_adDescs = ad;
            s_adFrame = af;
            i2s_std_clk_config_t clkCfg = I2S_STD_CLK_DEFAULT_CONFIG(s_hwRate);
            i2s_std_slot_config_t slotCfg =
                I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
            i2s_std_gpio_config_t gpioCfg = {
                .bclk = PIN_I2S_BCLK, .din = I2S_GPIO_UNUSED,
                .dout = PIN_I2S_DOUT, .ws = PIN_I2S_LRC,
                .mclk = I2S_GPIO_UNUSED};
            esp_err_t rClk = i2s_channel_reconfig_std_clock(s_tx, &clkCfg);
            esp_err_t rSlot = (rClk == ESP_OK) ? i2s_channel_reconfig_std_slot(s_tx, &slotCfg) : rClk;
            esp_err_t rGpio = (rSlot == ESP_OK) ? i2s_channel_reconfig_std_gpio(s_tx, &gpioCfg) : rSlot;
            if (rClk == ESP_OK && rSlot == ESP_OK && rGpio == ESP_OK)
            {
                ESP_LOGI(TAG, "adopted persistent i2s channel (descs=%u frames=%u)",
                         (unsigned)ad, (unsigned)af);
            }
            else
            {
                ESP_LOGE(TAG, "adopted reconfig clk=%d slot=%d gpio=%d -> fresh channel",
                         rClk, rSlot, rGpio);
                i2s_del_channel(s_tx); /* 半重配通道不可复用，真拆（不 park 回坏通道） */
                s_tx = NULL;
            }
        }
        else
        {
            ESP_LOGE(TAG, "adopted meta invalid (descs=%u frames=%u) -> fresh channel", ad, af);
            i2s_del_channel(s_tx);
            s_tx = NULL;
        }
    }
    if (!s_tx)
    {
        i2s_chan_config_t chanCfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
        chanCfg.dma_desc_num = I2S_DMA_DESC_NUM;
        chanCfg.dma_frame_num = I2S_DMA_FRAME_NUM; /* 2.23.126 显式化（与延迟模型一致） */
        chanCfg.auto_clear = true; /* 无数据自动发零（防哑音残留毛刺） */
        esp_err_t err = i2s_new_channel(&chanCfg, &s_tx, NULL);
        if (err != ESP_OK) { ESP_LOGE(TAG, "new_channel %d", err); return false; }
        i2s_std_config_t stdCfg = {
            .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(s_hwRate),
            .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
            .gpio_cfg = {.bclk = PIN_I2S_BCLK, .din = I2S_GPIO_UNUSED,
                         .dout = PIN_I2S_DOUT, .ws = PIN_I2S_LRC,
                         .mclk = I2S_GPIO_UNUSED},
        };
        err = i2s_channel_init_std_mode(s_tx, &stdCfg);
        if (err != ESP_OK)
        {
            ESP_LOGE(TAG, "init_std %d", err);
            i2s_del_channel(s_tx);
            s_tx = NULL; return false;
        }
    }
    esp_err_t err2 = i2s_channel_enable(s_tx);
    if (err2 != ESP_OK)
    {
        ESP_LOGE(TAG, "enable %d", err2);
        i2s_del_channel(s_tx); /* READY 态 enable 失败=通道不可靠，真拆 */
        s_tx = NULL; return false;
    }

    atomic_store(&s_running, true);
    atomic_store(&s_submittedFrames, 0);
    s_curQ15 = -1;
    /* 2.25.30：不再创建 ap_play 任务（并入 receiver_task 的 audio_output_pump） */
    s_pumpStallMs = 0;
    s_started = true;
    APMEM("post-ap-play"); /* 批4 v6 账闭合（adopt 走此桩时 desc 已有停车通道=零新增） */
    ESP_LOGI(TAG, "started (44.1k 16bit, desc=%u frame=%u, I2S_NUM_AUTO)",
             (unsigned)s_adDescs, (unsigned)s_adFrame);
    return true;
}

void audio_output_flush(void)
{
    if (!s_tx) return;
    i2s_channel_disable(s_tx); /* 清 DMA 残帧（上游 flush 同语义） */
    atomic_store(&s_submittedFrames, 0);
    s_curQ15 = -1;
    i2s_channel_enable(s_tx);
}

void audio_output_stop(void)
{
    if (!s_started && !s_tx) return;
    atomic_store(&s_running, false); /* 2.25.30：泵由 receiver 驱动，置位后其循环退出 */
    s_started = false;
    if (s_tx)
    {
        audioI2sChanPark(s_tx, s_adDescs, s_adFrame); /* §7.29 刀一：停车不拆（§7.30：元数据用实值） */
        s_tx = NULL;
    }
    ESP_LOGI(TAG, "stopped");
}

esp_err_t audio_output_write(const void *data, size_t bytes, TickType_t wait)
{
    if (!s_tx) return ESP_ERR_INVALID_STATE;
    size_t written = 0;
    return i2s_channel_write(s_tx, data, bytes, &written, wait);
}

void audio_output_set_sample_rate(uint32_t rate)
{
    if (!s_tx) { s_hwRate = rate; return; }
    i2s_channel_disable(s_tx);
    i2s_std_clk_config_t clkCfg = I2S_STD_CLK_DEFAULT_CONFIG(rate);
    i2s_channel_reconfig_std_clock(s_tx, &clkCfg);
    i2s_channel_enable(s_tx);
    s_hwRate = rate;
}

void audio_output_set_source_rate(int rate) { (void)rate; /* 44.1k 直通：非 44.1k 流接重采样（P3） */ }

uint32_t audio_output_get_hardware_latency_us(void) { return ap_hw_latency_us(); }

bool audio_output_get_pipeline_us(int64_t *now_us, uint32_t *pipeline_us)
{
    /* 2.23.128 语义修复（语速 2x/断流总根因）：上游此接口=「DMA 在途排队时长」
     * （on_sent ISR 游标的 live queued 深度），compute_early_us 用它扣「提交→出声」
     * 延迟；本后端原误返累计提交时长（submitted/rate，随播放无界增长）→ early 每
     * 秒漂负 1 秒 → late-drop run 持续把播放位置回窗 → 稳态每秒丢约 1 秒内容
     * （50% 丢帧=语速 2x：127 真机 pace 44,066st/s 对照 Playout rtp 差分 88,140/s
     * 实锤）；手机预灌 2x 后转 1x 补流即饿死（「后面就没有了」）。
     * 无发送完成游标，按环容量建模：启动期环未满返回已提交值，稳态封顶环中点
     * AP_HW_LATENCY_US（保守方向=宁大勿小，与上游注释一致，误差由伺服吸收）。 */
    if (now_us) *now_us = esp_timer_get_time();
    if (pipeline_us)
    {
        uint32_t cap = ap_hw_latency_us();
        uint64_t f = atomic_load(&s_submittedFrames);
        uint64_t us = s_hwRate ? (f * 1000000ULL) / s_hwRate : 0;
        *pipeline_us = us > (uint64_t)cap ? cap
                                                       : (uint32_t)us;
    }
    return s_tx != NULL;
}

uint32_t audio_output_get_underruns(void) { return atomic_load(&s_underruns); }

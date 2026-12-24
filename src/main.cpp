/**
 * @file main.cpp
 * @brief My4732Radio 主程序：启动动画（复古调谐面板）→ 菜单首页框架
 *
 * 板卡：LilyGo T-Display S3（模组 ESP32-S3R8N16：16MB Flash + 内嵌 8MB OPI PSRAM，
 * 2026-09-26 按模组丝印更正——此前误记"8MB Flash 无 PSRAM"；PSRAM 运行时探测见 setup 打印）
 * 屏：板载 ST7789 170×320（8-bit i80 并口），LVGL 9.6 + esp_lcd 官方 API DMA 推屏
 * （显示链路方法见 docs/屏幕驱动方法.md，改显示相关代码前必读）
 *
 * 架构（页面路由见 lib/AppUI）：
 *   - 启动动画（lib/BootAnim）：约 2.2s，按压拨轮跳过
 *   - 菜单首页（lib/MainMenu）：2×2 网格（日历天气/收音机/网络收音机/设置），
 *     当前全部为"开发中"占位页，功能后续逐个接入
 *   - 拨轮（lib/DialEncoder）：7 种手势，事件统一交 app_ui_handle_event 路由
 *   - 电池（lib/Battery）/背光（lib/Brightness）：从旧功能测试固件抽出的基础模块
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include <Arduino.h>
#include <lvgl.h>
#include <WiFi.h>
#include <esp_task_wdt.h> /* 2026-10-25 死机防御：lvgl/loop 任务看门狗（B354 无网双击挂死 PON 实证） */

#include "DialEncoder.h"
#include "HwKeys.h"  /* 新主板四物理按键（引脚 -1=静默禁用；物理按键与收藏方案 §2） */
#include "FavStore.h" /* 收藏存取（favStoreNvsAttach 设备侧 NVS 装配，lib/FavStore/FavStoreNvs.cpp） */
#include "AppUI.h"

extern void favStoreNvsAttach(void); /* 设备侧 NVS 持久化装配（FavStoreNvs.cpp，仅 ARDUINO 链） */
#include "BootAnim.h"
#include "MainMenu.h"
#include "Battery.h"
#include "Brightness.h"
#include "Radio.h"
#include "NetRadio.h" /* 含 WifiCreds.h（凭据/g_wifiOwner，NTP 任务用） */
#include "VolumeMap.h" /* 全局音量真源（setup 最先初始化，先于两台收音机；方案 §3.7.1） */
#include "SleepTimer.h" /* 定时休眠（深度休眠+拨轮/BOOT 唤醒；方案 §3.3） */
#include "AlarmClock.h" /* 闹钟收音机（方案 docs/闹钟SSB与在线电台目录方案.md §2） */
#include "WifiProv.h"
#include "ConfigStore.h" /* wifiProvInit（配网任务队列/互斥锁，setup 必须先建） */
#include "RadioSub.h"    /* 2.25.0 电台 TXT 订阅 */
#include "PodSub.h"      /* 2.25.0 播客订阅 */
#include "SubSync.h"     /* 2.26.2 播放中强制刷新订阅（docs/播放中刷新订阅方案.md） */
#include "SubSyncUI.h"   /* 2.26.2 刷新进度弹窗（串口测试口 ~s 同链） */
#include "WifiProvUI.h"
#include "SettingsUI.h"
#include "Weather.h"
#include "OtaAgent.h" /* OTA 升级+心跳（docs/OTA与心跳上报方案.md；netSvc 任务驱动） */
#include "AirPlay.h" /* AirPlay 接收（2.23.127：netSvc 关网守卫/投流期让带宽需要读其状态） */
#include "rtsp/rtsp_server.h" /* §7.20 'X' 自测钩子（listener kill/查询；头已补 extern "C" 守卫） */
#include "Dlna.h"    /* DLNA 渲染器（netSvc 心跳共享门判 DLNA 拉流态，DLNA音频渲染器方案.md §5.3.7） */
#include "CastService.h" /* 音频推送服务管理器+中央仲裁（音频推送终极形态方案.md；setup 尾 cast_svc_init） */
#include "ap_pool.h" /* 2.25.21 池竞技场预留 */
#include "RemoteCtl.h"   /* 局域网远程控制（docs/远程控制方案.md v1.2；setup 尾 rc_ui_init+OTA 注入） */
#include "UiMemOverlay.h" /* 内存余量全局浮层（标题栏方案 v1.4；lv_layer_top 左下角，调试信息开关控制） */
#include "CrashLog.h" /* §17.1 崩溃取证（免串口三通道） */
#include "NetTimeSync.h" /* §17.13e 对时公共方法 */
#include "RbSync.h"   /* 在线电台目录同步（docs/闹钟SSB与在线电台目录方案.md §3） */

#include "esp_lcd_panel_io.h"
#include "esp_timer.h" /* 拨轮 2ms 硬采样定时器 */
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include <esp_sleep.h>       /* 深睡唤醒原因/配置（SleepTimer） */
#include <driver/rtc_io.h>   /* 唤醒后 pad hold 释放（方案 §3.3.2） */
#include <driver/gpio.h>     /* gpio_set_drive_capability（2026-11-08 花屏根修：LCD 线驱动拉满） */
#include <esp_memory_utils.h> /* esp_ptr_external_ram 落位取证（§17.16 互审 P2-4：显式 include 勿赖传递链） */
#include <esp_heap_caps.h>   /* §7.12 psTlsCalloc */
#include <mbedtls/platform.h> /* §7.12 mbedtls_platform_set_calloc_free */
#include "esp_ota_ops.h"     /* OTA 运行槽位打印（netSvc 会话取证行） */

#include "Pins.h"
#include "MemPolicy.h" /* 2.25.13 全局 PSRAM 分配阈值 */
#include "UiTheme.h" /* 分辨率真源 UI_RES_W/H（docs/UI风格统一方案.md §4.4） */

/* ---- 显示与缓冲 ---- */
#define DISP_W UI_RES_W
#define DISP_H UI_RES_H
#define BUF_ROWS 20       /* 40→20（网络收音机内存让位，方案 §4）：2×12.8K 省 25.6K heap；
                             只影响 LVGL 分块渲染粒度，不碰 esp_lcd DMA 链路，帧率掉帧再调回 */
#define BUF_SIZE (DISP_W * BUF_ROWS * 2)
#define LCD_PCLK_HZ (16 * 1000 * 1000) /* 【禁令·勿再提频】2026-11-01 真机实测结论：本屏（T-Display S3 板载
                                      ST7789 170×320 8-bit i80）不支持其他频率——40MHz 花屏、32MHz 花屏、20MHz 画面撕裂；
                                      PSRAM 与内部 DMA RAM 双缓冲方案双证，已排除 PSRAM 直读归因，判为本屏/本板信号完整性硬限。
                                      16MHz（160M PLL/10 整数分频）= 官方出厂保守值 = 唯一稳定档。详见 docs/屏幕驱动方法.md §6 */

static esp_lcd_panel_io_handle_t io_handle = NULL;
static esp_lcd_panel_handle_t panel_handle = NULL;
static lv_display_t *disp;
static volatile bool s_lvgl_ready = false;

/* ---- 拨轮编码器（解码/手势状态机在 lib/DialEncoder）---- */
static DialEncoder s_dial;

/* ================= 显示链路（与已验证版本一致，勿改） ================= */

static bool IRAM_ATTR trans_done_cb(esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t *, void *)
{
    if (s_lvgl_ready)
        lv_display_flush_ready(disp);
    return false;
}

static void flush_cb(lv_display_t *d, const lv_area_t *area, uint8_t *px_map)
{
    /* §17.16（互审 P2-1）：非 ESP_OK 必须补 flush_ready——否则 LVGL 等 trans_done
     * 永挂（整屏冻结）。本总线下错误路径不可达（PSRAM 源 ext_mem_align=1 实测恒真、
     * size≤12800≪max_transfer 108800、队列满时驱动内部阻塞），此为未来 bus/IDF
     * 配置漂移的保险丝：失败降级为跳帧而非挂死 */
    if (esp_lcd_panel_draw_bitmap(panel_handle, area->x1, area->y1,
                                  area->x2 + 1, area->y2 + 1, px_map) != ESP_OK)
    {
        static uint32_t s_flushErrAt = 0;
        uint32_t now = millis();
        if (now - s_flushErrAt > 5000)
        {
            s_flushErrAt = now;
            LOG_PRINTLN("[disp] draw_bitmap FAIL (flush skip)");
        }
        lv_display_flush_ready(d);
    }
}

static uint32_t my_tick_cb(void) { return (uint32_t)millis(); }

/* 花屏兜底：周期整屏重刷（见 setup 注册处注释） */
static void repaint_guard_cb(lv_timer_t *t)
{
    (void)t;
    lv_obj_invalidate(lv_screen_active());
}

static void lcd_init(void)
{
    pinMode(PIN_LCD_RD, OUTPUT);
    digitalWrite(PIN_LCD_RD, HIGH);

    esp_lcd_i80_bus_handle_t i80_bus = NULL;
    esp_lcd_i80_bus_config_t bus_config = {
        .dc_gpio_num = PIN_LCD_DC,
        .wr_gpio_num = PIN_LCD_WR,
        .clk_src = LCD_CLK_SRC_PLL160M,
        .data_gpio_nums =
            {
                PIN_LCD_D0, PIN_LCD_D1, PIN_LCD_D2, PIN_LCD_D3,
                PIN_LCD_D4, PIN_LCD_D5, PIN_LCD_D6, PIN_LCD_D7,
            },
        .bus_width = 8,
        .max_transfer_bytes = DISP_W * DISP_H * 2,
        .psram_trans_align = 0,
        .sram_trans_align = 0,
    };
    ESP_ERROR_CHECK(esp_lcd_new_i80_bus(&bus_config, &i80_bus));

    /* 2026-11-08 花屏根修（用户 B354 实拍单行花块）：16MHz 下仍偶发传输误码
     * （主菜单图标区/网收列表行/亮度页文字均实证；亮度 100%=PWM 恒高下同样复现
     * → 已排除 235 背光 25kHz 耦合假设；一周前"16MHz 稳定"为短测结论）。
     * ① 数据线与控制线驱动强度拉满（默认 CAP_2≈20mA → CAP_3≈40mA）：边沿更陡
     *    =屏幕端建立时间余量增大，零频率代价的第一道防线；*/
    {
        static const int lcdPins[] = {PIN_LCD_CS, PIN_LCD_DC, PIN_LCD_WR,
                                      PIN_LCD_D0, PIN_LCD_D1, PIN_LCD_D2, PIN_LCD_D3,
                                      PIN_LCD_D4, PIN_LCD_D5, PIN_LCD_D6, PIN_LCD_D7};
        for (size_t pi = 0; pi < sizeof(lcdPins) / sizeof(lcdPins[0]); pi++)
            gpio_set_drive_capability((gpio_num_t)lcdPins[pi], GPIO_DRIVE_CAP_3);
    }

    esp_lcd_panel_io_i80_config_t io_config = {
        .cs_gpio_num = PIN_LCD_CS,
        .pclk_hz = LCD_PCLK_HZ,
        .trans_queue_depth = 10,
        .on_color_trans_done = trans_done_cb,
        .user_ctx = NULL,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .dc_levels =
            {
                .dc_idle_level = 0,
                .dc_cmd_level = 0,
                .dc_dummy_level = 0,
                .dc_data_level = 1,
            },
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i80(i80_bus, &io_config, &io_handle));

    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = PIN_LCD_RST,
        .color_space = ESP_LCD_COLOR_SPACE_RGB,
        .bits_per_pixel = 16,
        .vendor_config = NULL,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(io_handle, &panel_config, &panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));

    esp_lcd_panel_invert_color(panel_handle, true);
    esp_lcd_panel_swap_xy(panel_handle, true);
    esp_lcd_panel_mirror(panel_handle, false, true); /* 调头 180°（已验收方向） */
    esp_lcd_panel_set_gap(panel_handle, 0, 35);
    esp_lcd_panel_disp_on_off(panel_handle, true);

    /* 面板专用序列（LilyGo 官方 factory 固件 lcd_st7789v 原表） */
    struct LcdCmd
    {
        uint8_t cmd;
        uint8_t data[14];
        uint8_t len;
    };
    static const LcdCmd seq[] = {
        {0x11, {0}, 0 | 0x80},
        {0x3A, {0X05}, 1},
        {0xB2, {0X0B, 0X0B, 0X00, 0X33, 0X33}, 5},
        {0xB7, {0X75}, 1},
        {0xBB, {0X28}, 1},
        {0xC0, {0X2C}, 1},
        {0xC2, {0X01}, 1},
        {0xC3, {0X1F}, 1},
        {0xC6, {0X13}, 1},
        {0xD0, {0XA7}, 1},
        {0xD0, {0XA4, 0XA1}, 2},
        {0xD6, {0XA1}, 1},
        {0xE0, {0XF0, 0X05, 0X0A, 0X06, 0X06, 0X03, 0X2B, 0X32, 0X43, 0X36, 0X11, 0X10, 0X2B, 0X32}, 14},
        {0xE1, {0XF0, 0X08, 0X0C, 0X0B, 0X09, 0X24, 0X2B, 0X22, 0X43, 0X38, 0X15, 0X16, 0X2F, 0X37}, 14},
    };
    for (uint8_t i = 0; i < (sizeof(seq) / sizeof(seq[0])); i++)
    {
        esp_lcd_panel_io_tx_param(io_handle, seq[i].cmd, seq[i].data, seq[i].len & 0x7f);
        if (seq[i].len & 0x80)
            delay(120);
    }
}

/* ================= 拨轮与电池定时器（薄封装） ================= */

/* 手势事件 → AppUI 统一路由（当前页自行解释语义）；活动打点已迁入
 * app_ui_handle_event 入口（docs/亮度变暗方案.md §10：ping 须在守卫判定前，
 * 且熄屏首拍由 AppUI 吞掉=只亮屏不切换功能） */
static void dial_event_cb(DialEvent ev, int8_t steps, void *userData)
{
    (void)userData;
    app_ui_handle_event(ev, steps);
}

/* 拨轮格数切换的即时生效入口（RadioUiHw.h 双端声明；PC 端 sim/radio_stub.cpp 实现）：
 * 设置页「拨轮格数」行短按切换时调用，不重置手势状态机。档位映射 0=15格原装
 * （4 计数/格，如 SIQ-02FVS3 15脉冲/15格）/ 1=30格半周期（2 计数/格，如
 * EC11B15202AA 15脉冲/30定位）——docs/设置菜单扩展与全局音量方案.md §拨轮格数 */
void uiDialDetSet(uint8_t v)
{
    s_dial.setCountsPerDetent(v ? 2 : 4);
}

/* A/B 消融实验脚手架已清理（2026-09-30 结论：按键采样/FPS/串口日志三嫌疑全部无罪，
 * 战报见 PATCHES.md v2-12/13；打印门控与拨轮采样恢复常态） */

/* 拨轮硬件采样（esp_timer 2ms 硬实时：与 LVGL 渲染停顿彻底解耦——
 * 原挂在 LVGL 5ms 定时器上，网收页渲染+WiFi 活跃时实际周期膨胀，
 * 整格正交跳变落在两次采样之间被整格吞掉，"拨三四下没反应"根因）
 * 追加：四物理按键采样（HwKeys 同链；引脚全 -1 时内部空操作，物理按键与收藏方案 §2.1） */
static void enc_hw_sample_cb(void *arg)
{
    (void)arg;
    s_dial.update(digitalRead(PIN_ENC_A) == LOW, /* 低电平=true（导通） */
                  digitalRead(PIN_ENC_B) == LOW,
                  digitalRead(PIN_ENC_PUSH) == LOW,
                  millis());
    hwKeysSample(millis());
}

/* LVGL 侧拨轮定时器：只做出环分发 + 渲染停顿诊断（不再采样） */
static void enc_timer_cb(lv_timer_t *t)
{
    (void)t;
    static uint32_t lastMs = 0, worstGap = 0, lastPrint = 0;
    uint32_t now = millis();
    if (lastMs && now - lastMs > worstGap)
        worstGap = now - lastMs;
    lastMs = now;
    if (now - lastPrint > 5000)
    {
        if (worstGap > 30 || s_dial.droppedEvents())
            LOG_PRINTF("[enc] drain worstGap=%ums dropped=%u\n",
                          (unsigned)worstGap, (unsigned)s_dial.droppedEvents());
        worstGap = 0;
        lastPrint = now;
    }
    while (s_dial.poll())
        ; /* 出环逐条分发（渲染停顿期间排队的事件在此补发，格数不丢） */
    while (hwKeysPoll()) /* 四物理按键出环（唤醒吞拍已在环内拦，物理按键与收藏方案 §2.1） */
        app_ui_handle_key(hwKeysEventKey(), (uint8_t)hwKeysEventGesture());
}

/* 电池采样（500ms 周期；模块内 16 连采无 delay，不阻塞渲染） */
static void bat_timer_cb(lv_timer_t *t)
{
    (void)t;
    battery_sample();
    static uint32_t last_print = 0;
    if (millis() - last_print > 5000) /* 5 秒打印一次，避免刷屏 */
    {
        last_print = millis();
        LOG_PRINTF("[BAT] %lu mV (%s)\n", (unsigned long)battery_mv(),
                      battery_on_usb() ? "USB" : "battery");
    }
}

/* 闹钟 tick（1s 周期；方案 §2.2.4 P2-6）：开机态到点兜底触发 + 响铃斜坡/超时推进 */
static void alarm_tick_cb(lv_timer_t *t)
{
    (void)t;
    alarm_sys_tick();
}

/* ================= 串口自测钩子（'S' 自测 / 'P' 屏幕显存导出） ================= */
#include "RadioUI.h"
#include "NetRadioUI.h"
#include "NetLogo.h" /* 'L' 台标排查开关（2.23.89 三崩二分） */
#include "WeatherUI.h"
#include "../lib/WdavDiag/WdavDiag.h" /* 定位期：开机堆完整性检查点 */
static int s_selftestPhase = 0; /* 0=待命 1=已切页等待 2=完成 3=snap 等待 4=snap 完成 */
static uint32_t s_selftestAt = 0;
static int s_testSeq = -1;      /* 'T' 自动实测序列：-1 空闲，>=0 运行中 */
static uint32_t s_testAt = 0;
static int s_pswSeq = -1;       /* 'R' 切页回归序列：0=候等 1=进收音机页 2=回主页 3=进网络页 */
/* 'A' 通用切页钩子的页面符号（extern 前置防 LDF 环，AppUI.cpp:114 同款） */
extern const AppPage settingsPage; /* lib/SettingsUI */
extern const AppPage clockPage;    /* lib/ClockUI */
extern const AppPage favPage;      /* lib/FavUI */
extern const AppPage castPage;     /* lib/CastUI */
extern const AppPage webdavPage;   /* lib/WebDavUI（v2-28） */
extern void webdavui_cfg_set(const char *url, const char *user, const char *pwd, const char *dir); /* 同上：'w' 配置钩子用 */
/* §7.20 自测钩子 'X'：RTSP listener 存活/停止——rtsp_server.h 已补 extern "C" 守卫（探针 v7），直接用头 */
static uint32_t s_pswAt = 0;

/* 显存导出串口写（2026-10-23 真机 UI 取证修复）：USB-Serial/JTAG 的 Serial.write
 * 一次性灌 54~109KB 会因 CDC TX 缓冲背压丢字节（实测只出 ~460B）。改为按
 * availableForWrite 分块喂，主机持续读取即可完整收齐；30s 无进展则放弃。 */
static bool snapWriteAll(const uint8_t *d, size_t n)
{
    uint32_t t0 = millis();
    uint32_t lastFeed = 0;
    while (n)
    {
        int room = Serial.availableForWrite();
        if (room > 0)
        {
            size_t k = (size_t)room < n ? (size_t)room : n;
            size_t w = Serial.write(d, k);
            if (w == 0)
            {
                delay(1);
                continue;
            }
            d += w;
            n -= w;
        }
        else
        {
            if (millis() - t0 > 30000u)
                return false;
            delay(1);
        }
        /* 'P'/'Q' 转储 9.4s/4.7s >> TWDT 5s（2026-10-25 防线）会误咬：loopTask 此刻
         * 主动灌 CDC=活着，就地喂狗豁免调试转储（lvgl 独立任务自喂不受影响）。
         * 500ms 粒度=远小于 5s 判死窗，真挂死时本循环不动、喂狗自然停摆照常咬 */
        if (millis() - lastFeed >= 500)
        {
            lastFeed = millis();
            esp_task_wdt_reset();
        }
    }
    return true;
}

/* 屏幕显存导出：RGB565 原始字节流（帧头 AA 55 AA 55 + 长度 LE32 + 数据 + EE EE） */
static void snapshot_dump(void)
{
    /* 调试：活动屏身份与孩子数（定位串口路径渲染之谜） */
    lv_obj_t *act = lv_screen_active();
    Serial.printf("[SNAP] act=%p children=%d\n", act, (int)lv_obj_get_child_count(act));
    lv_draw_buf_t *buf = lv_snapshot_take(act, LV_COLOR_FORMAT_RGB565);
    if (!buf)
    {
        Serial.println("[SNAP] take failed");
        return;
    }
    const int N = 320 * 170 * 2;
    uint8_t hdr[8] = {0xAA, 0x55, 0xAA, 0x55,
                      (uint8_t)(N), (uint8_t)(N >> 8), (uint8_t)(N >> 16), (uint8_t)(N >> 24)};
    Serial.write(hdr, 8);
    if (!snapWriteAll((const uint8_t *)buf->data, N))
        Serial.println("[SNAP] write timeout");
    Serial.write(0xEE); Serial.write(0xEE);
    Serial.flush();
    lv_draw_buf_destroy(buf);
    LOG_PRINTLN("\n[SNAP] done");
}

/* 'Q' 低内存屏幕导出：L8 灰度（54.4K 连续块；'P' 的 RGB565 需 108.8K 在月历页必失败）
 * 用于天气页等对象密集页的读屏诊断。帧头同款 + EE EE 尾。 */
static void snapshot_dump_l8(void)
{
    lv_obj_t *act = lv_screen_active();
    Serial.printf("[SNAP8] act=%p children=%d\n", act, (int)lv_obj_get_child_count(act));
    lv_draw_buf_t *buf = lv_snapshot_take(act, LV_COLOR_FORMAT_L8);
    if (!buf)
    {
        Serial.println("[SNAP8] take failed");
        return;
    }
    const int N = 320 * 170;
    uint8_t hdr[8] = {0xAB, 0x55, 0xAB, 0x55,
                      (uint8_t)(N), (uint8_t)(N >> 8), (uint8_t)(N >> 16), (uint8_t)(N >> 24)};
    Serial.write(hdr, 8);
    if (!snapWriteAll((const uint8_t *)buf->data, N))
        Serial.println("[SNAP8] write timeout");
    Serial.write(0xEE); Serial.write(0xEE);
    Serial.flush();
    lv_draw_buf_destroy(buf);
    LOG_PRINTLN("\n[SNAP8] done");
    /* layer_top 组件诊断走 'Ql'（snapshot_dump_l8_layer）——两帧同流曾致解析交错 */
}

/* 'Ql' 弹层合成帧：layer_top 上 320×170 组件（网收源类弹层）临时 reparent 进屏树
 * 末位（z 序视觉等价）→snapshot 抓 screen 合成帧→立即恢复。三代尝试实证：
 * snapshot 不含 layer_top（screen 树外）、layer 子树直抓有透明底残留+对象错位
 * 伪影——reparent 法是可靠读屏路径（2026-11-05） */
static void snapshot_dump_l8_layer(void)
{
    lv_obj_t *lyr = lv_layer_top();
    lv_obj_t *tgt = NULL;
    for (uint32_t ci = 0; ci < lv_obj_get_child_count(lyr); ci++)
    {
        lv_obj_t *c = lv_obj_get_child(lyr, ci);
        if (lv_obj_get_width(c) == 320 && lv_obj_get_height(c) == 170) { tgt = c; break; }
    }
    if (!tgt)
    {
        Serial.println("[SNAP8L] no layer child (弹层未开)");
        return;
    }
    lv_obj_t *act = lv_screen_active();
    lv_obj_set_parent(tgt, act); /* 移到屏树末位=z 顶（视觉等价 layer_top） */
    lv_draw_buf_t *buf = lv_snapshot_take(act, LV_COLOR_FORMAT_L8);
    lv_obj_set_parent(tgt, lyr); /* 立即恢复（快照内部已强制重绘） */
    if (!buf)
    {
        Serial.println("[SNAP8L] take failed");
        return;
    }
    const int N = 320 * 170;
    uint8_t hdr[8] = {0xAB, 0x55, 0xAB, 0x55,
                      (uint8_t)(N), (uint8_t)(N >> 8), (uint8_t)(N >> 16), (uint8_t)(N >> 24)};
    Serial.write(hdr, 8);
    snapWriteAll((const uint8_t *)buf->data, N);
    Serial.write(0xEE); Serial.write(0xEE);
    Serial.flush();
    lv_draw_buf_destroy(buf);
    LOG_PRINTLN("\n[SNAP8L] done");
}

static uint32_t s_portalDbgAt = 0;
static uint8_t s_portalDbgN = 0; /* 'G' 门户自证打印延时 */
/* netSvc 命令队列（定义在 netSvc 段；前置声明供串口钩子 'V'/'M' 投递唤醒——
 * 真机验收发现：netSvc 6h 深睡中命令位图无人重查，必须队列踢醒） */
static QueueHandle_t s_netSvcQ = NULL;
/* 注入手势前的唤醒垫（WakeGuard 兼容，2026-10-28 诊断实锤）：熄屏中第一拍只唤醒
 * 不派发，且静默窗（300ms）逐拍重臂、单个 PRESS_DOWN 会置按压 latch 等 PRESS_UP
 * （3000ms 上限）——注入序列若不做垫，首拍被吞后整链错位（菜单不开/UP 落主界面
 * 变搜台）。垫=PRESS_DOWN+PRESS_UP 成对（屏熄时被吞且闭合 latch；屏亮时仅
 * s_pressed 翻转，零业务副作用）+ 350ms（> BL_WAKE_GUARD_MS）让静默窗过期。 */
static void uiInjectWarmup(void)
{
    app_ui_handle_event(DIAL_PRESS_DOWN, 0);
    app_ui_handle_event(DIAL_PRESS_UP, 0);
    vTaskDelay(pdMS_TO_TICKS(350));
}
static void selftest_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (s_portalDbgAt && millis() - s_portalDbgAt >= (s_portalDbgN ? 9000u : 3000u))
    {
        s_portalDbgAt = millis();
        if (++s_portalDbgN > 4) { s_portalDbgAt = 0; s_portalDbgN = 0; }
        LOG_PRINTF("[WPROV-DBG] mode=%d apIP=%s staConnected=%d ch=%d stations=%d\n",
                      (int)WiFi.getMode(), WiFi.softAPIP().toString().c_str(),
                      (int)(WiFi.status() == WL_CONNECTED), WiFi.channel(),
                      WiFi.softAPgetStationNum());
    }
    /* 命令监听：任意 phase 均可重新触发（不依赖复位）
     * 'S'=进收音机页跑自测；'P'=直接截取当前活动屏（避免同页重复切换被节流吞掉） */
    while (Serial.available())
    {
        if (ota_serial_input_active()) /* 'M' 输入模式：串口字符归 netSvc 独占收行 */
            return;
        char c = Serial.read();
        if (c == 's')
        {
            /* ETM 步进档位注入（自动化测试口，2026-11-02）：'s'<kHz>\n 直调
             * radio_cmd_step（须为当前波段可选步进之一，如 ALL 的 5/9/10）。
             * 目的：串口盲导航无法可靠设档，用于 E16@9k/5k 回归。 */
            String args = Serial.readStringUntil('\n');
            args.trim();
            long v = args.toInt();
            LOG_PRINTF("[SELFTEST] 's': step=%ld\n", v);
            if (v > 0 && v <= 1000)
            {
                radio_cmd_step((uint16_t)v);
                LOG_PRINTF("[SELFTEST] 's': step applied %ldk\n", v);
            }
            return;
        }
        if (c == 'S')
        {
            LOG_PRINTLN("[SELFTEST] trigger 'S': go radio page");
            s_selftestPhase = 1;
            /* 与物理拨轮路径完全一致的动画参数（ANIM_NONE 在该路径切换不生效） */
            app_ui_go(&radioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
            s_selftestAt = millis();
            return;
        }
        else if (c == 'P')
        {
            Serial.println("[SNAP] trigger 'P': snapshot current screen");
            s_selftestPhase = 3;
            s_selftestAt = millis();
            return;
        }
        else if (c == 'Y')
        {
            /* 休眠快速验证：设 60s 短档（SleepTimer 秒级调试档，方案 §8.3） */
            LOG_PRINTLN("[SELFTEST] trigger 'Y': sleep timer 60s");
            sleep_timer_debug_set_seconds(60);
            return;
        }
        else if (c == 'D')
        {
            /* 闲置变暗快速验证（docs/亮度变暗方案.md §8）：'D'<秒> 设变暗档（缺省 3，
             * D0=关）；先 ping 恢复全亮再设——重复触发=恢复+重新计时，可反复观察 */
            int v = -1;
            while (Serial.available())
            {
                char d = Serial.read();
                if (d >= '0' && d <= '9') v = (v < 0) ? (d - '0') : v * 10 + (d - '0');
                else if (d == '\r' || d == '\n' || d == ' ') continue;
                else break;
            }
            if (v < 0) v = 3;
            if (v > 600) v = 600;
            brightness_activity_ping();
            brightness_set_dimsec((uint16_t)v);
            LOG_PRINTF("[SELFTEST] trigger 'D': dim after %ds\n", v);
            return;
        }
        else if (c == 'B')
        {
            /* 熄屏链快速验证：'B'<秒> 设熄屏档（缺省 8）——配合 'D'（3s 变暗）一次踩完
             * NORMAL→DIM(3s)→OFF(8s) 三态链（docs/亮度变暗方案.md §2）。
             * 2026-10-06 事故修正：本钩子原误用 'F' 遮蔽既有台名验证钩子（tune+快照），
             * 2.23.15 已带伤发版，2.23.16 换 'B' 修复——加钩子前必须 grep 全部
             * c == '<字母>' 查重（'Z'→'E' 是先例，本次 'F' 是第二次踩） */
            int v = -1;
            while (Serial.available())
            {
                char d = Serial.read();
                if (d >= '0' && d <= '9') v = (v < 0) ? (d - '0') : v * 10 + (d - '0');
                else if (d == '\r' || d == '\n' || d == ' ') continue;
                else break;
            }
            if (v < 0) v = 8;
            if (v > 600) v = 600;
            brightness_activity_ping();
            brightness_set_autooff((uint16_t)v);
            LOG_PRINTF("[SELFTEST] trigger 'B': autooff after %ds\n", v);
            return;
        }
        else if (c == 'Z')
        {
            /* 休眠快速验证：立即走屏障+深度休眠（方案 §8.3） */
            LOG_PRINTLN("[SELFTEST] trigger 'Z': enter deep sleep now");
            sleep_timer_debug_enter_now();
            return;
        }
        else if (c == 'Q')
        {
            /* L8 灰度读屏（低内存版；立即执行，selftest 定时器上下文即 LVGL 线程）。
             * 后缀 'l'（"Ql"）=弹层合成帧（reparent 法，SNAP8L）——查重注：R/W 已被
             * 既有钩子占用（page-switch/天气页），弹层诊断不得新占字母（'F' 遮蔽前科） */
            char sub = Serial.available() ? Serial.read() : 0;
            if (sub == 'l')
            {
                Serial.println("[SNAP8L] trigger 'Ql'");
                snapshot_dump_l8_layer();
                return;
            }
            Serial.println("[SNAP8] trigger 'Q'");
            snapshot_dump_l8();
            return;
        }
        else if (c == 'W')
        {
            /* 日历天气冒烟（docs/日历天气方案.md 步骤 6）：进页自动连 WiFi+NTP+拉取 */
            LOG_PRINTLN("[SELFTEST] trigger 'W': go weather page");
            app_ui_go(&weatherPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
            return;
        }
        else if (c == 'L')
        {
            /* 2.23.89 台标排查开关：'L' 翻转 NVS netlogo/en（三崩二分——关台标跑一天
             * 不崩=真凶在 netlogo 链；重启/重进网收页 fully applies） */
            bool en = !netlogo_enabled();
            netlogo_set_enabled(en);
            LOG_PRINTF("[SELFTEST] netlogo -> %s\n", en ? "ON" : "OFF");
            return;
        }
        else if (c == 'W')
        {
            /* 日历天气冒烟（docs/日历天气方案.md 步骤 6）：进页自动连 WiFi+NTP+拉取 */
            LOG_PRINTLN("[SELFTEST] trigger 'W': go weather page");
            app_ui_go(&weatherPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
            return;
        }
        else if (c == 'w')
        {
            /* WebDAV 配置注入（v3.6）：'w'<url>|<user>|<pwd>\n（3 段，dir 不动）或
             * 'w'<url>|<user>|<pwd>|<dir>\n（4 段全量，以最后一个 | 分隔）。
             * 真身 webdavui_cfg_set 落 NVS webdav/ 域；写入置 pending 标志=下次进页生效。 */
            String args = Serial.readStringUntil('\n');
            int last = args.lastIndexOf('|');
            int p1 = args.indexOf('|');
            int p2 = p1 >= 0 ? args.indexOf('|', p1 + 1) : -1;
            if (p1 > 0 && p2 > p1 && last > p2)
            {
                /* 4 段：url|user|pwd|dir */
                webdavui_cfg_set(args.substring(0, p1).c_str(),
                                 args.substring(p1 + 1, p2).c_str(),
                                 args.substring(p2 + 1, last).c_str(),
                                 args.substring(last + 1).c_str());
                LOG_PRINTLN("[SELFTEST] 'w': webdav cfg saved (4-seg)");
            }
            else if (p1 > 0 && p2 > p1)
            {
                /* 3 段：url|user|pwd（dir 不动） */
                webdavui_cfg_set(args.substring(0, p1).c_str(),
                                 args.substring(p1 + 1, p2).c_str(),
                                 args.substring(p2 + 1).c_str(), NULL);
                LOG_PRINTLN("[SELFTEST] 'w': webdav cfg saved (3-seg)");
            }
            else
            {
                LOG_PRINTLN("[SELFTEST] 'w': bad format (url|user|pwd[|dir])");
            }
        }
        else if (c == 'U')
        {
            /* 定点播放：'U' 后跟 cat idx（"U1 0"=大猫第一台；"U120 0"=QTFM 第 120 类
             * 第 0 台——cat 支持多位数字，2026-10-03 台标图排障扩充）。无参默认 cat0 idx6 */
            int ucat = -1, uidx = -1, uphase = 0;
            while (Serial.available())
            {
                char d = Serial.read();
                if (d >= '0' && d <= '9')
                {
                    if (uphase == 0)
                        ucat = (ucat < 0) ? (d - '0') : ucat * 10 + (d - '0');
                    else
                        uidx = (uidx < 0) ? (d - '0') : uidx * 10 + (d - '0');
                }
                else if (d == ' ' || d == ',' || d == '\r' || d == '\n')
                {
                    if (ucat >= 0)
                        uphase = 1; /* 首个分隔符后转 idx 段 */
                }
                else break;
            }
            if (ucat < 0) { ucat = 0; uidx = 6; }
            LOG_PRINTF("[SELFTEST] trigger 'U': play cat=%d idx=%d\n", ucat, uidx);
            app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
            netradio_cmd_play(ucat, uidx);
            return;
        }
        else if (c == 'F')
        {
            /* 台名兜底视觉验证：进收音机页 → 调 94.50（表内频点）→ 截图串口导出 */
            LOG_PRINTLN("[SELFTEST] trigger 'F': tune 94.50 + snapshot");
            app_ui_go(&radioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
            radio_cmd_tune(0, 94500); /* BAND_VHF */
            s_selftestPhase = 3;      /* 复用 'P' 机制：4s 后 snapshot_dump（等轮询刷新台名） */
            s_selftestAt = millis();
            return;
        }
        else if (c == 'R')
        {
            /* 切页回归序列：主页 → 收音机页（SI4732 复电）→ 主页 → 网络页（自动播） */
            LOG_PRINTLN("[SELFTEST] trigger 'R': page-switch regression");
            s_pswSeq = 1; /* 直接进收音机页（同页守卫后主页上的 go_home 是无操作） */
            s_pswAt = millis();
            return;
        }
        else if (c == 'C')
        {
            /* 凭据仓清空（docs/WiFi配网方案.md §8.4 开发兜底）：重启后进首次引导配网 */
            wifiStoreClear();
            return;
        }
        else if (c == 'H')
        {
            /* 回主页（自动化迭代基建 tools/auto_harness 清场用）：'S' 自带页面
             * 自测序列（音量/切模式/双击开轮盘）污染场景判据，'H'=纯 app_ui_go_home
             * 无副作用——任何页面归位主页=播放源全停（网收后台播除外，见场景清场） */
            LOG_PRINTLN("[SELFTEST] trigger 'H': go home");
            brightness_activity_ping();
            app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
            return;
        }
        else if (c == 'I')
        {
            /* 单发拨轮长按（自动化基建：任意页手势注入——推送页长按=返回接入前页，
             * 问题2 复现「DLNA 抢播→推送页退出→回网收页」全链用） */
            LOG_PRINTLN("[SELFTEST] trigger 'I': inject DIAL_LONG_PRESS");
            brightness_activity_ping();
            uiInjectWarmup(); /* 唤醒垫 */
            app_ui_handle_event(DIAL_LONG_PRESS, 0);
            return;
        }
        else if (c == 'k')
        {
            /* 物理键注入（'k'<键号><手势>\n；ETM 键绑定专项用——键1切视图/键2清空/键3重扫
             * 等 AppPage.keyRaw 链真机验证。键号 1-3 独立键（键4=拨轮走 'J'/'z' 链），
             * 手势 0=单击 1=双击 2=长按（KeyGesture） */
            String args = Serial.readStringUntil('\n');
            int key = args.length() > 0 ? (args[0] - '0') : 0;
            int g = args.length() > 1 ? (args[1] - '0') : 0;
            LOG_PRINTF("[SELFTEST] trigger 'k': key=%d gesture=%d\n", key, g);
            if (key >= 1 && key <= 3 && g >= 0 && g <= 2)
            {
                brightness_activity_ping();
                uiInjectWarmup(); /* 唤醒垫 */
                app_ui_handle_key((uint8_t)key, (uint8_t)g);
            }
            return;
        }
        else if (c == 'g')
        {
            /* 算法对比专用（2026-10-28）：'g0'=清预置+自研 autoscan / 'g1'=清预置+官方 autoscan /
             * 'g2'=仅清预置。直调 Radio 公开 API，绕开 UI 导航（键绑定/层残留不可假设）。
             * 须页面活跃（'A1' 进页后）——autoscan 命令有 pageActive 门。 */
            char d = Serial.available() ? (char)Serial.read() : '0';
            LOG_PRINTF("[SELFTEST] trigger 'g': %c\n", d);
            if (d == '2')
            {
                radio_cmd_preset_clear();
            }
            else if (d == '0' || d == '1')
            {
                radio_cmd_seek_algo(d == '1' ? 1 : 0); /* 1=LIB 官方 / 0=CUSTOM 自研 */
                radio_cmd_preset_clear();
                radio_cmd_autoscan();
            }
            return;
        }
        else if (c == '#')
        {
            /* 引脚电平取证（2026-10-29 键2/3 终审配套，发版前删）：三物理键原始电平 */
            LOG_PRINTF("[KEYRAW] 43(TX/k1)=%d 44(RX/k2)=%d 0(GPIO0/k3)=%d (LOW=按下)\n",
                          digitalRead(PIN_KEY_1), digitalRead(PIN_KEY_2), digitalRead(PIN_KEY_3));
            /* P1-3 取证（2026-11-02）：各 caps 口径的 free/largest/fblocks，
             * 判定 psLargest=0 是"查询掩码错"还是"堆本身异常" */
            {
                struct
                {
                    const char *name;
                    uint32_t caps;
                } q[] = {
                    {"SPIRAM", MALLOC_CAP_SPIRAM},
                    {"SPIRAM|8BIT", MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT},
                    {"8BIT", MALLOC_CAP_8BIT},
                    {"INTERNAL|8BIT", MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT},
                    {"32BIT", MALLOC_CAP_32BIT},
                };
                for (auto &e : q)
                {
                    multi_heap_info_t hi;
                    heap_caps_get_info(&hi, e.caps);
                    LOG_PRINTF("[CAPQ] %-14s free=%u largest=%u fblocks=%u ablocks=%u total=%u\n",
                                  e.name, (unsigned)hi.total_free_bytes,
                                  (unsigned)hi.largest_free_block, (unsigned)hi.free_blocks,
                                  (unsigned)hi.allocated_blocks, (unsigned)hi.total_blocks);
                }
                LOG_PRINTF("[CAPQ] direct SPIRAM largest=%u, SPIRAM|8BIT largest=%u\n",
                              (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
                              (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
                /* 实际分配探针：计数失真时验证真可用性（分配→释放，无副作用） */
                const size_t probe[] = {8 * 1024, 64 * 1024, 256 * 1024, 1024 * 1024};
                for (size_t i = 0; i < sizeof(probe) / sizeof(probe[0]); ++i)
                {
                    void *p = heap_caps_malloc(probe[i], MALLOC_CAP_SPIRAM);
                    LOG_PRINTF("[CAPP] ps_malloc %7u -> %s\n", (unsigned)probe[i], p ? "OK" : "FAIL");
                    if (p) heap_caps_free(p);
                }
            }
            return;
        }
        else if (c == 'z')
        {
            /* 批量拨轮注入（'z'<序列>\n；'J' 双字节 CDC 分包竞态根治——'J' 的 fallback
             * '3' 会把 "J4"/"J1" 污染成 CLICK，菜单导航序列在真机不可靠；'E' 已占用
             * 两处故用 'z'）序列字符：数字=开菜单+旋 N 格（十进制多位）；u=UP；d=DOWN；
             * c=CLICK；l=LONG_PRESS；t=休止 50ms；T=休止 500ms。整序列单命令原子执行。
             * 例 "z17"=开菜单+17 格落 ETM 行；"z17c"=进 ETM；"zd2c"=DOWN×2+确认。 */
            String seq = Serial.readStringUntil('\n');
            LOG_PRINTF("[SELFTEST] trigger 'E': seq=%s\n", seq.c_str());
            brightness_activity_ping();
            uiInjectWarmup(); /* 唤醒垫（见定义处注释） */
            int menuRot = -1;
            auto flushMenu = [&]()
            {
                if (menuRot < 0) return;
                app_ui_handle_event(DIAL_LONG_PRESS, 0);
                vTaskDelay(pdMS_TO_TICKS(400));
                for (int r = 0; r < menuRot; r++)
                {
                    app_ui_handle_event(DIAL_UP, 1);
                    vTaskDelay(pdMS_TO_TICKS(30));
                }
                menuRot = -1;
            };
            for (size_t i = 0; i < seq.length(); i++)
            {
                char k = seq[i];
                if (k >= '0' && k <= '9')
                {
                    menuRot = (menuRot < 0 ? 0 : menuRot) * 10 + (k - '0');
                    continue;
                }
                flushMenu();
                switch (k)
                {
                case 'u': app_ui_handle_event(DIAL_UP, 1); break;
                case 'd': app_ui_handle_event(DIAL_DOWN, -1); break;
                case 'c': app_ui_handle_event(DIAL_CLICK, 0); break;
                case 'l': app_ui_handle_event(DIAL_LONG_PRESS, 0); break;
                case 'b': app_ui_handle_event(DIAL_DOUBLE_CLICK, 0); break; /* 双击（弹层方案真机回归：'zb'=呼出源类弹层） */
                case 'r': uiMenuFocusReset(); break; /* 一级焦点归零（盲转导航依赖已知起点） */
                case 't': vTaskDelay(pdMS_TO_TICKS(50)); break;
                case 'T': vTaskDelay(pdMS_TO_TICKS(500)); break;
                default: break;
                }
                vTaskDelay(pdMS_TO_TICKS(30));
            }
            flushMenu();
            return;
        }
        else if (c == 'A')
        {
            /* 通用切页（自动化基建 全场景矩阵）：'A'<页号>
             * 0=home 1=radio 2=netradio 3=weather 4=clock 5=settings 6=fav
             * 7=cast 8=menu 9=webdav——直达 app_ui_go 等价真实路由（各页 create enter 链原样触发） */
            char d = Serial.available() ? (char)Serial.read() : '0';
            int pg = (d >= '0' && d <= '9') ? (d - '0') : 0; /* v2-28：9=定阅播放 */
            LOG_PRINTF("[SELFTEST] trigger 'A': go page %d\n", pg);
            brightness_activity_ping();
            switch (pg)
            {
            case 1: app_ui_go(&radioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); break;
            case 2: app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); break;
            case 3: app_ui_go(&weatherPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); break;
            case 4: app_ui_go(&clockPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); break;
            case 5: app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); break;
            case 6: app_ui_go(&favPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); break;
            case 7: app_ui_go(&castPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); break;
            case 9: app_ui_go(&webdavPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); break; /* v2-28：定阅播放直达（真机自动化验收） */
            case 8: app_ui_go(&menuPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); break;
            default: app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250); break;
            }
            return;
        }
        else if (c == 'J')
        {
            /* 通用旋钮事件注入（自动化基建 全场景矩阵）：'J'<事件码>
             * 1=UP 2=DOWN 3=CLICK 4=LONG_PRESS 5=DOUBLE_CLICK——任意页页内交互
             * （收藏选台确认/菜单导航/设置调项）软件可驱动 */
            char d = Serial.available() ? (char)Serial.read() : '3';
            DialEvent ev = DIAL_CLICK;
            int code = (d >= '1' && d <= '5') ? (d - '0') : 3;
            switch (code)
            {
            case 1: ev = DIAL_UP; break;
            case 2: ev = DIAL_DOWN; break;
            case 3: ev = DIAL_CLICK; break;
            case 4: ev = DIAL_LONG_PRESS; break;
            case 5: ev = DIAL_DOUBLE_CLICK; break;
            }
            LOG_PRINTF("[SELFTEST] trigger 'J': inject dial event %d\n", code);
            brightness_activity_ping();
            uiInjectWarmup(); /* 唤醒垫 */
            /* §7.25：方向事件必须带符号（DOWN=-1），否则「上一首」类逻辑被
             * 误判成下一首（此前恒传 +1 的测试盲区） */
            app_ui_handle_event(ev, code == 2 ? -1 : 1);
            return;
        }
        else if (c == 'x')
        {
            /* 爆音定位诊断（2026-11-04 互审 Phase2；单变量实验开关，默认全零=行为不变）：
             * x? 状态 / x1 IO3翻转 / x2 IO10翻转 / x3 芯片静音翻转 / x4<band> 直发波段
             * x6<n> 切声延迟=n*10ms / x7<n> 恢复延迟=n*10ms / x8<n> 稳定窗=n*20ms
             * x9<0/1> 刀间blip门 / xA<0/1> 抑制波段落地(UI-only) */
            char sub = Serial.available() ? (char)Serial.read() : '?';
            LOG_PRINTF("[DIAG] cmd 'x%c'\n", sub);
            switch (sub)
            {
            case '?':
                LOG_PRINTF("[DIAG] band=%u mod=%u io3=%d amp=%d cutDelay=%lu relDelay=%lu "
                              "settle=%lu gate=%d suppress=%d\n",
                              (unsigned)0, (unsigned)0,
                              (int)digitalRead(PIN_SYS_MUTE), (int)digitalRead(PIN_AMP_EN),
                              (unsigned long)radio_diagCutDelayMs,
                              (unsigned long)radio_diagRelDelayMs,
                              (unsigned long)radio_diagAmpSettleMs,
                              (int)radio_diagPendingGate, (int)radio_diagSuppressBand);
                break;
            case '1':
                for (int i = 0; i < 10; i++) { radio_diag_io3_toggle(); vTaskDelay(pdMS_TO_TICKS(500)); }
                break;
            case '2':
                for (int i = 0; i < 10; i++) { radio_diag_amp_toggle(); vTaskDelay(pdMS_TO_TICKS(500)); }
                break;
            case '3':
                for (int i = 0; i < 10; i++) { radio_diag_chipmute_toggle(); vTaskDelay(pdMS_TO_TICKS(500)); }
                break;
            case '4':
            {
                char d = Serial.available() ? (char)Serial.read() : '0';
                radio_diag_band((uint8_t)(d >= '0' && d <= '9' ? d - '0' : 0));
                break;
            }
            case '6':
            case '7':
            case '8':
            {
                char d = Serial.available() ? (char)Serial.read() : '0';
                int n = (d >= '0' && d <= '9') ? d - '0' : 0;
                uint32_t ms = (sub == '8') ? (uint32_t)n * 20 : (uint32_t)n * 10;
                if (sub == '6') radio_diagCutDelayMs = ms;
                else if (sub == '7') radio_diagRelDelayMs = ms;
                else radio_diagAmpSettleMs = ms;
                LOG_PRINTF("[DIAG] x%c -> %lums\n", sub, (unsigned long)ms);
                break;
            }
            case '9':
            case 'A':
            case 'a':
            {
                char d = Serial.available() ? (char)Serial.read() : '0';
                uint8_t on = (d == '1') ? 1 : 0;
                if (sub == '9') radio_diagPendingGate = on;
                else radio_diagSuppressBand = on;
                LOG_PRINTF("[DIAG] x%c -> %d\n", sub, (int)on);
                break;
            }
            default:
                LOG_PRINTLN("[DIAG] unknown sub-cmd");
                break;
            }
            return;
        }
        else if (c == 'a')
        {
            /* NS4160 模式 E5 定标钩子（docs/功放AB-D模式控制方案.md §3.3；正式版保留无 UI 暴露）：
             * 'a'<N>\n = 强制关断(2ms)→开门→250ms 稳定→发 N(0/1/2) 个 5μs 脉冲。
             * 判模式三件：AM 邻机 450kHz 哨叫 / USB 电流表(AB≈2×D) / 温升。诊断期收音机页须空闲 */
            String args = Serial.readStringUntil('\n');
            args.trim();
            long n = args.toInt();
            if (n < 0) n = 0;
            if (n > AMP_PULSE_N_MAX) n = AMP_PULSE_N_MAX;
            LOG_PRINTF("[DIAG] 'a': amp open + %ld pulses\n", n);
            radio_diag_amp_pulses((uint8_t)n);
            return;
        }
        else if (c == 'v')
        {
            /* 无声取证钩子（2026-11-08 网收无声报障；长期能力）：输出链全态一屏。
             * 音量分源（volmap）/三引脚电平（IO10 功放/IO14 5102/IO3 静音）/功放模式。 */
            LOG_PRINTF("[DIAG] vol: mode=%u radio=%u net=%u trim=%d\n",
                          (unsigned)volmap_mode(), 
                          (unsigned)volmap_get_radio(), (unsigned)volmap_get_net(),
                          (int)volmap_net_trim());
            LOG_PRINTF("[DIAG] pins: IO10(amp)=%d IO14(5102)=%d IO3(mute)=%d ampmode=%u\n",
                          (int)digitalRead(PIN_AMP_EN), (int)digitalRead(PIN_PCM5102_EN),
                          (int)digitalRead(PIN_SYS_MUTE), (unsigned)disp_ampmode_rt());
            return;
        }
        else if (c == 'V')
        {
            /* 'V'<0-31>：设网收音量（在播立即跟随；volmap_notify_net 任务侧入口） */
            String args = Serial.readStringUntil('\n');
            args.trim();
            long n = args.toInt();
            if (n < 0) n = 0;
            if (n > 31) n = 31;
            volmap_notify_net((uint8_t)n);
            LOG_PRINTF("[DIAG] 'V': net vol -> %ld (radio=%u)\n", n,
                          (unsigned)volmap_get_radio());
            return;
        }
        else if (c == 'f')
        {
            /* §7.32 诊断（临时）：收藏存储转储 + 目录 id 表——三级关系审计 */
            {
                int n = favStoreCount();
                LOG_PRINTF("[FAVDUMP] n=%d\n", n);
                for (int i = 0; i < n && i < FAV_MAX; i++)
                {
                    const FavItem *it = favStoreGet(i);
                    if (!it) continue;
                    if (it->type == 0)
                        LOG_PRINTF("[FAVDUMP] row%d FM band=%u freq=%lu name=%s\n",
                                      i, (unsigned)it->radio.band,
                                      (unsigned long)it->radio.freqKhz, it->name);
                    else
                        LOG_PRINTF("[FAVDUMP] row%d NET src=%u catId=%u stnId=%lu name=%s\n",
                                      i, (unsigned)it->net.src, (unsigned)it->net.catId,
                                      (unsigned long)it->net.stnId, it->name);
                }
                uint16_t catId = 0; uint32_t stn = 0;
                if (netradio_cur_ids(&catId, &stn))
                    LOG_PRINTF("[FAVDUMP] cur_ids catId=%u stnId=%lu\n",
                                  (unsigned)catId, (unsigned long)stn);
                NetCatEntry cats[CFG_CAT_MAX]; int cn = 0; ConfigVersion ver;
                if (configGetNetIndex(cats, &cn, &ver))
                {
                    for (int c2 = 0; c2 < cn && c2 < 3; c2++)
                    {
                        LOG_PRINTF("[FAVDUMP] cat%d id=%u name=%s count=%d\n",
                                      c2, (unsigned)cats[c2].id, cats[c2].name, cats[c2].count);
                        NetStationRec page[8]; int got = 0;
                        if (configGetNetStationPage(cats[c2].id, 0, page, 8, &got))
                            for (int k = 0; k < got; k++)
                                LOG_PRINTF("[FAVDUMP]   stn[%d] id=%u name=%s\n",
                                              k, (unsigned)page[k].id, page[k].name);
                    }
                }
            }
            return;
        }
        else if (c == 'X')
        {
            /* §7.20 自测：主动停掉 RTSP listener（模拟 listener 死亡），验证
             * castListenerHeal 只重建 accept 链、不重播 mDNS。仅诊断用。 */
            LOG_PRINTLN("[SELFTEST] trigger 'X': kill RTSP listener");

            rtsp_server_stop();
            LOG_PRINTF("[SELFTEST] rtsp listening after stop=%d\n",
                          (int)rtsp_server_listening());
            return;
        }
        else if (c == '~')
        {
            /* §7.24 自动化：推送协议切换（0=关 1=AirPlay 2=DLNA）...
             * §7.25 追加 '~p<port>'：跳过 mDNS 指定 DACP 端口（仅测试） */
            char d = Serial.available() ? (char)Serial.read() : '0';
            if (d == 'p')
            {
                int port = 0;
                while (Serial.available())
                {
                    char x = (char)Serial.read();
                    if (x >= '0' && x <= '9')
                        port = port * 10 + (x - '0');
                    else if (x == '\r' || x == '\n' || x == ' ')
                        continue;
                    else
                        break;
                }
                AirPlay::debugSetDacpPort((uint16_t)port);
                LOG_PRINTF("[SELFTEST] trigger '~p%d': dacp port\n", port);
                return;
            }
            if (d == 'l')
            {
                /* 2.26.13 全局日志门旁路（docs/全局日志门方案.md §2.5）：~log1 开 /
                 * ~log0 关 / ~log? 或无参=查询。应答走裸 Serial——逃生通道本体，
                 * 不经门（门关时它是唯一有回声的通道）。'M' 输入模式下串口字符归
                 * netSvc 独占，本命令不解析（既有约定，脚本避开）。
                 * **整行 token 解析（code-review P0，2026-11-12）**：参数字节严禁
                 * 残留进单字符命令表——'g'=搜索算法对比（清预置台表落 NVS）会被
                 * ~log1 的 "g1" 尾巴误触发；兼容 ~l1 短形态（~b 族习惯）。 */
                String rest = Serial.readStringUntil('\n');
                rest.trim();
                if (rest.startsWith("og"))
                    rest = rest.substring(2); /* ~logX -> X（~lX 直接命中） */
                char a = rest.length() ? rest[0] : '?';
                if (rest.length() == 0 || rest.length() == 1)
                {
                    if (a == '1' || a == '0')
                    {
                        bool en = (a == '1');
                        Serial.printf("[LOG] gate -> %s%s\n", en ? "ON" : "OFF",
                                      en ? "" : " (last line until ~log1)");
                        logGateSet(en);
                    }
                    else
                    {
                        Serial.printf("[LOG] gate=%d (default OFF; nvs=loggate/on; doc §2.5)\n",
                                      (int)logGateOn());
                    }
                }
                else
                {
                    /* 非法参数（"ogxx" 等）：整行已消费无残留，只回用法 */
                    Serial.printf("[LOG] usage: ~log1 | ~log0 | ~log?\n");
                }
                return;
            }
            if (d == 'd')
            {
                /* 切 DLNA（历史 '~d' 钩子保留；c44_dlna_e2e*.py 等脚本同口径） */
                cast_set_push_proto(CAST_PUSH_DLNA);
                LOG_PRINTLN("[SELFTEST] trigger '~d': push proto -> DLNA");
                return;
            }
            if (d == 'm')
            {
                /* 2.26.14 静音链全量取证（翻台无声案）：即时转储五层静音账+物理电平。
                 * 整行消费（readStringUntil('\n')）防参数残留误触单字符命令表（~log P0 教训） */
                Serial.readStringUntil('\n');
                netradio_debug_mute_dump();
                return;
            }
            if (d == 'x')
            {
                /* 2026-11-17 碎片态栈兜底自测钩子已移除（PSRAM 栈方案经真机
                 * esp_task_stack_is_sane_cache_disabled 断言实锤不可行）；
                 * '~x' 保留为占位：整行消费后仅回提示 */
                Serial.readStringUntil('\n');
                Serial.printf("[SELFTEST] '~x' retired (psram stack path removed)\n");
                return;
            }
            if (d == 'k')
            {
                /* 2.26.14 播客源直达测试钩子（免费民间鬼故事试播自动化）：'~k' =
                 * set_src(PODCAST)+play(feed0,ep0)。整行消费防残留（~log P0 教训）。
                 * 'N' 系页钩子不涉源域，播客源 RC 到不了（rcParseSource 仅 fm/net），
                 * 弹层 UI 盲导航不可靠——本钩子=播客链真机验收的确定性入口 */
                Serial.readStringUntil('\n');
                netradio_cmd_set_src(1 /* NSRC_PODCAST（NetSrc.h:23）*/);
                delay(300);
                netradio_cmd_play(160 /* NRC_POD_CAT=feed0 免费民间鬼故事 */, 0);
                LOG_PRINTF("[SELFTEST] trigger '~k': podcast feed0 ep0\n");
                return;
            }
            if (d == 'j')
            {
                /* 2.26.15 播客双账诊断（弹层有集数但列表空案）：一屏看穿
                 * PodSub 两本账对照（feedCount 弹层账 / nameCacheN 列表名账）
                 * + UI 取数链（station_count/name 160 段）+ preload 自愈请求位。
                 * extern 原型对齐 PodSub.h / NetRadio.h（main.cpp 不直 include） */
                Serial.readStringUntil('\n');
                extern int podsub_feed_count(void);
                extern bool podsub_preload_feed(int feed);
                LOG_PRINTF("[podchk] feeds=%d\n", podsub_feed_count());
                for (int i = 0; i < 3; i++)
                {
                    int cat = 160 + i;
                    int cntApi = netradio_station_count(cat);
                    bool pre = podsub_preload_feed(i); /* 顺路触发自愈置旗（tick 下一拍重建） */
                    LOG_PRINTF("[podchk] feed%d cnt=%d preload=%d name=%.24s\n", i, cntApi,
                               (int)pre, netradio_cat_name(cat));
                    for (int k = 0; k < 3 && k < cntApi; k++)
                        LOG_PRINTF("[podchk]   ep[%d] name='%.40s'\n", k,
                                   netradio_station_name(cat, k));
                }
                return;
            }
            /* '~2'/'~3' 开/关窗钩子退役（章程模型 M：侦听常驻，手机随时推——
             * 无窗口概念；哨兵亦随常驻模型退役=7000 恒有真侦听服务） */
            if (d == 'g')
            {
                /* 批4 v6 探针钩子：'~g<n>'\n = AP accept 门运行期覆盖（KB；0=默认 36K）。
                 * 配合 [AP-MEM] 逐分配点桩做单次闭环账闭合（互审 P1-14）；不落 NVS。 */
                int kb = 0;
                while (Serial.available())
                {
                    char x = (char)Serial.read();
                    if (x >= '0' && x <= '9')
                        kb = kb * 10 + (x - '0');
                    else if (x == '\r' || x == '\n' || x == ' ')
                        break;
                    else
                        break;
                }
                cast_debug_ap_gate((uint32_t)kb);
                LOG_PRINTF("[SELFTEST] trigger '~g%d': ap gate\n", kb);
                return;
            }
            if (d == 't')
            {
                /* §7.25 测试：强制开 AirPlay 切歌静音窗（验证首 PCM 收口） */
                cast_track_mute_begin(CAST_OWNER_AIRPLAY);
                LOG_PRINTLN("[SELFTEST] trigger '~t': track mute AP");
                return;
            }
            if (d == 'b' || d == 'n')
            {
                /* §7.25 测试：后台播放偏好（b=FM / n=网收），参数 1/0 */
                char x = Serial.available() ? (char)Serial.read() : '1';
                bool en = (x == '1');
                if (d == 'b')
                    radio_cmd_bg_play(en);
                else
                    netradio_cmd_bg_play(en);
                LOG_PRINTF("[SELFTEST] trigger '~%c%c': bg=%d\n", d, x, (int)en);
                return;
            }
            if (d == 'u')
            {
                /* §7.27 测试：播任意外源 URL（ext 路径=连接预检黑洞复现，如
                 * "~u http://192.0.2.10:8000/x.mp3" SYN 黑洞应 2.5s 快速失败） */
                char url[513] = {0};
                size_t n = 0;
                while (Serial.available() && n < sizeof(url) - 1)
                {
                    char x = (char)Serial.read();
                    if (x == '\r' || x == '\n')
                        break;
                    url[n++] = x;
                }
                url[n] = 0;
                netradio_cmd_play_ext(url, "probe");
                LOG_PRINTF("[SELFTEST] trigger '~u': ext play %.80s\n", url);
                return;
            }
            if (d == 'r' || d == 'o') /* 2.25.0 测试口：~r<电台TXT URL> / ~o<播客 sub.txt URL> */
            {
                char url[320] = {0};
                size_t n = 0;
                while (Serial.available() && n < sizeof(url) - 1)
                {
                    char x = (char)Serial.read();
                    if (x == '\r' || x == '\n') break;
                    url[n++] = x;
                }
                url[n] = 0;
                char err[64] = {0};
                bool ok = (d == 'r') ? radioSubSetUrl(url, err, sizeof(err))
                                     : podsub_set_url(url, err, sizeof(err));
                if (ok)
                {
                    if (d == 'r') radioSubRequestRefresh(); else podsub_request_refresh();
                    LOG_PRINTF("[SELFTEST] '~%c' set ok: %.80s\n", d, url);
                }
                else
                    LOG_PRINTF("[SELFTEST] '~%c' set FAIL: %s\n", d, err);
                return;
            }
            if (d == 'R') { radioSubRequestRefresh(); LOG_PRINTLN("[SELFTEST] '~R' radio refresh"); return; }
            if (d == 'P') { podsub_request_refresh(); LOG_PRINTLN("[SELFTEST] '~P' pod refresh"); return; }
            if (d == 's')
            {
                /* 2.26.2 订阅强制刷新测试口：'~s1' 电台 / '~s2' 播客（LVGL 上下文=与 UI 同链；
                 * 输出 '~s?' 打当前状态）。真机 R1-R17 自动化用。 */
                char x = Serial.available() ? (char)Serial.read() : '1';
                if (x == '?')
                {
                    SubSyncState ss;
                    subSyncStateGet(&ss);
                    LOG_PRINTF("[SELFTEST] '~s?': phase=%u kind=%u result=%u msg=%s active=%d\n",
                                  (unsigned)ss.phase, (unsigned)ss.kind, (unsigned)ss.result,
                                  ss.msg, (int)subSyncForceActive());
                    return;
                }
                uint8_t kind = (x == '2') ? SUB_KIND_POD : SUB_KIND_RADIO;
                bool started = subSyncUI_start(kind, nullptr);
                LOG_PRINTF("[SELFTEST] '~s%c': subsync start=%d\n", x, (int)started);
                return;
            }
            if (d == 'h')
            {
                /* 2.25.20 诊断：内部堆块分布快照（碎片定位） */
                LOG_PRINTF("[SELFTEST] '~h': heap dump intFree=%u largest=%u\n",
                              (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                              (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
                heap_caps_print_heap_info(MALLOC_CAP_INTERNAL);
                return;
            }
            if (d == 'i')
            {
                char m[64]; int a = 0, b = 0; bool ok = false; uint32_t at = 0;
                radioSubInfo(m, sizeof(m), &a, &b, &ok, &at);
                LOG_PRINTF("[SELFTEST] radio: %s cats=%d stns=%d ok=%d\n", m, a, b, (int)ok);
                podsub_info(m, sizeof(m), &a, &b, &ok, &at);
                LOG_PRINTF("[SELFTEST] pod: %s feeds=%d eps=%d ok=%d\n", m, a, b, (int)ok);
                return;
            }
            /* 数字协议切换只剩 0=关/1=AirPlay（'2' 已被窗口 '~2' 截胡，DLNA 走 '~d'） */
            int p = (d >= '0' && d <= '1') ? (d - '0') : 0;
            bool ok = cast_set_push_proto((CastPushProto)p);
            LOG_PRINTF("[SELFTEST] trigger '~%d': push proto ok=%d\n", p, (int)ok);
            return;
        }
#ifdef WIFI_TEST_HOOKS
        else if (c == '@')
        {
            /* 临时真机测试口（-D WIFI_TEST_HOOKS 才编译；发布构建不含）：
             * '@a<ssid>|<pass>' 注入凭据 / '@d<idx>' 删除 / '@c' 清空 / '@l' 查询。
             * 用途：三网络轮换、AP 不存在快速失败、全失败 give-up 稳定性验证。 */
            char sub = Serial.available() ? (char)Serial.read() : 'l';
            char line[160] = {0};
            size_t ln = 0;
            while (Serial.available() && ln < sizeof(line) - 1)
            {
                char x = (char)Serial.read();
                if (x == '\r' || x == '\n')
                    break;
                line[ln++] = x;
            }
            line[ln] = 0;
            if (sub == 'a')
            {
                char *bar = strchr(line, '|');
                if (bar)
                {
                    *bar = 0;
                    wifiStorePut(line, bar + 1);
                }
                else
                {
                    wifiStorePut(line, "");
                }
            }
            else if (sub == 'd')
            {
                bool ok = wifiStoreDel((uint8_t)atoi(line));
                LOG_PRINTF("[SELFTEST] '@d%s' ok=%d\n", line, (int)ok);
            }
            else if (sub == 'c')
            {
                wifiStoreClear();
            }
            else if (sub == 'b')
            {
                /* 2026-11-02：开机默认页注入（0=主菜单/1=天气/2=收音机/3=网收），
                 * 供「网收为默认页」对时验收；重启生效 */
                disp_set_bootpage((uint8_t)atoi(line));
                LOG_PRINTF("[SELFTEST] '@b%s': bootpage now=%u\n",
                              line, (unsigned)disp_bootpage());
            }
            else if (sub == 't')
            {
                /* 对时验收：系统时间清零（IDF 把 boot_time 存 RTC_DATA_ATTR，跨软件复位
                 * 保持）→ 复位后等价冷启动的「时间无效」态，用于测 GOT_IP 提前对时 */
                struct timeval tv = {0, 0};
                settimeofday(&tv, nullptr);
                LOG_PRINTF("[SELFTEST] '@t': time cleared epoch=%ld\n", (long)time(nullptr));
            }
            LOG_PRINTF("[SELFTEST] '@%c': n=%u last=%u\n", sub,
                          (unsigned)wifiStoreCount(), (unsigned)wifiStoreLastGood());
            return;
        }
#endif
        else if (c == 'G')
        {
            /* 门户冒烟（docs/设备配置门户方案.md 改版附录）：进配网门户页起热点，不清凭据 */
            LOG_PRINTLN("[SELFTEST] trigger 'G': go wifi portal page");
            /* 调试专用：停 STA 自动重连防 AP_STA 信道漂移（不擦凭据，重启即恢复） */
            WiFi.setAutoReconnect(false);
            WiFi.disconnect(false);
            app_ui_go(&wifiProvPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
            s_portalDbgAt = millis();
            return;
        }
        else if (c == 'T')
        {
            /* 自动实测序列：进网络页 → 菜单 → 分类 → 列表 → 顺序试播 6 台（每台 8s）。
             * 用户只听声报台序，串口 [TEST]/[audio] 行为为客观证据 */
            LOG_PRINTLN("[SELFTEST] trigger 'T': netradio auto test-seq (6 stations x 8s)");
            app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
            s_testSeq = 0;
            s_testAt = millis();
            return;
        }
        else if (c == 'O')
        {
            /* 播放页覆盖层开关（等价真实操作链：长按菜单→旋 4 格→短按「界面」；改绑方案后菜单首项=分类；
             * 自由值方案 §5.3：MI_LIGHT 删除后 MI_UI 由 7→6；菜单排序方案 v1.1 §U7：MI_UI 再 6→4，
             * 旧 6 格会静默落「后台」）。
             * P0 复现用：播放页死机重启需远程驱动 + 抓 backtrace（2026-09-30 用户报障） */
            LOG_PRINTLN("[SELFTEST] trigger 'O': play-page overlay toggle");
            brightness_activity_ping(); /* 注入前打点：防熄屏守卫吞掉首拍（§10.2） */
            app_ui_handle_event(DIAL_LONG_PRESS, 0);
            for (int i = 0; i < 4; i++) app_ui_handle_event(DIAL_UP, 1);
            app_ui_handle_event(DIAL_CLICK, 0);
            return;
        }
#if USE_ESP_AAC_DEC
        else if (c == 'E')
        {
            /* S1 冒烟（docs/AAC解码器升级方案.md）：esp_audio_codec AAC+ 解码器
             * open/close + 堆差实测（链接成功 + 内存脚印 + MEM_LACK 门禁）。
             * 'Z' 已被休眠占用（本次实测踩坑），换 'E' */
            LOG_PRINTLN("[SELFTEST] trigger 'E': esp_audio_codec AAC smoke");
            extern void espAcSmoke(void);
            espAcSmoke();
            return;
        }
#endif
        else if (c == 'K')
        {
            /* 播放/暂停切换（远程自证 pauseResume 链路，等价中键单击） */
            LOG_PRINTLN("[SELFTEST] trigger 'K': netradio playpause toggle");
            netradio_cmd_playpause();
        }
        else if (c == 'V')
        {
            /* OTA（docs/OTA与心跳上报方案.md §7）：'V'=检查 'V''V'=回滚 'V'+数字=强制升级。
             * 只投命令/直接动作，不阻塞渲染；检查结果由 netSvc 打 [OTA] 行。
             * 投队列唤醒 netSvc（命令位图只在 wait 计算时被查，深睡中需队列踢醒） */
            char d = Serial.available() ? (char)Serial.read() : 0;
            if (d == 'V')
            {
                LOG_PRINTLN("[SELFTEST] trigger 'VV': ota rollback");
                ota_cmd_rollback();
            }
            else if (d == 'o')
            {
                /* W13 验收口（2026-11-02）：把更新模式置 2=条件自动（NVS 持久） */
                ota_set_mode(2);
                LOG_PRINTLN("[SELFTEST] 'Vo': ota mode=2 (auto)");
            }
            else if (d == 'p')
            {
                /* 验收口：打印当前模式/通道/base-url（核对注入是否生效） */
                char b[128] = {0};
                ota_get_base_url(b, sizeof(b));
                LOG_PRINTF("[SELFTEST] 'Vp': mode=%u base=%s\n",
                              (unsigned)ota_get_mode(), b);
            }
            else if (d == 'n')
            {
                /* 验收后恢复：更新模式回 0（仅手动） */
                ota_set_mode(0);
                LOG_PRINTLN("[SELFTEST] 'Vn': ota mode=0 (manual)");
            }
            else if (d == 'd')
            {
                /* 验收后恢复：base-url 回编译期默认（公网 OTA 入口） */
                ota_set_base_url("http://ieomkg.myds.me:20001/my4732radio");
                char b[128] = {0};
                ota_get_base_url(b, sizeof(b));
                LOG_PRINTF("[SELFTEST] 'Vd': base restored -> %s\n", b);
            }
            else if (d >= '0' && d <= '9')
            {
                LOG_PRINTLN("[SELFTEST] trigger 'V<digit>': ota force upgrade");
                ota_cmd_force_upgrade();
                if (s_netSvcQ)
                {
                    int8_t wake = 2;
                    xQueueSend(s_netSvcQ, &wake, 0);
                }
            }
            else
            {
                LOG_PRINTLN("[SELFTEST] trigger 'V': ota check");
                ota_cmd_check();
                if (s_netSvcQ)
                {
                    int8_t wake = 2;
                    xQueueSend(s_netSvcQ, &wake, 0);
                }
            }
            return;
        }
        else if (c == 'M')
        {
            /* OTA 服务器地址串口输入模式（P0 无门户段时的配置通道；netSvc 收行写 NVS）。
             * 投队列唤醒 netSvc（若在 6h 深睡，poll 无人执行=输入模式失效，真机验收发现） */
            LOG_PRINTLN("[SELFTEST] trigger 'M': ota base-url input");
            ota_serial_input_begin();
            if (s_netSvcQ)
            {
                int8_t wake = 2; /* 2=仅唤醒（无业务语义） */
                xQueueSend(s_netSvcQ, &wake, 0);
            }
            return;
        }
    }
    /* 'T' 自动实测状态机：400ms/tick。seq0=停播+开菜单 seq1=进分类 seq2=进列表
     * seq3+ 每台 22 tick（0=播放 1..20=等 8s 21=下一台），6 台后结束 */
    if (s_testSeq >= 0 && millis() - s_testAt >= 400)
    {
        s_testAt = millis();
        brightness_activity_ping(); /* 注入前打点：'T' 序列 8.8s/拍必撞 3s 熄屏档，防守卫吞拍（§10.2） */
        int q = s_testSeq;
        int k = q - 3;
        if (k >= 0 && k / 22 >= 6)
        {
            s_testSeq = -1;
            LOG_PRINTLN("[TEST] done");
            return; /* 修复：done 后不再 ++（否则 -1+1=0 序列无限重启） */
        }
        else if (q == 0)
        {
            /* 改绑方案 §9：菜单「分类」=开分类二级面板（v2.23.31 曾为进列表分类态） */
            LOG_PRINTLN("[TEST] menu -> category submenu");
            app_ui_handle_event(DIAL_LONG_PRESS, 0);
            app_ui_handle_event(DIAL_CLICK, 0);
        }
        else if (q == 1)
        {
            /* 旋 1 格→短按：确认下一分类，播第 1 台（落点按界面语境：列表页→列表/播放页→留播放页，§10） */
            LOG_PRINTLN("[TEST] confirm next category, play first (land per ui context)");
            app_ui_handle_event(DIAL_UP, 1);
            app_ui_handle_event(DIAL_CLICK, 0);
        }
        else
        {
            int phase = k % 22;
            if (phase == 0)
            {
                LOG_PRINTF("[TEST] rotate -> next station #%d\n", k / 22);
                app_ui_handle_event(DIAL_UP, 1); /* 旋转切台即播 */
            }
        }
        s_testSeq++;
    }
    /* 'R' 切页回归状态机：0=等 3s 进收音机页 1=等 8s 回主页 2=等 3s 进网络页 3=等 8s done */
    if (s_pswSeq >= 0 && millis() - s_pswAt >= 400)
    {
        s_pswAt = millis();
        if (s_pswSeq == 0 && millis() - s_pswAt > -100) { /* 每 tick 只计时 */ }
        static uint32_t pswStageAt = 0;
        if (s_pswSeq == 1)
        {
            LOG_PRINTLN("[PSW] go radio page (expect ENTER done + amp=1)");
            app_ui_go(&radioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
            pswStageAt = millis(); s_pswSeq = 2;
        }
        else if (s_pswSeq == 2 && millis() - pswStageAt > 8000)
        {
            LOG_PRINTLN("[PSW] go home (expect PP_LEAVE powerDown)");
            app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
            pswStageAt = millis(); s_pswSeq = 3;
        }
        else if (s_pswSeq == 3 && millis() - pswStageAt > 3000)
        {
            LOG_PRINTLN("[PSW] go netradio page (expect power+amp_hold)");
            app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
            /* 进页自动播由 PAGE_ENTER 任务侧负责 */
            pswStageAt = millis(); s_pswSeq = 4;
        }
        else if (s_pswSeq == 4 && millis() - pswStageAt > 8000)
        {
            LOG_PRINTLN("[PSW] regression done");
            s_pswSeq = -1;
        }
    }
    if (s_selftestPhase == 1 && millis() - s_selftestAt > 3000)
    {
        s_selftestPhase = 2;
        radioui_run_selftest();
    }
    else if (s_selftestPhase == 3 && millis() - s_selftestAt > 4000)
    {
        s_selftestPhase = 4;
        snapshot_dump();
    }
}

/* ================= netSvc 网络服务任务（原 ntpTask 扩编，docs/OTA与心跳上报方案.md §4.3） =================
 * 一次 WiFi 会话依次完成：SNTP 对时（CST-8）→ 心跳上报 → OTA 清单检查（→升级），
 * 完成即断开（沿用"连上→用完→断开"的一次性会话模型，不引入常驻连接）。
 * 归属仲裁：g_wifiOwner==NONE 时声明 WIFI_OWNER_OTA 自建会话（全程含刷写）；
 * 他方持有（网收/天气/配网）时只借用现有连接做对时+心跳（秒级，不长占），不抢断。
 * 各步限时（连接 15s+NTP 10s+心跳 10s+检查 5s ≈40s<90s 预算；lwip DNS 自身 ~14s
 * 超时也被涵盖）；刷写为分钟级例外，超时在 HTTPClient/Update 内部自管。 */
/* 凭据逐条连接（2.22.4 抽取复用：netSvc 会话与 OTA 升级下载自愈共用）。
 * 已连直返 true；否则从「上次成功」网络起步环形遍历全部凭据。
 * 2026-11-02 优化：①起步=wifiStoreLastGood（原来恒从 [0] 硬试）；
 * ②终态快速失败（NO_SSID/AUTH_FAIL 持续 1.5s 即换下一条，不再干等满 12s）。 */
static bool netSvcConnect(void)
{
    if (WiFi.status() == WL_CONNECTED)
        return true;
    uint8_t n = wifiStoreCount();
    if (n == 0)
        n = 1;
    uint8_t start = wifiStoreLastGood();
    if (start >= n)
        start = 0;
    for (uint8_t k = 0; k < n; k++)
    {
        uint8_t idx = (uint8_t)((start + k) % n);
        char ssid2[WSTORE_SSID_MAX + 1], pass2[WSTORE_PASS_MAX + 1];
        if (!wifiStoreGet(idx, ssid2, sizeof(ssid2), pass2, sizeof(pass2)))
            continue;
        LOG_PRINTF("[netsvc] try cred[%u] %s\n", idx, ssid2);
        /* 2026-11-02：换凭据的统一入口（断开+沉降+begin 重试；驱动 connecting 期
         * set_config 被拒时自动重试，返回 false=本条没真正发起，直接下一条） */
        if (!wifiCredsBeginAt(idx))
            continue;
        uint32_t t0 = millis();
        bool fastFail = false;
        while (WiFi.status() != WL_CONNECTED && millis() - t0 < 12000)
        {
            /* 终态事件（NO_AP_FOUND/AUTH_FAIL…）落在沉降窗之后 → 0.3s 后换下一条 */
            uint32_t tm = wifiRetryLastTerminalMs();
            if (wrFailFastDueSince(tm, t0, millis(), WR_FAILFAST_SETTLE_MS, WR_FAILFAST_HOLD_MS))
            {
                fastFail = true;
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(200));
        }
        if (WiFi.status() == WL_CONNECTED)
        {
            wifiStoreSetLastGood(idx); /* 下次会话直连这台 */
            return true;
        }
        if (fastFail)
            LOG_PRINTF("[netsvc] cred[%u] fast-fail (reason=%u)\n",
                          idx, (unsigned)wifiRetryLastTerminalReason());
    }
    return false;
}

/* 归属安全重连（附录 Q P1-2，注入 OtaAgent 下载自愈）：NONE→CAS 接管后连；
 * OTA→直连；他方持有→false（升级自愈仅发生在 netSvc own 会话内，此分支防御）。 */
static bool otaReconnectGuarded(void)
{
    if (g_wifiOwner == WIFI_OWNER_OTA)
        return netSvcConnect();
    if (g_wifiOwner == WIFI_OWNER_NONE)
    {
        g_wifiOwner = WIFI_OWNER_OTA;
        bool ok = netSvcConnect();
        if (!ok)
            g_wifiOwner = WIFI_OWNER_NONE; /* 失败归还（他方可接管） */
        return ok;
    }
    return false;
}

/* netSvc 踢醒（附录 Q P0-1：UI 命令路径与串口路径同权） */
static void netsvcKick(void)
{
    if (s_netSvcQ)
    {
        int8_t wake = 2;
        xQueueSend(s_netSvcQ, &wake, 0);
    }
}

/* 2.25.0：订阅模块公共唤醒（netsvcKick 是 static，模块经此薄封装踢醒 netSvc） */
extern "C" void netSvcWake(void) { netsvcKick(); }

/* 2.25.0 订阅刷新专用一次性任务：netSvc 任务栈仅 8KB，HTTPClient+TLS+
 * configTxtImport（CtxParser ~4KB 栈）会触发 canary。刷新跑临时任务，完成即
 * 自删归还栈；netSvc 只等结果（own 会话，无音频并发）。
 * 2.26.2：kind 选择（0=按 pending 全部（常规路径），1=电台，2=播客）；
 * 栈梯 14336/12288/10240（10240 硬下限，8K 跑 https 有 canary 实锤风险）。 */
static volatile bool s_subSyncDone = false;
static uint8_t s_subSyncKind = 0;
static volatile bool s_subCancel = false; /* 取消位：强制超时/竞态收口（定义提前供栈梯循环用） */
static SemaphoreHandle_t s_subExitSem = nullptr;
static StaticTask_t s_subTcb;            /* 竞技场静态栈任务 TCB（~100B BSS） */
static TaskHandle_t s_subTaskH = nullptr;

/* 竞技场借出栈尺寸：15K 竞技场对齐后余量内取 16 倍数（14336B=3584 words）。
 * 真机 R1 实测：停播+停侦听后 free≈26K 但 largest 仅 5108（碎片），
 * 10~14K 连续栈在任何堆档都建不出——竞技场（启动预留连续内部块）是
 * 唯一碎片免疫的大块来源；静态任务零堆分配、内部 RAM（flash 操作安全）。
 * 12272 档真机触发 Stack canary（同步任务真实需要 >12.2K）→ 14336（原一次性
 * 任务的已知安全档），HWM 由运行结束打印回填。 */
#define SUB_SYNC_ARENA_STACK 14336u

static void subSyncTaskFn(void *)
{
    if (s_subSyncKind == 0)
    {
        if (radioSubPending()) radioSubSyncOnce();
        if (podsub_pending()) podsub_sync_once();
    }
    else if (s_subSyncKind == 1)
        radioSubSyncOnce();
    else if (s_subSyncKind == 2)
        podsub_sync_once();
    LOG_PRINTF("[subsync] task stack hwm=%u\n", (unsigned)uxTaskGetStackHighWaterMark(NULL));
    s_subSyncDone = true;
    /* 两阶段退出（netradio 同款）：静态栈/动态栈都交 creator 侧 vTaskDelete 同步收账
     * （自删对静态栈会留下未回收 TCB；sem 永不 give=永不自行返回） */
    if (s_subExitSem) xSemaphoreTake(s_subExitSem, portMAX_DELAY);
    vTaskDelete(NULL); /* 理论不可达（sem 永不 give）；兜底 */
}

/* 创建（竞技场静态栈优先，堆梯兜底）→ 等完成 → 取消/超时兜底 → 两阶段收账 */
static TaskHandle_t s_bgTaskH = nullptr; /* 2.26.17 超时 detach 的后台任务柄（podsub_tick 收账） */
static bool s_bgArenaBorrowed = false;   /* detach 任务的 arena 借用标记（收账时归还） */
static bool runSubscriptionSyncLadder(uint8_t kind, uint32_t timeoutMs, uint32_t *stackUsed)
{
    /* 2.26.17 重入守卫：上一次超时 detach 的后台任务还在跑（或前台柄未收）——
     * 跳过本次同步（pending 保持，下轮 netSvc 周期再来），防两任务并发写槽文件 */
    if (s_bgTaskH || s_subTaskH)
    {
        LOG_PRINTF("[subsync] busy (bg task alive) -> skip this cycle\n");
        if (stackUsed) *stackUsed = 0;
        return false;
    }
    if (!s_subExitSem)
        s_subExitSem = xSemaphoreCreateBinary();
    s_subSyncDone = false;
    s_subSyncKind = kind;
    s_subTaskH = nullptr;
    uint32_t used = 0;
    bool created = false;
    bool arenaBorrowed = false;

    /* 1) 竞技场静态栈（无会话占用才可借；有推送会话时调用方先 tier2+try_release） */
    void *stk = ap_pool_arena_take(SUB_SYNC_ARENA_STACK);
    if (stk)
    {
        arenaBorrowed = true;
        s_subTaskH = xTaskCreateStatic(subSyncTaskFn, "subsync", SUB_SYNC_ARENA_STACK,
                                       nullptr, 1, (StackType_t *)stk, &s_subTcb);
        created = (s_subTaskH != nullptr);
        used = SUB_SYNC_ARENA_STACK;
        LOG_CPRINTF("[subsync] arena stack try=%u rc=%d free=%u largest=%u\n",
               (unsigned)SUB_SYNC_ARENA_STACK, (int)(created ? pdPASS : pdFAIL),
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        if (!created)
            ap_pool_arena_give(); /* 创建失败立即归还 */
    }
    /* 2) 堆梯兜底（竞技场被池会话占用/预留失败） */
    if (!created)
    {
        static const uint32_t kStacks[] = {14336, 12288, 10240};
        for (size_t i = 0; i < sizeof(kStacks) / sizeof(kStacks[0]); i++)
        {
            uint32_t freeI = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
            uint32_t largeI = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
            BaseType_t rc = xTaskCreate(subSyncTaskFn, "subsync", kStacks[i], nullptr, 1, &s_subTaskH);
            LOG_CPRINTF("[subsync] heap stack try=%u free=%u largest=%u rc=%d\n",
                   (unsigned)kStacks[i], (unsigned)freeI, (unsigned)largeI, (int)rc);
            if (rc == pdPASS)
            {
                created = true;
                used = kStacks[i];
                break;
            }
            s_subTaskH = nullptr;
        }
    }
    if (!created)
    {
        if (stackUsed) *stackUsed = 0;
        return false;
    }

    uint32_t t0 = millis();
    while (!s_subSyncDone && millis() - t0 < timeoutMs)
        vTaskDelay(pdMS_TO_TICKS(50));
    if (!s_subSyncDone)
    {
        /* 2.26.17 超时=detach：解除等待，任务转后台跑完（podsub 内层预算 540s
         * 自然收口）——原「cancel+20s 收尾+硬杀」让 16 源刷新永远半途而废反复
         * 重起（每轮从头重拉吃光预算，尾部源永远推不动，用户 13 源案实锤）；
         * 且 s_subCancel 从未桥接播客侧（s_prog.cancel 无写点），硬杀落在
         * httpGet/TLS 内=锁/内存残留隐患，一并消掉。电台侧 radioSubCancel()
         * 保留（radioSub 有真取消桥，立即中止省时间） */
        LOG_PRINTF("[subsync] wait timeout %ums -> detach (bg continue)\n", (unsigned)timeoutMs);
        radioSubCancel();
        s_bgTaskH = s_subTaskH;
        s_bgArenaBorrowed = arenaBorrowed;
        s_subTaskH = nullptr;
        if (stackUsed) *stackUsed = used;
        return true;
    }
    if (s_subTaskH)
    {
        vTaskDelete(s_subTaskH); /* 任务已 blocked：creator 侧同步归还 TCB/栈 */
        s_subTaskH = nullptr;
    }
    if (arenaBorrowed)
        ap_pool_arena_give();
    if (stackUsed) *stackUsed = used;
    return true;
}
/* 2.26.17：外层等待窗 240s→420s——FEED_MAX 16 实测 16 源全量刷新需 ~330s
 * （13 个 https RSS 源每个 TLS 握手+拉取 15-25s + 喜马专辑详情保底 2×50-90s），
 * 240s 窗到点 cancel+硬杀任务=每次刷新半途而废反复重起永远推不到尾部（feed10-13
 * 曾在收尾窗内到达的实锤）；podsub 内层预算 540s 不变（外层先到即收口）。
 * netSvc 阻塞本为此链既有行为（阻塞期心跳顺延），量变非质变 */
static void runSubscriptionSync(void) { runSubscriptionSyncLadder(0, 420000, NULL); }
/* 2.26.17 超时 detach 账：等待窗到点后任务不再被 cancel/硬杀——转后台跑完
 * （podsub 内层预算 540s 自然收口）。柄与 arena 归属由 s_bg* 接管，podsub_tick
 * 的收账点在任务完成沿归还（arena 14336 滞留至跑完，推送准入期间走池/动态兜底）；
 * ladder 入口重入守卫防并发。原 cancel 语义顺带修雷：s_subCancel 从未桥接播客侧
 * （s_prog.cancel 全仓无写点），超时后 vTaskDelete 硬杀在 httpGet/TLS 内=锁/内存
 * 残留隐患——detach 后不再硬杀 */
static void subSyncAttachFinish(void); /* 2.26.2 定义在后（netSvcTask 前） */

/* 2.23.133：WiFi begin 前内部堆水位门（低水位 begin 会 abort 死机，见 NetRadio 同款） */
static bool wifiBeginMemOk(void)
{
    return heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >= 25000;
}

/* 六修 §2.E lite 参数：lite=true 跳过 ota_check_cycle 与 rb_sync_once（开机首轮
 * 防自动刷机+目录同步抢网——互审 P1-5）；对时+心跳保留（mark-valid 收敛 OTA 回滚） */
static void netSvcCycle(bool lite = false)
{
    /* mode 2 预解析导入（订阅网站解析下发方案 §3/§4.2）：零网络——置于仓空/
     * WiFi/归属/OTA 一切门之前（断网、仓空、借用态都要能导入本地文件）；
     * 走栈梯任务（竞技场 14336B）与 RSS 路径同构，导入完即返回 */
    if (podsub_pending() && podsub_get_mode() == 2)
    {
        runSubscriptionSyncLadder(SUB_KIND_POD, 120000, NULL);
        subSyncAttachFinish();
        return;
    }
    char ssid[WSTORE_SSID_MAX + 1], pass[WSTORE_PASS_MAX + 1];
    if (!wifiStoreGet(0, ssid, sizeof(ssid), pass, sizeof(pass)))
        return; /* 仓空：等配网 */

    /* 连接策略（2.22.2 修复"检查更新连不上网"）：
     * own（owner==NONE 接管）→ 凭据仓逐条尝试（每条 12s——第 0 条失效不再一票否决，
     * 对齐网收 s_wifiIdx 轮询先例）；borrowed（他方持网）→ WiFi 已连直接用；断网则等
     * 10s 给对方重连（不接管，避免与网收重连状态机互抢），仍断以失败结算。 */
    bool own = false;
    /* §17.15 空闲窗口转 own（互审 P0-2）：网收/天气退页后 120s 保关联窗内 owner
     * 是"假持有"——不转 own 会话落 borrowed：心跳/检查/目录同步被跳过且下轮等 6h，
     * 升级下载自愈被 otaReconnectGuarded 拒绝。判 idle→请求立即释放→≤1s 等归属落地；
     * 真占用（bg 播放/页活动/借位中）释放请求在任务侧 no-op，超时后走原 borrowed */
    if (g_wifiOwner == WIFI_OWNER_NETRADIO && netradio_wifi_idle())
    {
        netradio_wifi_release_request();
        uint32_t t0 = millis();
        while (g_wifiOwner == WIFI_OWNER_NETRADIO && millis() - t0 < 1000)
            vTaskDelay(pdMS_TO_TICKS(50));
    }
    else if (g_wifiOwner == WIFI_OWNER_WEATHER && weather_wifi_idle())
    {
        weather_wifi_release_request();
        uint32_t t0 = millis();
        while (g_wifiOwner == WIFI_OWNER_WEATHER && millis() - t0 < 1000)
            vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (g_wifiOwner == WIFI_OWNER_NONE)
    {
        if (!wifiBeginMemOk())
        {
            LOG_PRINTLN("[netsvc] skip: low mem for wifi begin");
            return; /* 低内存不接管不 begin（防 phy init abort），下轮心跳再来 */
        }
        /* 2.23.127：借位/持有位活跃（AirPlay 页/投流/天气等长连接方在用网）不接管
         * ——接管后心跳尾会走关网路径，历史上无守卫=每轮心跳杀一次网（AirPlay 会话
         * 113 断连根因，真机 125 日志铁证）；保持 owner=NONE 走借用路径。
         * 音频推送解耦（方案 §3.2，互审 P0-2）：推送服务常驻态=用户明确要网——
         * own 会话照常接管（心跳/目录同步/OTA 全跑），收尾 kept 路径保持连接、
         * 关网责任交还服务宽限链；否则持网位恒亮→rb_sync_once（全仓唯一调用点）
         * 永不执行=在线电台目录同步常态停摆。
         * 远程控制（方案 §5.2）：rc_desired=用户明确要常驻网——own 接管同推送口径
         * （心跳/检查全跑；收尾 kept 因 WIFI_HOLD_RC 恒亮；关网责任在 rc 设置关/OTA suspend） */
        if (!wifiHoldActive() || cast_svc_serving() || rc_desired())
        {
            g_wifiOwner = WIFI_OWNER_OTA;
            own = true;
        }
    }
    bool borrowed = !own;
    bool connected = false;
    if (WiFi.status() == WL_CONNECTED)
    {
        connected = true;
    }
    else if (borrowed)
    { /* P1-5：等待中他方释放 owner（离页/停播）→ 立即接管主动连，不等满不等下轮 */
        uint32_t t0 = millis();
        while (WiFi.status() != WL_CONNECTED && millis() - t0 < 10000)
        {
            vTaskDelay(pdMS_TO_TICKS(1000));
            if (g_wifiOwner == WIFI_OWNER_NONE)
            {
                g_wifiOwner = WIFI_OWNER_OTA;
                own = true;
                connected = netSvcConnect();
                break;
            }
        }
        if (!connected)
            connected = (WiFi.status() == WL_CONNECTED);
    }
    else
    {
        connected = netSvcConnect();
    }

    if (connected)
    {
        otaConsumeCommands(NULL); /* 命令消费（2.22.4：只在有网时消费——断网保留命令位图，
                                     由 netSvc 命令期 30s 重试周期续命，不再一抖就丢） */
        /* running 槽位每会话打印（OTA 回滚判定取证：回滚后槽位会变） */
        const esp_partition_t *runSlot = esp_ota_get_running_partition();
        LOG_PRINTF("[netsvc] ip=%s gw=%s running=%s\n",
                      WiFi.localIP().toString().c_str(), WiFi.gatewayIP().toString().c_str(),
                      runSlot ? runSlot->label : "?");
        /* NTP 对时：SNTP 内部走 tcpip 线程（lwip 安全），借用态（网收持网）也必须做
         * ——v2.5 曾误圈进跳过范围致时钟不显示（2026-09-30 用户实测纠正） */
        configTzTime("CST-8", "ntp.aliyun.com", "pool.ntp.org"); /* 与 NetRadio/Weather 重复配置无害 */
        struct tm t;
        getLocalTime(&t, 3000); /* 阻塞等 SNTP 同步（任务上下文；10s→3s：AirPlay 共享
                                   期少占——NTP 已同步时 getLocalTime 立即返回） */

        /* 心跳/OTA 检查（DNS+HTTPClient+mbedtls）必须独占归属——这才是 lwip 竞态面；
         * 借用态跳过；归属中途被夺 → 门条件自然拦截 */
        /* 命令消费提到归属门外（2.22.1 修复）：be3c949 把消费圈进"独占归属"后，台标预取
         * 保活让网收长期持网（owner 长期非 NONE）→ 用户"检查更新"/'V' 命令永远悬置，
         * UI 显示陈旧快照"已是最新"。检查/升级走共享连接与 weather 借用同类（lwip 并发
         * 先例），升级执行体内部自有停播门槛；心跳保持独占（预取路径已有保活心跳）。 */
        if ((!borrowed && g_wifiOwner == WIFI_OWNER_OTA) ||
            /* 复核 P1-2 窄化：仅「AirPlay 持网（owner 被开场门挡在 NONE）且未投流」
             * 共享——网收/天气借用态仍维持历史独占纪律（lwip 竞态面） */
            (borrowed && g_wifiOwner == WIFI_OWNER_NONE &&
             (((g_wifiHoldBits & WIFI_HOLD_AIRPLAY) &&
               AirPlay::state() != AirPlayState::STREAMING) ||
              /* DLNA 持网且未拉流同样共享心跳连接（DLNA音频渲染器方案.md §5.3.7：
               * 防「页常开=OTA/命令永停」回归，2.22.1 存量症状同口径） */
              ((g_wifiHoldBits & WIFI_HOLD_DLNA) && !Dlna::streaming()) ||
              /* 远程控制持网共享心跳（docs/远程控制方案.md §5.2：rc 开启=WiFi 常驻，
               * 不入白名单=心跳/OTA 检查被静默跳过的章程级回归——互审 P0-3） */
              (g_wifiHoldBits & WIFI_HOLD_RC))))
        {
            ota_heartbeat_once(); /* 心跳 + mark-valid 提前路径（base_url 空时内部直回） */
            /* 2.23.127：AirPlay 页/投流持网期间心跳共享连接也跑（百字节级，lwip 多任务
             * 并发已有 weather 先例）——否则页常开=OTA/命令永停；大流量项仍限独占或
             * 投流让路：目录同步可能数百 KB，自动升级与音频抢带宽 */
            if (!lite && ota_effective_mode() >= 1)
                ota_check_cycle(); /* mode1=提示 / mode2=发现即升级（2.23.210 附录 T
                                      改造：取消「空闲才刷」门，直接停播升级；例外=
                                      响铃期 + §12 起 ext 播放中延后一周期） */
            if (!borrowed && !lite)
                if (radioSubPending() || podsub_pending())
                {
                    runSubscriptionSync(); /* 2.25.0 订阅刷新（16KB 临时任务；own 会话） */
                    subSyncAttachFinish(); /* 2.26.2 挂靠本次常规同步的 UI 状态结算 */
                }
        }
    }

    if (own && g_wifiOwner == WIFI_OWNER_OTA)
    {
        if (wifiHoldActive())
        {
            /* 2.23.127：持有位/借位活跃（AirPlay 等）——保留连接只还归属；
             * 关网责任交还持有方（AirPlayUI 释放收尾 60s 宽限链）。
             * 此前无守卫=每轮心跳杀网（AirPlay 断连根因，真机 125 日志铁证） */
            LOG_PRINTLN("[netsvc] wifi kept (hold active)");
            g_wifiOwner = WIFI_OWNER_NONE;
        }
        else
        {
            WiFi.disconnect(true, true);
            WiFi.mode(WIFI_OFF);
            g_wifiOwner = WIFI_OWNER_NONE;
        }
    }
}

/* ===== netSvc 窗口抑制（AirPush 窗口 v1.3 M1，方案 §3.3 第三洞来源） =====
 * 窗口期停 netsvc（OTA/心跳/对时暂停——用户推歌期升级检查错过下周期补）：
 * rcSuppress(true) 置旗→任务循环首判协作退出（8.2K 栈块归还=窗口池第三洞）；
 * 关窗 netSvcSuppress(false)+netSvcEnsure() 重建。窗口易失语义同 rcSuppress。 */
static volatile bool s_netSvcSuppress = false;
static volatile TaskHandle_t s_netSvcTaskH = NULL;

void netSvcSuppress(bool on)
{
    s_netSvcSuppress = on;
    LOG_PRINTF("[netsvc] suppress=%d (AirPush window)\n", (int)on);
    if (on && s_netSvcQ)
    {
        /* 队列踢醒（'M' 分支同款先例）：netSvc 可能阻塞在 6h xQueueReceive——
         * 不踢则抑制旗要 6h 后才被看到（窗口真机首轮实证 largest 不变根因） */
        int8_t wake = 0;
        xQueueSend(s_netSvcQ, &wake, 0);
    }
}

static void netSvcTask(void *); /* 定义在后（netSvcSuppress 区之后） */

void netSvcEnsure(void)
{
    if (s_netSvcTaskH == NULL)
    {
        xTaskCreate(netSvcTask, "netsvc", 8192, NULL, 1, (TaskHandle_t *)&s_netSvcTaskH);
    }
}

bool netSvcGone(void)
{
    /* 窗口腾洞判据（v1.3 M5）：抑制已置且任务已退（栈 8.2K 洞归堆）。
     * 非抑制态恒 false（任务在场）。CastService 开窗序列等它（≤10s——netsvc
     * 可能正在网络会话 cycle 中，收到队列踢后 cycle 完才退，共存回归实证 7.5s）。 */
    return s_netSvcSuppress && s_netSvcTaskH == NULL;
}

/* ================= 2.26.2 播放中强制刷新订阅（docs/播放中刷新订阅方案.md） =================
 * 显式刷新=最高优先级：暂停本地网络播放腾内存/网络 → 强制同步（不受 borrowed 门
 * 限制）→ 按 page/bg 分流恢复播放 → 结果码+文案。推送 tier1 不动；内存不足
 * tier2 停会话、tier2.5 停侦听面（均可明示/可自动重开）。请求由 UI 写入，
 * netSvcTask 在 suppress 检查之后消费（同一时刻仅一个）。 */
static volatile uint8_t s_subReqKind = 0;
static volatile uint32_t s_subReqGen = 0;
static volatile uint32_t s_subReqMs = 0;
static volatile uint8_t s_subExecGen = 0;
static volatile bool s_subAttach = false;      /* 挂靠既有常规同步（不另起请求） */
static volatile uint8_t s_subAttachKind = 0;
static bool s_subOwnerSet = false;             /* 本次把 g_wifiOwner 设为 OTA（出口归还） */

static void subSyncMsgFromModule(uint8_t kind, uint8_t *code, char *msg, uint32_t cap)
{
    *code = SUB_OK;
    msg[0] = 0;
    if (kind == SUB_KIND_RADIO)
    {
        RadioSubProgress p;
        radioSubProgressGet(&p);
        *code = p.result;
        char m[64];
        int c = 0, s = 0;
        bool lastOk = false;
        uint32_t at = 0;
        radioSubInfo(m, sizeof(m), &c, &s, &lastOk, &at);
        if (m[0]) snprintf(msg, cap, "%s", m);
    }
    else
    {
        PodSubProgress p;
        podsub_progress_get(&p);
        *code = p.result;
        char m[64];
        int f = 0, e = 0;
        bool lastOk = false;
        uint32_t at = 0;
        podsub_info(m, sizeof(m), &f, &e, &lastOk, &at);
        if (m[0]) snprintf(msg, cap, "%s", m);
    }
    if (!msg[0]) snprintf(msg, cap, "%s", subSyncResultText(*code));
}

/* 统一收尾：pending 结算 → 恢复播放 → 监听面恢复 → keep 重挂 → 清 HOLD/owner → 结果 */
static void subSyncConclude(uint8_t kind, uint8_t code, const char *msg, uint32_t podGen,
                            bool wasPlaying, bool pageAct, bool dlExt, bool suspended)
{
    bool success = (code == SUB_OK);
    char finalMsg[64];
    snprintf(finalMsg, sizeof(finalMsg), "%s", (msg && msg[0]) ? msg : subSyncResultText(code));
    if (kind == SUB_KIND_RADIO)
        radioSubForceSettle(success, finalMsg);
    else
        podsub_force_settle(success, finalMsg, podGen);
    podsub_set_forced_budget(0);
    bool restored = true;
    if (wasPlaying && !dlExt)
    {
        if (pageAct)
            netradio_cmd_play(-1, -1);
        else
            restored = netradio_restore_session();
        if (!restored && success)
            snprintf(finalMsg, sizeof(finalMsg), "%s，恢复播放失败", msg && msg[0] ? msg : "完成");
    }
    if (suspended)
        cast_resume_listeners();
    if (wasPlaying && !dlExt)
        netradio_wifi_keep_rearm(); /* 清 HOLD 前重挂 keep 锚（P2-a：防 1s tick 断网） */
    g_wifiHoldBits &= (uint8_t)~WIFI_HOLD_SUBSYNC;
    if (s_subOwnerSet)
    {
        if (g_wifiOwner == WIFI_OWNER_OTA) /* 恢复链可能已接管为 NETRADIO，不覆盖 */
            g_wifiOwner = WIFI_OWNER_NONE;
        s_subOwnerSet = false;
    }
    subSyncStateSet(success ? SUB_PHASE_DONE : SUB_PHASE_FAIL, kind,
                    success ? SUB_OK : code, finalMsg);
    LOG_CPRINTF("[subsync] done code=%u success=%d restored=%d msg=%s\n",
           (unsigned)code, (int)success, (int)restored, finalMsg);
}

static void subSyncForceExecute(void)
{
    uint8_t kind = s_subReqKind;
    uint32_t gen = s_subReqGen;
    uint32_t reqMs = s_subReqMs;
    s_subReqKind = 0;
    if (kind != SUB_KIND_RADIO && kind != SUB_KIND_POD)
        return;
    s_subExecGen = (uint8_t)gen;
    s_subCancel = false;
    SubSyncState st;
    subSyncStateGet(&st);
    if (st.phase != SUB_PHASE_PREPARE && st.phase != SUB_PHASE_RUN)
    {
        LOG_CPRINTF("[subsync] stale request gen=%u phase=%u (UI 已超时/清场)\n",
               (unsigned)gen, (unsigned)st.phase);
        return;
    }
    if (millis() - reqMs > 60000)
    {
        LOG_CPRINTF("[subsync] request too old (%lums) -> cancel\n", (unsigned long)(millis() - reqMs));
        subSyncStateSet(SUB_PHASE_FAIL, kind, SUB_ERR_CANCEL, "已取消");
        return;
    }

    /* mode 2 早分支（订阅网站解析下发方案 §4.6）：预解析导入零网络零停播——
     * 不进停播/联网/栈梯，直接在本任务上下文跑（importPrepared 全程堆缓冲，
     * 栈占用小）；wasPlaying 计算之前分流（方案 P0 明确次序） */
    if (kind == SUB_KIND_POD && podsub_get_mode() == 2)
    {
        uint32_t podGen = podsub_req_gen();
        subSyncStateSet(SUB_PHASE_RUN, kind, SUB_OK, "导入预解析清单");
        bool ok = podsub_sync_once();
        uint8_t code = SUB_OK;
        char m[64] = {0};
        subSyncMsgFromModule(kind, &code, m, sizeof(m));
        subSyncConclude(kind, ok ? SUB_OK : SUB_ERR_PARSE, m, podGen, false, false, false, false);
        return;
    }

    uint32_t podGen = (kind == SUB_KIND_POD) ? podsub_req_gen() : 0; /* 结算代际快照（conclude 传参） */
    bool wasPlaying = netradio_audio_active() || netradio_audio_up();
    bool pageAct = netradio_page_active();
    bool dlExt = Dlna::streaming() || netradio_ext_active();
    bool wasPush = AirPlay::streaming() || AirPlay::clientConnected() ||
                   Dlna::streaming() || netradio_ext_active();
    LOG_CPRINTF("[subsync] begin kind=%u wasPlaying=%d page=%d dlExt=%d push=%d free=%u largest=%u\n",
           (unsigned)kind, (int)wasPlaying, (int)pageAct, (int)dlExt, (int)wasPush,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));

    subSyncStateSet(SUB_PHASE_PREPARE, kind, SUB_OK, "准备刷新");

    /* 1) 停本地播放（DLNA ext 例外：与网收同引擎，停了=杀推流） */
    if (wasPlaying && !dlExt)
    {
        netradio_cmd_stop();
        uint32_t t0 = millis();
        while (netradio_audio_up() && millis() - t0 < 3000)
            vTaskDelay(pdMS_TO_TICKS(20));
        uint32_t last = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        for (int i = 0; i < 20; i++) /* 堆收敛：free 增幅<512B 或 ≤2s */
        {
            vTaskDelay(pdMS_TO_TICKS(100));
            uint32_t now = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
            if ((int32_t)(now - last) < 512)
                break;
            last = now;
        }
        subSyncStateSet(SUB_PHASE_PREPARE, kind, SUB_OK, "已暂停播放");
    }
    g_wifiHoldBits |= WIFI_HOLD_SUBSYNC;
    /* 竞技场若残留池态（上一会话已结束但未 tick 回收）：先归还，供同步任务静态栈用 */
    ap_pool_try_release();

    /* 2) 联网保证（未连：lastGood 优先逐条试，每条 ≤8s 总 ≤16s） */
    bool wifiOk = (WiFi.status() == WL_CONNECTED);
    if (!wifiOk)
    {
        if (g_wifiOwner == WIFI_OWNER_NONE)
        {
            g_wifiOwner = WIFI_OWNER_OTA;
            s_subOwnerSet = true;
        }
        uint8_t n = wifiStoreCount();
        uint32_t beginAll = millis();
        for (uint8_t i = 0; i < n && WiFi.status() != WL_CONNECTED; i++)
        {
            if (millis() - beginAll > 16000)
                break;
            char ssid[WSTORE_SSID_MAX + 1], pass[WSTORE_PASS_MAX + 1];
            if (!wifiStoreGet(i, ssid, sizeof(ssid), pass, sizeof(pass)))
                continue;
            if (!wifiCredsBeginAt(i))
                continue;
            uint32_t t0 = millis();
            while (WiFi.status() != WL_CONNECTED && millis() - t0 < 8000)
                vTaskDelay(pdMS_TO_TICKS(100));
        }
        wifiOk = (WiFi.status() == WL_CONNECTED);
    }
    if (!wifiOk)
    {
        subSyncConclude(kind, SUB_ERR_WIFI, "WiFi 未连接", podGen, wasPlaying, pageAct, dlExt, false);
        return;
    }

    /* 3) 同步（栈梯 + tier2 停推送会话 + tier2.5 停侦听面） */
    /* 2.26.40 进度窗根修（用户实锤「弹窗进度条纹丝不动突然成功/失败」）：自跑路径
     * 原全程停在 SUB_PHASE_PREPARE——UI pollCb 命中 PREPARE 分支恒显「准备刷新 0%」，
     * stageText/progressPct（含 podsub 逐 feed 15+55*got/total）代码从未被执行；
     * SUB_PHASE_RUN 只在挂靠路径设置过。此处进 RUN（不置 attach——自跑路径由
     * subSyncConclude 结算，attach=挂靠语义专属） */
    subSyncStateSet(SUB_PHASE_RUN, kind, SUB_OK, "刷新中");
    uint32_t timeoutMs = (kind == SUB_KIND_RADIO) ? 90000u : 120000u;
    bool created = runSubscriptionSyncLadder(kind, timeoutMs, NULL);
    if (!created && wasPush)
    {
        LOG_CPRINTF("[subsync] tier2: stop push sessions\n");
        AirPlay::abortSession();
        rtsp_server_drop_clients();
        Dlna::stopStream();
        for (int i = 0; i < 5 && !ap_pool_try_release(); i++)
            vTaskDelay(pdMS_TO_TICKS(200)); /* 等会话任务退净，归还竞技场 */
        created = runSubscriptionSyncLadder(kind, timeoutMs, NULL);
    }
    bool suspended = false;
    if (!created)
    {
        LOG_CPRINTF("[subsync] tier2.5: suspend listeners\n");
        cast_suspend_listeners();
        suspended = true;
        vTaskDelay(pdMS_TO_TICKS(300));
        ap_pool_try_release();
        created = runSubscriptionSyncLadder(kind, timeoutMs, NULL);
    }
    uint8_t code = SUB_ERR_MEM_TASK;
    char msg[64] = {0};
    if (!created)
    {
        snprintf(msg, sizeof(msg), "%s", "内存不足");
        subSyncConclude(kind, code, msg, podGen, wasPlaying, pageAct, dlExt, suspended);
        return;
    }

    /* 4) 结果（模块自报）+ 收尾 */
    subSyncMsgFromModule(kind, &code, msg, sizeof(msg));
    /* DLNA ext 在播时 note：本会话未停（tier1/tier2 语义） */
    if (dlExt && created)
        LOG_CPRINTF("[subsync] note: dlExt kept (engine shared, not stopped)\n");
    subSyncConclude(kind, code, msg, podGen, wasPlaying, pageAct, dlExt, suspended);
}

/* 挂靠既有常规同步：常规周期在 netSvcCycle 里跑，结束后由本函数结算 UI 状态 */
static void subSyncAttachFinish(void)
{
    if (!s_subAttach)
        return;
    uint8_t kind = s_subAttachKind;
    s_subAttach = false;
    uint8_t code = SUB_OK;
    char msg[64] = {0};
    subSyncMsgFromModule(kind, &code, msg, sizeof(msg));
    SubSyncState st;
    subSyncStateGet(&st);
    if (st.phase != SUB_PHASE_RUN || !st.attach)
        return; /* UI 已超时关闭/清场 */
    subSyncStateSet(code == SUB_OK ? SUB_PHASE_DONE : SUB_PHASE_FAIL, kind,
                    code, msg);
}

extern "C" uint8_t subSyncPrecheck(uint8_t kind, char *msg, uint32_t cap)
{
    if (msg && cap) msg[0] = 0;
    if (kind != SUB_KIND_RADIO && kind != SUB_KIND_POD)
        return SUB_ERR_BUSY;
    SubSyncState st;
    subSyncStateGet(&st);
    if (st.phase == SUB_PHASE_PREPARE || st.phase == SUB_PHASE_RUN || s_subReqKind != 0)
        return SUB_ERR_BUSY;
    /* mode 2 跳过 OTA 门（订阅网站解析下发方案 §4.6）：导入零网络零 flash 写竞争面；
     * 仅播客 kind 适用——电台刷新仍受 OTA 互斥约束。闹铃/抑制门保留 */
    if (ota_busy() && !(kind == SUB_KIND_POD && podsub_get_mode() == 2))
        return SUB_ERR_OTA;
    if (alarm_ring_active())
        return SUB_ERR_ALARM;
    if (s_netSvcSuppress)
        return SUB_ERR_SUPPRESS;
    if (kind == SUB_KIND_RADIO)
    {
        char u[8];
        if (!radioSubGetUrl(u, sizeof(u)))
            return SUB_ERR_NO_URL;
    }
    return SUB_OK;
}

extern "C" uint8_t subSyncForceRequest(uint8_t kind)
{
    char msg[64] = {0};
    uint8_t rc = subSyncPrecheck(kind, msg, sizeof(msg));
    if (rc != SUB_OK)
    {
        LOG_CPRINTF("[subsync] request reject rc=%u\n", (unsigned)rc);
        subSyncStateSet(SUB_PHASE_FAIL, kind, rc, msg[0] ? msg : subSyncResultText(rc));
        return rc;
    }
    /* 挂靠：常规同步已在跑（radioSubRefreshing/podsub_refreshing）→ 不排新请求 */
    if ((kind == SUB_KIND_RADIO && radioSubRefreshing()) ||
        (kind == SUB_KIND_POD && podsub_refreshing()))
    {
        s_subAttach = true;
        s_subAttachKind = kind;
        subSyncStateSet(SUB_PHASE_RUN, kind, SUB_OK, "刷新中");
        subSyncStateSetAttach(1);
        LOG_CPRINTF("[subsync] request attach kind=%u\n", (unsigned)kind);
        return SUB_OK;
    }
    s_subReqGen++;
    s_subReqMs = millis();
    s_subReqKind = kind;
    /* 置模块 pending（否则 radioSubSyncOnce 首行 !s_pending 直接返回=空跑；
     * 真机首测踩坑：done success=1 但无 [radiosub] 行） */
    if (kind == SUB_KIND_RADIO)
        radioSubRequestRefresh();
    else
        podsub_request_refresh();
    subSyncStateSet(SUB_PHASE_PREPARE, kind, SUB_OK, "准备刷新");
    netsvcKick(); /* 唤醒 netSvc 消费（阻塞在 6h 队列也立即醒） */
    LOG_CPRINTF("[subsync] request kind=%u gen=%lu\n", (unsigned)kind, (unsigned long)s_subReqGen);
    return SUB_OK;
}

extern "C" void subSyncForceCancel(void)
{
    s_subCancel = true;
    radioSubCancel();
    LOG_CPRINTF("[subsync] cancel requested\n");
}

static void netSvcTask(void *)
{
    vTaskDelay(pdMS_TO_TICKS(3000)); /* 避开开机峰（屏初始化/收音机探测/启动动画） */
    bool first = true; /* 六修 §2.E：首轮 lite 标记（跳过自动升级/目录同步） */
    for (;;)
    {
        /* 窗口抑制（v1.3 M1）：协作自拆（栈 8.2K 归还给窗口池 cut）；
         * 关窗由 netSvcEnsure() 重建（队列 s_netSvcQ 不删，命令位图保留） */
        if (s_netSvcSuppress)
        {
            LOG_PRINTLN("[netsvc] suppress -> task exit (re-arm via netSvcEnsure)");
            s_netSvcTaskH = NULL;
            vTaskDelete(NULL); /* 自删（rcTask 协作出口同款纪律） */
        }
        /* 2.26.2 强制刷新订阅：suppress 自拆之后、'M' 输入模式检查之前消费
         * （该窗口内 netSvc 任务阻塞在同步里=心跳/升级让路，符合「刷新优先」） */
        if (s_subReqKind)
            subSyncForceExecute();
        /* 'M' 输入模式：只收行不起网络会话（100ms 小片；30s 超时自退——真机验收
         * 发现的 P0：begin() 置标志时若本任务已进 6h 深睡则 poll 永不执行，
         * 'M' 激活时必须投队列唤醒（见 selftest 'M' 分支）） */
        if (ota_serial_input_active())
        {
            ota_serial_input_poll();
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        if (ota_cmd_expired(millis()))
        { /* 10min 未消费（一直连不上网）：清位图+置 FAIL（P0-2，防无限重试挤掉 6h 周期） */
            ota_drop_commands();
            ota_fail_msg("网络不可用，请检查 Wi-Fi");
            LOG_PRINTLN("[OTA] 命令超时（网络不可用）");
        }
        /* 六修 §2.E 先跑再睡（恢复 b61a3bb「先跑再睡」语义）：原序「先阻塞收队列
         * (wait 6h) 再 cycle」把首轮对时推到 boot+6h（f3d0e0f 循环反转回归，用户
         * 报障⑥「开机不对时」根因）。首轮延至 boot+20s（≈17s 补差）：避开开机内存峰
         * 与推送 castWifiEnsure/boot 默认网收页 wifiBegin 的抢网窗（互审 P1-5）；lite=
         * 只对时+心跳。此后有命令 500ms 冷却即起会话；无命令按周期。
         * 对时未成功（getLocalTime 假）→ wait 降 60s 短周期重试（互审 P1-4：低内存
         * 早退/连接失败不再等 6h）；成功后回 6h 静默重校 */
        if (first)
        {
            first = false;
            vTaskDelay(pdMS_TO_TICKS(17000));
            netSvcCycle(true); /* 首轮 lite：只对时+心跳（跳过自动升级/目录同步） */
        }
        else
        {
            netSvcCycle();
        }
        struct tm tchk;
        TickType_t wait = (ota_has_command() || radioSubPending() || podsub_pending()) ? pdMS_TO_TICKS(30000) /* 命令/订阅期 30s 重试 */
                      : (wifiStoreCount() > 0
                             ? (getLocalTime(&tchk, 0) ? pdMS_TO_TICKS(6UL * 3600UL * 1000UL)
                                                       : pdMS_TO_TICKS(60000))
                             : pdMS_TO_TICKS(60000)); /* 仓空 60s 轻轮询（配网成功无需重启即生效） */
        int8_t cmd;
        /* 批4 内存审计插桩（2026-11-06）：周期回传 netsvc 任务栈 HWM（降档判据） */
        LOG_PRINTF("[netsvc-mem] hwm=%u free=%u largest=%u\n",
                      (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)),
                      (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        xQueueReceive(s_netSvcQ, &cmd, wait); /* 超时=周期到点；命令到达=提前唤醒 */
    }
}

/* ================= LVGL 内存监控（真机首烧：轮盘整层淡入/transform 峰值观测） ================= */
static void mem_timer_cb(lv_timer_t *t)
{
    (void)t;
    /* core3 迁移后 LVGL 走 CLIB 分配（池在 PSRAM），lv_mem_monitor 恒 0 无意义；
     * 观测口径改为：内部堆 / PSRAM 剩余（网络收音机音频/配网内存看护的依据） */
    LOG_PRINTF("[MEM] int=%uK psram=%uK\n",
                  (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                  (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
}

/* ================= setup / loop ================= */

static void lvgl_task(void *); /* 前置声明（定义在 setup 后；setup 尾部创建本任务） */

/* §7.12 mbedTLS 分配器 PSRAM 换向（互审 PASS-WITH-NITS 全吸收）：本固件 mbedTLS 为
 * 运行期函数指针模式（MBEDTLS_PLATFORM_MEMORY；105 个库内编译单元全部经 mbedtls_calloc
 * 指针分配、零直连内部入口，nm 审计；SETUP_AND_TEARDOWN 未定义=设置不被重置）。
 * 一行换向把 SSL 记录缓冲 16,717B×2 + 证书链/握手结构（合计 ≥32K）迁出内部堆=https
 * 音频台从内存悬崖出局。影响面=全局 mbedTLS 用户：https 台 + AirPlay 配对/AES 原语 +
 * WPA3/EAP（PSRAM 经 esp_cache_msync，非对齐走 ≤1.6KB 内部 DMA bounce——非零拷贝，
 * 错误是返回不是崩；真机盯 Cache sync failed/Failed to allocate memory/
 * esp_aes_dma_start failed 三类日志）。
 * OTA 默认 base_url 是 http 明文不走 TLS（互审 P1-1 勘误）。挂点须早于一切 TLS 用户
 * （netSvc/cast_svc_init 都在 setup 后段），启动期无 TLS 在途分配=零配对问题。 */
static void *psTlsCalloc(size_t n, size_t s)
{
    void *p = heap_caps_calloc(n, s, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p)
        p = heap_caps_calloc(n, s, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); /* PSRAM 满回退 */
    /* 互审 P1-3：大块打点（≥8KB）——SSL 33K 迁出的直接证据；小分配不刷屏 */
    if (p && n * s >= 8192)
        LOG_PRINTF("[tls] calloc %ux%u -> %s\n", (unsigned)n, (unsigned)s,
                      esp_ptr_external_ram(p) ? "psram" : "internal");
    return p;
}

/* PSRAM 堆统计损坏定位（2026-11-02 P1-3 根因；-D WDAV_DIAG 才编译）：
 * 分阶段打印 multi_heap_info（fblocks/largest/free）+ 完整性检查，二分首次损坏点。
 * 背景：真机 free=8.2MB 但 fblocks=0/largest=0，而 ps_malloc 1MB 仍成功 → 分配器可用、
 * 统计被写坏（与 92B canary / P0 同族）。 */
#ifdef WDAV_DIAG
static void psramStageProbe(const char *tag)
{
    multi_heap_info_t hi;
    heap_caps_get_info(&hi, MALLOC_CAP_SPIRAM);
    bool ok = heap_caps_check_integrity_all(false);
    LOG_PRINTF("[psram] %-12s fblocks=%u largest=%u free=%u integrity=%d int_free=%u\n",
                  tag ? tag : "?", (unsigned)hi.free_blocks, (unsigned)hi.largest_free_block,
                  (unsigned)hi.total_free_bytes, (int)ok,
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}
#else
static inline void psramStageProbe(const char *) {}
#endif

void setup()
{
    Serial.begin(115200);
    Serial.setTxTimeoutMs(0); /* D.2：USB-CDC 无主机接收时写会阻塞（ms~数十 ms 级），
                                 由取流任务打印会反向制造断流假象，污染遥测判据（互审 P2） */

    mbedtls_platform_set_calloc_free(psTlsCalloc, free); /* §7.12：必须早于一切 TLS 用户 */

    /* 2.26.13 全局日志门（docs/全局日志门方案.md §2.1）：NVS 装载+esp_log 侧应用，
     * 必须先于一切 [boot] 打印——默认关（2026-11-12 用户拍板）=开机即静音；
     * 曾开过的设备由此恢复开门态。设置页「日志输出」/~log 旁路运行期切门 */
    logGateBegin();


    /* 2.25.13（用户定案）：全局小分配转 PSRAM（>512B 一律外部）——内部堆只留
     * DMA/任务栈等硬需求，抬高 largest，修复推送准入（free≥36K && largest≥9216）
     * 在 FM/网收在播时被拒。下限=512 见 MemPolicy.h（LittleFS/NVS 512B 页块贴线）。 */
    heap_caps_malloc_extmem_enable(APP_EXTMEM_THRESHOLD);
    LOG_PRINTF("[boot] extmem threshold=%u (malloc >%uB -> PSRAM)\n",
                  (unsigned)APP_EXTMEM_THRESHOLD, (unsigned)APP_EXTMEM_THRESHOLD);

    /* 断流死机取证（方案 §2.1）：复位原因首行直打（1=POWERON 正常；701/702/703=panic/WDT 族=死机归因） */
    LOG_PRINTF("[boot] reset_reason=%d\n", (int)esp_reset_reason());
    LOG_PRINTLN("[tls] allocator -> psram-preferred"); /* §7.12 挂载留痕（挪后保首行取证，码审 P2-6） */
    crashlog_init(); /* §17.1 免串口取证：读 RTC 崩溃残留+复位原因（关于页/心跳读出） */
    netimesync_init(); /* §17.13e 对时公共方法（防重入旗复位） */

    /* -1) 深睡唤醒（拨轮按压/BOOT 键/timer 闹钟）：先释放休眠期 pad hold——POWER_ON 可能被
     *     hold 钉在低，未释放前拉高无效（方案 §3.3.2）。必须最顶，先于一切外设初始化。
     *     唤醒原因用位图口径（P2-3）：多源同时唤醒 esp_sleep_get_wakeup_cause 单值可能丢源 */
    uint64_t wakeCauses = esp_sleep_get_wakeup_causes();
    bool alarmWake = (wakeCauses & BIT64(ESP_SLEEP_WAKEUP_TIMER)) != 0;
    if ((wakeCauses & ~BIT64(ESP_SLEEP_WAKEUP_UNDEFINED)) != 0)
    {
        LOG_PRINTF("[SLEEP] wake causes=0x%08X%08X (reboot)\n",
                      (unsigned)(wakeCauses >> 32), (unsigned)wakeCauses);
        /* 休眠期 rtc_gpio_init 过的脚逐个 deinit（IDF5 API 按引脚），回到普通 GPIO 复用，
         * 之后由既有 pinMode/模块初始化重新接管 */
        const gpio_num_t sleepPins[] = {
            (gpio_num_t)PIN_SYS_MUTE, (gpio_num_t)PIN_AMP_EN,
            (gpio_num_t)PIN_PCM5102_EN, (gpio_num_t)PIN_RADIO_EN,
            (gpio_num_t)PIN_BTN_1, (gpio_num_t)PIN_ENC_PUSH};
        for (gpio_num_t p : sleepPins)
        {
            rtc_gpio_hold_dis(p);
            rtc_gpio_deinit(p);
        }
        gpio_hold_dis((gpio_num_t)PIN_LCD_BL);
        gpio_deep_sleep_hold_dis();
    }

    /* -0.5) 时区显式设置（P1-4）：configTzTime 只在 netSvc 联网分支执行，开机未联网时
     * TZ 保持 UTC——闹钟臂期/响铃时刻判定必须本地时区，与 configTzTime 幂等共存 */
    setenv("TZ", "CST-8", 1);
    tzset();
    alarm_tz_ready();

    /* 0) WiFi 凭据仓：NVS → RAM 镜像（后续 NTP/配网首页判定都依赖；docs/WiFi配网方案.md §5）
     *    配网任务同处初始化（队列/互斥锁/任务；漏调则首次引导 wifiProvStart 入队空句柄必崩） */
    psramStageProbe("s0_prestore"); /* PSRAM 统计基线（应用代码执行前） */
    wifiStoreInit();
    configStoreInit(); /* 配置存储（LittleFS/双槽 manifest；docs/设备配置门户方案.md §A0） */
    radioSubInit();    /* 2.25.0 电台 TXT 订阅状态（NVS） */
    podsub_init();     /* 2.25.0 播客订阅清单（LittleFS /pod） */
    psramStageProbe("s1_cfg");

    /* §7.16/#4 newlib FILE 槽+锁预初始化（切源悬崖底 abort 根治·v3 提额）：
     * v1 放 setup 最前=LittleFS 未挂载 fopen 全败（preinit 0/12 实锤）形同虚设；
     * v2 12 个=高水位不够（第 13 个 FILE 的槽+锁 malloc 在悬崖底 abort，真机
     * stress 三轮实锤）。newlib FILE 槽池全局共享、fclose 复用不销毁锁——一次建
     * 32 个（≈5.8KB 内部堆）覆盖任意尖峰并发，运行期 fopen 不再 malloc 槽/锁。 */
    {
        FILE *keep[32];
        int n = 0;
        for (int i = 0; i < 32; i++)
        {
            char p[32];
            snprintf(p, sizeof(p), "/cfg/net/probe%02d.tmp", i);
            keep[i] = fopen(p, i == 0 ? "w" : "r");
            if (!keep[i]) /* 不存在则写建（首个探针文件落盘，后续轮次 r 可开） */
                keep[i] = fopen(p, "w");
            if (keep[i])
                n++;
        }
        for (int i = 0; i < 32; i++)
            if (keep[i])
                fclose(keep[i]);
        LOG_PRINTF("[boot] newlib FILE slots preinit: %d/32\n", n);
    }
    psramStageProbe("s2_fileslots");

    wifiProvInit(); /* 附录 Q：只建队列/互斥；wprov 任务改按需创建+停泊 30s 自灭 */
    /* 2026-11-02：配网成功收尾后踢醒 netSvc 立即重建会话（否则时间已同步时等 6h 周期）。
     * 回调只做队列投递，s_netSvcQ 未建时内部自行忽略。 */
    wifiProvSetDoneHook(netsvcKick);

    /* 0.5) 全局音量真源（含旧档一次性迁移；必须先于两台收音机 init，方案 §3.7.1） */
    volmap_init();
    alarm_init();       /* 闹钟 NVS 读入（P1-4：tz 已就绪） */
    sleep_timer_init(); /* 休眠倒计时（会话态不持久化，重启回未设） */
    psramStageProbe("s3_volalarm");

    /* 1) 收音机电源（RADIO_EN IO15）先上电（高有效）。2026-10-26 用户定案：IO15 仅控
     *    收音机轨，不控屏（旧"屏幕电源"注释作废）。功放 GPIO10 交由 Radio 模块按页面
     *    进出控制，此处不再拉高（非收音机页保持低，避免无声底噪）；
     *    运行期 FM 关闭即由 Radio 模块拉低硬断电（docs/RADIO_EN硬下电方案.md） */
    pinMode(PIN_RADIO_EN, OUTPUT);
    digitalWrite(PIN_RADIO_EN, HIGH);
    delay(100);

    /* 1.5) 收音机：建 I2C + radio 任务（SI4732 上电探测在任务内完成） */
    radio_init();
    psramStageProbe("s3c_radio");

    /* 1.6) 网络收音机：建队列/快照/NVS（任务懒启动，进页才连 WiFi） */
    netradio_init();
    psramStageProbe("s3d_netradio");

    /* 1.65) 日历天气：建队列/快照/NVS 缓存（任务懒启动，进页才连 WiFi；docs/日历天气方案.md） */
    weather_init();
    psramStageProbe("s3e_weather");

    /* 1.66) netSvc 网络服务任务（原 ntpTask 扩编：对时+心跳+OTA 检查/刷写；
     * 栈 16384 对齐 wprov 先例——下载缓冲已下沉静态数组，此处为 HTTPClient/JSON
     * 调用链余量；仓空 60s 轻轮询，配网成功无需重启即生效） */
    s_netSvcQ = xQueueCreate(4, sizeof(int8_t));
    ota_set_wake_fn(netsvcKick);          /* UI 命令踢醒（附录 Q P0-1） */
    ota_set_reconnect_fn(otaReconnectGuarded); /* 下载自愈重连（P1-2） */
    ota_set_rc_suspend_fn(rc_ota_suspend); /* 远程控制 OTA 停服（方案 §5.6；只落旗零竞态） */
    ota_set_rc_idle_fn(rc_ota_idle);       /* rc 收敛判据注入（互审 P1-14 双注入解 LDF 环） */
    ota_agent_init();
    psramStageProbe("s3f_ota");
    /* 批4 右尺寸（2026-11-06）：16384→8192——HWM 实测仅用 ~1.7K（[netsvc-mem] 插桩），
     * 8192 留 4.8×；SSL/mbedTLS 记录缓冲已 PSRAM 换向（psTlsCalloc），深调用链栈帧
     * 已实测安全。烧录后跑 OTA cycle+HTTPS 台+目录同步回归验证。 */
    netSvcEnsure();
    psramStageProbe("s3g_netsvc_task");

    /* 1.7) PCM5102 使能（IO14，2026-09-26 用户确认：自定义板专用脚、无按键冲突；
     * 输出推挽。原实现把 IO14 误认为 POWER 键而悬空/上拉，DAC 处于不定电平
     * = 网络收音机无声根因。
     * IO14=电源控制使能（外部电路，2026-10-14 用户纠正）：附录 F 会话化——
     * 开机默认 LOW（不开网收=省电），NetRadio 起播拉高（翻转后 100ms 上电稳定窗）
     * 停播终态拉低 */
    pinMode(PIN_PCM5102_EN, OUTPUT);
    digitalWrite(PIN_PCM5102_EN, LOW);

    /* 2) 背光 LEDC（初始灭，启动动画 80~430ms 渐亮） */
    brightness_init();
    uiSkinSet(disp_skin()); /* P2 换肤：NVS disp/skin 恢复（UiTheme 铁律——启动读一次，绘制路径不碰 NVS） */

    /* 3) 编码器：上拉输入，低电平有效 */
    pinMode(PIN_ENC_A, INPUT_PULLUP);
    pinMode(PIN_ENC_B, INPUT_PULLUP);
    pinMode(PIN_ENC_PUSH, INPUT_PULLUP);

    /* 4) 电池 ADC（立即采一次，菜单首帧状态栏即有数据） */
    battery_init();
    battery_sample();

    /* 5) esp_lcd i80 + ST7789（DMA） */
    lcd_init();

    /* 6) LVGL */
    lv_init();
    lv_tick_set_cb(my_tick_cb);
    psramStageProbe("s4_lvgl");
    /* 皮肤二次应用（互审 P1-6）：步骤 2 的 uiSkinSet 早于 lv_init，宣纸肤的
     * uiLcdGridApply 当时被 lv_is_initialized() 门拦下（防 NULL 解引用）；此处
     * display/top layer 就绪后补挂格栅覆层（uiSkinSet 幂等，仅重跑覆层挂载） */
    uiSkinSet(disp_skin());

    /* 渲染缓冲双块 12.8K×2 下放 PSRAM（§17.16 内存治理）：S3 LCD_CAM 由 AHB-GDMA
     * 搬运且 access_ext_mem=true 可零拷贝直读 PSRAM；esp_lcd i80 驱动对 PSRAM 源
     * 在投递 DMA 描述符前自动 esp_cache_msync(C2M) 写回（互审反汇编实证 libesp_lcd.a）。
     * 内部堆净释 25.6K——播放中 free 从 15-20K（NetLogo.cpp:31 实测口径）抬回 40K+，
     * 呼起轮盘内存门（free<12K）余量翻倍，与 §17.15 WiFi 保关联窗共存。
     * 64B 对齐=cache line 口径的推荐做法（本总线 ext_mem_align 实测=1B 无硬约束，
     * 留裕量防 IDF/bus 配置漂移）；PSRAM 分配失败回退内部 DMA 保险丝（功能不劣化）。
     * 真机 FPS 若掉帧（WiFi/台标/音频同载场景），回滚点=本节（docs §17.16） */
    uint8_t *buf1 = (uint8_t *)heap_caps_aligned_alloc(64, BUF_SIZE, MALLOC_CAP_SPIRAM);
    uint8_t *buf2 = (uint8_t *)heap_caps_aligned_alloc(64, BUF_SIZE, MALLOC_CAP_SPIRAM);
    if (!buf1 || !buf2)
    {
        if (buf1) heap_caps_free(buf1); /* 单块失败也整体重分，防一半 PSRAM 一半内部混置 */
        if (buf2) heap_caps_free(buf2);
        buf1 = (uint8_t *)heap_caps_malloc(BUF_SIZE, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        buf2 = (uint8_t *)heap_caps_malloc(BUF_SIZE, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        LOG_PRINTLN("[MEM] draw buf fallback INTERNAL");
    }
    if (!buf1 || !buf2)
    {
        LOG_PRINTLN("[ERR] LVGL buffer alloc failed");
        while (true) delay(1000);
    }
    LOG_PRINTF("[MEM] drawbuf @ %p/%p (PSRAM=%d)\n", buf1, buf2,
                  (int)esp_ptr_external_ram(buf1)); /* 落位取证：PSRAM 地址 0x42xxx vs 内部 0x3FCx */

    /* 2.23.90 drawbuf 尾后 canary（四崩取证网：四崩全部 LVGL 渲染链崩+野指针为像素/
     * 样本值形态，渲染缓冲本身是 PSRAM 内"每帧写像素"的最大写者——越界写假说的裁决
     * 者。双块各跟独立 16B 魔数，1s 周期校验，破损打日志+flush（防崩溃吞日志）） */
    {
        static uint32_t *s_canD1 = NULL, *s_canD2 = NULL; /* 静态：校验定时器闭包外读 */
        static const uint32_t cw = 0xC2A5A9E1u;
        s_canD1 = (uint32_t *)heap_caps_malloc(16, MALLOC_CAP_SPIRAM);
        s_canD2 = (uint32_t *)heap_caps_malloc(16, MALLOC_CAP_SPIRAM);
        if (s_canD1) s_canD1[0] = s_canD1[1] = s_canD1[2] = s_canD1[3] = cw;
        if (s_canD2) s_canD2[0] = s_canD2[1] = s_canD2[2] = s_canD2[3] = cw;
        lv_timer_create([](lv_timer_t *) {
            if (s_canD1 && (s_canD1[0] != cw || s_canD1[3] != cw))
            {
                LOG_PRINTF("[MEM] CANARY BROKEN drawbuf1 v0=%08X v3=%08X\n",
                              (unsigned)s_canD1[0], (unsigned)s_canD1[3]);
                Serial.flush();
            }
            if (s_canD2 && (s_canD2[0] != cw || s_canD2[3] != cw))
            {
                LOG_PRINTF("[MEM] CANARY BROKEN drawbuf2 v0=%08X v3=%08X\n",
                              (unsigned)s_canD2[0], (unsigned)s_canD2[3]);
                Serial.flush();
            }
        }, 1000, NULL);
    }

    disp = lv_display_create(DISP_W, DISP_H);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565_SWAPPED);
    lv_display_set_flush_cb(disp, flush_cb);
    lv_display_set_buffers(disp, buf1, buf2, BUF_SIZE, LV_DISPLAY_RENDER_MODE_PARTIAL);

    /* 7) 页面装配：首页按凭据仓状态选择（docs/WiFi配网方案.md §8.4）——
     *    NVS 无凭据且未跳过 → 首页=配网页（首次引导）；否则菜单。
     *    配网页退出目的地=菜单（首次引导 home 即配网页，退出须复位首页防陷阱）。
     *    闹钟唤醒（§2.2.3）：跳过 BootAnim 直上收音机页 + 显式补背光（跳过动画=无人
     *    渐亮，P1-2），强制 FM（不恢复 NVS 上次波段——可能停在 SW/SSB，P2-5） */
    bool needProv = (wifiStoreCount() == 0 && !wifiStoreSkipGet());
    app_ui_set_home(needProv ? &wifiProvPage : &menuPage);
    wifiProvUI_setExitPage(&menuPage);
    wifiProvUI_setOkPage(&weatherPage); /* 配网成功→跳日历天气页（v3.1，进页自动连 WiFi/对时/拉天气） */
    if (alarmWake)
    {
        alarm_boot_wakeup(); /* 进入响铃态（渐强/贪睡/停止由 tick 与手势驱动） */
        app_ui_init(&radioPage);
        brightness_apply(brightness_get()); /* 显式补背光（P1-2） */
        radio_cmd_mod(MOD_FM);              /* 起床强制 FM（P2-5；VHF 段记忆频率随 bandSwitch 恢复） */
        LOG_PRINTLN("[alarm] boot: radio page + FM");
    }
    else
    {
        /* 开机默认页（docs/开机默认方案.md §4）：仅正常开机路径参与——首次引导
         * （needProv）与闹钟唤醒都不设出口；首屏恒为 bootPage，动画播完/按压跳过
         * 后由 boot_finish 切入。映射表须与 sim/main.cpp 装配镜像同步（sim 不编本文件） */
        if (!needProv)
        {
            const AppPage *bootDest = NULL;
            switch (disp_bootpage())
            {
            case 1: bootDest = &weatherPage; break;   /* 日历天气 */
            case 2: bootDest = &radioPage; break;     /* 收音机 */
            case 3: bootDest = &netRadioPage; break;  /* 网络收音机 */
            default: break; /* 0=主菜单 / 脏值：不设出口，动画完回主菜单 */
            }
            if (bootDest)
                bootanim_set_exit_page(bootDest);
        }
        app_ui_init(&bootPage);
    }
    s_lvgl_ready = true;
    psramStageProbe("s5_ui");

    /* 拨轮格数档（docs/设置菜单扩展与全局音量方案.md §拨轮格数）：NVS dialdet
     * 0=15格原装 4计数/格（默认）/ 1=30格半周期 2计数/格（EC11B 类），开机即按档解码 */
    {
        DialConfig dialCfg;
        dialCfg.countsPerDetent = disp_dialdet() ? 2 : 4;
        s_dial.begin(dial_event_cb, NULL, /* invert= */ true, dialCfg); /* 实物顺时针解码为负，取反 */
    }
    /* 拨轮 2ms 硬采样定时器（esp_timer 高优任务，不受渲染停顿影响；事件经 SPSC 环由 enc_timer_cb 出环） */
    {
        const esp_timer_create_args_t encTmrArgs = {
            .callback = &enc_hw_sample_cb,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "enc_sample",
        };
        esp_timer_handle_t encHwTmr = NULL;
        esp_timer_create(&encTmrArgs, &encHwTmr);
        esp_timer_start_periodic(encHwTmr, 2000); /* 2ms */
    }
    /* 四物理按键（新主板）：引脚 -1=不配 GPIO 不碰 NVS（旧板/现板零影响）；
     * 收藏持久化设备侧装配（NVS fav 域，先 blob 后计数） */
    hwKeysBegin();
    favStoreNvsAttach();
    lv_timer_create(enc_timer_cb, 5, NULL);
    lv_timer_create(bat_timer_cb, 500, NULL);
    lv_timer_create(selftest_timer_cb, 100, NULL); /* 串口自测钩子 */
    /* 2026-11-08 花屏兜底（用户 B354 实拍）：偶发传输误码的错行只能等该区域下次局部
     * 重绘自愈（静态区可残留很久）——10s 周期整屏 invalidate 让任何花行最长存活 ≤10s；
     * 总线负载 ≈108KB/10s ≈ 11KB/s 可忽略 */
    lv_timer_create(repaint_guard_cb, 10000, NULL);
    lv_timer_create(mem_timer_cb, 2000, NULL);     /* LVGL 内存峰值观测（2s 周期） */
    lv_timer_create(alarm_tick_cb, 1000, NULL);    /* 闹钟兜底/响铃 tick（1s，方案 §2.2.4 P2-6） */
    /* 调试信息开关（2026-11-03）：开=左下角内存浮窗（lv_layer_top 跨页常显 1s 自刷），
     * 默认关=不建对象/不建 timer；设置页「设备参数→调试信息」即时切换。 */
    uiMemOverlaySetEnabled(disp_dbgmem() != 0);
    /* 2.25.36：预留 client 6144 + worker 4096 两块（12K）——它是池里最大块且碎片态无落点；
     * audio/ctrl/ap_play 各 3K 走堆（3K 洞常见）。
     * 2.26.2：12K→15K——订阅强制刷新在碎片态（停播后 largest≈5.1K）无连续栈可建，
     * 借同一竞技场做 xTaskCreateStatic 栈：14336B + 16B 对齐 + 余量；同步任务
     * 栈 HWM 实测将回填（真机 12272 档已触发 canary → 必须 ≥14336）。 */
    if (!ap_pool_reserve(15 * 1024))
        LOG_PRINTLN("[boot] client stack reserve failed (fallback heap)");

    cast_svc_init(); /* 音频推送服务：boot 按两协议 NVS 开关拉起常驻后台服务（方案 §3.2；
                      * 不进页手机即可搜到设备；开关关=服务不加载。仲裁/准入/持网位随服务走） */
    rc_ui_init(); /* 远程控制：NVS disp/rc 开=置 WIFI_HOLD_RC+建 rcTask/执行器 timer
                   * （rcTask 自等 WiFi 后监听 8123；关=零占用，方案 §5.2） */
    psramStageProbe("s6_cast");

    /* 2026-11-02（用户验收：对时提前到 3~5s）：开机默认页=网收时，提前在这里发起 WiFi——
     * 页面要等启动动画结束（~4s）才 PAGE_ENTER，等它自己连会把首个 GOT_IP 拖到 ~5.8s。
     * 条件：①闹钟唤醒（强制进收音机页）不拉；②首次引导（配网页）不拉；③推送已开时不拉
     * ——castWifiEnsure 本来 ~1.9s 就连，重复 begin 会互相打断（互审 P2）；④网收开关关/
     * 默认页非网收时不拉。失败无妨：页面 enter 的 wifiBegin 与重试链兜底。 */
    if (!alarmWake && !needProv && disp_bootpage() == 3 &&
        cast_push_proto_get() == CAST_PUSH_OFF)
        wifiCredsBeginAt(wifiStoreLastGood());

    /* LVGL 任务：pinned core0 prio2（v2.5 用户实验定案，见 lvgl_task 注释）。
     * 栈 12KB：lv_timer_handler 调用链（页面重绘/自测钩子/netPlayUI_tick） */
    xTaskCreatePinnedToCore(lvgl_task, "lvgl", 12288, NULL, 2, NULL, 0); /* §7.33 12K：fav 跳转解析链（favResolveNet 全目录扫描+littlefs/flash IPC 深链 ~2K）叠加渲染深度后 8K 栈金丝雀间歇爆（真机 J3 实锤 Stack canary watchpoint (lvgl)）；+4K 内部 RAM 换收藏链稳定 */

    /* 2026-10-25 死机防御（用户 B354 实证：无网态双击波段菜单彻底挂死→拔电 rs=PON；
     * 十轮真机复现未果=根因未定位，先上「挂死可自愈+现场可上报」防线）：
     * lvgl/loop 双任务订阅任务看门狗——死循环 ~5s（平台默认值已 init，12s 重配置
     * 被 INVALID_STATE 容错跳过；实测 'K' 验证 6s 咬）→ TWDT panic（Arduino panic
     * 包装钩子落 RTC backtrace）→自动复位→心跳 rs=TWDT.PC.BT… 上报 NAS=下次死机
     * 直接定位根因。全项目此前零 esp_task_wdt 订阅（实证形态=彻底哑死只能拔电）。
     * 误咬风险审计：lvgl 最长合法链 favResolveNet 深链 ~2s<<5s ✓ */
    {
        esp_task_wdt_config_t wdt_cfg = {};
        wdt_cfg.timeout_ms = 12000; /* 期望值；已 init 时保持平台默认 5s（实测安全） */
        wdt_cfg.idle_core_mask = 0; /* 不新增 idle 订阅（保持平台默认；显式订阅双任务已足够） */
        wdt_cfg.trigger_panic = true; /* 走 panic handler 拿 backtrace（CrashLog RTC 钩子+复位原因上报） */
        esp_err_t e1 = esp_task_wdt_init(&wdt_cfg); /* 已 init 时=INVALID_STATE（默认 5s 也安全） */
        if (e1 != ESP_OK && e1 != ESP_ERR_INVALID_STATE)
            LOG_PRINTF("[INIT] task wdt init err=%d\n", (int)e1);
        TaskHandle_t h = xTaskGetHandle("lvgl");
        if (h)
        {
            esp_err_t e2 = esp_task_wdt_add(h);
            LOG_PRINTF("[INIT] lvgl task wdt add=%d\n", (int)e2);
        }
        esp_task_wdt_add(NULL); /* loopTask（本上下文）；空转 1s 心跳喂狗 */
    }

    LOG_PRINTLN("[INIT] 产品固件启动, free heap: " + String(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
    /* PSRAM 硬件探测（板定义 memory_type=qio_opi 按 S3R8 写的；项目此前按"无 PSRAM"推演，
     * 若实测 >0 说明模组带 PSRAM（丝印应为 ESP32-S3R8/R2），内存扩容可走 docs/网络收音机方案.md 实施状态节的回滚路径 */
    LOG_PRINTF("[INIT] psram: found=%d size=%u free=%u\n",
                  (int)psramFound(), (unsigned)ESP.getPsramSize(), (unsigned)ESP.getFreePsram());
    wdav_heap_probe("boot"); /* 诊断：开机初始化完成后（界定坏块是否先于本页存在） */
}

/* LVGL 专用任务（v2.5 用户实验定案）：pinned core0 prio2——核 1 留给音频任务
 * （prio3 独占，节拍 10ms），LVGL 在核 0 与网收取流（prio2 同级分时，其大部分
 * 时间阻塞于 recv）共存；WiFi RX 突发期（prio 23/18 同核）会短暂抢占渲染，属
 * 已知代价。loopTask（core1 prio1）退化为空转。LVGL 仍单线程：所有 LVGL 调用
 * （定时器/页面/自测钩子）都在本任务上下文 */
static void lvgl_task(void *)
{
    uint32_t s_crashBeaconAt = 0; /* §17.10 水位信标节流（60s→15s 粒度细化） */
    for (;;)
    {
        if (millis() - s_crashBeaconAt >= 15000)
        {
            s_crashBeaconAt = millis();
            crashlog_beacon(); /* lvgl 任务高水位入 RTC（重启后残留=崩溃前最后水位） */
        }
        ota_mark_tick(millis()); /* OTA pending 态 90s 存活基线 mark（方案 §6.4） */
        if (!ota_busy() && !subSyncForceActive())
        { /* 升级/订阅强制刷新全程禁自动熄屏/定时休眠（进度页黑屏=误伤；深睡复位=触发回滚/腰斩刷新）。
             响铃期同禁熄屏（P2-4：无人操作到点黑屏=横幅消失误关闹钟） */
            if (!alarm_ring_active())
                brightness_autooff_tick(); /* 自动熄屏检查（随 LVGL 同上下文） */
            sleep_timer_tick();        /* 定时休眠到点检查（方案 §3.3；含屏障，超时自恢复） */
        }
        uint32_t wait = lv_timer_handler();
        esp_task_wdt_reset(); /* 2026-10-25 死机防御：每轮喂狗（timer_handler 最深合法链 ~2s<<12s） */
        vTaskDelay(pdMS_TO_TICKS(wait > 30 ? 30 : (wait ? wait : 4)));
    }
}

void loop()
{
    /* §17.15 关网窗消费（互审三轮 P1-A）：netSvc 周期最长 6h 撑不起 120s 窗，
     * 移本处 1s 节拍高频驱动（任务在/不在都覆盖；wifiIdleCloseNow hold-aware） */
    netradio_wifi_keep_tick();
    podsub_tick(); /* 2.26.15 名称缓存失配自愈（弹层有集数列表空案）：任务侧 loadAllNames */
    /* 2.26.17 超时 detach 的后台任务收账：完成沿（done 后 blocked 在 exitSem）
     * 删任务+归还 arena——arena 14336 滞留至后台跑完（最长 podsub 预算 540s），
     * 期间推送准入走池/动态兜底 */
    if (s_bgTaskH && s_subSyncDone)
    {
        vTaskDelete(s_bgTaskH);
        s_bgTaskH = nullptr;
        if (s_bgArenaBorrowed)
        {
            ap_pool_arena_give();
            s_bgArenaBorrowed = false;
        }
        LOG_PRINTF("[subsync] bg task collected (arena returned)\n");
    }
    esp_task_wdt_reset(); /* 2026-10-25 死机防御：loopTask 喂狗（keep tick 为纯内存判定） */
    /* loopTask（core1 prio1）空转休眠：渲染已交 lvgl_task(core0)；
     * 睡眠让出核 1 给音频任务与 idle（音频保护） */
    vTaskDelay(pdMS_TO_TICKS(1000));
}

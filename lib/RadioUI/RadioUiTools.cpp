/**
 * @file RadioUiTools.cpp
 * @brief 信号工具页（场强曲线/频谱瀑布，docs/信号曲线与ETM扫频方案.md）+ ETM 扫频页（恢复，docs/ETM扫频恢复方案.md）
 *
 * 架构（互审 P1-1 定案）：RadioUI **页内覆盖层**（uiWheel* 先例）——动态建层/关闭即销毁、
 * UST_SIGNAL/UST_ETM 态接管拨轮，全程不调 radio_cmd_page_leave（pageActive 持续
 * 为真是曲线采样继续的设计依赖）。勿照 NetRadioPlayUI 独立页面模式。
 * 刷新统一挂 refreshTimer 200ms（uiToolsTick）；各页期间打点防熄屏（P1-11）。
 * 曲线渲染=lv_canvas 缓冲直写像素（FFT canvas 先例 P2-1；分配失败退化纯数字页 P2-2）。
 * UI 读侧缓冲一律文件级 static（lvgl 栈 8190B，禁局部大数组，P1-7）。
 */
#include "UiFont.h" /* uiFontSmall：密排豁免页恒 14 */
#include "RadioUiPriv.h"
#include "UiTheme.h"
#include "AppUI.h"
#include "Brightness.h" /* brightness_activity_ping（熄屏打点） */
#include "StationNames.h" /* radio_station_name（ETM 底行台名第三级，2026-10-29 用户需求） */
#include <cstdio>
#include <cstdlib>
#include <string.h>

/* ===== 几何与配色（方案 §3.2/§4.5） ===== */
#define TOOL_W 320
#define TOOL_H 170
#define SIG_CANVAS_W 320
#define SIG_CANVAS_H 120 /* §23.12：信息行弃用（并入顶行），布局还原 */
#define SIG_CANVAS_Y 24
#define ETM_ROW_H 24
#define ETM_ROW_STEP 25
#define ETM_ROWS 5

/* ===== 窗长档（决策 D3 用户拍板：旋转切换；100ms/点） ===== */
static const uint16_t SIG_SPANS[3] = {600, 300, 150}; /* 约 60s/30s/15s */
static const char *SIG_SPAN_NAMES[3] = {"约 60s", "约 30s", "约 15s"};
static uint8_t s_sigSpanIdx = 0;

/* ===== 信号页视图态（附录 D：瀑布=主形态，曲线=按压切换的第二视图） ===== */
enum SigView { SV_WATERFALL = 0, SV_PLOT };
static uint8_t s_sigView = SV_WATERFALL;
static uint8_t s_wfSpanUi = 1; /* 瀑布监控窗口档（W1 默认；附录 E：旋转切档，UI 本地即时反馈） */
static bool s_wfRestartPend = false; /* toggle 切回瀑布时 cancel 可能未生效：tick 里等 seeking==false 再发（互审 P0-2 另注） */
static uint32_t s_wfRestartAt = 0;   /* pend 超时基准（F.6 P2-7：~2s 强发，防 cancel 意外未落地永卡曲线） */
static lv_obj_t *s_sigHint = NULL;   /* 底行右提示（随态更新：F.6 P2-3 文件级 static） */

/* ===== 曲线页运行态 ===== */
static lv_obj_t *s_sigLayer = NULL;
static lv_obj_t *s_sigFreqLbl = NULL;   /* 顶行左：波段+频率 */
static lv_obj_t *s_sigValLbl = NULL;    /* 顶行右：RSSI/SNR 数字 */
static lv_obj_t *s_sigFootLbl = NULL;   /* 底行左：窗长+峰谷 */
static lv_obj_t *s_sigCanvas = NULL;
static uint16_t *s_sigBuf = NULL;       /* lv_malloc（>16K 入 PSRAM；失败退化纯数字页） */
/* UI 读侧缓冲（文件级 static，P1-7）。
 * 批3-A #6（互审 P1-2/P1-8/P2-2）：两数组 BSS→PSRAM 单块（1200B，uiSigOpen 一次性
 * 分配失败不再重试——radio_get_sig_history 对 NULL 早退=曲线退化纯数字页（既有口径）；
 * SIM_BUILD 无 heap_caps 走 calloc（RadioUiWheel ARDUINO 分支先例）。s_wfLut 留内部：
 * wfRedraw 每帧 ~36K 次 LUT 读非冷数据（互审 P2-2），转 flash const 留后续挂账） */
static uint8_t *s_histRssi = NULL;
static uint8_t *s_histSnr = NULL;
static bool s_histAllocTried = false;
static void histAllocOnce(void)
{
    if (s_histAllocTried)
        return;
    s_histAllocTried = true;
    uint8_t *b = NULL;
#ifdef ARDUINO
    b = (uint8_t *)heap_caps_calloc(1200, 1, MALLOC_CAP_SPIRAM);
#endif
    if (!b)
        b = (uint8_t *)calloc(1200, 1);
    if (b)
    {
        s_histRssi = b;
        s_histSnr = b + 600;
    }
}
/* 瀑布帧读侧（lv_malloc 进页分配/离页释放：36.5KB>16K 自动入 PSRAM，不占内部 RAM） */
static uint8_t *s_wfFrame = NULL;

/* 折线段（简单 DDA 逐点写像素） */
static void sigPlotLine(uint16_t *buf, int x0, int y0, int x1, int y1, uint16_t rgb565)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int dy = y1 > y0 ? y1 - y0 : y0 - y1;
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int err = dx - dy;
    for (;;)
    {
        if (x0 >= 0 && x0 < SIG_CANVAS_W && y0 >= 0 && y0 < SIG_CANVAS_H)
            buf[y0 * SIG_CANVAS_W + x0] = rgb565;
        if (x0 == x1 && y0 == y1) break;
        int e2 = err * 2;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 < dx) { err += dx; y0 += sy; }
    }
}

static uint16_t sigColor565(uint32_t hex)
{
    uint8_t r = (hex >> 16) & 0xFF, g = (hex >> 8) & 0xFF, b = hex & 0xFF;
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

/* 层销毁时控件指针清零（对象随层删除，此处只清指针防 double-del） */
static void sigDestroyWidgets(void)
{
    s_sigCanvas = NULL;
    s_sigFreqLbl = NULL;
    s_sigValLbl = NULL;
    s_sigFootLbl = NULL;
    s_sigHint = NULL;
}

/* ===== 瀑布视图（附录 D）：X=频率（304 列 @x8）、Y=时间（行 0=最新在顶）、
 * 亮度=RSSI（经典 SDR 七段调色板 + §23.10 段间混色连续化）；当前频率白色竖线指示 ===== */

/* §23.10 横向颜色连续化：radioTask 侧数值已是连续斜坡（§23.9 桶内插值），但「值→色」
 * 若仍查 8 段表会把斜坡量化回 5-6 条硬边色带（30 列斜坡=细竖条纹，格感仍在）。
 * 128 项 LUT：v/10 取段、v%10 在相邻段色间做 RGB565 分量线性混色——逐列无级渐变。
 * 2026-10-26：段色经 uiMonoMap 肤感知（经典肤原值=科学色标；LCD 肤落同族墨/亮阶，
 * 换肤即重建 LUT） */
static uint32_t wfSegHex(int k)
{
    /* 栈上 const（非 static）：UI_SCALE_DOT/UI_SEG 已是肤感知函数调用，非常量表达式 */
    const uint32_t SEG[8] = {
        0x000000, /* 0-9   黑 */
        0x0A1E6E, /* 10-19 深蓝 */
        0x1450C8, /* 20-29 蓝 */
        0x00B4D8, /* 30-39 青 */
        0x30D858, /* 40-49 绿 */
        UI_SCALE_DOT, /* 50-59 黄 */
        UI_SEG, /* 60-69 白 */
        UI_SEG, /* 70+   白 */
    };
    return uiMonoMap(SEG[k & 7]);
}
static uint16_t s_wfLut[128];
static uint8_t s_wfLutSkin = 0xFF; /* 建表时肤 id（换肤重建） */
static bool s_wfLutReady = false;
static void wfLutBuild(void)
{
    for (int v = 0; v < 128; v++)
    {
        int k = v / 10;
        if (k > 7) k = 7;
        int f = v % 10;
        uint16_t c0 = sigColor565(wfSegHex(k));
        uint16_t c1 = sigColor565(wfSegHex(k + 1 > 7 ? 7 : k + 1));
        int r = (((c0 >> 11) & 0x1F) * (10 - f) + ((c1 >> 11) & 0x1F) * f) / 10;
        int g = (((c0 >> 5) & 0x3F) * (10 - f) + ((c1 >> 5) & 0x3F) * f) / 10;
        int b = ((c0 & 0x1F) * (10 - f) + (c1 & 0x1F) * f) / 10;
        s_wfLut[v] = (uint16_t)((r << 11) | (g << 5) | b);
    }
    s_wfLutReady = true;
    s_wfLutSkin = uiSkinGet();
}

/* 曲线重绘（单频点视图 v1.0：canvas 直写整幅；200ms 一拍） */
static void sigRedraw(void)
{
    RadioStatus st;
    radio_get_status(&st);

    /* 顶行（任何态都刷） */
    {
        char buf[48];
        uint32_t di, df;
        int fd;
        radioFreqToDisplay(st.mod, st.freqKhz, di, df, fd);
        if (fd == 2) snprintf(buf, sizeof(buf), "%s %lu.%02luMHz",
                              RADIO_BANDS[st.band].name, (unsigned long)di, (unsigned long)df);
        else if (fd == 0) snprintf(buf, sizeof(buf), "%s %lukHz",
                                   RADIO_BANDS[st.band].name, (unsigned long)di);
        else snprintf(buf, sizeof(buf), "%s %lu.%03luMHz",
                      RADIO_BANDS[st.band].name, (unsigned long)di, (unsigned long)df);
        lv_label_set_text(s_sigFreqLbl, buf);
        snprintf(buf, sizeof(buf), "RSSI %d  SNR %d", (int)st.rssi, (int)st.snr);
        lv_label_set_text(s_sigValLbl, buf);
    }

    uint16_t span = SIG_SPANS[s_sigSpanIdx];
    uint16_t n = radio_get_sig_history(s_histRssi, s_histSnr, span);

    /* 底行：窗长 + 窗内峰/谷 */
    {
        int pk = 0, lo = 127;
        for (uint16_t i = 0; i < n; i++)
        {
            if (s_histRssi[i] > pk) pk = s_histRssi[i];
            if (s_histRssi[i] < lo) lo = s_histRssi[i];
        }
        char buf[48];
        if (n == 0) snprintf(buf, sizeof(buf), "%s 采集...", SIG_SPAN_NAMES[s_sigSpanIdx]);
        else snprintf(buf, sizeof(buf), "%s 峰%d 谷%d", SIG_SPAN_NAMES[s_sigSpanIdx], pk, lo);
        lv_label_set_text(s_sigFootLbl, buf);
    }
    if (!s_sigCanvas) return; /* canvas 分配失败=纯数字页（兜底） */

    /* 背景清黑 + 参照刻度线（RSSI 25/50，满度 RSSI_MAX=70 口径） */
    uint16_t bg = 0;
    for (int p = 0; p < SIG_CANVAS_W * SIG_CANVAS_H; p++) s_sigBuf[p] = bg;
    uint16_t gridC = sigColor565(UI_SIG_GRID);
    for (int lv = 25; lv <= 50; lv += 25)
    {
        int y = SIG_CANVAS_H - 1 - (int)(SIG_CANVAS_H - 2) * lv / RSSI_MAX;
        for (int x = 0; x < SIG_CANVAS_W; x++) s_sigBuf[y * SIG_CANVAS_W + x] = gridC;
    }
    if (n < 2) { lv_obj_invalidate(s_sigCanvas); return; }

    /* 数据点 → cols 列聚合（均匀分桶取 max；右端=最新） */
    static uint8_t colR[320], colS[320];
    int cols = (n < 320) ? n : 320;
    memset(colR, 0, (size_t)cols);
    memset(colS, 0, (size_t)cols);
    for (uint16_t i = 0; i < n; i++)
    {
        int c = (int)((uint32_t)i * (uint32_t)cols / n);
        if (s_histRssi[i] > colR[c]) colR[c] = s_histRssi[i];
        if (s_histSnr[i] > colS[c]) colS[c] = s_histSnr[i];
    }
    uint16_t cR = sigColor565(LED_RSSI_COL), cS = sigColor565(LED_SNR_COL);
    for (int c = 1; c < cols; c++)
    {
        int x0 = (c - 1) * (SIG_CANVAS_W - 1) / (cols - 1);
        int x1 = c * (SIG_CANVAS_W - 1) / (cols - 1);
        int yR0 = SIG_CANVAS_H - 2 - (int)(SIG_CANVAS_H - 4) * colR[c - 1] / RSSI_MAX;
        int yR1 = SIG_CANVAS_H - 2 - (int)(SIG_CANVAS_H - 4) * colR[c] / RSSI_MAX;
        int yS0 = SIG_CANVAS_H - 2 - (int)(SIG_CANVAS_H - 4) * colS[c - 1] / SNR_MAX;
        int yS1 = SIG_CANVAS_H - 2 - (int)(SIG_CANVAS_H - 4) * colS[c] / SNR_MAX;
        sigPlotLine(s_sigBuf, x0, yR0, x1, yR1, cR);
        sigPlotLine(s_sigBuf, x0, yS0, x1, yS1, cS);
    }
    lv_obj_invalidate(s_sigCanvas);
}

static void wfRedraw(void)
{
    RadioStatus st;
    radio_get_status(&st);
    const RadioBandInfo &b = RADIO_BANDS[st.band];
    uint32_t lo = 0, hi = 0, ctr = 0;
    radio_wf_window(&lo, &hi, &ctr);

    /* 顶行：左=波段+窗口范围；右=当前扫频频率（随扫描跳动；选频=选中频率，F.2） */
    {
        /* §23.12：频宽/步进并入顶行左标签（用户「不要单独一行」），随 200ms 刷新 */
        int bwn = 0;
        const RadioBwOption *bt = radioBwTable(st.mod, bwn);
        const char *bw = (st.bwIdx >= 0 && st.bwIdx < bwn) ? bt[st.bwIdx].label : "?";
        char buf[52];
        if (lo == 0 && hi == 0)
            snprintf(buf, sizeof(buf), "%s W%u %s %luk", b.name, (unsigned)s_wfSpanUi,
                     bw, (unsigned long)st.stepKhz);
        else if (b.hiKhz >= 20000)
            snprintf(buf, sizeof(buf), "%s %lu.%lu-%lu.%luM  %s %luk", b.name,
                     (unsigned long)(lo / 1000), (unsigned long)(lo % 1000 / 100),
                     (unsigned long)(hi / 1000), (unsigned long)(hi % 1000 / 100),
                     bw, (unsigned long)st.stepKhz);
        else
            snprintf(buf, sizeof(buf), "%s %lu-%luk  %s %luk", b.name,
                     (unsigned long)lo, (unsigned long)hi,
                     bw, (unsigned long)st.stepKhz);
        lv_label_set_text(s_sigFreqLbl, buf);
        uint32_t di, df; int fd;
        radioFreqToDisplay(st.mod, st.freqKhz, di, df, fd); /* 频率格式单源（P2-8） */
        if (fd == 2) snprintf(buf, sizeof(buf), "%lu.%02lu", (unsigned long)di, (unsigned long)df);
        else snprintf(buf, sizeof(buf), "%lu", (unsigned long)di);
        lv_label_set_text(s_sigValLbl, buf);
    }
    /* 底行左：档位+行耗时（实测口径；跨度顶行 lo-hi 已表达——勿用正负号：
     * U+00B1 不在 ASCII 0x20-0x7F 也不在汉字集，字体子集两头不沾=方块） */
    {
        char buf[44];
        uint16_t rm = radio_wf_row_ms();
        snprintf(buf, sizeof(buf), "W%u %u.%us/行", (unsigned)s_wfSpanUi,
                 (unsigned)(rm / 100), (unsigned)(rm / 100 % 10));
        lv_label_set_text(s_sigFootLbl, buf);
    }
    /* 底行右提示随态（F.6 P2-3）：扫描中/选频中 */
    if (s_sigHint)
        /* 「双击曲线」已随 G.1 拆分失效（信号页双击=无操作），文案移除（§23.11） */
        lv_label_set_text(s_sigHint, radio_wf_paused() ? "旋转移动 单击切档" : "单击切档 旋转选频");

    if (!s_sigCanvas || !s_wfFrame) return;

    if (!s_wfLutReady || s_wfLutSkin != uiSkinGet()) wfLutBuild(); /* 换肤重建（段色经 uiMonoMap） */
    int rows = radio_wf_get_frame(s_wfFrame);
    uint16_t strongC = sigColor565(UI_SCALE_DOT); /* 强台黄（radioTask 侧 bit7 标：RSSI≥40+SNR≥20 真台双门槛，§23.7） */
    /* 整幅重绘：背景黑 + 每行 1px（行 r 画 y=r，未积累区自然留黑） */
    for (int y = 0; y < SIG_CANVAS_H; y++)
    {
        uint16_t *line = s_sigBuf + (size_t)y * SIG_CANVAS_W;
        memset(line, 0, SIG_CANVAS_W * 2);
        if (y < rows)
        {
            const uint8_t *row = s_wfFrame + (size_t)y * RADIO_WF_COLS;
            for (int c = 0; c < RADIO_WF_COLS; c++)
            {
                uint8_t cell = row[c];
                line[8 + c] = (cell & 0x80) ? strongC : s_wfLut[cell & 0x7F];
            }
        }
    }
    /* 指针线=当前扫频探头频率（F.2 实时跳动；选频态=选中频率静止）。
     * 列映射与列桶同分桶式（P2-2）：rel=(f-lo)/step → col=rel*COLS/count */
    if (hi > lo && st.stepKhz > 0 && st.freqKhz >= lo && st.freqKhz <= hi)
    {
        uint32_t rel = (st.freqKhz - lo) / st.stepKhz;
        uint32_t cnt = (hi - lo) / st.stepKhz + 1;
        uint32_t col = rel * RADIO_WF_COLS / (cnt ? cnt : 1);
        if (col >= RADIO_WF_COLS) col = RADIO_WF_COLS - 1;
        uint16_t white = sigColor565(UI_SEG);
        for (int y = 0; y < SIG_CANVAS_H; y++) s_sigBuf[y * SIG_CANVAS_W + 8 + col] = white;
    }
    lv_obj_invalidate(s_sigCanvas);
}

/* ================= 信号页（附录 G.1：场强=曲线 / 频谱=瀑布，进页即定） ================= */

/* 打开信号页（view 定死；频谱缓冲不可用=toast 拒绝不进页） */
void uiSigOpen(uint8_t view)
{
    if (s_sigLayer) uiSigClose();
    if (view != SV_WATERFALL && view != SV_PLOT) view = SV_WATERFALL;
    histAllocOnce(); /* 批3-A #6：一次性分配（失败不重试，曲线退化纯数字页） */

    s_sigLayer = lv_obj_create(lv_screen_active());
    lv_obj_set_size(s_sigLayer, TOOL_W, TOOL_H);
    lv_obj_set_pos(s_sigLayer, 0, 0);
    lv_obj_set_style_bg_color(s_sigLayer, lv_color_hex(uiHexBg()), 0);
    lv_obj_set_style_bg_opa(s_sigLayer, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_sigLayer, 0, 0);
    lv_obj_set_style_radius(s_sigLayer, 0, 0);
    lv_obj_set_style_pad_all(s_sigLayer, 0, 0);
    lv_obj_remove_flag(s_sigLayer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_sigLayer, LV_SCROLLBAR_MODE_OFF);

    s_sigFreqLbl = lv_label_create(s_sigLayer);
    lv_obj_set_style_text_font(s_sigFreqLbl, uiFontSmall(), 0);
    lv_obj_set_style_text_color(s_sigFreqLbl, lv_color_hex(uiHexData()), 0);
    lv_obj_set_pos(s_sigFreqLbl, 6, 4);
    lv_label_set_text(s_sigFreqLbl, "--");

    s_sigValLbl = lv_label_create(s_sigLayer);
    lv_obj_set_style_text_font(s_sigValLbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_sigValLbl, lv_color_hex(uiHexFg2()), 0);
    lv_obj_align(s_sigValLbl, LV_ALIGN_TOP_RIGHT, -6, 4);
    lv_label_set_text(s_sigValLbl, "");

    /* canvas（FFT 先例：缓冲直写；分配失败退化纯数字页） */
    s_sigBuf = (uint16_t *)malloc(SIG_CANVAS_W * SIG_CANVAS_H * 2);
    if (s_sigBuf)
    {
        memset(s_sigBuf, 0, (size_t)SIG_CANVAS_W * SIG_CANVAS_H * 2);
        s_sigCanvas = lv_canvas_create(s_sigLayer);
        lv_canvas_set_buffer(s_sigCanvas, s_sigBuf, SIG_CANVAS_W, SIG_CANVAS_H,
                             LV_COLOR_FORMAT_RGB565);
        lv_obj_set_pos(s_sigCanvas, 0, SIG_CANVAS_Y);
    }

    s_sigFootLbl = lv_label_create(s_sigLayer);
    lv_obj_set_style_text_font(s_sigFootLbl, uiFontSmall(), 0);
    lv_obj_set_style_text_color(s_sigFootLbl, lv_color_hex(uiHexDim()), 0);
    lv_obj_set_pos(s_sigFootLbl, 6, 150);
    lv_label_set_text(s_sigFootLbl, "");

    s_sigHint = lv_label_create(s_sigLayer);
    lv_obj_set_style_text_font(s_sigHint, uiFontSmall(), 0);
    lv_obj_set_style_text_color(s_sigHint, lv_color_hex(uiHexDim()), 0);
    lv_obj_align(s_sigHint, LV_ALIGN_TOP_RIGHT, -6, 150);
    lv_label_set_text(s_sigHint, "");

    if (view == SV_WATERFALL)
    {
        if (!radio_wf_ready())
        {
            uiSigClose();
            uiToast("频谱缓冲不可用");
            return;
        }
        if (!s_wfFrame)
            s_wfFrame = (uint8_t *)malloc(RADIO_WF_COLS * RADIO_WF_ROWS);
        if (!s_wfFrame)
        {
            uiSigClose();
            uiToast("频谱缓冲不可用");
            return;
        }
        s_sigView = SV_WATERFALL;
        lv_label_set_text(s_sigHint, "单击切档 旋转选频");
        radio_cmd_waterfall(s_wfSpanUi); /* 持续扫频（静音）；退出经取消路径恢复出声 */
    }
    else
    {
        s_sigView = SV_PLOT; /* 场强=曲线：不发起扫频，正常收听态采样 */
        lv_label_set_text(s_sigHint, "旋转窗长 长按返回");
    }

    uiUst = UST_SIGNAL;
    uiUpdateModeIcon();
    uiToolsTick(); /* 首拍立即出内容 */
}

void uiSigClose(void)
{
    s_wfRestartPend = false; /* 悬垂 pend 清零（G.8 P2-6） */
    if (!s_sigLayer) return;
    /* 瀑布扫频中离页：走既有取消原子路径（seekFinish 恢复出声+回最后选中频率） */
    if (s_sigView == SV_WATERFALL) radio_cmd_seek_cancel();
    lv_obj_del(s_sigLayer);
    s_sigLayer = NULL;
    sigDestroyWidgets();
    if (s_sigBuf) { free(s_sigBuf); s_sigBuf = NULL; }
    if (s_wfFrame) { free(s_wfFrame); s_wfFrame = NULL; }
    uiUst = UST_NORMAL;
    uiUpdateModeIcon();
}

/* 旋转（G.1）：场强=窗长 60/30/15s（D3）；频谱=选频（进入暂停+中心出声 / 移动指针出声） */
void uiSigRotate(int d, int n)
{
    if (uiUst != UST_SIGNAL || !s_sigLayer) return;
    if (s_sigView == SV_WATERFALL)
    {
        if (n < 1) n = 1;
        if (radio_wf_paused()) radio_cmd_wf_sel(d, n); /* 移动（窗口内夹紧） */
        else radio_cmd_wf_sel(0, 0);                   /* 首格=进入选频（暂停+中心出声） */
        return;
    }
    s_sigSpanIdx = (uint8_t)((s_sigSpanIdx + (d > 0 ? 1 : 2)) % 3);
    uiToolsTick();
}

/* 单击（G.1）：频谱=切档 W0-W3 循环（选频态下=切档并恢复扫描）；场强=无操作 */
void uiSigClick(void)
{
    if (uiUst != UST_SIGNAL || !s_sigLayer) return;
    if (s_sigView != SV_WATERFALL) return;
    s_wfSpanUi = (uint8_t)((s_wfSpanUi + 1) % RADIO_WF_SPAN_N);
    radio_cmd_waterfall(s_wfSpanUi);
    uiToolsTick();
}

/* ===== 200ms 总 tick（refreshTimer 调；两页打点防熄屏 P1-11） ===== */
void uiToolsTick(void)
{
    if (uiUst == UST_ETM)
    {
        uiEtmTick(); /* 进度刷新/es==2 转场/熄屏打点（恢复方案 §4.2） */
        return;
    }
    if (uiUst == UST_SIGNAL && s_sigLayer)
    {
        brightness_activity_ping();
        if (s_sigView == SV_WATERFALL)
        {
            if (s_wfRestartPend)
            {
                RadioStatus st;
                radio_get_status(&st);
                if (!st.seeking)
                {
                    s_wfRestartPend = false;
                    radio_cmd_waterfall(s_wfSpanUi);
                }
                else if (uiMillis() - s_wfRestartAt > 2000)
                {
                    /* 超时强发（P2-7）：cancel 意外未落地时不永卡曲线视图
                     * （RCMD_WF 在 wfActive 时为原地换窗，s_seeking 真也能安全生效） */
                    s_wfRestartPend = false;
                    radio_cmd_waterfall(s_wfSpanUi);
                }
            }
            wfRedraw();
        }
        else sigRedraw();
        return;
    }
}

/* 页面删除兜底（radioDeleteCb 调）：层随屏删除，指针/态必须清（防悬空 double-del） */
static void etmOnPageDelete(void); /* 定义在 ETM 区（文件尾） */
void uiToolsOnPageDelete(void)
{
    s_sigLayer = NULL;
    sigDestroyWidgets();
    if (s_sigBuf) { free(s_sigBuf); s_sigBuf = NULL; }
    if (s_wfFrame) { free(s_wfFrame); s_wfFrame = NULL; } /* 瀑布扫频由离页代际失效收尾（seekFinish） */
    etmOnPageDelete();
}

/* ================= ETM 扫频页（恢复方案 §4.2；docs/ETM扫频恢复方案.md）=================
 * 页内覆盖层（uiSig* 同模式，不调 page_leave）。UI 只做状态呈现：发起后 radioTask
 * 同拍接管（RCMD_ETM 见在途扫描静音罩住收编），无等待链无重发（互审 P1-8 单一权威）。
 * 进度层：扫频中频率+已搜台数+进度条（seekDone+1 夹紧）+门限；按压=取消（等 es==2
 * 再转结果页，互审 P1-11）、长按=取消+退层（互审 P1-9）。
 * 结果页：波段名+N 条+5 行列表（频率+8 段 RSSI 微条+数值）+底行操作项
 * 清空/重扫/返回（选中域 [0,N+3) 回绕导航，互审 P2-4）。 */
enum EtmPage { EP_CLOSED = 0, EP_WAVE, EP_LIST }; /* EP_WAVE=波形（扫描实时/扫完全景，
                                                   * 进度条兜底）；键1 与列表互切 */
static uint8_t s_etmPage = EP_CLOSED;
static lv_obj_t *s_etmLayer = NULL;
/* 顶栏五栏（2026-10-29 用户需求②）：波段频率/RSSI/SNR/STEP/n台 各自独立成栏；
 * 排布规则见 etmTopBarLayout（栏1 左锚 x=4——方案原稿中心 36 裁字修正案） */
static lv_obj_t *s_etmTopLbl = NULL;   /* 栏1：波段名+当前探头频率 */
static lv_obj_t *s_etmRssiLbl = NULL;  /* 栏2：RSSI:n */
static lv_obj_t *s_etmSnrLbl = NULL;   /* 栏3：SNR:n（SSB 隐藏） */
static lv_obj_t *s_etmStepLbl = NULL;  /* 栏4：STEP:nk */
static lv_obj_t *s_etmCntLbl = NULL;   /* 栏5：已搜 N 台 / 达上限 */
static lv_obj_t *s_etmBar = NULL;      /* 进度条（进度层专属） */
static lv_obj_t *s_etmMidLbl = NULL;   /* 中行：门限（进度层）/ 空态提示（结果页） */
static lv_obj_t *s_etmFootLbl = NULL;  /* 底行左：选中台名（贴左 x=88，超长截断不走马灯） */
static lv_obj_t *s_etmHintLbl = NULL;  /* 底行右：手势提示（有台名时隐藏=不重叠） */
static lv_obj_t *s_etmRows[ETM_ROWS];  /* 结果列表 5 行窗口 */
static lv_obj_t *s_etmRowOb[ETM_ROWS]; /* 行容器（焦点底色，菜单行同款） */
static lv_obj_t *s_etmRowBars[ETM_ROWS];
static lv_obj_t *s_etmRowVals[ETM_ROWS];
static lv_obj_t *s_etmRowRLbl[ETM_ROWS];  /* 「R」字母标注（条前） */
static lv_obj_t *s_etmRowSBars[ETM_ROWS]; /* S=SNR 进度条（R=RSSI 并列，2026-10-28 用户需求） */
static lv_obj_t *s_etmRowSLbl[ETM_ROWS];  /* 「S」字母标注（条前） */
static lv_obj_t *s_etmRowSVals[ETM_ROWS];
/* 波形三色体系（2026-10-28 用户定案）：黑底 / 白=RSSI 波形 / 黄=确认台 / 红=选中台 */
#define ETM_WAVE_COL_RSSI 0xFFFFFF
#define ETM_WAVE_COL_HIT  0xC8C800
#define ETM_WAVE_COL_SEL  0xC80000
#define ETM_WAVE_COL_GRID 0x282828
#define ETM_AXIS_W 26
#define ETM_WAVE_PX (ETM_WAVE_W - ETM_AXIS_W)
static lv_obj_t *s_etmAxisLbl[4];             /* Y 轴刻度数字（120/80/40/0；ETM 页） */
static lv_obj_t *s_etmXLbl[5];                /* X 轴频率刻度 5 等分点（首尾恒显，窗口随动） */
static lv_obj_t *s_etmSelTag = NULL;          /* 选中台标注（三角上方 R/S 两行，需求④） */
static RadioEtmHit *s_etmUiTab = NULL; /* 读侧缓冲 8B×256（PSRAM 一次分配；文件级 static P1-7） */
static bool s_etmTabTried = false;
static int s_etmUiN = 0;               /* 已拷贝条数 */
static int s_etmSel = 0;               /* 选中域 [0, N+3)：N 列表行 + 清空/重扫/返回 */
static int s_etmWin0 = 0;              /* 列表窗口起点 */
static lv_obj_t *s_etmCanvas = NULL;
static uint16_t *s_etmWaveBuf = NULL;  /* canvas 缓冲（malloc>16K 入 PSRAM） */
static uint8_t *s_etmWaveTab = NULL;   /* 曲线读侧 1KB（PSRAM 一次分配） */
static bool s_etmWaveTabTried = false;
static int s_etmWaveN = 0;             /* 已拷贝点数 */
static bool s_etmListSeen = false;     /* es==2 后已自动进过列表（防键1切回波形再被踢回） */
static int s_etmWaveWin0 = 0;          /* 波形窗口起始格（格数>320 时每列=1 格，窗口左右移动；
                                        * 扫描中跟随探头居中，扫完后旋转平移。2026-10-28 用户定案；
                                        * 与列表窗口 s_etmWin0 独立） */
#define ETM_WAVE_ZOOM_STEP 10          /* 扫完后旋转一格=平移 10 格 */
static bool s_etmCancelPend = false;   /* 已发取消（「正在结束…」等 es==2 再转场，P1-11） */
static bool s_etmReqPend = false;      /* 已发扫描请求（close/页面删除清；无重发语义） */
static bool s_etmAdjReturn = false;    /* ADJ 弹窗从 ETM 打开（关闭后回 ETM 层） */
static lv_style_t s_etmBarStyle;       /* bar 指示条统一样式（首用 init） */
static bool s_etmBarStyleReady = false;
static void etmBarStyleOnce(void)
{
    if (s_etmBarStyleReady) return;
    lv_style_init(&s_etmBarStyle);
    lv_style_set_bg_color(&s_etmBarStyle, lv_color_hex(uiHexData()));
    s_etmBarStyleReady = true;
}

/* 门限显示单源：FM=seekThr[0/1]（RSSI/SNR）/AM·SSB=seekThr[2/3]——RadioStatus 快照。
 * 标题栏参数条用（2026-10-28 用户需求：显示影响扫频的关键参数） */
static int etmThrRssi(const RadioStatus &st) { return st.seekThr[(st.mod == 0) ? 0 : 2]; }
static int etmThrSnr(const RadioStatus &st) { return st.seekThr[(st.mod == 0) ? 1 : 3]; }

static void etmOnPageDelete(void)
{
    s_etmLayer = NULL;
    s_etmTopLbl = s_etmRssiLbl = s_etmSnrLbl = s_etmStepLbl = s_etmCntLbl = NULL;
    s_etmBar = NULL;
    s_etmMidLbl = s_etmFootLbl = s_etmHintLbl = NULL;
    s_etmCanvas = NULL;
    s_etmWaveBuf = NULL; /* 层随屏删除=缓冲已释放，仅清指针（防悬空） */
    for (int i = 0; i < 4; i++) s_etmAxisLbl[i] = NULL;
    for (int i = 0; i < 5; i++) s_etmXLbl[i] = NULL;
    s_etmSelTag = NULL;
    for (int i = 0; i < ETM_ROWS; i++)
    {
        s_etmRowOb[i] = NULL;
        s_etmRows[i] = NULL;
        s_etmRowRLbl[i] = NULL;
        s_etmRowBars[i] = NULL;
        s_etmRowVals[i] = NULL;
        s_etmRowSLbl[i] = NULL;
        s_etmRowSBars[i] = NULL;
        s_etmRowSVals[i] = NULL;
        s_etmRowRLbl[i] = NULL;
        s_etmRowSLbl[i] = NULL;
    }
    s_etmPage = EP_CLOSED;
    s_etmCancelPend = false;
    s_etmReqPend = false;
    s_etmListSeen = false;
    s_etmAdjReturn = false;
    /* s_etmUiTab/s_etmWaveTab 保留（跨进页复用；PSRAM 一次分配不释放——同 histAllocOnce 口径） */
}

static bool etmTabAllocOnce(void)
{
    if (s_etmUiTab || s_etmTabTried) return s_etmUiTab != NULL;
    s_etmTabTried = true;
    void *b = NULL;
#ifdef ARDUINO
    b = heap_caps_calloc(1, (size_t)RADIO_ETM_MAX_N * sizeof(RadioEtmHit), MALLOC_CAP_SPIRAM);
#endif
    if (!b) /* sim/真机 PSRAM 失败兜底（histAllocOnce 同口径） */
        b = calloc(1, (size_t)RADIO_ETM_MAX_N * sizeof(RadioEtmHit));
    s_etmUiTab = (RadioEtmHit *)b;
    return s_etmUiTab != NULL;
}

static void etmDestroyWidgets(void)
{
    /* 层销毁时子控件随之删除，仅清指针（uiSigClose 同口径）；波形缓冲 free（PSRAM 大块随层释放） */
    s_etmTopLbl = s_etmRssiLbl = s_etmSnrLbl = s_etmStepLbl = s_etmCntLbl = NULL;
    s_etmBar = NULL;
    s_etmMidLbl = s_etmFootLbl = s_etmHintLbl = NULL;
    s_etmCanvas = NULL;
    for (int i = 0; i < 4; i++) s_etmAxisLbl[i] = NULL;
    for (int i = 0; i < 5; i++) s_etmXLbl[i] = NULL;
    s_etmSelTag = NULL;
    if (s_etmWaveBuf) { free(s_etmWaveBuf); s_etmWaveBuf = NULL; }
    for (int i = 0; i < ETM_ROWS; i++)
    {
        s_etmRowOb[i] = NULL;
        s_etmRows[i] = NULL;
        s_etmRowRLbl[i] = NULL;
        s_etmRowBars[i] = NULL;
        s_etmRowVals[i] = NULL;
        s_etmRowSLbl[i] = NULL;
        s_etmRowSBars[i] = NULL;
        s_etmRowSVals[i] = NULL;
        s_etmRowRLbl[i] = NULL;
        s_etmRowSLbl[i] = NULL;
    }
}

static lv_obj_t *etmLabel(lv_obj_t *parent, const lv_font_t *font, uint32_t hexCol,
                          int x, int y, lv_align_t align, int ox, int oy)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(hexCol), 0);
    if (align == LV_ALIGN_TOP_LEFT) lv_obj_set_pos(l, x, y);
    else lv_obj_align(l, align, ox, oy);
    lv_label_set_text(l, "");
    return l;
}

/* 底行左：当前选中台名（2026-10-29 用户需求②「选台时左下角显示当前台名，如果有」）。
 * 台名按「选中台频率」取——ETM 进页默认选中第 0 台但未预听（st.freqKhz=扫描停留
 * 频率），RDS 名只在预听同步后（st.freqKhz==选中台）才对应该台。取名链：
 * 频率别名 > 预置名 > RDS PS（仅预听同频）> FM 导入表 > 内置 100k 网格表；全无=空。
 * 返回是否有台名（有=隐藏右侧键位提示，需求①「不与右方文字重叠」的取舍案） */
static bool etmFootNameShow(const RadioStatus &st)
{
    if (st.seeking || s_etmSel >= s_etmUiN)
    {
        lv_label_set_text(s_etmFootLbl, ""); /* 扫描中探头无台名意义；空表同 */
        return false;
    }
    uint32_t selFreq = s_etmUiTab[s_etmSel].freqKhz;
    char al[64];
    const char *show = radio_freq_alias_lookup(selFreq, al, sizeof(al)) ? al : NULL;
    if (!show)
    {
        int pi = radio_preset_find_by_freq(st.band, selFreq);
        const char *pn = pi ? radio_get_preset_name(st.band, pi) : "";
        if (pn && pn[0]) show = pn;
    }
    if (!show && st.freqKhz == selFreq && st.rdsValid && st.rdsName[0])
        show = st.rdsName;
    char imp[64];
    if (!show && radio_fmname_lookup(selFreq, imp, sizeof(imp)) && imp[0])
        show = imp;
    if (!show)
    {
        const char *builtin = radio_station_name((selFreq / 100) * 100);
        if (builtin && builtin[0]) show = builtin;
    }
    lv_label_set_text(s_etmFootLbl, "");
    if (!show) return false;
    /* 手动按可用宽度截断成单行（杜绝换行：sim/真机 lvgl 对 CLIP 的换行行为分裂，
     * 且无跨版本 text_wrap API；量宽砍字符到 ≤312px，屏幕边缘裁剪仅兜底） */
    char clipped[64];
    strncpy(clipped, show, sizeof(clipped) - 1);
    clipped[sizeof(clipped) - 1] = '\0';
    lv_point_t sz;
    lv_text_get_size(&sz, clipped, uiFontSmall(), 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    while (sz.x > 312 && clipped[0])
    {
        size_t len = strlen(clipped);
        while (len > 0 && (clipped[--len] & 0xC0) == 0x80) {} /* UTF-8 尾字节回退到字符边界 */
        clipped[len] = '\0';
        lv_text_get_size(&sz, clipped, uiFontSmall(), 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    }
    lv_label_set_text(s_etmFootLbl, clipped);
    return true;
}

static void etmLayerBase(void);
/* 前置声明：etmTopBarRefresh 本体在 etmListNav 前（列表/波形重绘共用，需求②） */
static void etmTopBarRefresh(const RadioStatus &st, const char *bandName);
/* 前置：ETM 网格步进单源（本体在 uiEtmRescanAct 后；读侧映射 5 处共用，互审 P1-3） */
static uint16_t etmGridStepKhz(const RadioStatus &st);

/* 顶栏五栏排布单源（需求②修正版）：栏1（波段+频率，最宽 ~78px）**左对齐 x=4**——
 * 方案原稿"中心 36"数学错：78/2=39 > 36，左缘 -3 出屏裁字（用户截图 V 被切实锤）；
 * 栏5 右对齐 -4；中间三栏中心 110/166/226 均分剩余空间（宽度核算互不重叠）。
 * SSB 四栏：中间两栏 110/190。layout=build 初始与每帧刷新共用（单源）。 */
static void etmTopBarLayout(lv_obj_t **cols, bool ssb)
{
    lv_obj_align(cols[0], LV_ALIGN_TOP_LEFT, 4, 4);          /* 栏1 左锚（不裁字） */
    lv_obj_align(cols[4], LV_ALIGN_TOP_RIGHT, -4, 4);        /* 栏5 右锚 */
    static const int MID5[3] = {110, 166, 226};
    static const int MID4[2] = {110, 190};
    if (ssb)
    {
        lv_obj_align(cols[1], LV_ALIGN_TOP_MID, MID4[0] - TOOL_W / 2, 4);
        lv_obj_align(cols[3], LV_ALIGN_TOP_MID, MID4[1] - TOOL_W / 2, 4);
    }
    else
    {
        for (int i = 0; i < 3; i++)
            lv_obj_align(cols[1 + i], LV_ALIGN_TOP_MID, MID5[i] - TOOL_W / 2, 4);
    }
}

/* 建层骨架（两形态共用）：顶栏五栏等距 + 底行台名/提示。
 * 五栏（2026-10-29 用户需求②）：中心 36/98/160/222/284 等距 62px 对称屏心；
 * SSB 态由刷新侧隐藏 SNR 栏并四栏重排。 */
static void etmLayerBase(void)
{
    s_etmLayer = lv_obj_create(lv_screen_active());
    lv_obj_set_size(s_etmLayer, TOOL_W, TOOL_H);
    lv_obj_set_pos(s_etmLayer, 0, 0);
    lv_obj_set_style_bg_color(s_etmLayer, lv_color_hex(uiHexBg()), 0);
    lv_obj_set_style_bg_opa(s_etmLayer, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_etmLayer, 0, 0);
    lv_obj_set_style_radius(s_etmLayer, 0, 0);
    lv_obj_set_style_pad_all(s_etmLayer, 0, 0);
    lv_obj_remove_flag(s_etmLayer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_etmLayer, LV_SCROLLBAR_MODE_OFF);

    lv_obj_t *cols[5] = {NULL, NULL, NULL, NULL, NULL};
    uint32_t colHex[5] = {uiHexData(), uiHexData(), uiHexData(), uiHexData(), uiHexFg2()};
    s_etmTopLbl = etmLabel(s_etmLayer, uiFontSmall(), colHex[0], 0, 0, LV_ALIGN_TOP_LEFT, 0, 0);
    s_etmRssiLbl = etmLabel(s_etmLayer, uiFontSmall(), colHex[1], 0, 0, LV_ALIGN_TOP_LEFT, 0, 0);
    s_etmSnrLbl = etmLabel(s_etmLayer, uiFontSmall(), colHex[2], 0, 0, LV_ALIGN_TOP_LEFT, 0, 0);
    s_etmStepLbl = etmLabel(s_etmLayer, uiFontSmall(), colHex[3], 0, 0, LV_ALIGN_TOP_LEFT, 0, 0);
    /* cn_14（「N台」中文；曾挂 montserrat_14 纯 ASCII 致中文全方块，2026-10-28 修） */
    s_etmCntLbl = etmLabel(s_etmLayer, uiFontSmall(), colHex[4], 0, 0, LV_ALIGN_TOP_LEFT, 0, 0);
    cols[0] = s_etmTopLbl; cols[1] = s_etmRssiLbl; cols[2] = s_etmSnrLbl;
    cols[3] = s_etmStepLbl; cols[4] = s_etmCntLbl;
    etmTopBarLayout(cols, false); /* 初始排布（FM 五栏；实际波段由每帧刷新重排） */
    s_etmMidLbl = etmLabel(s_etmLayer, uiFontSmall(), uiHexFg2(), 0, 0,
                           LV_ALIGN_TOP_MID, 0, 30);
    /* 台名贴左（2026-10-29 用户三次定案）：屏幕最左 x=4、底行 y=150，mem 浮层
     * 是悬浮层从底下穿过即可；换行由 etmFootNameShow 手动截断杜绝 */
    s_etmFootLbl = etmLabel(s_etmLayer, uiFontSmall(), uiHexDim(), 4, 150,
                            LV_ALIGN_TOP_LEFT, 0, 0);
    s_etmHintLbl = etmLabel(s_etmLayer, uiFontSmall(), uiHexDim(), 0, 0,
                            LV_ALIGN_TOP_RIGHT, -6, 150);
}

/* 波形态骨架（EP_WAVE）：canvas 波形（扫描实时生长/扫完全景+台亮标+探头竖线）；
 * canvas 分配失败退化 lv_bar 进度条（兜底）。缓冲 PSRAM（2026-10-28 用户定案） */
#define ETM_WAVE_W 320
#define ETM_WAVE_H 104
#define ETM_WAVE_Y 36 /* 横坐标刻度条带在顶栏下方、波形上方（y=23）；台名回底行
                     * y=150 贴最左 x=4——mem 浮层是 layer_top 悬浮层，台名从其
                     * 底下穿过即可（2026-10-29 用户定案「浮层是浮层」），禁换行 */
#define ETM_XAXIS_Y 23 /* X 轴刻度行 y（顶栏 cn_14 底 ~20 之下、canvas 36 之上） */
static bool etmWaveTabAllocOnce(void)
{
    if (s_etmWaveTab || s_etmWaveTabTried) return s_etmWaveTab != NULL;
    s_etmWaveTabTried = true;
    void *b = NULL;
#ifdef ARDUINO
    b = heap_caps_calloc(1, RADIO_ETM_GRID_MAX, MALLOC_CAP_SPIRAM);
#endif
    if (!b) b = calloc(1, RADIO_ETM_GRID_MAX);
    s_etmWaveTab = (uint8_t *)b;
    return s_etmWaveTab != NULL;
}

static void etmWaveBuild(void)
{
    etmLayerBase();
    etmBarStyleOnce();
    if (etmWaveTabAllocOnce())
    {
        s_etmWaveBuf = (uint16_t *)malloc(ETM_WAVE_W * ETM_WAVE_H * 2); /* >16K 入 PSRAM */
        if (s_etmWaveBuf)
        {
            memset(s_etmWaveBuf, 0, (size_t)ETM_WAVE_W * ETM_WAVE_H * 2);
            s_etmCanvas = lv_canvas_create(s_etmLayer);
            lv_canvas_set_buffer(s_etmCanvas, s_etmWaveBuf, ETM_WAVE_W, ETM_WAVE_H,
                                 LV_COLOR_FORMAT_RGB565);
            lv_obj_set_pos(s_etmCanvas, 0, ETM_WAVE_Y);
        }
    }
    if (!s_etmCanvas) /* 波形不可用：进度条兜底 */
    {
        s_etmBar = lv_bar_create(s_etmLayer);
        lv_obj_set_size(s_etmBar, TOOL_W - 12, 12);
        lv_obj_set_pos(s_etmBar, 6, 60);
        lv_obj_add_style(s_etmBar, &s_etmBarStyle, LV_PART_INDICATOR);
        lv_bar_set_range(s_etmBar, 0, 100);
        lv_bar_set_value(s_etmBar, 0, LV_ANIM_OFF);
    }
    /* Y 轴刻度数字（canvas 左侧留白 26px；y=刻度值映射位置）。
     * 坐标走 x/y 形参——曾误传 (0,0,align,ox,oy)：etmLabel 对 TOP_LEFT 只取 x/y、
     * 忽略 ox/oy，四个数字全叠死 (0,0) 与标题重叠（用户「左上角显示的是什么」实因） */
    {
        static const int MARKS[4] = {120, 80, 40, 0};
        char ab[8];
        for (int i = 0; i < 4; i++)
        {
            int y = ETM_WAVE_Y + ETM_WAVE_H - (int)((uint32_t)MARKS[i] * ETM_WAVE_H / 128);
            snprintf(ab, sizeof(ab), "%d", MARKS[i]);
            s_etmAxisLbl[i] = etmLabel(s_etmLayer, &lv_font_montserrat_10, uiHexFg2(),
                                       2, y - 7, LV_ALIGN_TOP_LEFT, 0, 0);
            lv_label_set_text(s_etmAxisLbl[i], ab);
        }
    }
    /* X 轴频率刻度（2026-10-29 用户需求③）：canvas 下方 12px 条带 5 个等分点 label
     *（首/尾恒显；文本与位置每帧由 etmWaveRedraw 按窗口重算——扫描中全景+扫完平移）。
     * y=ETM_XAXIS_Y（顶栏下方、波形上方——方案原文；曾误放 canvas 下方与台名叠压） */
    for (int i = 0; i < 5; i++)
    {
        s_etmXLbl[i] = etmLabel(s_etmLayer, &lv_font_montserrat_10, uiHexDim(),
                                0, ETM_XAXIS_Y, LV_ALIGN_TOP_LEFT, 0, 0);
        lv_label_set_text(s_etmXLbl[i], "");
    }
    /* 选中台数值标注（2026-10-29 用户需求④）：三角上方两行 R/S（montserrat_10 白字
     * +**黑底垫**（方案原文：防与波形/红竖线混叠）；位置每帧跟随选中台列（含窗口
     * 平移），滚动出窗/空表隐藏。SSB 单行 R（刷新侧） */
    s_etmSelTag = etmLabel(s_etmLayer, &lv_font_montserrat_10, uiHexFg2(),
                           0, 0, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_label_set_long_mode(s_etmSelTag, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_bg_color(s_etmSelTag, lv_color_hex(uiHexBg()), 0);
    lv_obj_set_style_bg_opa(s_etmSelTag, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_etmSelTag, 2, 0);
    lv_obj_set_style_pad_hor(s_etmSelTag, 2, 0);
    lv_obj_set_style_pad_ver(s_etmSelTag, 1, 0);
    lv_label_set_text(s_etmSelTag, "");
    lv_label_set_text(s_etmFootLbl, "");
    lv_label_set_text(s_etmHintLbl, "按压取消");
    s_etmPage = EP_WAVE;
}

/* 结果页骨架：+5 行列表（二级列表模式，2026-10-28 用户反馈照惯例重做：
 * 逻辑行=[0]返回（首行惯例）/ [1]重扫 / [2]清空 / [3..]=结果行——同一纵向焦点
 * 序列+5 行窗口滚动（同菜单 renderRows），废弃 v1 的「底行横排操作项+跨界回绕」
 * 发明形态。行容器样式照菜单行（焦点底色 uiSelRowBg/文字 uiSelRowFg）。 */
static void etmListBuild(void)
{
    etmLayerBase();
    etmBarStyleOnce();
    for (int i = 0; i < ETM_ROWS; i++)
    {
        lv_obj_t *row = lv_obj_create(s_etmLayer);
        lv_obj_set_size(row, TOOL_W, ETM_ROW_H);
        lv_obj_set_pos(row, 0, 24 + i * ETM_ROW_STEP);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_radius(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        s_etmRowOb[i] = row;
        /* 行布局（2026-10-28 用户需求②）：[01 103.90M] R▓▓ 17 S▓▓ 8 */
        s_etmRows[i] = etmLabel(row, uiFontSmall(), uiHexData(), 6, 4, LV_ALIGN_TOP_LEFT, 0, 0);
        /* R 组（2026-10-29 用户需求①：条加宽 38→54px，吃掉右侧余量；
         * 2026-10-28 用户格式：R [条] 数值） */
        s_etmRowRLbl[i] = etmLabel(row, uiFontSmall(), uiHexDim(), 128, 4, LV_ALIGN_TOP_LEFT, 0, 0);
        lv_label_set_text(s_etmRowRLbl[i], "R");
        s_etmRowBars[i] = lv_bar_create(row);
        lv_obj_set_size(s_etmRowBars[i], 54, 9);
        lv_obj_set_pos(s_etmRowBars[i], 140, 7);
        lv_bar_set_range(s_etmRowBars[i], 0, RSSI_MAX);
        lv_obj_add_style(s_etmRowBars[i], &s_etmBarStyle, LV_PART_INDICATOR);
        s_etmRowVals[i] = etmLabel(row, uiFontSmall(), uiHexFg2(), 198, 4, LV_ALIGN_TOP_LEFT, 0, 0);
        /* S 组（S [条] 数值）；16px 归一（2026-11-03）：S 标 218→226、条 230→236、
         * 值 288→292——S 标 8px+条 236..290 与 R 值 198+24=222 各留 4px，不压条 */
        s_etmRowSLbl[i] = etmLabel(row, uiFontSmall(), uiHexDim(), 226, 4, LV_ALIGN_TOP_LEFT, 0, 0);
        lv_label_set_text(s_etmRowSLbl[i], "S");
        s_etmRowSBars[i] = lv_bar_create(row);
        lv_obj_set_size(s_etmRowSBars[i], 54, 9);
        lv_obj_set_pos(s_etmRowSBars[i], 236, 7);
        lv_bar_set_range(s_etmRowSBars[i], 0, 30); /* SNR 满幅 30dB（显示口径） */
        lv_obj_add_style(s_etmRowSBars[i], &s_etmBarStyle, LV_PART_INDICATOR);
        s_etmRowSVals[i] = etmLabel(row, uiFontSmall(), uiHexFg2(), 292, 4, LV_ALIGN_TOP_LEFT, 0, 0);
    }
    s_etmPage = EP_LIST;
}

/* 重扫公共助手（互审 G.8 P1：绕开「es==2&&count>0 直进列表」捷径强制重扫） */
static void etmBeginScanUi(void)
{
    radio_cmd_etm_scan();
    s_etmReqPend = true;
    s_etmCancelPend = false;
    s_etmListSeen = false; /* 新一轮扫完仍默认进列表（键1 可切回波形） */
    s_etmSel = 0;
    s_etmWin0 = 0;         /* 波形窗口回起点（扫描中由探头自动跟随） */
    if (s_etmPage != EP_WAVE)
    {
        etmDestroyWidgets();
        if (s_etmLayer) lv_obj_del(s_etmLayer);
        s_etmLayer = NULL;
        etmWaveBuild();
    }
    uiEtmTick(); /* 首拍立即出内容 */
}

void uiEtmOpen(void)
{
    if (s_etmLayer) { uiEtmClose(); }
    RadioStatus st;
    radio_get_status(&st);
    if (!st.ready || !radio_powered()) /* 双门（互审 P0-4：ready≠powered，冷复电窗拦截） */
    {
        uiToast("正在上电，请稍后");
        return;
    }
    if (!etmTabAllocOnce())
    {
        uiToast("内存不足");
        return;
    }
    uint8_t es = radio_etm_state(); /* 0=idle 1=scan 2=done 3=failed（radioTask 私有枚举，UI 以数值判） */
    uiUst = UST_ETM;
    uiUpdateModeIcon();
    if (es == 2 && radio_etm_count() > 0)
    {
        /* 旧结果直看（D4：再进先看旧结果）；ListSeen 置位——键1 切波形后
         * 不被「es==2 转场」踢回（转场仅扫完首拍） */
        s_etmListSeen = true;
        etmListBuild();
        s_etmUiN = radio_etm_get(s_etmUiTab, RADIO_ETM_MAX_N);
        s_etmSel = 0;
        s_etmWin0 = 0;
        uiEtmTick();
        return;
    }
    if (es == 1)
    {
        /* 异常残留的进行中扫描（如页外发起）——接波形态观察；不重发（UI 禁重发铁律） */
        etmWaveBuild();
        s_etmReqPend = true;
        uiEtmTick();
        return;
    }
    if (st.band == BAND_ALL)
    {
        /* 全频段时长预期管理（2026-10-29 ETM 支持ALL，互审 P2-1：只在新建扫描路径
         * 提示，旧结果直看/接回在途不提示；按压可取消——互审 P1-11 既有链） */
        uiToast("全频段扫描约 9 分钟，按压可取消");
    }
    etmBeginScanUi();
}

void uiEtmClose(void)
{
    if (!s_etmLayer) { s_etmPage = EP_CLOSED; return; }
    /* 扫描中离层=取消（防看不见的后台扫描；结果/回看态无需） */
    if (s_etmPage == EP_WAVE && radio_etm_state() == 1) radio_cmd_seek_cancel();
    uiAdjForceDismiss(); /* ADJ 弹窗残留收（键2/3 长按从 ETM 打开的设置窗） */
    s_etmAdjReturn = false;
    lv_obj_del(s_etmLayer);
    s_etmLayer = NULL;
    etmDestroyWidgets();
    s_etmPage = EP_CLOSED;
    s_etmCancelPend = false;
    s_etmReqPend = false;
    s_etmListSeen = false;
    uiUst = UST_NORMAL;
    uiUpdateModeIcon();
}

/* ADJ 弹窗关闭点回调（uiAdjConfirm/uiAdjTick 调）：ETM 来源则覆盖回 ETM 层 */
void uiEtmAdjClosed(void)
{
    if (!s_etmAdjReturn || !s_etmLayer) return;
    s_etmAdjReturn = false;
    uiUst = UST_ETM;
    uiUpdateModeIcon();
    uiEtmTick();
}

/* 图表窗口平移（键2/键3 单击·图表态；dir=+1 右移 / -1 左移） */
static void etmWavePan(int dir)
{
    RadioStatus st;
    radio_get_status(&st);
    if ((uint32_t)st.seekTotal <= ETM_WAVE_PX) return; /* 全景一屏无可移（口径=数据列宽，互审 P2-4） */
    int maxWin = (int)st.seekTotal - ETM_WAVE_PX;
    s_etmWaveWin0 += dir * ETM_WAVE_ZOOM_STEP;
    if (s_etmWaveWin0 < 0) s_etmWaveWin0 = 0;
    if (s_etmWaveWin0 > maxWin) s_etmWaveWin0 = maxWin;
    uiEtmTick();
}

/* 图表态选台（拨轮上/下）：sel±1+窗口自动跟随到台+实时 tune 出声（列表焦点同步） */
static void etmWaveSel(int d)
{
    if (s_etmUiN <= 0) return;
    s_etmSel = ((s_etmSel + d) % s_etmUiN + s_etmUiN) % s_etmUiN;
    uint8_t band = radio_etm_band();
    if (band < BAND_COUNT)
        radio_cmd_tune(band, s_etmUiTab[s_etmSel].freqKhz); /* 实时出声 */
    RadioStatus st;
    radio_get_status(&st);
    if ((uint32_t)st.seekTotal > ETM_WAVE_W)
    {
        uint32_t idx = radioFreqToIndex(st.band, etmGridStepKhz(st), s_etmUiTab[s_etmSel].freqKhz);
        int maxWin = (int)st.seekTotal - ETM_WAVE_W;
        s_etmWaveWin0 = (int)idx - ETM_WAVE_W / 2; /* 选中台居中 */
        if (s_etmWaveWin0 < 0) s_etmWaveWin0 = 0;
        if (s_etmWaveWin0 > maxWin) s_etmWaveWin0 = maxWin;
    }
    uiEtmTick();
}

/* 选择当前台并返回主界面（键4 单击；图表/列表共用；空表仅退层） */
static void etmConfirmAndBack(void)
{
    if (s_etmSel < s_etmUiN)
    {
        uint8_t band = radio_etm_band();
        if (band < BAND_COUNT)
            radio_cmd_tune(band, s_etmUiTab[s_etmSel].freqKhz);
    }
    uiEtmClose();
}

bool uiEtmActive(void) { return s_etmLayer != NULL; }

/* 结果列表重绘（纯结果行：操作绑定物理键——键2清空/键3重扫/键4长按返回/键4双击清空后
 * 重扫，2026-10-28 用户定案；列表不再有功能行）。5 行窗口滚动（win=sel-2 夹紧），
 * 焦点行底色高亮（菜单行同款）。 */
static void etmListRedraw(void)
{
    uint8_t band = radio_etm_band();
    const char *bn = (band < BAND_COUNT) ? RADIO_BANDS[band].name : "--";
    char buf[96];
    int total = s_etmUiN;
    /* 顶栏五栏等距（2026-10-29 用户需求②）+底行台名/提示互斥（需求①） */
    {
        RadioStatus st;
        radio_get_status(&st);
        etmTopBarRefresh(st, bn);
        bool hasName = etmFootNameShow(st); /* 底行左：选中台名（贴左截断） */
        /* 有台名=隐藏右侧键位提示（不重叠，用户确认案）；无台名=提示显示 */
        lv_obj_add_flag(s_etmHintLbl, LV_OBJ_FLAG_HIDDEN);
        if (!hasName)
        {
            lv_label_set_text(s_etmHintLbl, "键2/3 移动选台");
            lv_obj_remove_flag(s_etmHintLbl, LV_OBJ_FLAG_HIDDEN);
        }
        if (total > 0)
            lv_label_set_text(s_etmMidLbl,
                              total >= RADIO_ETM_MAX_N ? "已达 256 条上限" : "");
        else
            lv_label_set_text(s_etmMidLbl, "本波段未检出信号 可调低门限");
    }
    if (s_etmSel >= total) s_etmSel = total > 0 ? total - 1 : 0;
    /* 窗口起点（菜单 renderRows 同款：sel 居中跟随，边界夹紧） */
    s_etmWin0 = 0;
    if (total > ETM_ROWS)
    {
        s_etmWin0 = s_etmSel - 2;
        if (s_etmWin0 < 0) s_etmWin0 = 0;
        if (s_etmWin0 > total - ETM_ROWS) s_etmWin0 = total - ETM_ROWS;
    }
    uint8_t mod = (band < BAND_COUNT) ? RADIO_BANDS[band].baseMod : 0;
    for (int i = 0; i < ETM_ROWS; i++)
    {
        int idx = s_etmWin0 + i;
        bool vis = idx < total;
        if (!vis)
        {
            lv_label_set_text(s_etmRows[i], "");
            lv_obj_add_flag(s_etmRowBars[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_etmRowSBars[i], LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(s_etmRowVals[i], "");
            lv_label_set_text(s_etmRowSVals[i], "");
            lv_obj_add_flag(s_etmRowRLbl[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_etmRowSLbl[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_bg_opa(s_etmRowOb[i], LV_OPA_TRANSP, 0);
            continue;
        }
        bool sel = (idx == s_etmSel);
        lv_obj_set_style_bg_opa(s_etmRowOb[i], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        if (sel) lv_obj_set_style_bg_color(s_etmRowOb[i], lv_color_hex(uiSelRowBg()), 0);
        const RadioEtmHit &h = s_etmUiTab[idx];
        uint32_t di, df; int fd;
        radioFreqToDisplay(mod, h.freqKhz, di, df, fd);
        if (fd == 2)
            snprintf(buf, sizeof(buf), "%02d %lu.%02luM", idx + 1, (unsigned long)di, (unsigned long)df);
        else
            snprintf(buf, sizeof(buf), "%02d %luk", idx + 1, (unsigned long)di);
        lv_label_set_text(s_etmRows[i], buf); /* 序号+频率 */
        lv_obj_set_style_text_color(s_etmRows[i], lv_color_hex(sel ? uiSelRowFg() : uiHexData()), 0);
        lv_obj_remove_flag(s_etmRowBars[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_etmRowSBars[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_etmRowRLbl[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_etmRowSLbl[i], LV_OBJ_FLAG_HIDDEN);
        /* 轨道/值条按行态动态配色（曾静态轨道=uiHexBg 40%——与页面背景同色叠加=
         * 零对比「没有底色」；选中行黑底上更全黑。现：非选中轨道=dim 实色、值条=data；
         * 选中行（反转底）轨道=前景色 30%、值条=前景全亮，两态均有对比） */
        lv_obj_set_style_bg_color(s_etmRowBars[i],
                                  lv_color_hex(sel ? uiSelRowFg() : uiHexDim()), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(s_etmRowBars[i], sel ? LV_OPA_30 : LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(s_etmRowSBars[i],
                                  lv_color_hex(sel ? uiSelRowFg() : uiHexDim()), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(s_etmRowSBars[i], sel ? LV_OPA_30 : LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(s_etmRowBars[i],
                                  lv_color_hex(sel ? uiSelRowFg() : uiHexData()), LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(s_etmRowSBars[i],
                                  lv_color_hex(sel ? uiSelRowFg() : uiHexData()), LV_PART_INDICATOR);
        lv_bar_set_value(s_etmRowBars[i], h.rssi, LV_ANIM_OFF);
        lv_bar_set_value(s_etmRowSBars[i], h.snr > 30 ? 30 : h.snr, LV_ANIM_OFF);
        snprintf(buf, sizeof(buf), "%d", (int)h.rssi);
        lv_label_set_text(s_etmRowVals[i], buf); /* 纯数值（R 标注为静态 label） */
        snprintf(buf, sizeof(buf), "%d", (int)h.snr);
        lv_label_set_text(s_etmRowSVals[i], buf);
        lv_obj_set_style_text_color(s_etmRowVals[i], lv_color_hex(sel ? uiSelRowFg() : uiHexFg2()), 0);
        lv_obj_set_style_text_color(s_etmRowSVals[i], lv_color_hex(sel ? uiSelRowFg() : uiHexFg2()), 0);
        lv_obj_set_style_text_color(s_etmRowRLbl[i], lv_color_hex(sel ? uiSelRowFg() : uiHexDim()), 0);
        lv_obj_set_style_text_color(s_etmRowSLbl[i], lv_color_hex(sel ? uiSelRowFg() : uiHexDim()), 0);
    }
    lv_label_set_text(s_etmHintLbl, "键2/3 移动选台"); /* 底行右：物理键绑定提示（清空/重扫=长按） */
}

/* 波形态刷新（EP_WAVE）：扫描中=波形从左向右实时生长+探头竖线；扫完=完整波形+
 * 已确认台亮标+「键1看列表」提示（扫完默认视图=结果列表，本态为键1切回的全景回看）。
 * canvas 缓冲直写（sigRedraw 先例）；分配失败退化 lv_bar。 */
/* 波形竖线：col 列从基线到 rssi 高度（色 rgb565） */
static void etmWaveCol(int col, int rssi, uint16_t rgb)
{
    if (col < 0 || col >= ETM_WAVE_W) return;
    int h = (int)((uint32_t)rssi * ETM_WAVE_H / 128); /* RSSI 0-127 → 波形高 */
    if (h > ETM_WAVE_H) h = ETM_WAVE_H;
    for (int y = ETM_WAVE_H - 1; y >= ETM_WAVE_H - h; y--)
        s_etmWaveBuf[y * ETM_WAVE_W + col] = rgb;
}

static void etmWaveRedraw(void)
{
    RadioStatus st;
    radio_get_status(&st);
    uint8_t es = radio_etm_state();
    char buf[96];
    if (es == 3) /* ETM_FAILED */
    {
        uiToast("扫描启动失败，请稍后再试");
        uiEtmClose();
        return;
    }
    if (es == 2 && !s_etmListSeen)
    {
        /* 扫完（含取消保结果）默认转结果列表（es==2 直判，附录 C 修正 1）；
         * s_etmListSeen 防键1切回波形后被本转场再踢回 */
        s_etmListSeen = true;
        s_etmCancelPend = false;
        s_etmReqPend = false;
        etmDestroyWidgets();
        lv_obj_del(s_etmLayer);
        s_etmLayer = NULL;
        etmListBuild();
        s_etmUiN = radio_etm_get(s_etmUiTab, RADIO_ETM_MAX_N);
        s_etmSel = 0;
        s_etmWin0 = 0;
        etmListRedraw();
        return;
    }
    if (s_etmCancelPend)
    {
        lv_label_set_text(s_etmTopLbl, "正在结束…");
        return;
    }
    /* 顶栏五栏（etmTopBarRefresh 内含波段名+当前频率拼装） */
    const char *bn = (st.band < BAND_COUNT) ? RADIO_BANDS[st.band].name : "--";
    bool ssb = (st.mod == 2 || st.mod == 3); /* LSB/USB：SNR 门不适用（radioSeekStopOk 仅 RSSI） */
    etmTopBarRefresh(st, bn); /* 顶栏五栏等距（需求②共用） */
    lv_label_set_text(s_etmMidLbl, "");
    bool hasName = etmFootNameShow(st); /* 底行左：选中台名（扫描中自动置空） */
    lv_obj_add_flag(s_etmHintLbl, LV_OBJ_FLAG_HIDDEN);
    if (!hasName) /* 有台名=隐藏键位提示（需求①不重叠）；无=显示（下方分支补文案） */
        lv_obj_remove_flag(s_etmHintLbl, LV_OBJ_FLAG_HIDDEN);

    /* 波形（canvas 直写，2026-10-28 用户定案两分支）：
     * 格数<=320：每格占多列（柱状展宽，同值复制——格少时柱子变粗）；
     * 格数>320 ：**每列严格 1 格**（1:1，不压缩），显示 320 格窗口左右横向移动——
     *            扫描中窗口跟随探头（探头居中），扫完后旋转平移（ETM_WAVE_ZOOM_STEP/格）。 */
    if (s_etmCanvas)
    {
        s_etmWaveN = radio_etm_curve(s_etmWaveTab, RADIO_ETM_GRID_MAX);
        uint32_t total = st.seekTotal ? st.seekTotal : 1;
        memset(s_etmWaveBuf, 0, (size_t)ETM_WAVE_W * ETM_WAVE_H * 2);
        uint16_t white = sigColor565(ETM_WAVE_COL_RSSI);
        uint16_t hitCol = sigColor565(ETM_WAVE_COL_HIT);
        uint16_t selCol = sigColor565(ETM_WAVE_COL_SEL);
        uint16_t gridCol = sigColor565(ETM_WAVE_COL_GRID);
        /* 扫描中实时同步已确认台表（台标即时出现，2026-10-28 用户定案） */
        s_etmUiN = radio_etm_get(s_etmUiTab, RADIO_ETM_MAX_N);
        int win0 = 0;
        if (total > ETM_WAVE_PX)
        {
            /* 窗口夹紧 [0, total-PX]（互审 P2-4：口径统一数据列宽 294——旧 320 使尾部
             * 26 格（ALL 段 29740~30000k）永不可见）；扫描中跟随探头居中（es==1），
             * 扫完用 s_etmWaveWin0 */
            int maxWin = (int)(total - ETM_WAVE_PX);
            if (es == 1)
            {
                uint32_t ci = radioFreqToIndex(st.band, etmGridStepKhz(st), st.freqKhz);
                s_etmWaveWin0 = (int)ci - ETM_WAVE_PX / 2;
                if (s_etmWaveWin0 < 0) s_etmWaveWin0 = 0;
                if (s_etmWaveWin0 > maxWin) s_etmWaveWin0 = maxWin;
            }
            if (s_etmWaveWin0 < 0) s_etmWaveWin0 = 0;
            if (s_etmWaveWin0 > maxWin) s_etmWaveWin0 = maxWin;
            win0 = s_etmWaveWin0;
            for (int c = 0; c < ETM_WAVE_PX; c++)
            {
                uint32_t idx = (uint32_t)(win0 + c);
                if (idx < (uint32_t)s_etmWaveN && s_etmWaveTab[idx])
                    etmWaveCol(ETM_AXIS_W + c, s_etmWaveTab[idx], white); /* 1 列 = 1 格 */
            }
        }
        else
        {
            for (int c = 0; c < ETM_WAVE_PX; c++)
            {
                uint32_t i0 = (uint32_t)c * total / ETM_WAVE_PX;
                if (i0 >= (uint32_t)s_etmWaveN) break;
                if (s_etmWaveTab[i0]) etmWaveCol(ETM_AXIS_W + c, s_etmWaveTab[i0], white); /* 展宽复制 */
            }
        }
        /* 台标（2026-10-28 用户手势表）：黄柱（台 RSSI 高度）+柱顶倒三角 ▼，
         * 扫描中/扫完同款形态（确认即出现）；当前选中台=红柱+红三角+红贯穿竖线 */
        for (int k = 0; k < s_etmUiN; k++)
        {
            uint32_t idx = radioFreqToIndex(st.band, etmGridStepKhz(st), s_etmUiTab[k].freqKhz);
            int col;
            if (total > ETM_WAVE_PX)
            {
                if ((int)idx < win0 || (int)idx >= win0 + ETM_WAVE_PX) continue; /* 窗内才画 */
                col = ETM_AXIS_W + (int)idx - win0;
            }
            else
            {
                col = ETM_AXIS_W + (int)((uint32_t)idx * ETM_WAVE_PX / total);
            }
            bool isSel = (es == 2 && k == s_etmSel);
            uint16_t markCol = isSel ? selCol : hitCol;
            int rssi = s_etmUiTab[k].rssi;
            /* 台标形态统一：黄/红柱（该台 RSSI 高度）+柱顶倒三角 ▼——
             * 扫描中曾画到顶贯穿竖线（用户指认「不是已经调整过到三角形了吗」），
             * 与扫完形态不一致=观感回退，现两态同款 */
            etmWaveCol(col, rssi, markCol);
            if (col + 1 < ETM_WAVE_W) etmWaveCol(col + 1, rssi, markCol); /* 2px 宽可辨 */
            int triY = ETM_WAVE_H - (int)((uint32_t)rssi * ETM_WAVE_H / 128) - 6;
            if (triY < 0) triY = 0;
            for (int r = 0; r < 4; r++)
            {
                int half = 3 - r; /* 上宽下尖=▼ */
                for (int dx = -half; dx <= half; dx++)
                {
                    int x = col + dx;
                    if (x >= ETM_AXIS_W - 3 && x < ETM_WAVE_W)
                        s_etmWaveBuf[(triY + r) * ETM_WAVE_W + x] = markCol;
                }
            }
            if (isSel)
            {
                for (int y = 0; y < ETM_WAVE_H; y++)
                    s_etmWaveBuf[y * ETM_WAVE_W + col] = selCol; /* 选中贯穿竖线 */
            }
        }
        if (es == 1)
            lv_label_set_text(s_etmHintLbl,
                              total > ETM_WAVE_PX ? "旋转跟随扫描" : "按压取消");
        else if (radio_etm_count() == 0)
            lv_label_set_text(s_etmHintLbl, "键3双击 重扫"); /* 0 台态（清空/空扫）：指路重扫 */
        else if (!hasName) /* 有台名时上方已隐藏提示（需求①），勿再显 */
            lv_label_set_text(s_etmHintLbl,
                              total > ETM_WAVE_PX ? "键2/3 移动 键1列表" : "键2/3 选台 键1列表");
        if (es == 1)
        {
            /* 探头位置竖线（白，当前扫到的列）；
             * cc 夹紧——es==0（扫描未生效）时 seekTotal=0→total=1，列号越界写崩（sim 实锤） */
            uint32_t ci = radioFreqToIndex(st.band, etmGridStepKhz(st), st.freqKhz);
            int cc;
            if (total > ETM_WAVE_PX)
                cc = ETM_AXIS_W + (int)ci - win0;
            else
                cc = ETM_AXIS_W + (int)((uint32_t)ci * ETM_WAVE_PX / total);
            if (cc < ETM_AXIS_W) cc = ETM_AXIS_W;
            if (cc >= ETM_WAVE_W) cc = ETM_WAVE_W - 1;
            for (int y = 0; y < ETM_WAVE_H; y++)
                s_etmWaveBuf[y * ETM_WAVE_W + cc] = sigColor565(UI_SEG);
        }
        /* 基线（0 刻度线） */
        for (int c = ETM_AXIS_W; c < ETM_WAVE_W; c++)
            s_etmWaveBuf[(ETM_WAVE_H - 1) * ETM_WAVE_W + c] = gridCol;
        lv_obj_invalidate(s_etmCanvas);

        /* X 轴频率刻度（2026-10-29 用户需求③）：FM 显 MHz 一位小数、其余整数 kHz；
         * 展宽模式（total≤PX）=波段 lo~hi 5 等分点比例映射；窗口模式（total>PX）改
         * **窗口首/中/尾 3 点自适应**（互审 P2-4：全局 5 等分在 294 列窗内平均 ≤1 个
         * 可见=大段空白）。label x 夹紧屏内，中心对齐防串行 */
        {
            uint8_t eb = radio_etm_band();
            if (eb < BAND_COUNT)
            {
                uint32_t lo = RADIO_BANDS[eb].loKhz, hi = RADIO_BANDS[eb].hiKhz;
                bool fmDisp = (RADIO_BANDS[eb].baseMod == 0);
                bool winMode = total > ETM_WAVE_PX;
                uint32_t fs[5];
                int cols[5];
                int n;
                if (winMode)
                {
                    n = 3;
                    uint32_t denom = total - 1;
                    uint32_t w1 = win0 + ETM_WAVE_PX / 2;
                    uint32_t w2 = win0 + ETM_WAVE_PX;
                    if (w1 > denom) w1 = denom; /* 窗口越段尾夹紧（防刻度超 hi） */
                    if (w2 > denom) w2 = denom;
                    fs[0] = lo + (uint32_t)((uint64_t)(hi - lo) * win0 / denom);
                    fs[1] = lo + (uint32_t)((uint64_t)(hi - lo) * w1 / denom);
                    fs[2] = lo + (uint32_t)((uint64_t)(hi - lo) * w2 / denom);
                    cols[0] = ETM_AXIS_W;
                    cols[1] = ETM_AXIS_W + ETM_WAVE_PX / 2;
                    cols[2] = ETM_WAVE_W - 1;
                }
                else
                {
                    n = 5;
                    for (int i = 0; i < 5; i++)
                    {
                        uint32_t f = lo + (uint32_t)((uint64_t)(hi - lo) * i / 4);
                        fs[i] = f;
                        uint32_t idx = radioFreqToIndex(eb, st.stepKhz, f);
                        cols[i] = ETM_AXIS_W + (int)((uint32_t)idx * ETM_WAVE_PX / total);
                    }
                }
                for (int i = 0; i < 5; i++)
                {
                    if (i >= n)
                    {
                        lv_label_set_text(s_etmXLbl[i], ""); /* 窗口模式只用 3 点 */
                        continue;
                    }
                    uint32_t f = fs[i];
                    char xb[12];
                    if (fmDisp)
                        snprintf(xb, sizeof(xb), "%lu.%lu", (unsigned long)(f / 1000),
                                 (unsigned long)((f % 1000) / 100));
                    else
                        snprintf(xb, sizeof(xb), "%luk", (unsigned long)f);
                    lv_label_set_text(s_etmXLbl[i], xb);
                    int lx = cols[i] - 14; /* ~5 字符宽的一半，近似中心对齐 */
                    if (lx < 0) lx = 0;
                    if (lx > TOOL_W - 30) lx = TOOL_W - 30;
                    lv_obj_set_pos(s_etmXLbl[i], lx, ETM_XAXIS_Y);
                }
            }
        }
        /* 选中台数值标注（2026-10-29 用户需求④）：三角上方两行 R/S（SSB 单行 R）；
         * 跟随选中台列中心；出窗/空表/es!=2 隐藏；满高柱顶贴近 canvas 顶时下移夹紧 */
        if (es == 2 && s_etmSel < s_etmUiN && s_etmSelTag)
        {
            uint32_t idx = radioFreqToIndex(st.band, etmGridStepKhz(st), s_etmUiTab[s_etmSel].freqKhz);
            int col = -1;
            if (total > ETM_WAVE_PX)
            {
                if ((int)idx >= win0 && (int)idx < win0 + ETM_WAVE_PX)
                    col = ETM_AXIS_W + (int)idx - win0;
            }
            else
                col = ETM_AXIS_W + (int)((uint32_t)idx * ETM_WAVE_PX / total);
            if (col >= 0)
            {
                char tb[24];
                if (ssb) /* SSB 无 SNR 门：单行 RSSI */
                    snprintf(tb, sizeof(tb), "R %d", (int)s_etmUiTab[s_etmSel].rssi);
                else
                    snprintf(tb, sizeof(tb), "R %d\nS %d",
                             (int)s_etmUiTab[s_etmSel].rssi, (int)s_etmUiTab[s_etmSel].snr);
                lv_label_set_text(s_etmSelTag, tb);
                int rssi = s_etmUiTab[s_etmSel].rssi;
                int triY = ETM_WAVE_H - (int)((uint32_t)rssi * ETM_WAVE_H / 128) - 6;
                int ty = triY - 22; /* 两行 10 号字 ~22px，三角顶再上方 */
                if (ty < 0) ty = 0; /* 满高夹紧进波形区 */
                int tx = col + 1 - TOOL_W / 2; /* TOP_MID 中心对齐台列 */
                /* 缘夹紧（pad 2×2+文字 ~33px→半宽 18；黑底垫已挡红竖线穿字，
                 * 但仍不许压屏缘/出屏） */
                if (tx > TOOL_W / 2 - 22) tx = TOOL_W / 2 - 22;
                if (tx < -TOOL_W / 2 + 22) tx = -TOOL_W / 2 + 22;
                lv_obj_align(s_etmSelTag, LV_ALIGN_TOP_MID, tx, ETM_WAVE_Y + ty);
            }
            else
                lv_label_set_text(s_etmSelTag, ""); /* 选中台滚出窗口 */
        }
        else if (s_etmSelTag)
            lv_label_set_text(s_etmSelTag, "");
    }
    else if (s_etmBar) /* 进度条兜底 */
    {
        int pct = 0;
        if (st.seekTotal > 0)
            pct = (int)(((uint32_t)st.seekDone + 1) * 100 / st.seekTotal);
        if (pct > 100) pct = 100;
        lv_bar_set_value(s_etmBar, pct, LV_ANIM_OFF);
        lv_label_set_text(s_etmHintLbl, es == 2 ? "键1看列表" : "按压取消");
    }
}

void uiEtmTick(void)
{
    if (uiUst != UST_ETM || !s_etmLayer) return;
    brightness_activity_ping(); /* 防熄屏（P1-11） */
    if (s_etmPage == EP_WAVE) etmWaveRedraw();
    else if (s_etmPage == EP_LIST) etmListRedraw();
}

/* 键1：波形/结果列表互切（2026-10-28 用户定案）——仅扫完后（es!=1）可切；
 * 扫描中锁定波形（列表半成品无意义）。切换=销毁重建对应形态控件+首拍重绘 */
void uiEtmToggleView(void)
{
    if (uiUst != UST_ETM || !s_etmLayer) return;
    if (radio_etm_state() == 1) return;
    uint8_t from = s_etmPage;
    etmDestroyWidgets();
    if (s_etmLayer) lv_obj_del(s_etmLayer);
    s_etmLayer = NULL;
    if (from == EP_WAVE)
    {
        etmListBuild();
        s_etmUiN = radio_etm_get(s_etmUiTab, RADIO_ETM_MAX_N);
        s_etmSel = 0;
        s_etmWin0 = 0;
    }
    else
    {
        etmWaveBuild();
    }
    uiEtmTick();
}

/* 顶栏五栏刷新（2026-10-29 用户需求②共用：列表/波形两形态同一布局）。
 * 五栏中心 36/98/160/222/284 等距 62px；SSB（无 SNR 门）自动四栏：
 * VHF(40)/RSSI(120)/STEP(200)/n台(280)。bandName 由调用方传（列表=ETM 波段，
 * 波形=当前 RadioStatus 波段——扫描中一致，扫完一致）。 */
static void etmTopBarRefresh(const RadioStatus &st, const char *bandName)
{
    char buf[40];
    uint32_t di, df;
    int fd;
    radioFreqToDisplay(st.mod, st.freqKhz, di, df, fd);
    if (fd == 2)
        snprintf(buf, sizeof(buf), "%s %lu.%02lu", bandName, (unsigned long)di, (unsigned long)df);
    else
        snprintf(buf, sizeof(buf), "%s %luk", bandName, (unsigned long)di);
    lv_label_set_text(s_etmTopLbl, buf);
    snprintf(buf, sizeof(buf), "RSSI:%d", etmThrRssi(st));
    lv_label_set_text(s_etmRssiLbl, buf);
    bool ssb = (st.mod == 2 || st.mod == 3);
    snprintf(buf, sizeof(buf), "STEP:%luk", (unsigned long)st.stepKhz);
    lv_label_set_text(s_etmStepLbl, buf);
    int n = radio_etm_count();
    /* 满表扫描态披露（互审 P2-5）：256 上限时「N台」改「N台满」——否则曲线仍在走而
     * 台标不再增长，用户会误读成「后面这段没台」（结果页已有事后披露，此为扫描态） */
    if (n >= RADIO_ETM_MAX_N)
        snprintf(buf, sizeof(buf), "%d台满", n);
    else
        snprintf(buf, sizeof(buf), "%d台", n); /* 台数恒显（0 台也显示） */
    lv_label_set_text(s_etmCntLbl, buf);
    lv_obj_t *cols[5] = {s_etmTopLbl, s_etmRssiLbl, s_etmSnrLbl, s_etmStepLbl, s_etmCntLbl};
    if (ssb)
        lv_obj_add_flag(s_etmSnrLbl, LV_OBJ_FLAG_HIDDEN);
    else
    {
        snprintf(buf, sizeof(buf), "SNR:%d", etmThrSnr(st));
        lv_label_set_text(s_etmSnrLbl, buf);
        lv_obj_remove_flag(s_etmSnrLbl, LV_OBJ_FLAG_HIDDEN);
    }
    etmTopBarLayout(cols, ssb); /* 排布单源（栏1 左锚不裁字/栏5 右锚/中间均分） */
}

/* 焦点移动 + 实时选台（2026-10-28 用户定案 (b)：焦点转移即切对应台出声，不退层；
 * 拨轮旋转与键2/键3 共用本入口）。d=+1 下一台 / -1 上一台（回绕域 [0,N)） */
static void etmListNav(int d)
{
    if (s_etmUiN <= 0) return;
    s_etmSel = ((s_etmSel + d) % s_etmUiN + s_etmUiN) % s_etmUiN;
    uint8_t band = radio_etm_band();
    if (band < BAND_COUNT)
        radio_cmd_tune(band, s_etmUiTab[s_etmSel].freqKhz); /* 实时切台出声（预听） */
    uiEtmTick();
}

void uiEtmRotate(int d, int n)
{
    if (uiUst != UST_ETM || !s_etmLayer) return;
    if (n < 1) n = 1;
    if (s_etmPage == EP_WAVE)
    {
        /* 波形态扫完：拨轮下（dir>0，与主页频率升同向）=下一个台、拨轮上=上一个
         * （2026-10-28 用户手势表；方向曾写反——下转焦点往上走，用户真机实测指正）；
         * 窗口自动跟随选中台居中。扫描中拨轮无操作。 */
        if (radio_etm_state() == 2)
            for (int i = 0; i < n; i++)
                etmWaveSel(d > 0 ? +1 : -1);
        return;
    }
    if (s_etmPage != EP_LIST) return;
    for (int i = 0; i < n; i++)
        etmListNav(d > 0 ? +1 : -1); /* 拨轮下=下一个（同主页 dir 语义） */
}

void uiEtmClick(void)
{
    if (uiUst != UST_ETM || !s_etmLayer) return;
    if (s_etmPage == EP_WAVE)
    {
        /* 扫描中按压=取消；扫完波形态按压=选择当前台并返回（2026-10-28 用户手势表） */
        if (radio_etm_state() == 1)
        {
            if (!s_etmCancelPend)
            {
                radio_cmd_seek_cancel();
                s_etmCancelPend = true; /* 等 es==2 转场（P1-11） */
                uiEtmTick();
            }
            return;
        }
        etmConfirmAndBack();
        return;
    }
    etmConfirmAndBack(); /* 列表态：确认焦点台退层 */
}

/* ===== 物理键动作（2026-10-28 用户定案：键1切波形/列表、键2清空、键3重扫、
 * 键4长按返回、键4双击清空后重扫）===== */
void uiEtmClearAct(void)
{
    if (uiUst != UST_ETM || !s_etmLayer) return;
    if (radio_etm_state() == 1) return; /* 扫描中不清（产出未定） */
    radio_cmd_etm_clear();
    s_etmUiN = 0;
    s_etmSel = 0;
    if (s_etmPage == EP_LIST)
    {
        /* 清空后自动回波形态（2026-10-28 用户反馈「双击不切换还留空白页」）：
         * 清空只清台表不清波形缓冲（RCMD_ETM_CLEAR 语义），波形态仍有全程曲线
         * 可回看；空列表页无内容=死页 */
        etmDestroyWidgets();
        if (s_etmLayer) lv_obj_del(s_etmLayer);
        s_etmLayer = NULL;
        etmWaveBuild();
    }
    uiEtmTick(); /* 波形态=台亮标消失（曲线保留，过程回看） */
}

void uiEtmRescanAct(void)
{
    if (uiUst != UST_ETM || !s_etmLayer) return;
    if (radio_etm_state() == 1) return; /* 扫描中重扫无意义（正在扫） */
    etmBeginScanUi(); /* 新扫描清旧表=「清空后重扫」语义（etmStart 清表+波形清零） */
}

/* ETM 网格步进单源（互审 P1-3 方案 a）：读侧映射（台标/探头/刻度/选中台定位）一律用
 * 扫描时快照 radio_etm_step()——结果态改步进只影响下一轮扫描，旧网格不错位；
 * 从未扫过（0）回退当前 st.stepKhz。顶栏 STEP 显示仍用 st.stepKhz（=下一轮扫频参数，
 * 用户 10-28 定案「标题栏显示影响扫频的关键参数」）。 */
static uint16_t etmGridStepKhz(const RadioStatus &st)
{
    uint16_t v = radio_etm_step();
    return v ? v : st.stepKhz;
}

bool uiEtmKeyTake(uint8_t key, uint8_t gesture)
{
    if (uiUst != UST_ETM || !s_etmLayer) return false;
    if (gesture == 0 /* KG_CLICK */)
    {
        if (key == 1) { uiEtmToggleView(); return true; } /* 波形/列表互切（仅扫完） */
        if (key == 2) /* 图表=左移窗口 / 列表=选择上一个（2026-10-28 用户手势表） */
        {
            if (s_etmPage == EP_WAVE) { if (radio_etm_state() == 2) etmWavePan(-1); return true; }
            if (s_etmPage == EP_LIST) { etmListNav(-1); return true; }
            return true;
        }
        if (key == 3) /* 图表=右移窗口 / 列表=选择下一个 */
        {
            if (s_etmPage == EP_WAVE) { if (radio_etm_state() == 2) etmWavePan(+1); return true; }
            if (s_etmPage == EP_LIST) { etmListNav(+1); return true; }
            return true;
        }
        if (key == 4) { etmConfirmAndBack(); return true; } /* 选择电台并返回 */
        return false;
    }
    if (gesture == 1 /* KG_DOUBLE */)
    {
        if (key == 2) { uiEtmClearAct(); return true; }  /* 键2 双击=清空当前数据 */
        if (key == 3 || key == 4) { uiEtmRescanAct(); return true; } /* 双击=重新搜索 */
        return false;
    }
    if (gesture == 2 /* KG_LONG */)
    {
        /* 长按键位（2026-10-29 用户定案重排）：键1=RSSI、键2=SNR、键3=步进、键4=返回；
         * 弹窗三件套共用（move_foreground 提最前+关闭回 ETM 层+UST_ADJUST）。
         * 注：key==4 分支实际不可达（AppUI keyRaw 只收键1-3，键4 走拨轮链 uiEtmLongPress）
         * ——保留为防御性死分支，禁止把键4 语义往 keyRaw 搬。 */
        RadioStatus st;
        radio_get_status(&st);
        bool fm = (st.mod == 0);
        AdjustKind kind;
        if (key == 1)      kind = fm ? ADJ_SK_FM_RSSI : ADJ_SK_AM_RSSI; /* RSSI */
        else if (key == 2) kind = fm ? ADJ_SK_FM_SNR : ADJ_SK_AM_SNR;   /* SNR */
        else if (key == 3) kind = ADJ_SK_STEP; /* 步进（档位型，当前波段 steps 表自适应） */
        else { uiEtmClose(); return true; } /* 键4 长按=返回 */
        uiAdjShow(kind);
        lv_obj_move_foreground(uiAdjPanel); /* 提最前（move_to_index(-1) 在 LVGL9 无效=弹窗被 ETM 层盖住，实测） */
        s_etmAdjReturn = true; /* 关闭后回 ETM 层（uiEtmAdjClosed） */
        uiUst = UST_ADJUST;
        return true;
    }
    return false;
}

void uiEtmLongPress(void)
{
    if (uiUst != UST_ETM || !s_etmLayer) return;
    uiEtmClose(); /* Close 内：进度态=取消+退层（P1-9）；结果态=返回 */
}

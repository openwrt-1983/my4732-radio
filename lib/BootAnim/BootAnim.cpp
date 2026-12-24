/**
 * @file BootAnim.cpp
 * @brief 启动动画（v3 频谱扫描主题）：24 柱 FFT 频谱生长律动 + 黄标扫过 + 标题定格
 *
 * 用户定稿（选型稿 tools/bootanim_proposals/d_spectrum.gif，2026-10-03）：
 *   - 24 根频谱柱从左到右依序生长并律动（钟形包络 + 伪随机抖动，柱顶黄标随扫过点亮）；
 *   - 虚拟扫描自左向右推进（800~1800ms；扫描红线经用户要求已移除，仅保留黄标叙事）；
 *   - 1800ms 后频谱定格、黄标全亮；1900ms 标题 My4732Radio + 副标题居中淡入；
 *   - 固件版本号右上角常驻（引 FwVersion.h，发版自动跟随）；
 *   - 背光同步渐亮；2400ms 闹钟（或按压跳过）→ 开机默认页/主菜单。
 * 构图（用户逐轮拍板：黄金分割基准、累计上台 7%、底边留白）：
 *   标题中心 y=54 / 峰值柱顶 y=94 / 柱底 y=141（底边留白 29px）/ 版本号右上角 y=12。
 * 时间轴（总 2400ms）：
 *   80-430    背光 0→恢复亮度（NVS 存档值，不落盘）
 *   400-900   版本号淡入（右上角，开机全程可见）
 *   150+45i   柱 i 起始生长（120ms 长成；80ms tick 逐帧驱动生长+律动）
 *   800-1800  虚拟扫描推进 → 扫过的柱顶黄标依次点亮
 *   1800      频谱定格 + 黄标全亮
 *   1900-2200 标题 + 副标题淡入
 *   2400      闹钟 boot_finish → go_home(FADE_IN 300ms)
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "BootAnim.h"
#include "Brightness.h"
#include "UiTheme.h" /* 跟肤色源（需求8：uiHexBg/Brand/Fg/Fg2） */
#include "FwVersion.h"
#include <math.h> /* sinf/floorf：频谱律动伪随机（sim 主机编译无 Arduino.h 间接引入） */
#ifdef ARDUINO
#include <Arduino.h>
#endif

/* ===== 配色与几何（与选型稿 GIF 一比一对齐）=====
 * 跟肤（UI 八项优化方案 2026-10-27 需求8，互审 P1-5）：固定色改 UiTheme 槽——
 * 柱=uiHexBrand()（玄金肤 0xFFB300 与原 COL_AMBER 位级相同=定稿观感不变；浅肤取
 * 强调色随肤）、帽/标题=uiHexFg、副标题/版本=uiHexFg2（宣纸 dim 过淡，互审 P2-13）、
 * 底=uiHexBg。浅肤 data/fg 为深色而固定深底不可读=必须整屏跟随（方案需求8 论证）。
 * uiHex* 为皮肤色表直取（UiTheme.h:118-133；LCD 肤槽值本身即单色，无内建映射）。
 * create 期一次性取色（启动期皮肤不变）；uiSkinSet 先于本页创建（main.cpp:1351<1461） */
#define COL_AMBER 0xFFB300 /* 兜底（UiTheme 未初始化场景无；保留宏名减少 diff 噪声） */

#define N_BARS 24        /* 频谱柱数 */
#define BAR_X0 42        /* 首柱左缘 */
#define BAR_W 6          /* 柱宽 */
#define BAR_PITCH 10     /* 柱距（宽 6 + 间隙 4） */
#define BAR_BASE_Y 141   /* 柱底（底边留白 29px） */
#define PEAK_H 47        /* 峰值柱高（柱顶 94 = 下黄金线上台位） */
#define TITLE_Y 54       /* 标题中心（上黄金线上台位） */
#define BOOT_TOTAL_MS 2400

/* ===== 运行态 ===== */
static lv_obj_t *s_bars[N_BARS];  /* 频谱柱 */
static lv_obj_t *s_caps[N_BARS];  /* 柱顶黄标（3px，扫过后点亮） */
static lv_obj_t *s_title;         /* 标题 My4732Radio */
static lv_obj_t *s_sub;           /* 副标题 FM 98.0 MHz */
static lv_timer_t *s_spec = NULL; /* 80ms 频谱驱动（生长+律动+黄标） */
static lv_timer_t *s_alarm = NULL;
static lv_anim_timeline_t *s_tl = NULL;
static uint32_t s_t0;             /* 动画起点（bar_tick 时间轴基准） */
static bool s_finished = false;
static uint8_t s_bl_dummy;        /* 背光动画哨兵 var */
static uint8_t s_fade_dummy;      /* 标题组淡入哨兵 var */
static const AppPage *s_exitPage = NULL; /* 开机默认页（NULL=回 home 主菜单） */

void bootanim_set_exit_page(const AppPage *page) { s_exitPage = page; }

/* ===== 频谱形状（tools/bootanim_proposals 定稿稿 seed=2026 导出，写死保证每次开机同形）===== */
static const uint8_t s_barBase[N_BARS] = {
    5, 5, 7, 11, 12, 17, 25, 30, 38, 39, 46, 48,
    48, 43, 35, 36, 25, 27, 18, 16, 11, 7, 5, 5};

/* 确定性伪随机 0~1（与选型稿 h2 同式：逐帧律动可复现） */
static float spec_rnd(int32_t a, int32_t b)
{
    float n = sinf(a * 127.1f + b * 311.7f) * 43758.5453f;
    return n - floorf(n);
}

/* 柱 i 在 elapsed 时刻的高度（选型稿 bar_height 同式：生长段线性、律动 80ms 变档） */
static int32_t bar_height_at(int i, uint32_t el)
{
    uint32_t t0 = 150 + i * 45;
    if (el < t0)
        return 0;
    uint32_t grow = el - t0;
    if (grow > 120) grow = 120;
    float grown = s_barBase[i] * grow / 120.0f;
    float jitter = 0.82f + 0.36f * spec_rnd(el / 80, i);
    float h = grown * jitter;
    if (h > PEAK_H) h = PEAK_H;
    return (int32_t)h;
}

/* 柱与黄标落位（黄标贴柱顶；未点亮的黄标由 opa 隐藏） */
static void bar_apply(int i, int32_t h)
{
    lv_obj_set_height(s_bars[i], h);
    lv_obj_set_y(s_bars[i], BAR_BASE_Y - h);
    lv_obj_set_y(s_caps[i], BAR_BASE_Y - h - 3);
}

/* ===== 80ms 频谱驱动：生长 → 律动+黄标扫过 → 定格 ===== */
static void spec_tick_cb(lv_timer_t *t)
{
    (void)t;
    uint32_t el = lv_tick_elaps(s_t0);

    if (el >= 1800)
    { /* 定格：全部柱停基高、黄标全亮，驱动自删 */
        for (int i = 0; i < N_BARS; i++)
        {
            bar_apply(i, s_barBase[i] > PEAK_H ? PEAK_H : s_barBase[i]);
            lv_obj_set_style_bg_opa(s_caps[i], LV_OPA_COVER, 0);
        }
        lv_timer_del(s_spec);
        s_spec = NULL;
        return;
    }

    /* 虚拟扫描推进（无红线）：x 过整柱右缘 → 该柱黄标点亮 */
    if (el >= 800)
    {
        int32_t scan_x = 36 + 250 * (el - 800) / 1000;
        for (int i = 0; i < N_BARS; i++)
        {
            if (scan_x > BAR_X0 + i * BAR_PITCH + BAR_W)
                lv_obj_set_style_bg_opa(s_caps[i], LV_OPA_COVER, 0);
        }
    }

    for (int i = 0; i < N_BARS; i++)
        bar_apply(i, bar_height_at(i, el));
}

/* ===== 动画执行回调 ===== */
static void bl_anim_cb(void *var, int32_t v)
{
    (void)var;
    brightness_apply((uint8_t)v); /* 不落盘：开机渐亮不得覆写用户存档（2026-09-28 修复） */
}

static void ver_fade_cb(void *var, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)var, v, 0);
}

/* 标题组共用哨兵 var：两行文字同步淡入 */
static void title_fade_cb(void *var, int32_t v)
{
    (void)var;
    lv_obj_set_style_opa(s_title, v, 0);
    lv_obj_set_style_opa(s_sub, v, 0);
}

/* ===== 结束（闹钟/跳过双路径收敛，幂等）===== */
void boot_finish(void)
{
    if (s_finished) return;
    s_finished = true;

    if (s_spec)
    {
        lv_timer_del(s_spec);
        s_spec = NULL;
    }
    if (s_tl)
    {
        lv_anim_timeline_delete(s_tl); /* 内部先 pause 再释放 */
        s_tl = NULL;
    }
    brightness_apply(brightness_get()); /* 跳过时渐亮未到位，补齐到恢复亮度（不落盘） */

    /* 开机默认页（docs/开机默认方案.md §4.1）：装配段已设则直达，否则回 home 主菜单 */
    if (s_exitPage)
        app_ui_go(s_exitPage, LV_SCR_LOAD_ANIM_FADE_IN, 300);
    else
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 300);

#ifdef ARDUINO
    lv_mem_monitor_t mon;
    lv_mem_monitor(&mon);
    LOG_PRINTF("[BOOT] done, lv_mem free %u KB / %u KB, heap %u KB\n",
                  (unsigned)(mon.free_size / 1024), (unsigned)(mon.total_size / 1024),
                  (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
#endif
}

static void boot_alarm_cb(lv_timer_t *t)
{
    (void)t;
    s_alarm = NULL; /* repeat_count=1，本回调只触发一次，定时器随后自删 */
    boot_finish();
}

/* ===== 跳过路径（AppUI 事件入口）===== */
static void boot_on_event(DialEvent ev, int8_t steps)
{
    (void)steps;
    if (ev == DIAL_PRESS_DOWN)
        boot_finish(); /* 按压立即跳过；AppUI 会吞掉本按压会话的剩余事件 */
}

/* ===== screen 删除兜底清理（正常路径经 boot_finish 已清空，此处防残留野定时器）===== */
static void boot_delete_cb(lv_event_t *e)
{
    (void)e;
    if (s_spec)
    {
        lv_timer_del(s_spec);
        s_spec = NULL;
    }
    if (s_alarm)
    {
        lv_timer_del(s_alarm);
        s_alarm = NULL;
    }
    if (s_tl)
    {
        lv_anim_timeline_delete(s_tl); /* 内部先 pause 再释放 */
        s_tl = NULL;
    }
}

/* ===== 页面构建 ===== */
static void boot_create(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, lv_color_hex(uiHexBg()), 0);
    /* screen 关滚动+关滚动条（MainMenu 同款处理，启动页惯例） */
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(scr, LV_SCROLLBAR_MODE_OFF);

    /* 24 频谱柱 + 柱顶黄标（黄标后建，z 序自然盖住柱顶 3px） */
    for (int i = 0; i < N_BARS; i++)
    {
        int32_t x = BAR_X0 + i * BAR_PITCH;

        lv_obj_t *bar = lv_obj_create(scr);
        lv_obj_remove_style_all(bar);
        lv_obj_set_size(bar, BAR_W, 0);
        lv_obj_set_pos(bar, x, BAR_BASE_Y);
        lv_obj_set_style_bg_color(bar, lv_color_hex(uiHexBrand()), 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        s_bars[i] = bar;

        lv_obj_t *cap = lv_obj_create(scr);
        lv_obj_remove_style_all(cap);
        lv_obj_set_size(cap, BAR_W, 3);
        lv_obj_set_pos(cap, x, BAR_BASE_Y - 3);
        lv_obj_set_style_bg_color(cap, lv_color_hex(uiHexFg()), 0);
        lv_obj_set_style_bg_opa(cap, LV_OPA_TRANSP, 0); /* 扫过后点亮 */
        s_caps[i] = cap;
    }

    /* 标题：居中淡入（中心 y=54；montserrat_24 行高 28 → 顶 40） */
    s_title = lv_label_create(scr);
    lv_obj_set_style_text_font(s_title, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(s_title, lv_color_hex(uiHexFg()), 0);
    lv_obj_set_style_opa(s_title, LV_OPA_TRANSP, 0);
    lv_label_set_text(s_title, "My4732Radio");
    lv_obj_align(s_title, LV_ALIGN_TOP_MID, 0, 40);

    /* 副标题（中心 y=74；montserrat_14 行高 16 → 顶 66。内置字库纯 ASCII，不踩生僻符号） */
    s_sub = lv_label_create(scr);
    lv_obj_set_style_text_font(s_sub, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_sub, lv_color_hex(uiHexFg2()), 0);
    lv_obj_set_style_opa(s_sub, LV_OPA_TRANSP, 0);
    lv_label_set_text(s_sub, "FM 98.0 MHz");
    lv_obj_align(s_sub, LV_ALIGN_TOP_MID, 0, 66);

    /* 固件版本号：右上角常驻（v + FW_VERSION_STRING，发版自动跟随） */
    lv_obj_t *ver = lv_label_create(scr);
    lv_obj_set_style_text_font(ver, &lv_font_montserrat_10, 0);
    lv_obj_set_style_text_color(ver, lv_color_hex(uiHexFg2()), 0);
    lv_label_set_text(ver, "v" FW_VERSION_STRING);
    lv_obj_align(ver, LV_ALIGN_TOP_RIGHT, -6, 6);

    s_t0 = lv_tick_get();

    /* 时间轴（见文件头）：背光渐亮 + 版本号淡入 + 标题组淡入 */
    lv_anim_t a;
    s_tl = lv_anim_timeline_create();

    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_bl_dummy);
    lv_anim_set_exec_cb(&a, bl_anim_cb);
    lv_anim_set_values(&a, 0, brightness_get());
    lv_anim_set_time(&a, 350);
    lv_anim_timeline_add(s_tl, 80, &a);

    lv_anim_init(&a);
    lv_anim_set_var(&a, ver);
    lv_anim_set_exec_cb(&a, ver_fade_cb);
    lv_anim_set_values(&a, LV_OPA_TRANSP, LV_OPA_COVER);
    lv_anim_set_time(&a, 500);
    lv_anim_timeline_add(s_tl, 400, &a);

    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_fade_dummy);
    lv_anim_set_exec_cb(&a, title_fade_cb);
    lv_anim_set_values(&a, LV_OPA_TRANSP, LV_OPA_COVER);
    lv_anim_set_time(&a, 300);
    lv_anim_timeline_add(s_tl, 1900, &a);

    lv_anim_timeline_start(s_tl);

    /* 80ms 频谱驱动（生长+律动+黄标），1800ms 后自删定格 */
    s_spec = lv_timer_create(spec_tick_cb, 80, NULL);

    /* 兜底清理 + 结束闹钟：总时长到 → boot_finish → 回菜单 */
    lv_obj_add_event_cb(scr, boot_delete_cb, LV_EVENT_DELETE, NULL);
    s_alarm = lv_timer_create(boot_alarm_cb, BOOT_TOTAL_MS, NULL);
    lv_timer_set_repeat_count(s_alarm, 1); /* 一次性：触发后自删 */
}

/* keyLock=1（docs/WiFi状态统一与配置交互修复方案.md §1）：跳过走 DIAL_PRESS_DOWN
 * 本不受键4 重映射影响，此为键1-3 输入锁的显式化（pageBlocksKeys 等价行为） */
const AppPage bootPage = {boot_create, boot_on_event, NULL, 0, NULL, 1};

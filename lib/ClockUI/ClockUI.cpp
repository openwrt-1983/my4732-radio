/**
 * @file ClockUI.cpp
 * @brief 时钟页（独立一级入口，docs/日历天气方案.md §13/§14/§15/§16 v1.4.3）：两样式大时钟
 *
 * 布局（320×170，顶/底行两样式共享）：
 *   顶行：农历(行首) | 地区(右对齐屏缘)——无年月段（与底行日期重复，用户定稿）
 *   样式区（两容器切换，§16 v1.4.3：彩字样式②已删）：
 *     ① 翻页 s_boxFlip（**默认视图**，NVS disp/clkview 记忆）：6 卡 45×96 白卡深字（§14 排版）
 *        + **纸张翻页动效（§15 v1.4.2）**：每数字位四层——staticBot(旧下半)→flapBot(新下半
 *        自折线盖落 h:0→48)→staticTop(新上半,被旧片下落逐段露出)→flapTop(旧上半向折线压缩,
 *        墨迹钉卡坐标系);四层全透明、staticTop/staticBot 与翻片**互补裁剪**（新墨只露翻片
 *        腾出区/旧墨只露未覆盖区，新旧墨迹任一像素恒只露一层，白底方案会涂掉卡圆角已弃
 *        §15.6b）;两片黑罩渐变(翻落变暗/盖落由暗转亮);单动画 v0..1000 全帧单写(写口收口
 *        flipApplyFrame/Steady)。
 *     ② 段码 s_boxSeg：DSEG7 60px + "88:88:88" 底影（y45，像素校准居中）
 *   底行 y128：四枚胶囊徽章（日期 | 星期 | 温度/天气 | 湿度，参考图同款）
 * 手势（§16 两态）：下拨/上拨/短按=互切（delta 归一 ±1，两态无方向义） 长按=回主菜单
 * 会话（互审 P0-2 方案 B）：只读快照；仅 timeValid=false 时 weather_cmd_page_enter 补
 *   对时/数据（离页 page_leave 收尾），时间有效则零会话纯只读。
 * 亮度（§17 v1.5）：本页抑制闲置熄屏（brightness_suppress_autooff，create 置位/
 *   DELETE 复位）——相框场景不自动熄屏，变暗照常按用户设置生效；退出即恢复。
 * 字体：font_dseg72/font_flip80（均含 '-'）。
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "UiFont.h" /* uiFontSmall：密排豁免页恒 14 */
#include "ClockUI.h"
#include "HwKeys.h"   /* 按键上下文（CTX_WEATHER；docs/物理按键与全场景绑定方案.md） */
#include "Brightness.h" /* disp_clkview 视图记忆（§16）+ brightness_suppress_autooff 熄屏抑制（§17 v1.5） */
#include "UiTheme.h"
#include "Weather.h"
#include "weather_icons.h"
#include "LunarCal.h"
#include <lvgl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <math.h>

#ifdef ARDUINO
#include <Arduino.h>
#define CLKDBG(...) LOG_PRINTF(__VA_ARGS__)
static bool clkLocalTime(struct tm *out) { return getLocalTime(out, 0) != 0; }
#else
#define CLKDBG(...) ((void)0)
/* sim 出图器：确定性时钟注入（§15.6 逐帧验收——墙钟漂移由场景逐帧重钉抵消） */
static int32_t s_simClockOff = 0;
extern "C" void uiSimSetClockOffset(int32_t secs) { s_simClockOff = secs; }
static bool clkLocalTime(struct tm *out)
{
    time_t t = time(nullptr) + (time_t)s_simClockOff;
    struct tm *p = localtime(&t);
    if (!p) return false;
    *out = *p;
    return true;
}
#endif

LV_FONT_DECLARE(font_cn_16);
LV_FONT_DECLARE(font_dseg72);
LV_FONT_DECLARE(font_flip80);

/* ===== 几何 ===== */
#define LUNAR_X 4         /* 顶行：农历行首 */
#define LUNAR_W 120
#define CITY_W 216        /* 地区：x100..316 右对齐收尾屏缘 */
#define CITY_X 100
#define TOP_Y 2
#define TBOT_Y 133        /* 底行胶囊 y（用户定稿 2026-10-16 dy5：上间隙 13/下 18 视觉平衡，原 128=上 8/下 23 头重脚轻） */
/* 段码（v1.3.1 像素校准值沿用） */
#define TSEG_Y 45
/* 翻页（§14/§15：卡 45×96，font_flip80 实测 line_height 60/base 1/字形高 59/adv 44.5）
 * 排版：三对卡 组内缝 4 / 组间缝 12 / 左右边距 7（恒等式 6*45+3*4+2*12+2*7=320） */
#define FLIP_CARD_W 45
#define FLIP_CARD_H 96
#define FLIP_HALF 48
#define FLIP_DIG_GH 59
#define FLIP_DIG_TOP 18   /* (96-59)/2；字形墨迹顶=18 */
#define FLIP_ERASE_H 30   /* 上半擦除行程 = FS − DIG_TOP（墨迹空间重参数化，互审 P1-1b） */
#define FLIP_CARD_Y 24    /* 卡带 20..127 居中 */
#define FLIP_ANIM_MS 500  /* 总时长（pT=v/550 上半、pB=(v−450)/550 下半，重叠 50ms，互审 P1-1 钉死） */
static const int FLIP_DX[6] = {7, 56, 113, 162, 219, 268};

/* ===== 控件 ===== */
static lv_obj_t *s_cityLbl;
static lv_obj_t *s_boxSeg, *s_boxFlip;
static lv_obj_t *s_tsegLbl, *s_tsegGhost;
/* 翻页四层（每数字位）：staticBot/flapBot 下半，staticTop/flapTop 上半；各含数字 label */
static lv_obj_t *s_flipCard[6];
static lv_obj_t *s_flipStaticBotC[6], *s_flipFlapBotC[6], *s_flipStaticTopC[6], *s_flipFlapTopC[6];
static lv_obj_t *s_flipLblSB[6], *s_flipLblFB[6], *s_flipLblST[6], *s_flipLblFT[6];
static lv_obj_t *s_flipShadeT[6], *s_flipShadeB[6];
static bool s_lightSkin;                          /* 浅肤（iPod 银）：胶囊 Aqua 渐变蓝底+白字（用户定稿） */
static lv_obj_t *s_pillDate, *s_pillDateLbl;  /* 底行胶囊：日期 */
static lv_obj_t *s_pillWeek, *s_pillWeekLbl;  /* 星期 */
static lv_obj_t *s_pillLunar, *s_pillLunarLbl; /* 农历（2026-10-16 布局重排：自顶行移入底栏胶囊） */
static lv_obj_t *s_pillFest, *s_pillFestLbl;  /* 节假日（农历+公历节日，无则 --） */
static lv_obj_t *s_topWeaLbl, *s_topTempLbl, *s_topHumLbl; /* 顶栏：天气/温度/湿度（自底栏上移） */
static lv_timer_t *s_timer = NULL;
static uint32_t s_pageGen = 0;
static bool s_sessionOwned = false; /* 本页发起的天气会话（对时补拉） */

/* 视图（§16 v1.4.3 两态）：0=翻页（默认，NVS disp/clkview 记忆）1=段码 */
#define CLK_VIEW_FLIP 0
#define CLK_VIEW_SEG 1
static uint8_t s_view = CLK_VIEW_FLIP;

/* 防抖缓存 */
static char s_lunarBuf[24];
static char s_cityBuf[32];
static char s_segBuf[12];
static char s_pillDateBuf[16];
static char s_pillWeekBuf[12];
static char s_pillLunarBuf[24];
static char s_pillFestBuf[24];
static char s_topWeaBuf[24];
static char s_topTempBuf[16];
static char s_topHumBuf[16];
static uint32_t s_snapEpoch = 0xFFFFFFFF;

static void set_text_if(lv_obj_t *lbl, char *cache, size_t cap, const char *text)
{
    if (strcmp(cache, text) == 0)
        return;
    snprintf(cache, cap, "%s", text);
    lv_label_set_text(lbl, cache);
}

static lv_obj_t *mk_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    return l;
}

static lv_obj_t *mk_viewbox(lv_obj_t *parent)
{
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_set_pos(b, 0, 0);
    lv_obj_set_size(b, UI_RES_W, UI_RES_H);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_radius(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    return b;
}

/* 裁剪层容器（无样式=默认按自身矩形裁切子对象） */
static lv_obj_t *mk_clipbox(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_remove_style_all(c);
    lv_obj_set_pos(c, x, y);
    lv_obj_set_size(c, w, h);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    return c;
}

/* 翻页数字 label（宽 47/x−1 消 adv 贴边 wrap 陷阱，互审 P2-3；CENTER） */
static lv_obj_t *mk_flip_label(lv_obj_t *clip, int rel_y)
{
    lv_obj_t *l = mk_label(clip, &font_flip80, UI_FLIP_DIG);
    lv_obj_set_width(l, FLIP_CARD_W + 2);
    lv_obj_set_pos(l, -1, rel_y);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(l, "-");
    return l;
}

/* UTF-8 解码一个码位（同 WeatherUI；两页各自编译期实例） */
static uint32_t clk_utf8_next(const char **p)
{
    const unsigned char *c = (const unsigned char *)*p;
    if (c[0] < 0x80)
    {
        (*p)++;
        return c[0];
    }
    uint32_t n = (c[0] & 0xE0) == 0xC0 ? 2 : (c[0] & 0xF0) == 0xE0 ? 3 : (c[0] & 0xF8) == 0xF0 ? 4 : 1;
    uint32_t ucp = 0;
    for (uint32_t i = 0; i < n; i++)
    {
        if (!c[i])
            return 1;
        if (i == 0)
            ucp = (c[0] & (0xFF >> (n + 1)));
        else
        {
            if ((c[i] & 0xC0) != 0x80)
                return 1;
            ucp = (ucp << 6) | (c[i] & 0x3F);
        }
    }
    *p += n;
    return ucp ? ucp : 1;
}

/* 字库守卫（防地区名缺字方块） */
static bool clk_font_covers(const char *utf8)
{
    const char *p = utf8;
    while (*p)
    {
        uint32_t ucp = clk_utf8_next(&p);
        if (ucp < 0x80)
            continue;
        lv_font_glyph_dsc_t d;
        if (!lv_font_get_glyph_dsc(uiFontSmall(), &d, ucp, 0))
            return false;
    }
    return true;
}

static int t_disp(int16_t t)
{
    return (int)(t + (t >= 0 ? 5 : -5)) / 10;
}

/* ===== 纸张翻页动效（§15 v1.4.2；写口收口：flipApplyFrame / flipApplySteady，互审 P0-2） ===== */
typedef struct
{
    int8_t pos;
    char newCh;
    bool busy;
} FlipCtx;
static FlipCtx s_flipCtx[6];
static char s_flipLast[6];      /* 逐位上次显示（'-'=未对时；中止/快路径跳真值基准） */
static bool s_flipFirst = true; /* 首帧哨兵：进页/切回/对时翻转首置不排动画（互审 P1-3） */

/* 稳态一锤子（起始/首帧/快路径/completed/stopAll 全走此口）：4 文本 + 几何 + 黑罩归零 */
static void flipApplySteady(int8_t pos, char ch)
{
    char one[2] = {ch, 0};
    lv_label_set_text(s_flipLblST[pos], one);
    lv_label_set_text(s_flipLblSB[pos], one);
    lv_label_set_text(s_flipLblFT[pos], one);
    lv_label_set_text(s_flipLblFB[pos], one);
    lv_obj_set_y(s_flipFlapTopC[pos], 0);
    lv_obj_set_height(s_flipFlapTopC[pos], FLIP_HALF);
    lv_obj_set_y(s_flipLblFT[pos], FLIP_DIG_TOP); /* ← rel_y 复位（互审 P0-2：漏此数字上半错位） */
    lv_obj_set_height(s_flipStaticTopC[pos], FLIP_HALF);          /* 露出区复位（互补裁剪） */
    lv_obj_set_height(s_flipFlapBotC[pos], 0);
    lv_obj_set_y(s_flipStaticBotC[pos], FLIP_HALF);               /* 互补裁剪复位 */
    lv_obj_set_height(s_flipStaticBotC[pos], FLIP_CARD_H - FLIP_HALF);
    lv_obj_set_y(s_flipLblSB[pos], FLIP_DIG_TOP - FLIP_HALF);
    lv_obj_set_style_bg_opa(s_flipShadeT[pos], LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(s_flipShadeB[pos], LV_OPA_TRANSP, 0);
    lv_obj_add_flag(s_flipStaticTopC[pos], LV_OBJ_FLAG_HIDDEN); /* 稳态隐 staticTop（消双绘 AA，P2-1） */
}

/* 帧函数：v 0..1000——上半墨迹空间擦除 30cosθ + label rel_y 反向补偿钉墨迹；下半 48sinφ 盖落。
 * 互补裁剪：staticTop 高度=翻片腾出区、staticBot 下移同样高度——新旧墨迹任一像素恒只露一层 */
static void flipApplyFrame(int8_t pos, int32_t v)
{
    float pT = (float)v / 550.0f;
    if (pT < 0.0f) pT = 0.0f;
    if (pT > 1.0f) pT = 1.0f;
    float pB = (float)(v - 450) / 550.0f;
    if (pB < 0.0f) pB = 0.0f;
    if (pB > 1.0f) pB = 1.0f;

    int hf = (int)(FLIP_ERASE_H * cosf(pT * 1.5707963f));
    lv_obj_set_y(s_flipFlapTopC[pos], FLIP_HALF - hf);
    lv_obj_set_height(s_flipFlapTopC[pos], hf);
    lv_obj_set_y(s_flipLblFT[pos], FLIP_DIG_TOP - (FLIP_HALF - hf));
    lv_obj_set_height(s_flipStaticTopC[pos], FLIP_HALF - hf); /* 新上半露出区：与翻片互补 */

    int hb = (int)(FLIP_HALF * sinf(pB * 1.5707963f));
    lv_obj_set_height(s_flipFlapBotC[pos], hb);
    lv_obj_set_y(s_flipStaticBotC[pos], FLIP_HALF + hb); /* 旧下半露出区：自折线下移同量 */
    lv_obj_set_height(s_flipStaticBotC[pos], FLIP_HALF - hb);
    lv_obj_set_y(s_flipLblSB[pos], (FLIP_DIG_TOP - FLIP_HALF) - hb); /* 墨迹钉卡坐标系 */

    /* 黑罩：翻落变暗 0→80；盖落由暗转亮 50→0（互审 P1-3） */
    lv_obj_set_style_bg_opa(s_flipShadeT[pos], (lv_opa_t)(pT * 80.0f), 0);
    lv_obj_set_style_bg_opa(s_flipShadeB[pos], (lv_opa_t)(50.0f * (1.0f - pB)), 0);
}

/* exec 回调：签名无 user_data，按 var（卡对象）反查位号（互审 P0-1：var=页面对象防 UAF） */
static void flip_frame_cb(void *var, int32_t v)
{
    for (int8_t p = 0; p < 6; p++)
        if ((lv_obj_t *)var == s_flipCard[p])
        {
            flipApplyFrame(p, v);
            return;
        }
}

static void flip_done_cb(lv_anim_t *a)
{
    FlipCtx *c = (FlipCtx *)lv_anim_get_user_data(a);
    c->busy = false;
    flipApplySteady(c->pos, c->newCh);
}

/* 触发一次翻页：旧字→新字（prepare 布四层内容 → 单动画全帧 → completed 稳态） */
static void flipAnimate(int8_t pos, char oldCh, char newCh)
{
    FlipCtx *c = &s_flipCtx[pos];
    if (c->busy) /* 快路径：停动画一锤子稳态（含 staticBot 置新——防上下混字，互审 P0-2） */
    {
        lv_anim_del(s_flipCard[pos], NULL);
        c->busy = false;
        flipApplySteady(pos, newCh);
        return;
    }
    c->pos = pos;
    c->newCh = newCh;
    c->busy = true;
    char oneO[2] = {oldCh, 0}, oneN[2] = {newCh, 0};
    lv_label_set_text(s_flipLblST[pos], oneN); /* 背后新上半（旧片下落逐段露出） */
    lv_label_set_text(s_flipLblSB[pos], oneO); /* 旧下半（被盖落片覆盖前保持） */
    lv_label_set_text(s_flipLblFT[pos], oneO); /* 翻片正面 = 旧上半 */
    lv_label_set_text(s_flipLblFB[pos], oneN); /* 盖落片 = 新下半 */
    lv_obj_clear_flag(s_flipStaticTopC[pos], LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_bg_opa(s_flipShadeT[pos], LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(s_flipShadeB[pos], 50, 0);
    flipApplyFrame(pos, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_flipCard[pos]); /* P0-1：页面对象（析构自动清，防悬空写） */
    lv_anim_set_exec_cb(&a, flip_frame_cb);
    lv_anim_set_values(&a, 0, 1000);
    lv_anim_set_time(&a, FLIP_ANIM_MS);
    lv_anim_set_completed_cb(&a, flip_done_cb);
    lv_anim_set_user_data(&a, c);
    lv_anim_start(&a);
}

/* 切出翻页/离页：停全部动画 + 按 s_flipLast 静态跳真值（几何+文本同步，互审 P1-2） */
static void flipStopAll(void)
{
    for (int8_t i = 0; i < 6; i++)
    {
        lv_anim_del(s_flipCard[i], NULL);
        s_flipCtx[i].busy = false;
        flipApplySteady(i, s_flipLast[i]);
    }
}

/* ===== 视图切换（§16 两态互切） ===== */
static void refreshTimerCb(lv_timer_t *tm);

static void viewApply(void)
{
    lv_obj_add_flag(s_boxSeg, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_boxFlip, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t *show = (s_view == CLK_VIEW_FLIP) ? s_boxFlip : s_boxSeg;
    lv_obj_clear_flag(show, LV_OBJ_FLAG_HIDDEN);
}

static void viewShift(int delta)
{
    if (delta > 0)
        delta = 1; /* 两态无方向义：delta 归一 ±1（互审 P1——真机一次拨动可累计 |steps|≥2， */
    else if (delta < 0)
        delta = -1; /* 偶数格 %2 原地不动；归一后任意非零拨动=切一次，且"值变才写 NVS"） */
    uint8_t old = s_view;
    s_view = (uint8_t)(((int)s_view + delta % 2 + 2) % 2);
    if (old == CLK_VIEW_FLIP && s_view != CLK_VIEW_FLIP)
        flipStopAll(); /* 切出翻页：停动画+静态跳真值（防"错字 60 秒"，互审 P1-2） */
    if (old != s_view)
        disp_set_clkview(s_view); /* 样式记忆（§16 D2；单次 putUChar 非高频） */
    viewApply();
    refreshTimerCb(NULL); /* 切换即出最新帧 */
}

/* ===== 时间视图数据刷新（150ms 无条件；秒位变才 set_text） ===== */
static void timeViewsRefresh(bool timeValid)
{
    struct tm lt;
    bool ok = timeValid && clkLocalTime(&lt);

    /* 段码：整串 */
    {
        char seg[12];
        if (ok)
            snprintf(seg, sizeof(seg), "%02d:%02d:%02d", lt.tm_hour, lt.tm_min, lt.tm_sec);
        else
            snprintf(seg, sizeof(seg), "--:--:--");
        set_text_if(s_tsegLbl, s_segBuf, sizeof(s_segBuf), seg);
    }

    /* 粗体样式②已删（§16 v1.4.3 用户定） */

    /* 翻页：逐位比对；仅翻页视图内播动画（隐藏中静态置数，互审 P2-2） */
    {
        char digits[6];
        if (ok)
        {
            digits[0] = (char)('0' + lt.tm_hour / 10);
            digits[1] = (char)('0' + lt.tm_hour % 10);
            digits[2] = (char)('0' + lt.tm_min / 10);
            digits[3] = (char)('0' + lt.tm_min % 10);
            digits[4] = (char)('0' + lt.tm_sec / 10);
            digits[5] = (char)('0' + lt.tm_sec % 10);
        }
        else
            memset(digits, '-', sizeof(digits));

        if (s_flipFirst)
        {
            memcpy(s_flipLast, digits, sizeof(s_flipLast)); /* 首帧哨兵（互审 P1-3） */
            for (int i = 0; i < 6; i++)
                flipApplySteady((int8_t)i, digits[i]);
            s_flipFirst = false;
        }
        else
        {
            for (int i = 0; i < 6; i++)
            {
                if (s_flipLast[i] == digits[i])
                    continue;
                char oldCh = s_flipLast[i];
                s_flipLast[i] = digits[i];
                if (s_view == CLK_VIEW_FLIP)
                    flipAnimate((int8_t)i, oldCh, digits[i]);
                else
                    flipApplySteady((int8_t)i, digits[i]);
            }
        }
    }

    /* 底行胶囊：日期 | 星期（温度/湿度在 panelRefresh 随快照更新） */
    char dt[16];
    if (ok)
        snprintf(dt, sizeof(dt), "%04d/%02d/%02d", lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
    else
        snprintf(dt, sizeof(dt), "----/--/--");
    set_text_if(s_pillDateLbl, s_pillDateBuf, sizeof(s_pillDateBuf), dt);

    if (ok)
    {
        static const char *WK[7] = {"星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"};
        set_text_if(s_pillWeekLbl, s_pillWeekBuf, sizeof(s_pillWeekBuf), WK[lt.tm_wday]);
    }
    else
        set_text_if(s_pillWeekLbl, s_pillWeekBuf, sizeof(s_pillWeekBuf), "--");
}

/* ===== 天气数据 → 顶栏四段（地址/天气/温度/湿度，2026-10-16 布局重排） ===== */
static void panelRefresh(const WeatherStatus *st)
{
    if (st->hasCache)
    {
        if (st->city[0] && clk_font_covers(st->city))
        {
            lv_obj_clear_flag(s_cityLbl, LV_OBJ_FLAG_HIDDEN);
            set_text_if(s_cityLbl, s_cityBuf, sizeof(s_cityBuf), st->city);
        }
        else
        {
            lv_obj_add_flag(s_cityLbl, LV_OBJ_FLAG_HIDDEN);
            s_cityBuf[0] = 0;
        }
        char b[24];
        set_text_if(s_topWeaLbl, s_topWeaBuf, sizeof(s_topWeaBuf), st->textNow[0] ? st->textNow : "--");
        snprintf(b, sizeof(b), "%d°", t_disp(st->tempNow));
        set_text_if(s_topTempLbl, s_topTempBuf, sizeof(s_topTempBuf), b);
        if (st->humidity != 255)
            snprintf(b, sizeof(b), "湿%d%%", st->humidity);
        else
            snprintf(b, sizeof(b), "湿--");
        set_text_if(s_topHumLbl, s_topHumBuf, sizeof(s_topHumBuf), b);
    }
    else
    {
        lv_obj_add_flag(s_cityLbl, LV_OBJ_FLAG_HIDDEN);
        s_cityBuf[0] = 0;
        set_text_if(s_topWeaLbl, s_topWeaBuf, sizeof(s_topWeaBuf), "无数据");
        set_text_if(s_topTempLbl, s_topTempBuf, sizeof(s_topTempBuf), "");
        set_text_if(s_topHumLbl, s_topHumBuf, sizeof(s_topHumBuf), "");
    }
}

/* ===== 主刷新（150ms） ===== */
static void refreshTimerCb(lv_timer_t *tm)
{
    (void)tm;
    WeatherStatus st;
    weather_get_status(&st);

    timeViewsRefresh(st.timeValid);

    /* 底栏胶囊：农历（原顶行移入）+ 节假日（农历节 | 公历节小表，无则「工作日」，
     * 2026-10-27 需求3；timeValid=false 保持空） */
    char lu[24] = "";
    char fest[24] = ""; /* 无节日=「工作日」兜底（2026-10-27 需求3，取代旧「空占位」口径） */
    if (st.timeValid)
    {
        struct tm lt;
        clkLocalTime(&lt);
        struct LunarDate ld;
        if (lunar_from_solar(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, &ld))
        {
            lunar_date_text(&ld, lu, sizeof(lu));
        }
        const char *lf = lunar_festival(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
        if (lf)
            snprintf(fest, sizeof(fest), "%s", lf);
        else
        {
            /* 公历节日小表（仅收字库内节日名；情人节/妇女节/圣诞节 4 字不在字库且贴线禁加字） */
            static const struct { uint8_t m, d; const char *n; } SOLAR_FEST[] = {
                {1, 1, "元旦"}, {5, 1, "劳动节"}, {6, 1, "儿童节"},
                {9, 10, "教师节"}, {10, 1, "国庆节"}};
            for (unsigned k = 0; k < sizeof(SOLAR_FEST) / sizeof(SOLAR_FEST[0]); k++)
                if (SOLAR_FEST[k].m == lt.tm_mon + 1 && SOLAR_FEST[k].d == lt.tm_mday)
                {
                    snprintf(fest, sizeof(fest), "%s", SOLAR_FEST[k].n);
                    break;
                }
        }
        /* 无节日=固定「工作日」（UI 八项优化方案 2026-10-27 需求3；取代 2026-10-16
         * 「空=胶囊占位不显字」口径。timeValid=false 保持空=无日期不显伪信息） */
        if (!fest[0])
            snprintf(fest, sizeof(fest), "工作日");
    }
    else
        snprintf(lu, sizeof(lu), "--");
    set_text_if(s_pillLunarLbl, s_pillLunarBuf, sizeof(s_pillLunarBuf), lu);
    set_text_if(s_pillFestLbl, s_pillFestBuf, sizeof(s_pillFestBuf), fest);

    /* 快照变化 → 地区 + 温度/湿度胶囊 */
    if (st.dataEpoch != s_snapEpoch)
    {
        s_snapEpoch = st.dataEpoch;
        panelRefresh(&st);
    }
}

/* ===== 生命周期 ===== */
static void clkDeleteCb(lv_event_t *e)
{
    (void)e;
    /* 熄屏抑制复位（§17 v1.5）：本回调=一切离页路径的统一收尾口（长按/串口钩子直切页/
     * 未来新增出口都经 auto_del → LV_EVENT_DELETE），退出即恢复原熄屏行为 */
    brightness_suppress_autooff(false);
    if (s_timer)
    {
        lv_timer_del(s_timer);
        s_timer = NULL;
    }
    flipStopAll(); /* 语义复位（LVGL 9.6 析构已自动清动画，此为双保险） */
    if (s_sessionOwned)
        weather_cmd_page_leave(s_pageGen); /* 本页发起的补时会话在此收尾 */
    s_sessionOwned = false;
}

static void clkCreate(lv_obj_t *scr)
{
    /* 熄屏抑制置位（§17 v1.5）：时钟页=相框场景，闲置不熄屏、变暗照常；
     * 复位在 clkDeleteCb（值变才生效，幂等） */
    brightness_suppress_autooff(true);

    lv_obj_t *s = scr;
    lv_obj_set_style_bg_color(s, lv_color_hex(uiHexBg()), 0);
    lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s, clkDeleteCb, LV_EVENT_DELETE, NULL);

    s_snapEpoch = 0xFFFFFFFF;
    s_view = disp_clkview(); /* 视图记忆（§16 D2：NVS disp/clkview，默认 0=翻页） */
    s_lunarBuf[0] = 0;
    s_cityBuf[0] = 0;
    s_segBuf[0] = 0;
    s_pillDateBuf[0] = 0;
    s_pillWeekBuf[0] = 0;
    s_pillLunarBuf[0] = 0;
    s_pillFestBuf[0] = 0;
    s_topWeaBuf[0] = 0;
    s_topTempBuf[0] = 0;
    s_topHumBuf[0] = 0;
    /* 翻页首帧哨兵（互审 P1-3：以 create 复位为准，DELETE/stopAll 为双保险） */
    s_flipFirst = true;
    memset(s_flipLast, 0, sizeof(s_flipLast));
    memset(s_flipCtx, 0, sizeof(s_flipCtx));

    /* 会话策略（互审 P0-2 方案 B）：时间无效才建会话补对时/数据；有效=纯只读 */
    {
        WeatherStatus st;
        weather_get_status(&st);
        if (!st.timeValid)
        {
            s_pageGen = weather_cmd_page_enter();
            s_sessionOwned = true;
            CLKDBG("[CLOCK] 时间无效，补会话 gen=%u\n", (unsigned)s_pageGen);
        }
    }

    /* --- 顶行：农历 + 地区 --- */
    /* 顶栏四段（地址 | 天气 | 温度 | 湿度；农历移入底栏胶囊——用户布局定稿 2026-10-16） */
    s_cityLbl = mk_label(s, uiFontSmall(), uiHexBrand());
    lv_obj_set_pos(s_cityLbl, 8, TOP_Y);
    lv_obj_set_width(s_cityLbl, 96);
    lv_label_set_long_mode(s_cityLbl, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(s_cityLbl, "");
    s_topWeaLbl = mk_label(s, uiFontSmall(), uiHexDim());
    lv_obj_set_pos(s_topWeaLbl, 110, TOP_Y);
    lv_obj_set_width(s_topWeaLbl, 72); /* 16px 归一：晴转多云 64+8（原 60 截断） */
    lv_label_set_long_mode(s_topWeaLbl, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(s_topWeaLbl, "--");
    s_topTempLbl = mk_label(s, uiFontSmall(), uiHexData());
    lv_obj_set_pos(s_topTempLbl, 188, TOP_Y);
    lv_obj_set_width(s_topTempLbl, 44);
    lv_label_set_long_mode(s_topTempLbl, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(s_topTempLbl, "");
    s_topHumLbl = mk_label(s, uiFontSmall(), uiHexDim());
    lv_obj_set_pos(s_topHumLbl, 236, TOP_Y);
    lv_obj_set_width(s_topHumLbl, 80); /* 16px 归一：236+80=316 ≤320（原 238+84=322 湿度右缘出屏） */
    lv_obj_set_style_text_align(s_topHumLbl, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(s_topHumLbl, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(s_topHumLbl, "");

    /* --- 样式① 段码 --- */
    s_boxSeg = mk_viewbox(s);
    {
        lv_obj_t *tb = s_boxSeg;
        s_tsegGhost = mk_label(tb, &font_dseg72, uiHexPanel());
        lv_label_set_text(s_tsegGhost, "88:88:88");
        lv_obj_align(s_tsegGhost, LV_ALIGN_TOP_MID, 0, TSEG_Y);
        s_tsegLbl = mk_label(tb, &font_dseg72, uiHexData());
        lv_label_set_text(s_tsegLbl, "--:--:--");
        lv_obj_align(s_tsegLbl, LV_ALIGN_TOP_MID, 0, TSEG_Y);
    }

    /* --- 样式② 粗体粉彩已删（§16 v1.4.3 用户定；font_tbold76 全链随之退役） --- */

    /* --- 样式③ 翻页卡片（§15 四层纸张结构；z 序=创建序） --- */
    s_boxFlip = mk_viewbox(s);
    {
        lv_obj_t *tb = s_boxFlip;
        for (int i = 0; i < 6; i++)
        {
            lv_obj_t *card = lv_obj_create(tb);
            lv_obj_remove_style_all(card);
            lv_obj_set_style_bg_color(card, lv_color_hex(UI_FLIP_CARD), 0);
            lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(card, UI_RADIUS_PANEL, 0);
            if (uiSkinIsLcdLight())
            {
                /* 正显 LCD 肤：纯白卡+发丝边（白卡与纸底亮差小，靠边线区分页——
                 * 2026-10-26 用户反馈「页的概念完全看不清」） */
                lv_obj_set_style_border_color(card, lv_color_hex(UI_FLIP_EDGE), 0);
                lv_obj_set_style_border_width(card, 1, 0);
            }
            lv_obj_set_size(card, FLIP_CARD_W, FLIP_CARD_H);
            lv_obj_set_pos(card, FLIP_DX[i], FLIP_CARD_Y);
            lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
            s_flipCard[i] = card;

            /* 折痕（最先建=在数字之下，v1.4.1 验收外观，互审 P1-4；全层透明故恒可见） */
            lv_obj_t *ln = mk_clipbox(card, 0, FLIP_HALF - 1, FLIP_CARD_W, 2);
            lv_obj_set_style_bg_color(ln, lv_color_hex(UI_FLIP_CREASE), 0);
            lv_obj_set_style_bg_opa(ln, LV_OPA_COVER, 0);

            /* ① 旧下半（静态，被盖落片覆盖前保持） */
            s_flipStaticBotC[i] = mk_clipbox(card, 0, FLIP_HALF, FLIP_CARD_W, FLIP_CARD_H - FLIP_HALF);
            s_flipLblSB[i] = mk_flip_label(s_flipStaticBotC[i], FLIP_DIG_TOP - FLIP_HALF);

            /* ② 新下半盖落片（y 固定折线，h 0→48）+ 黑罩（后建=罩住数字）
             * 透明底 + staticBot 互补裁剪：旧墨只从「未被盖落片覆盖区」露出——
             * 两层永不重叠（白底方案会把卡圆角涂方，§15.6b 定版） */
            s_flipFlapBotC[i] = mk_clipbox(card, 0, FLIP_HALF, FLIP_CARD_W, 0);
            s_flipLblFB[i] = mk_flip_label(s_flipFlapBotC[i], FLIP_DIG_TOP - FLIP_HALF);
            {
                lv_obj_t *sh = lv_obj_create(s_flipFlapBotC[i]);
                lv_obj_remove_style_all(sh);
                lv_obj_set_style_bg_color(sh, lv_color_hex(UI_FLIP_SHADE), 0); /* 黑罩基色（恒定，只动 opa） */
                lv_obj_set_style_bg_opa(sh, LV_OPA_TRANSP, 0);
                lv_obj_set_size(sh, FLIP_CARD_W, FLIP_CARD_H - FLIP_HALF);
                lv_obj_set_pos(sh, 0, 0);
                s_flipShadeB[i] = sh;
            }

            /* ③ 新上半（静态；被旧片下落逐段露出） */
            s_flipStaticTopC[i] = mk_clipbox(card, 0, 0, FLIP_CARD_W, FLIP_HALF);
            s_flipLblST[i] = mk_flip_label(s_flipStaticTopC[i], FLIP_DIG_TOP);

            /* ④ 旧上半翻片（向折线压缩）+ 黑罩（翻落变暗）；透明底同②，
             * 配 staticTop 互补裁剪（新墨只从翻片腾出区露出） */
            s_flipFlapTopC[i] = mk_clipbox(card, 0, 0, FLIP_CARD_W, FLIP_HALF);
            s_flipLblFT[i] = mk_flip_label(s_flipFlapTopC[i], FLIP_DIG_TOP);
            {
                lv_obj_t *sh = lv_obj_create(s_flipFlapTopC[i]);
                lv_obj_remove_style_all(sh);
                lv_obj_set_style_bg_color(sh, lv_color_hex(UI_FLIP_SHADE), 0);
                lv_obj_set_style_bg_opa(sh, LV_OPA_TRANSP, 0);
                lv_obj_set_size(sh, FLIP_CARD_W, FLIP_HALF);
                lv_obj_set_pos(sh, 0, 0);
                s_flipShadeT[i] = sh;
            }
        }
    }
    viewApply(); /* 按记忆视图落位（默认翻页，§16） */

    /* --- 底行胶囊徽章排（§14.2：日期|星期|温度/天气|湿度，居中，参考图同款） --- */
    {
        struct PillDef
        {
            int x, w;
        };
        /* 16px 归一（2026-11-03）：农历 4 字 64+8=72、星期 48+8=56 → PD 加宽重排；
         * 日期 84（10 ASCII=80）、节假日 64 原够 */
        const PillDef PD[4] = {{6, 92}, {106, 72}, {186, 56}, {250, 64}}; /* 日期|农历|星期|节假日 */
        {
        uint32_t bg = uiHexBg();
        uint32_t pl = (((bg >> 16) & 0xFF) * 77 + ((bg >> 8) & 0xFF) * 150 + (bg & 0xFF) * 29) >> 8;
        /* LCD 单色肤一并走 GRAD 渐变分支（已 uiMonoMap 跟肤；否则未知暗肤会回落
         * 玄金 GOLD 胶囊——荧翠夜下出金胶囊破坏统一色调，2026-10-26 验收机检抓出） */
        s_lightSkin = pl > 128 || uiSkinIsLcd();
        }
        lv_obj_t **boxes[4] = {&s_pillDate, &s_pillLunar, &s_pillWeek, &s_pillFest};
        lv_obj_t **labels[4] = {&s_pillDateLbl, &s_pillLunarLbl, &s_pillWeekLbl, &s_pillFestLbl};
        for (int i = 0; i < 4; i++)
        {
            lv_obj_t *pl = lv_obj_create(s);
            lv_obj_remove_style_all(pl);
            if (s_lightSkin)
            {
                /* 浅肤：iPod/Aqua 玻璃质感蓝渐变（上亮下深，用户定稿 2026-10-16——亮平铺蓝突兀） */
                lv_obj_set_style_bg_color(pl, lv_color_hex(UI_PILL_GRAD_TOP), 0);
                lv_obj_set_style_bg_grad_color(pl, lv_color_hex(UI_PILL_GRAD_BOT), 0);
                lv_obj_set_style_bg_grad_dir(pl, LV_GRAD_DIR_VER, 0);
            }
            else
            {
                /* 暗肤：品牌色轻度渐变（用户定稿三套都用轻度） */
                uint32_t gt, gb;
                switch (uiSkinGet())
                {
                case UI_SKIN_CYAN: gt = UI_PILL_CYAN_TOP; gb = UI_PILL_CYAN_BOT; break;
                case UI_SKIN_AMBER: gt = UI_PILL_AMBER_TOP; gb = UI_PILL_AMBER_BOT; break;
                default: gt = UI_PILL_GOLD_TOP; gb = UI_PILL_GOLD_BOT; break;
                }
                lv_obj_set_style_bg_color(pl, lv_color_hex(gt), 0);
                lv_obj_set_style_bg_grad_color(pl, lv_color_hex(gb), 0);
                lv_obj_set_style_bg_grad_dir(pl, LV_GRAD_DIR_VER, 0);
            }
            lv_obj_set_style_bg_opa(pl, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(pl, UI_RADIUS_CARD, 0);
            lv_obj_set_size(pl, PD[i].w, 20);
            lv_obj_set_pos(pl, PD[i].x, TBOT_Y);
            lv_obj_remove_flag(pl, LV_OBJ_FLAG_SCROLLABLE);
            *boxes[i] = pl;
            lv_obj_t *l = mk_label(pl, uiFontSmall(), s_lightSkin ? UI_PILL_FG : uiHexFg());
            lv_obj_set_width(l, PD[i].w - 8);
            lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
            lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0); /* 文字盒内居中（全肤修正：原盒居中字左对齐） */
            lv_obj_align(l, LV_ALIGN_CENTER, 0, -2); /* 上移 2px 垂直居中（墨迹中心实测比胶囊中心低 2） */
            lv_label_set_text(l, "");
            *labels[i] = l;
        }
    }

    s_timer = lv_timer_create(refreshTimerCb, 150, NULL);
    refreshTimerCb(NULL);
    CLKDBG("[CLOCK] create scr=%p gen=%u owned=%d\n", (void *)scr, (unsigned)s_pageGen,
           (int)s_sessionOwned);
}

/* ===== 拨轮事件（§16 两态：下拨/上拨/短按=互切（方向义已消，delta 入 viewShift 归一）；长按=回主页） ===== */
static void clkOnEvent(DialEvent ev, int8_t steps)
{
    switch (ev)
    {
    case DIAL_DOWN:
    case DIAL_HOLD_DOWN:
        viewShift(steps); /* 下拨（steps 可为负/累计多格，viewShift 归 ±1） */
        break;
    case DIAL_UP:
    case DIAL_HOLD_UP:
        viewShift(steps ? -steps : -1); /* 上拨（两态同效互切） */
        break;
    case DIAL_CLICK:
        viewShift(1);
        break;
    case DIAL_LONG_PRESS:
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
        break;
    default:
        break;
    }
}

const AppPage clockPage = {clkCreate, clkOnEvent, NULL, CTX_WEATHER};

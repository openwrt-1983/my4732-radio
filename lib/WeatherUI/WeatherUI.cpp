/**
 * @file WeatherUI.cpp
 * @brief 天气日历页面（docs/日历天气方案.md v1.4：时钟已拆出为独立一级入口 lib/ClockUI）
 *
 * 布局（320×170）：顶行三段（年月 x4 | 农历 x78 DOTS | 地区 x162 DOTS）
 *   左区：星期行(y21) / 月历网格(y40,6×18) / 状态行(y152)
 *   右区 x228..320：时钟 cn_24(y1) / 图标44(y30) / 温度 / 类型 / 湿度 / 分隔 / 3日
 * 手势（§13.1 定稿）：旋转=翻月 短按=手动刷新(60s节流) 双击=预留 长按=回主菜单
 * 未对时守卫：月历占位，绝不渲染 1970；地区名守卫：缺字整段隐藏。
 * （时间三视图（段码/粗体/翻页）已迁 lib/ClockUI——时钟独立入口，上/下拨轮切换）
 */#include "WeatherUI.h"
#include "LogGate.h" /* 2.26.13 global log gate */

#include "UiFont.h" /* uiFontSmall：密排豁免页恒 14 */
#include "HwKeys.h"   /* 按键上下文（CTX_*，docs/物理按键与全场景绑定方案.md） */
#include "UiTheme.h"
#include "Weather.h"
#include "weather_icons.h"
#include "LunarCal.h"
#include <lvgl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#ifdef ARDUINO
#include <Arduino.h>
#define WXDBG(...) LOG_PRINTF(__VA_ARGS__)
static bool wxLocalTime(struct tm *out) { return getLocalTime(out, 0) != 0; }
#else
#define WXDBG(...) ((void)0)
/* MinGW 无 localtime_r（RadioUiHw.h 双端模式同款处理；sim 单线程安全） */
static bool wxLocalTime(struct tm *out)
{
    time_t t = time(nullptr);
    struct tm *p = localtime(&t);
    if (!p) return false;
    *out = *p;
    return true;
}
#endif

/* LCD 单色肤：糖果色位图图标染墨（RGB565A8 recolor 走 alpha 形状；统调样图同款，
 * 2026-10-26 定稿）。经典肤原样（糖彩色=科学色标恒定层）。 */
static void wxIconMono(lv_obj_t *img)
{
    if (!img || !uiSkinIsLcd())
        return;
    lv_obj_set_style_image_recolor(img, lv_color_hex(uiHexFg()), 0);
    lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, 0);
}

LV_FONT_DECLARE(font_cn_16);
LV_FONT_DECLARE(font_cn_22);

/* 色板对齐 RadioUiPriv.h / NetRadioUI */

/* ===== 几何（§4.1/§11 像素账） ===== */
#define LX_W 224          /* 左区宽（7 列 × 32） */
#define CELL_W 32
#define CELL_H 18
#define GRID_Y 40
#define GRID_ROWS 6
#define TITLE_Y 2
#define TITLE_X 4         /* 年月段（16px「2026年11月」宽 80 → 4..84） */
#define LUNAR_X 88        /* 农历段（16px 归一：原 78 被阳历压 6px；≤72px，DOTS） */
#define LUNAR_W 72
#define CITY_X 164        /* 地区段（≤60px，DOTS，右对齐收尾紧邻右栏时钟） */
#define CITY_W 60
#define WEEK_Y 21
#define STAT_Y 152
#define RX_X 228          /* 右区 */
#define RX_W 92
#define TBCOLON_W 26
#define TBDIG_X 8

/* ===== 控件 ===== */
static lv_obj_t *s_titleLbl;    /* "2026年9月" */
static lv_obj_t *s_lunarLbl;    /* "八月十七/中秋节" */
static lv_obj_t *s_cityLbl;     /* "廊坊市" */
static lv_obj_t *s_calBox;      /* 日历视图容器 */
static bool s_lightSkin;        /* 浅肤（iPod 银）标志：双白卡+周末红加深（C3+C1 用户定稿） */
static lv_obj_t *s_weekLbl[7];
static lv_obj_t *s_cellLbl[GRID_ROWS * 7];
static lv_obj_t *s_statLbl;     /* 状态行 */
static lv_obj_t *s_noTimeLbl;   /* 未对时占位 */
static lv_obj_t *s_clockLbl;
static lv_obj_t *s_arc;         /* loading 弧 */
static lv_obj_t *s_iconImg;
static lv_obj_t *s_tempLbl;
static lv_obj_t *s_typeLbl;
static lv_obj_t *s_humLbl;
static lv_obj_t *s_dayIcon[WX_DAY_N];
static lv_obj_t *s_dayLbl[WX_DAY_N];
static lv_timer_t *s_timer = NULL;
static uint32_t s_pageGen = 0;

static int16_t s_viewY = 2026, s_viewM = 1;
static int16_t s_todayY = -1, s_todayM = 0, s_todayD = 0; /* -1=哨兵：强制首帧走初始化分支 */

/* 防抖缓存 */
static char s_titleBuf[16];
static char s_lunarBuf[24];
static char s_cityBuf[32];
static char s_statBuf[48];
static uint32_t s_snapEpoch = 0xFFFFFFFF;
static uint8_t s_snapFetch = 0xFF, s_snapErr = 0xFF, s_snapIcon = 0xFF;
static uint32_t s_statHintUntil = 0; /* 状态行临时提示截止 tick（双击刷新反馈） */

static void set_text_if(lv_obj_t *lbl, char *cache, size_t cap, const char *text)
{
    if (strcmp(cache, text) == 0)
        return;
    snprintf(cache, cap, "%s", text);
    lv_label_set_text(lbl, cache);
}

/* ===== 小工具 ===== */
static lv_obj_t *mk_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    return l;
}

/* 视图容器构造模板（互审 P1-6：清默认主题样式，防坐标账漂移） */
static lv_obj_t *mk_viewbox(lv_obj_t *parent)
{
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_set_pos(b, 0, 0);
    lv_obj_set_size(b, 320, 170);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_radius(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    return b;
}

/* UTF-8 解码一个码位（返回字节数，非法字节按 1 跳过） */
static uint32_t wx_utf8_next(const char **p)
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

/* 字库守卫：串中全部码位在 font_cn_14 有字形才 true */
static bool wx_font_covers(const char *utf8)
{
    const char *p = utf8;
    while (*p)
    {
        uint32_t ucp = wx_utf8_next(&p);
        if (ucp < 0x80)
            continue;
        lv_font_glyph_dsc_t d;
        if (!lv_font_get_glyph_dsc(uiFontSmall(), &d, ucp, 0))
            return false;
    }
    return true;
}

/* 0.1℃ → 整数显示（四舍五入，负数对称） */
static int t_disp(int16_t t)
{
    return (int)(t + (t >= 0 ? 5 : -5)) / 10;
}

/* ===== 月历网格 ===== */
static void gridRebuild(void)
{
    static const char *WK[7] = {"一", "二", "三", "四", "五", "六", "日"};
    for (int i = 0; i < 7; i++)
        lv_label_set_text(s_weekLbl[i], WK[i]);

    uint8_t mdays = solar_month_days(s_viewY, s_viewM);
    uint8_t first = lunar_weekday(s_viewY, s_viewM, 1);          /* 0=周日 */
    uint8_t lead = (uint8_t)((first + 6) % 7);                   /* 周一为 0 列 */
    int8_t prevY = s_viewY, prevM = s_viewM - 1;
    if (prevM == 0) { prevM = 12; prevY--; }
    uint8_t prevDays = solar_month_days(prevY, prevM);

    for (int r = 0; r < GRID_ROWS; r++)
    {
        for (int c = 0; c < 7; c++)
        {
            int idx = r * 7 + c;
            lv_obj_t *l = s_cellLbl[idx];
            int seq = r * 7 + c - lead + 1;
            char txt[8];
            uint32_t col = uiHexFg2();
            bool inMonth = seq >= 1 && seq <= mdays;
            bool isToday = inMonth && s_todayY == s_viewY && s_todayM == s_viewM && s_todayD == seq;

            if (inMonth)
            {
                snprintf(txt, sizeof(txt), "%d", seq);
                bool weekend = c >= 5;
                const char *fest = lunar_festival(s_viewY, s_viewM, (uint8_t)seq);
                bool term = lunar_term_name(s_viewY, s_viewM, (uint8_t)seq) != NULL;
                if (fest)
                    col = UI_CAL_RED;
                else if (weekend)
                    col = s_lightSkin ? UI_CAL_WEEKEND_LIGHT : UI_CAL_WEEKEND; /* 浅底加深（C1） */
                else if (term)
                    col = UI_CAL_TERM;
                if (isToday)
                {
                    lv_obj_set_style_bg_color(l, lv_color_hex(uiHexData()), 0);
                    lv_obj_set_style_bg_opa(l, LV_OPA_COVER, 0);
                    lv_obj_set_style_radius(l, 4, 0);
                    lv_obj_set_style_text_color(l, lv_color_hex(uiHexBg() /* 规则1a */), 0);
                }
                else
                {
                    lv_obj_set_style_bg_opa(l, LV_OPA_TRANSP, 0);
                    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
                }
            }
            else
            {
                int v = seq < 1 ? (int)prevDays + seq : seq - mdays;
                snprintf(txt, sizeof(txt), "%d", v);
                lv_obj_set_style_bg_opa(l, LV_OPA_TRANSP, 0);
                lv_obj_set_style_text_color(l, lv_color_hex(uiHexPanel()), 0);
            }
            lv_label_set_text(l, txt);
        }
    }
}

static void titleRefresh(void)
{
    char t[16];
    if (s_todayY)
        snprintf(t, sizeof(t), "%d年%d月", s_viewY, s_viewM);
    else
        snprintf(t, sizeof(t), "----年--月");
    set_text_if(s_titleLbl, s_titleBuf, sizeof(s_titleBuf), t);

    char lu[24] = "";
    if (s_todayY)
    {
        struct LunarDate ld;
        if (lunar_from_solar(s_todayY, s_todayM, s_todayD, &ld))
        {
            const char *fest = lunar_festival(s_todayY, s_todayM, s_todayD);
            if (fest)
                snprintf(lu, sizeof(lu), "%s", fest);
            else
                lunar_date_text(&ld, lu, sizeof(lu));
        }
    }
    else
        snprintf(lu, sizeof(lu), "--");
    set_text_if(s_lunarLbl, s_lunarBuf, sizeof(s_lunarBuf), lu);
    lv_obj_set_style_text_color(s_lunarLbl,
                                lv_color_hex(s_lunarBuf[0] == '-' ? uiHexDim()
                                             : lunar_festival(s_todayY, s_todayM, s_todayD) ? UI_CAL_RED
                                                                                            : uiHexData()),
                                0);
}

/* ===== 翻月（旋转；时间视图下先回日历再翻） ===== */
static void monthFlip(int delta)
{
    int y = s_viewY, m = s_viewM + delta;
    if (m < 1) { m = 12; y--; }
    if (m > 12) { m = 1; y++; }
    if (y < 1900 || y > 2100)
        return;
    s_viewY = (int16_t)y;
    s_viewM = (int8_t)m;
    gridRebuild();
    titleRefresh();
}

/* ===== 右区天气面板 ===== */
static char s_tempBuf[16];
static char s_typeBuf[32];
static char s_humBuf[32];

static void panelRefresh(const WeatherStatus *st)
{
    if (st->hasCache)
    {
        if (st->iconNow != s_snapIcon)
        {
            s_snapIcon = st->iconNow;
            lv_image_set_src(s_iconImg, weather_icon_44(st->iconNow));
        }
        char t[16];
        snprintf(t, sizeof(t), "%d°", t_disp(st->tempNow));
        set_text_if(s_tempLbl, s_tempBuf, sizeof(s_tempBuf), t);
        set_text_if(s_typeLbl, s_typeBuf, sizeof(s_typeBuf), st->textNow);

        char h[32] = "";
        if (st->humidity != 255)
            snprintf(h, sizeof(h), "湿%d%%", st->humidity);
        if (st->quality[0])
            snprintf(h + strlen(h), sizeof(h) - strlen(h), "%s%s", h[0] ? " " : "", st->quality);
        set_text_if(s_humLbl, s_humBuf, sizeof(s_humBuf), h);

        /* 顶行地区段：字库守卫，缺字整段隐藏（互审 P0-2 兜底） */
        if (st->city[0] && wx_font_covers(st->city))
        {
            lv_obj_clear_flag(s_cityLbl, LV_OBJ_FLAG_HIDDEN);
            set_text_if(s_cityLbl, s_cityBuf, sizeof(s_cityBuf), st->city);
        }
        else
        {
            lv_obj_add_flag(s_cityLbl, LV_OBJ_FLAG_HIDDEN);
            s_cityBuf[0] = 0;
        }

    }
    else
    {
        set_text_if(s_tempLbl, s_tempBuf, sizeof(s_tempBuf), "--");
        set_text_if(s_typeLbl, s_typeBuf, sizeof(s_typeBuf), "无数据");
        set_text_if(s_humLbl, s_humBuf, sizeof(s_humBuf), "");
        lv_obj_add_flag(s_cityLbl, LV_OBJ_FLAG_HIDDEN);
        s_cityBuf[0] = 0;
    }
}

/* ===== 主刷新（150ms） ===== */
static void refreshTimerCb(lv_timer_t *tm)
{
    (void)tm;
    static uint32_t s_tick = 0;
    s_tick++;

    WeatherStatus st;
    weather_get_status(&st);


    /* 右栏时钟（原位保留，冒号 500ms 闪） */
    if (st.timeValid)
    {
        struct tm lt;
        wxLocalTime(&lt);
        char ck[8];
        snprintf(ck, sizeof(ck), "%02d%s%02d", lt.tm_hour,
                 (lv_tick_get() % 1000 < 500) ? ":" : " ", lt.tm_min);
        lv_label_set_text(s_clockLbl, ck);
    }
    else
        lv_label_set_text(s_clockLbl, "--:--");

    /* 今天变更（含首次对时成功）→ 重置视图月 + 重建网格 */
    int16_t ty = 0, tm_ = 0, td = 0;
    if (st.timeValid)
    {
        struct tm lt;
        wxLocalTime(&lt);
        ty = lt.tm_year + 1900;
        tm_ = lt.tm_mon + 1;
        td = lt.tm_mday;
    }
    if (ty != s_todayY || tm_ != s_todayM || td != s_todayD)
    {
        s_todayY = ty;
        s_todayM = tm_;
        s_todayD = td;
        if (ty)
        {
            s_viewY = ty;
            s_viewM = (int8_t)tm_;
        }
        bool noTime = (ty == 0);
        for (int i = 0; i < 7; i++)
            if (noTime) lv_obj_add_flag(s_weekLbl[i], LV_OBJ_FLAG_HIDDEN); else lv_obj_clear_flag(s_weekLbl[i], LV_OBJ_FLAG_HIDDEN);
        for (int i = 0; i < GRID_ROWS * 7; i++)
            if (noTime) lv_obj_add_flag(s_cellLbl[i], LV_OBJ_FLAG_HIDDEN); else lv_obj_clear_flag(s_cellLbl[i], LV_OBJ_FLAG_HIDDEN);
        if (noTime) lv_obj_clear_flag(s_noTimeLbl, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(s_noTimeLbl, LV_OBJ_FLAG_HIDDEN);
        if (!noTime)
            gridRebuild();
        titleRefresh();
    }

    /* 快照变化 → 右区 + 状态行 + 3 日 + 顶行地区段 + 时间视图底行 */
    if (st.dataEpoch != s_snapEpoch || st.fetchState != s_snapFetch ||
        st.err != s_snapErr || (st.hasCache && !s_snapIcon))
    {
        s_snapEpoch = st.dataEpoch;
        s_snapFetch = st.fetchState;
        s_snapErr = st.err;
        panelRefresh(&st);

        char stat[48];
        if (st.wifiState == WW_CONNECTING)
            snprintf(stat, sizeof(stat), "连接WiFi…");
        else if (!st.hasCache && st.fetchState == WF_UPDATING)
            snprintf(stat, sizeof(stat), "获取天气数据…");
        else if (st.fetchState == WF_FAIL)
        {
            static const char *ERRTXT[6] = {"", "网络失败", "HTTP错误", "响应异常", "数据异常", "不支持压缩"};
            snprintf(stat, sizeof(stat), "刷新失败:%s", ERRTXT[st.err < 6 ? st.err : 0]);
        }
        else if (st.dataEpoch > 0)
        {
            time_t dd = (time_t)st.dataEpoch;
            struct tm lt;
#ifdef ARDUINO
            localtime_r(&dd, &lt);
#else
            { struct tm *p = localtime(&dd); if (p) lt = *p; else memset(&lt, 0, sizeof(lt)); }
#endif
            snprintf(stat, sizeof(stat), "数据 %02d:%02d%s", lt.tm_hour, lt.tm_min,
                     st.timeFromItboy ? "(接口)" : "");
        }
        else
            snprintf(stat, sizeof(stat), st.wifiState == WW_FAILED ? "WiFi不可用" : "等待数据…");
        if (!(s_statHintUntil && lv_tick_get() < s_statHintUntil))
        {
            s_statHintUntil = 0;
            set_text_if(s_statLbl, s_statBuf, sizeof(s_statBuf), stat);
        }

        /* 3 日预报 */
        static const char *DN[3] = {"今", "明", "后"};
        for (int i = 0; i < WX_DAY_N; i++)
        {
            if (!st.hasCache || !st.days[i].dateY)
            {
                lv_obj_add_flag(s_dayLbl[i], LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_flag(s_dayIcon[i], LV_OBJ_FLAG_HIDDEN);
                continue;
            }
            char t[32];
            snprintf(t, sizeof(t), "%s %d~%d°", DN[i], t_disp(st.days[i].tMin), t_disp(st.days[i].tMax));
            lv_label_set_text(s_dayLbl[i], t);
            lv_obj_clear_flag(s_dayLbl[i], LV_OBJ_FLAG_HIDDEN);
            lv_image_set_src(s_dayIcon[i], weather_icon_16(st.days[i].icon));
            lv_obj_clear_flag(s_dayIcon[i], LV_OBJ_FLAG_HIDDEN);
        }
    }

    /* loading 弧：拉取中旋转，否则隐藏 */
    bool busy = (st.fetchState == WF_UPDATING);
    if (busy) lv_obj_clear_flag(s_arc, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(s_arc, LV_OBJ_FLAG_HIDDEN);
    if (busy)
    {
        int16_t a = (int16_t)((s_tick * 30) % 360);
        lv_arc_set_angles(s_arc, a, (int16_t)((a + 120) % 360));
    }
}

/* ===== 生命周期 ===== */
static void wxDeleteCb(lv_event_t *e)
{
    (void)e;
    if (s_timer)
    {
        lv_timer_del(s_timer);
        s_timer = NULL;
    }
    weather_cmd_page_leave(s_pageGen);
}

static void wxCreate(lv_obj_t *scr)
{
    lv_obj_t *s = scr;
    lv_obj_set_style_bg_color(s, lv_color_hex(uiHexBg()), 0);
    lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s, wxDeleteCb, LV_EVENT_DELETE, NULL);

    s_pageGen = weather_cmd_page_enter();
    s_snapEpoch = 0xFFFFFFFF;
    s_snapIcon = 0xFF;
    s_snapFetch = 0xFF;
    s_snapErr = 0xFF;
    s_todayY = -1;
    s_cityBuf[0] = 0;

    /* --- 顶行三段（screen 级，三视图共享常显） --- */
    s_titleLbl = mk_label(s, uiFontSmall(), uiHexFg2());
    lv_obj_set_pos(s_titleLbl, TITLE_X, TITLE_Y);
    lv_label_set_text(s_titleLbl, "----年--月");
    s_lunarLbl = mk_label(s, uiFontSmall(), uiHexData());
    lv_obj_set_pos(s_lunarLbl, LUNAR_X, TITLE_Y);
    lv_obj_set_width(s_lunarLbl, LUNAR_W);
    lv_label_set_long_mode(s_lunarLbl, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(s_lunarLbl, "");
    s_cityLbl = mk_label(s, uiFontSmall(), UI_WARN);
    lv_obj_set_pos(s_cityLbl, CITY_X, TITLE_Y);
    lv_obj_set_width(s_cityLbl, CITY_W);
    lv_obj_set_style_text_align(s_cityLbl, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(s_cityLbl, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(s_cityLbl, "");

    s_calBox = mk_viewbox(s);
    /* 浅肤（页底 luma>128）日历专用白卡分区（C3+C1 定稿）：两卡先建于内容之下 */
    {
        uint32_t bg = uiHexBg();
        uint32_t pl = (((bg >> 16) & 0xFF) * 77 + ((bg >> 8) & 0xFF) * 150 + (bg & 0xFF) * 29) >> 8;
        s_lightSkin = pl > 128;
    }
    if (s_lightSkin)
    {
        lv_obj_t *card, *cardW;
        for (int k = 0; k < 2; k++)
        {
            lv_obj_t **pc = k == 0 ? &card : &cardW;
            *pc = lv_obj_create(s_calBox);
            lv_obj_set_pos(*pc, k == 0 ? 1 : 226, 1);
            lv_obj_set_size(*pc, k == 0 ? 225 : 93, 168);
            lv_obj_set_style_bg_color(*pc, lv_color_hex(UI_LIGHT_CARD), 0);
            lv_obj_set_style_bg_opa(*pc, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(*pc, 6, 0);
            lv_obj_set_style_border_color(*pc, lv_color_hex(UI_LIGHT_CARD_EDGE), 0);
            lv_obj_set_style_border_width(*pc, 1, 0);
            lv_obj_set_style_pad_all(*pc, 0, 0);
            lv_obj_remove_flag(*pc, LV_OBJ_FLAG_SCROLLABLE);
        }
        /* 卡后建于 s_calBox，会压住先建的标题三件套（挂 s 页）——提到最上层 */
        lv_obj_move_foreground(s_titleLbl);
        lv_obj_move_foreground(s_lunarLbl);
        lv_obj_move_foreground(s_cityLbl);
    }

    /* === 日历视图（坐标与 v1.2 逐像素一致） === */
    {
        lv_obj_t *cb = s_calBox;
        for (int i = 0; i < 7; i++)
        {
            s_weekLbl[i] = mk_label(cb, uiFontSmall(), uiHexDim());
            lv_obj_set_pos(s_weekLbl[i], i * CELL_W, WEEK_Y);
            lv_obj_set_width(s_weekLbl[i], CELL_W);
            lv_obj_set_style_text_align(s_weekLbl[i], LV_TEXT_ALIGN_CENTER, 0);
            lv_label_set_text(s_weekLbl[i], "");
        }
        for (int r = 0; r < GRID_ROWS; r++)
            for (int c = 0; c < 7; c++)
            {
                lv_obj_t *l = mk_label(cb, &lv_font_montserrat_14, uiHexFg2());
                lv_obj_set_pos(l, c * CELL_W, GRID_Y + r * CELL_H + 1);
                lv_obj_set_width(l, CELL_W);
                lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
                lv_label_set_text(l, "");
                lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN);
                s_cellLbl[r * 7 + c] = l;
            }

        s_noTimeLbl = mk_label(cb, uiFontSmall(), uiHexData());
        lv_obj_set_pos(s_noTimeLbl, 8, WEEK_Y + 8);
        lv_label_set_text(s_noTimeLbl, "等待网络对时…");
        lv_obj_add_flag(s_noTimeLbl, LV_OBJ_FLAG_HIDDEN);

        s_statLbl = mk_label(cb, uiFontSmall(), uiHexDim());
        lv_obj_set_pos(s_statLbl, 4, STAT_Y);
        lv_label_set_text(s_statLbl, "");

        /* 右区（坐标原样保留） */
        s_clockLbl = mk_label(cb, &font_cn_22, uiHexData());
        lv_obj_set_pos(s_clockLbl, RX_X + 2, 1);
        /* 用户定稿 2026-10-16：时钟右对齐贴屏右缘（原左对齐右侧留空不对称） */
        lv_obj_set_width(s_clockLbl, 320 - RX_X - 4);
        lv_obj_set_style_text_align(s_clockLbl, LV_TEXT_ALIGN_RIGHT, 0);

        s_arc = lv_arc_create(cb);
        lv_obj_set_size(s_arc, 16, 16);
        lv_obj_set_pos(s_arc, RX_X + RX_W - 18, 6);
        lv_arc_set_bg_angles(s_arc, 0, 360);
        lv_obj_remove_style(s_arc, NULL, LV_PART_KNOB);
        lv_obj_set_style_arc_width(s_arc, 2, 0);
        lv_obj_set_style_arc_width(s_arc, 2, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(s_arc, lv_color_hex(uiHexPanelHi()), 0);
        lv_obj_set_style_arc_color(s_arc, lv_color_hex(uiHexData()), LV_PART_INDICATOR);
        lv_obj_clear_flag(s_arc, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(s_arc, LV_OBJ_FLAG_HIDDEN);

        s_iconImg = lv_image_create(cb);
        lv_obj_set_pos(s_iconImg, RX_X + 2, 30);
        lv_image_set_src(s_iconImg, weather_icon_44(WICON_NOT_AVAILABLE));
        wxIconMono(s_iconImg); /* LCD 单色肤：糖果色图标染墨（统调样图同款，2026-10-26） */

        s_tempLbl = mk_label(cb, &font_cn_22, uiHexFg2());
        lv_obj_set_pos(s_tempLbl, RX_X + 52, 38);
        lv_label_set_text(s_tempLbl, "--");

        s_typeLbl = mk_label(cb, uiFontSmall(), uiHexFg2());
        lv_obj_set_pos(s_typeLbl, RX_X + 52, 74);
        lv_obj_set_width(s_typeLbl, 40); /* 16px 归一：雷阵雨 48 会出屏缘（280+48=328） */
        lv_label_set_long_mode(s_typeLbl, LV_LABEL_LONG_DOT);
        lv_label_set_text(s_typeLbl, "");

        s_humLbl = mk_label(cb, uiFontSmall(), uiHexDim());
        lv_obj_set_pos(s_humLbl, RX_X + 2, 92);
        lv_label_set_text(s_humLbl, "");

        {
            lv_obj_t *div = lv_obj_create(cb);
            lv_obj_set_size(div, RX_W - 8, 2);
            lv_obj_set_pos(div, RX_X + 4, 110);
            lv_obj_set_style_bg_color(div, lv_color_hex(uiHexPanel()), 0);
            lv_obj_set_style_bg_opa(div, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(div, 0, 0);
            lv_obj_set_style_radius(div, 0, 0);
            lv_obj_set_style_pad_all(div, 0, 0);
            lv_obj_remove_flag(div, LV_OBJ_FLAG_SCROLLABLE);
        }
        for (int i = 0; i < WX_DAY_N; i++)
        {
            s_dayIcon[i] = lv_image_create(cb);
            lv_obj_set_pos(s_dayIcon[i], RX_X + 2, 114 + i * 18);
            wxIconMono(s_dayIcon[i]);
            s_dayLbl[i] = mk_label(cb, uiFontSmall(), uiHexFg2());
            lv_obj_set_pos(s_dayLbl[i], RX_X + 22, 114 + i * 18 + 1);
            lv_label_set_text(s_dayLbl[i], "--");
        }
    }

    s_timer = lv_timer_create(refreshTimerCb, 150, NULL);
    refreshTimerCb(NULL);
    WXDBG("[WEATHER] create scr=%p gen=%u\n", (void *)scr, (unsigned)s_pageGen);
}

/* ===== 拨轮事件（§13.1 定稿：时钟拆出，短按恢复手动刷新） ===== */
static void wxOnEvent(DialEvent ev, int8_t steps)
{
    switch (ev)
    {
    case DIAL_UP:
    case DIAL_HOLD_UP:
        monthFlip(steps > 0 ? steps : 1);
        break;
    case DIAL_DOWN:
    case DIAL_HOLD_DOWN:
        monthFlip(steps < 0 ? steps : -1);
        break;
    case DIAL_CLICK:
        weather_cmd_refresh(); /* 手动刷新（60s 节流在任务侧，v1.2 语义恢复） */
        break;
    case DIAL_LONG_PRESS:
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
        break;
    default:
        break;
    }
}

const AppPage weatherPage = {wxCreate, wxOnEvent, NULL, CTX_WEATHER};

/**
 * @file RadioUiBandList.cpp
 * @brief 波段快切列表（§17.22 轮盘兜底）——效果稿：三变体静态渲染
 *
 * 上半=效果稿渲染体（SIM_BUILD 包裹，sim bandlistA/B/C 选型场景回归基线）；
 * 下半=正式实现（B 案宽幅信息式，2026-10-21 选型定稿）。约束承互审 §17.22.6：
 * 面板不透明（bg_opa=COVER，禁对象级 opa 淡入=40KB 中间层）、无 transform/无位图/
 * 无动画；NET 行 font_cn_14、波段行 montserrat_14（同轮盘 cardBind 惯例）。
 * 正式实现要点：点选提交制/落地三路径共享 hook 槽/创建窗复用/组合耗尽门/go_watch
 * 无条件收盘（码审吸收全文见 docs/半圆波段轮盘方案.md §17.22.7）。
 */
#include "UiFont.h" /* uiFontSmall：密排豁免页恒 14 */
#include "RadioUiBandList.h"
#include "UiTheme.h"
#include "RadioBands.h"
#include "RadioUiPriv.h" /* font_cn_14/uiUst/uiUpdateModeIcon/radio_* */
#include "RadioUI.h" /* 本模块正式 API 声明+BandApplyFn（§17.22） */
#include "AppUI.h" /* app_ui_go/app_ui_set_go_watch（NET 行跳网收+切页收盘） */
#include "Brightness.h" /* disp_bandmenu（§17.23 样式分发读取） */
#include <cstdio>
#ifdef ARDUINO
#include "esp_heap_caps.h" /* §17.22 P1-2 组合耗尽门读数 */
#endif

/* 2026-11-05：NET 项退役——extern netRadioPage 删除（本文件不再跨页跳转） */

/* 效果稿公共参数：21 逻辑项（20 波段+NET 垫底）；焦点窗=10M（15..18,ALL,NET,VHF,LW
 * 同屏可见：同时演示回绕+NET 行样式+竖标） */
#define MOCK_CUR_BAND BAND_VHF /* 当前波段竖标演示基准 */

static int mockItemAt(int focus, int rel)
{
    const int N = BAND_COUNT; /* 2026-11-05：NET 项退役（原 BAND_COUNT+1） */
    return ((focus + rel) % N + N) % N;
}

/* 范围文本（与轮盘 bandRangeText §17.17 同口径：VHF 一位小数缀 M、其余 kHz 整数） */
static void mockRangeText(uint8_t band, char *buf, size_t sz)
{
    const RadioBandInfo &b = RADIO_BANDS[band];
    if (b.baseMod == MOD_FM)
    {
        char side[2][8];
        uint32_t e[2] = {b.loKhz, b.hiKhz};
        for (int i = 0; i < 2; i++)
        {
            if (e[i] % 1000 / 100 == 0)
                snprintf(side[i], sizeof(side[i]), "%lu", (unsigned long)(e[i] / 1000));
            else
                snprintf(side[i], sizeof(side[i]), "%lu.%lu", (unsigned long)(e[i] / 1000),
                         (unsigned long)(e[i] % 1000 / 100));
        }
        snprintf(buf, sz, "%s-%sM", side[0], side[1]);
    }
    else
        snprintf(buf, sz, "%lu-%lu", (unsigned long)b.loKhz, (unsigned long)b.hiKhz);
}

/* 行/卡公共清扫：透明化+禁滚动（样式由调用方覆写） */
static void mockRowBase(lv_obj_t *row)
{
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_radius(row, 0, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
}

#ifdef SIM_BUILD /* 码审 P2-9：效果稿渲染体仅 sim 选型场景使用，不进固件镜像 */

/* 行内容绑定：NET 行中文+14px 中文体，波段行 ASCII 名（同轮盘 cardBind 口径） */
static void mockBindName(lv_obj_t *lbl, int item)
{
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
    lv_label_set_text(lbl, RADIO_BANDS[item].name);
}

/* 当前波段左缘竖标（w×h 内嵌条；focus 行传反色=品牌底上仍可辨） */
static void mockCurMark(lv_obj_t *row, int item, int rowH, bool isFocus)
{
    if (item != MOCK_CUR_BAND)
        return;
    lv_obj_t *bar = lv_obj_create(row);
    lv_obj_set_size(bar, 3, rowH - 10);
    lv_obj_align(bar, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_style_bg_color(bar, lv_color_hex(isFocus ? uiHexBg() : uiHexBrand()), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_radius(bar, 1, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
}

/* ===== 变体 A：紧凑菜单式（120px×28 行×6 行，焦点=品牌底反白） ===== */
static void mockBuildCompact(lv_obj_t *parent, int focus)
{
    const int W = 120, ROWS = 6, RH = 28;
    lv_obj_t *panel = lv_obj_create(parent);
    lv_obj_set_pos(panel, 320 - W, 0);
    lv_obj_set_size(panel, W, 170);
    lv_obj_set_style_bg_color(panel, lv_color_hex(uiHexPanel()), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(panel, 1, 0);
    lv_obj_set_style_border_side(panel, LV_BORDER_SIDE_LEFT, 0);
    lv_obj_set_style_border_color(panel, lv_color_hex(uiHexPanelHi()), 0);
    lv_obj_set_style_radius(panel, 0, 0);
    lv_obj_set_style_pad_all(panel, 0, 0);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    for (int r = 0; r < ROWS; r++)
    {
        int item = mockItemAt(focus, r - 1); /* 焦点钉第 2 行（上留 1 行上文） */
        bool isF = (r == 1);
        lv_obj_t *row = lv_obj_create(panel);
        lv_obj_set_pos(row, 0, r * RH);
        lv_obj_set_size(row, W, RH);
        mockRowBase(row);
        lv_obj_t *lbl = lv_label_create(row);
        mockBindName(lbl, item);
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 10, 0);
        if (isF)
        {
            lv_obj_set_style_bg_color(row, lv_color_hex(uiHexBrand()), 0);
            lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
            lv_obj_set_style_text_color(lbl, lv_color_hex(uiHexBg()), 0);
        }
        else
        {
            lv_obj_set_style_text_color(lbl, lv_color_hex(item == BAND_COUNT ? uiHexFg2() : uiHexFg()), 0);
            mockCurMark(row, item, RH, false);
        }
    }
}

/* ===== 变体 B：宽幅信息式（150px×34 行×5 行，名+范围小字，焦点=亮面板+品牌竖标） ===== */
static void mockBuildWide(lv_obj_t *parent, int focus)
{
    const int W = 150, ROWS = 5, RH = 34;
    lv_obj_t *panel = lv_obj_create(parent);
    lv_obj_set_pos(panel, 320 - W, 0);
    lv_obj_set_size(panel, W, 170);
    lv_obj_set_style_bg_color(panel, lv_color_hex(uiHexPanel()), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(panel, 1, 0);
    lv_obj_set_style_border_side(panel, LV_BORDER_SIDE_LEFT, 0);
    lv_obj_set_style_border_color(panel, lv_color_hex(uiHexPanelHi()), 0);
    lv_obj_set_style_radius(panel, 0, 0);
    lv_obj_set_style_pad_all(panel, 0, 0);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    for (int r = 0; r < ROWS; r++)
    {
        int item = mockItemAt(focus, r - 1);
        bool isF = (r == 1);
        lv_obj_t *row = lv_obj_create(panel);
        lv_obj_set_pos(row, 0, r * RH);
        lv_obj_set_size(row, W, RH);
        mockRowBase(row);
        if (isF)
        {
            lv_obj_set_style_bg_color(row, lv_color_hex(uiHexPanelHi()), 0);
            lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
            lv_obj_t *bar = lv_obj_create(row); /* 焦点品牌竖标（通高） */
            lv_obj_set_size(bar, 3, RH);
            lv_obj_align(bar, LV_ALIGN_LEFT_MID, 0, 0);
            lv_obj_set_style_bg_color(bar, lv_color_hex(uiHexBrand()), 0);
            lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(bar, 0, 0);
            lv_obj_set_style_radius(bar, 0, 0);
            lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
        }
        lv_obj_t *lbl = lv_label_create(row);
        mockBindName(lbl, item);
        lv_obj_align(lbl, LV_ALIGN_TOP_LEFT, 10, isF ? 4 : 4);
        lv_obj_set_style_text_color(lbl, lv_color_hex(uiHexFg()), 0);
        if (item != BAND_COUNT)
        {
            char buf[24];
            mockRangeText((uint8_t)item, buf, sizeof(buf));
            lv_obj_t *rg = lv_label_create(row);
            lv_label_set_text(rg, buf);
            lv_obj_set_style_text_font(rg, &lv_font_montserrat_10, 0);
            lv_obj_set_style_text_color(rg, lv_color_hex(uiHexFg2()), 0);
            lv_obj_align(rg, LV_ALIGN_BOTTOM_LEFT, 10, -3);
        }
        if (!isF)
            mockCurMark(row, item, RH, false);
    }
}

/* ===== 变体 C：卡片式（无面板底，122px 圆角卡×6，焦点=品牌边框亮字） ===== */
static void mockBuildCards(lv_obj_t *parent, int focus)
{
    const int W = 122, ROWS = 6, CH = 26, GAP = 2;
    for (int r = 0; r < ROWS; r++)
    {
        int item = mockItemAt(focus, r - 1);
        bool isF = (r == 1);
        lv_obj_t *card = lv_obj_create(parent);
        lv_obj_set_pos(card, 320 - W - 4, 1 + r * (CH + GAP));
        lv_obj_set_size(card, W, CH);
        mockRowBase(card);
        lv_obj_set_style_bg_color(card, lv_color_hex(isF ? uiHexPanelHi() : uiHexPanel()), 0);
        lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(card, 6, 0);
        lv_obj_set_style_border_width(card, isF ? 2 : 1, 0);
        lv_obj_set_style_border_color(card, lv_color_hex(isF ? uiHexBrand() : uiHexPanelHi()), 0);
        lv_obj_t *lbl = lv_label_create(card);
        mockBindName(lbl, item);
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 10, 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(isF ? uiHexBrand() : uiHexFg()), 0);
        if (!isF)
            mockCurMark(card, item, CH, false);
    }
}

void uiBandListMock(int variant)
{
    lv_obj_t *parent = lv_layer_top();
    const int focus = BAND_10M; /* 窗口=CB/10M/ALL/NET/VHF/LW：回绕+NET+竖标一图全见 */
    if (variant == 0)
        mockBuildCompact(parent, focus);
    else if (variant == 1)
        mockBuildWide(parent, focus);
    else
        mockBuildCards(parent, focus);
}
#endif /* SIM_BUILD（效果稿渲染体） */

/* ===== 正式实现（§17.22 用户选型 B 案宽幅信息式，2026-10-21） =====
 * 交互=点选提交制（互审 P1-5 写死）：旋钮仅移焦点、短按落地、5s 超时=取消不落地；
 * 层挂 layer_top+go_watch 无条件收盘（P0-2，禁 page 子对象）；hook 与轮盘共用
 * 单槽（P0-1，uiWheelBandApplyGet 读同槽）；落地先关列表再调 hook（网收状态回写
 * 与层存在性一致）；5s 自动关=一次性 lv_timer（P2-9，免跨页 tick 接线——网收页
 * 状态滞留由 refreshTimerCb 492 段清理兜底）。 */
#define BL_GATE_FREE_KB 4 /* §17.22 P1-2 组合耗尽门：internal<4K 且 psFree<8K 才拦
                           * （真·双耗尽；窗口化后小额走 PSRAM，internal 单条件方向错） */
#define BL_GATE_PS_KB 8
#define BL_W 150
#define BL_ROWS 5
#define BL_RH 34

static lv_obj_t *s_list = NULL;      /* 列表层（layer_top；不透明面板） */
static lv_obj_t *s_rowObj[BL_ROWS];  /* 行容器（焦点恒钉 r=1，滚动=内容重绑） */
static lv_obj_t *s_rowName[BL_ROWS];
static lv_obj_t *s_rowRange[BL_ROWS];
static lv_obj_t *s_rowMark[BL_ROWS]; /* 当前波段左缘竖标（逐行常驻，重绑显隐） */
static int s_focus = 0;              /* 焦点逻辑项（BAND_COUNT=NET） */
static int s_items = BAND_COUNT; /* 2026-11-05：NET 项退役，恒 20 */
static lv_timer_t *s_autoTmr = NULL; /* 5s 自动关一次性计时 */

static void bandListTeardown(void);
static void bandListRebind(void);

static void bandListAutoCb(lv_timer_t *t)
{
    (void)t;
    s_autoTmr = NULL; /* 码审 P2-5：repeat_count=1 LVGL 回调后自删——指针先摘防 teardown 二次删 */
    uiBandListClose(false); /* 超时=取消；网收页 s_uiState 由 refreshTimerCb 滞留清理恢复（§17.22.6 P0-3） */
}

static void bandListDeleteCb(lv_event_t *e)
{
    (void)e;
    s_list = NULL; /* 层析构兜底（行/标随层级联，指针组作废；防悬空静态指针） */
}

static void bandListGoWatch(const AppPage *next)
{
    (void)next;
    if (!s_list) return; /* go_watch 单槽纪律：层空 no-op（轮盘/列表互斥不同开，陈旧注册无害） */
    uiBandListClose(false); /* 列表无 keep-open 语义：无关切页无条件收盘（P0-2） */
}

static void bandListBar(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color)
{
    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_set_pos(bar, x, y);
    lv_obj_set_size(bar, w, h);
    lv_obj_set_style_bg_color(bar, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_radius(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
}

static void bandListRowBuild(lv_obj_t *panel, int r)
{
    lv_obj_t *row = lv_obj_create(panel);
    s_rowObj[r] = row;
    lv_obj_set_pos(row, 0, r * BL_RH);
    lv_obj_set_size(row, BL_W, BL_RH);
    mockRowBase(row);
    lv_obj_t *nm = lv_label_create(row);
    s_rowName[r] = nm;
    lv_obj_set_style_text_color(nm, lv_color_hex(uiHexFg()), 0);
    lv_obj_t *rg = lv_label_create(row);
    s_rowRange[r] = rg;
    lv_obj_align(rg, LV_ALIGN_BOTTOM_LEFT, 10, -3);
    lv_obj_set_style_text_font(rg, &lv_font_montserrat_10, 0);
    lv_obj_set_style_text_color(rg, lv_color_hex(uiHexFg2()), 0);
    s_rowMark[r] = NULL; /* 竖标按需建（重绑时惰性创建，防 5 行×常驻冗余对象） */
}

/* 内容重绑（滚动=仅换文本/样式/竖标显隐，不删建对象——运转期零对象churn） */
static void bandListRebind(void)
{
    RadioStatus st;
    radio_get_status(&st);
    for (int r = 0; r < BL_ROWS; r++)
    {
        int item = mockItemAt(s_focus, r - 1); /* 焦点恒钉 r=1 */
        bool isF = (r == 1);
        lv_obj_t *nm = s_rowName[r];
        lv_obj_t *rg = s_rowRange[r];
        if (item == BAND_COUNT)
        {
            lv_obj_set_style_text_font(nm, uiFontSmall(), 0);
            lv_label_set_text(nm, "网络收音机");
            lv_obj_align(nm, LV_ALIGN_LEFT_MID, 10, 0);
            lv_label_set_text(rg, "");
        }
        else
        {
            lv_obj_set_style_text_font(nm, &lv_font_montserrat_14, 0);
            lv_label_set_text(nm, RADIO_BANDS[item].name);
            lv_obj_align(nm, LV_ALIGN_TOP_LEFT, 10, 4);
            char buf[24];
            mockRangeText((uint8_t)item, buf, sizeof(buf));
            lv_label_set_text(rg, buf);
        }
        /* 焦点行=亮面板底；其余透明 */
        lv_obj_set_style_bg_color(s_rowObj[r], lv_color_hex(isF ? uiHexPanelHi() : uiHexPanel()), 0);
        lv_obj_set_style_bg_opa(s_rowObj[r], LV_OPA_COVER, 0);
        /* 当前波段竖标：非焦点行惰性建（3px 品牌条；焦点行由通高品牌竖标表达不重复） */
        bool mark = (!isF && item != BAND_COUNT && item == (int)st.band);
        if (mark && !s_rowMark[r])
        {
            s_rowMark[r] = lv_obj_create(s_rowObj[r]);
            lv_obj_set_size(s_rowMark[r], 3, BL_RH - 10);
            lv_obj_align(s_rowMark[r], LV_ALIGN_LEFT_MID, 0, 0);
            lv_obj_set_style_bg_color(s_rowMark[r], lv_color_hex(uiHexBrand()), 0);
            lv_obj_set_style_bg_opa(s_rowMark[r], LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(s_rowMark[r], 0, 0);
            lv_obj_set_style_radius(s_rowMark[r], 1, 0);
            lv_obj_set_style_pad_all(s_rowMark[r], 0, 0);
            lv_obj_remove_flag(s_rowMark[r], LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_clear_flag(s_rowMark[r], LV_OBJ_FLAG_CLICKABLE);
        }
        if (s_rowMark[r])
        {
            if (mark)
                lv_obj_clear_flag(s_rowMark[r], LV_OBJ_FLAG_HIDDEN);
            else
                lv_obj_add_flag(s_rowMark[r], LV_OBJ_FLAG_HIDDEN);
        }
    }
}

bool uiBandListOpenAt(int item)
{
#ifdef ARDUINO
    /* 码审 P2-2：门先于重入拆除——门拦 return false 时旧态原样保留（不留无层死态） */
    { /* §17.22 P1-2 组合耗尽门：internal<4K 且 psFree<8K 才拦（真·双耗尽；
       * 轮盘门拦水位下列表大概率开得成——对象树更小+创建窗全外置） */
        uint32_t freeKb = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024;
        uint32_t psFreeKb = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024;
        fprintf(stderr, "[bandlist] open gate free=%uK ps=%uK\n", (unsigned)freeKb, (unsigned)psFreeKb);
        fflush(stderr);
        if (freeKb < BL_GATE_FREE_KB && psFreeKb < BL_GATE_PS_KB)
            return false; /* §17.23：静默 false（toast 上移至 uiBandMenuOpenAt 按档编排） */
    }
#endif
    if (s_list)
        bandListTeardown(); /* 重入重建（幂等；门过后才拆旧） */
    s_items = BAND_COUNT; /* 2026-11-05：NET 项退役，恒 20 */
    s_focus = ((item % s_items) + s_items) % s_items;
#ifdef ARDUINO
    uiHeapWinOpen(); /* 共享创建窗（探针协作归还 §7.11 Audio 512 窗——禁自开自关） */
#endif
    s_list = lv_obj_create(lv_layer_top());
    if (s_list)
    {
        lv_obj_set_pos(s_list, 320 - BL_W, 0);
        lv_obj_set_size(s_list, BL_W, 170);
        lv_obj_set_style_bg_color(s_list, lv_color_hex(uiHexPanel()), 0);
        lv_obj_set_style_bg_opa(s_list, LV_OPA_COVER, 0); /* 不透明（互审：对象级 opa<255=40KB 中间层） */
        lv_obj_set_style_border_width(s_list, 1, 0);
        lv_obj_set_style_border_side(s_list, LV_BORDER_SIDE_LEFT, 0);
        lv_obj_set_style_border_color(s_list, lv_color_hex(uiHexPanelHi()), 0);
        lv_obj_set_style_radius(s_list, 0, 0);
        lv_obj_set_style_pad_all(s_list, 0, 0);
        lv_obj_remove_flag(s_list, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(s_list, bandListDeleteCb, LV_EVENT_DELETE, NULL);
        for (int r = 0; r < BL_ROWS; r++)
            bandListRowBuild(s_list, r);
        bandListBar(s_list, 0, BL_RH, 3, BL_RH, uiHexBrand()); /* 焦点通高竖标（r=1 恒焦点，静态） */
        bandListRebind();
    }
#ifdef ARDUINO
    uiHeapWinClose(); /* 创建完立即归还（直线段纪律：无早退——上方失败路径经 s_list 判空走统一出口） */
#endif
    if (!s_list)
        return false; /* §17.23：创建失败静默（toast 由分发层统一编排；P1-2 补第二处） */
    app_ui_set_go_watch(bandListGoWatch); /* 单槽覆盖注册（此时轮盘必未开——列表仅起于轮盘门拦后） */
    s_autoTmr = lv_timer_create(bandListAutoCb, 5000, NULL); /* 5s 自动关（转动重置） */
    if (s_autoTmr)
        lv_timer_set_repeat_count(s_autoTmr, 1); /* 显式一次性（码审 P2-5）；创建失败=无超时仅手动关，可接受 */
    uiUst = UST_BANDLIST;
    uiUpdateModeIcon();
    fprintf(stderr, "[bandlist] open focus=%d items=%d\n", s_focus, s_items);
    fflush(stderr);
    return true;
}

void uiBandListMove(int d)
{
    if (!s_list)
        return;
    int n = d >= 0 ? d : -d;
    if (n < 1) n = 1;
    int step = d >= 0 ? 1 : -1;
    for (int i = 0; i < n; i++)
        s_focus = (s_focus + step + s_items) % s_items;
    if (s_autoTmr)
        lv_timer_reset(s_autoTmr); /* 转动重置 5s（同轮盘计时刷新语义） */
    bandListRebind();
}

void uiBandListClose(bool apply)
{
    if (!s_list)
    {
        bandListTeardown(); /* 残留 timer 兜删（层被外部删除而 timer 仍在的防死循环） */
        return; /* 码审 P1-1：层已关（5s 超时后 ≤200ms 状态滞留窗）一律视为取消，
                 * 堵「超时消失后一点=陈旧 focus 落地误跳页/误切波段」窗口 */
    }
    fprintf(stderr, "[bandlist] close apply=%d focus=%d\n", (int)apply, s_focus);
    fflush(stderr);
    if (apply)
    {
        int sel = s_focus;
        /* 2026-11-05：NET 项（sel==BAND_COUNT）与 hook 链退役——列表=收音机页内
         * 频段选择器（对齐轮盘），仅剩本页波段落地一路 */
        bandListTeardown();
        radio_cmd_wheel_band((uint8_t)sel); /* 本页波段：latest-wins 槽（同轮盘） */
    }
    else
        bandListTeardown();
    uiUst = UST_NORMAL;
    uiUpdateModeIcon();
}

bool uiBandListIsOpen(void) { return s_list != NULL; }

static void bandListTeardown(void)
{
    if (s_autoTmr)
    {
        lv_timer_del(s_autoTmr);
        s_autoTmr = NULL;
    }
    if (s_list)
        lv_obj_del(s_list); /* deleteCb 置空 s_list */
    s_list = NULL;
}


/* ===== §17.23 波段菜单样式分发（轮盘/条带/自动；2026-10-21 用户需求） =====
 * 行为矩阵（§17.23.1）：固定档=仅所选方式，失败即阻断+toast「资源不足」（不试另
 * 一方式）；自动=轮盘→条带→toast（=§17.22 行为）。两个 OpenAt 均静默 false，
 * toast 编排唯一收口在本函数。调用方负责 hook 槽：网收页三处显式
 * uiWheelSetBandApply(netBandApply)；收音机页 uiWheelOpen 先清 NULL。 */
#ifndef ARDUINO
static int s_simBandListBlocked = 0; /* sim 注入：模拟条带组合门拦（条带档资源不足分支演练） */
void uiSimSetBandListBlocked(int on)
{
    s_simBandListBlocked = on;
    fprintf(stderr, "[sim] bandlist blocked -> %d\n", on);
    fflush(stderr);
}
#endif

void uiBandMenuOpenAt(int item)
{
    uint8_t style = disp_bandmenu();
    if (style == 0)
    { /* 固定轮盘 */
        bool ok = uiWheelOpenAt(item);
        fprintf(stderr, "[bandmenu] style=0(wheel) open=%s\n", ok ? "wheel" : "none");
        fflush(stderr);
        if (!ok)
            uiGateToast();
        return;
    }
    if (style == 1)
    { /* 固定条带 */
#ifndef ARDUINO
        if (s_simBandListBlocked)
        {
            fprintf(stderr, "[bandmenu] style=1(list) open=none (sim blocked)\n");
            fflush(stderr);
            uiGateToast();
            return;
        }
#endif
        bool ok = uiBandListOpenAt(item);
        fprintf(stderr, "[bandmenu] style=1(list) open=%s\n", ok ? "list" : "none");
        fflush(stderr);
        if (!ok)
            uiGateToast();
        return;
    }
    /* 自动（默认）：轮盘→条带→toast（=§17.22 行为） */
    if (uiWheelOpenAt(item))
    {
        fprintf(stderr, "[bandmenu] style=2(auto) open=wheel\n");
        fflush(stderr);
        return;
    }
#ifndef ARDUINO
    if (s_simBandListBlocked)
    {
        fprintf(stderr, "[bandmenu] style=2(auto) open=none (sim blocked)\n");
        fflush(stderr);
        uiGateToast();
        return;
    }
#endif
    bool ok = uiBandListOpenAt(item);
    fprintf(stderr, "[bandmenu] style=2(auto) open=%s\n", ok ? "list" : "none");
    fflush(stderr);
    if (!ok)
        uiGateToast();
}

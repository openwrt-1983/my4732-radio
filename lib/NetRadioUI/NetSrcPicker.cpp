/**
 * @file NetSrcPicker.cpp
 * @brief 网收双击「源·类弹层」正式实现——V4 双列同屏（选版定稿 2026-11-05）
 *
 * 交互=预览制（方案 §3.0）：旋转在左源列=预览源切换（右列即时 rebind，零音频副作用）；
 * 左列短按=确认源进右列（N==1 单类源直落）；右列短按=唯一落地（onCommit 回调，
 * 切源+切类+投播由页面 srcSwitchToCat 完成）；双击/长按/5s 超时取消全层级零副作用。
 * 右列顶行上旋回左列（仅边界越界换区）；N==0（订阅未同步）右列「未同步」空态、
 * 左列短按无效（预览制破坏性豁免：不停当前流）。
 *
 * 工程纪律（互审 §17.22 全套）：层挂 layer_top 动态建/关即销毁（零常驻 BSS）；
 * 列表组合耗尽门（阈值与 RadioUiBandList BL_GATE_* 对账同值）；uiHeapWin 创建窗
 * 包对象树（经 RadioUI.h 门面公开，互审 P1-6 选 (b)）；LV_EVENT_DELETE 兜底清
 * 指针/timer；app_ui_set_go_watch 无条件收盘；5s 一次性 lv_timer（旋转/换级重置）。
 * 当前源/类标记=文字下方 UI_OK 绿色选中条（用户定案弃「·」前缀；肤感知统调）。
 */
#include "NetSrcPicker.h"

#include <cstdio>
#include <lvgl.h>
#include "UiFont.h"
#include "UiTheme.h"
#include "NetRadio.h"
#include "NetSrc.h"
#include "RadioUI.h"     /* uiHeapWinOpen/Close（门面公开，弹层方案 §6） */
#include "AppUI.h"       /* app_ui_set_go_watch（切页收盘） */
#include "DialEncoder.h" /* DialEvent 枚举（页面 NU_PICK 转发） */
#ifdef ARDUINO
#include "esp_heap_caps.h" /* 列表组合耗尽门读数 */
#endif

/* ===== 几何（2026-11-05 用户整改：面板加宽保右列 4 字类名+台数；
 * 左源列贴顶去空白；绿条=整项宽；右列贴缘滚动指示条）
 * 2026-11-11 用户加圆角描边（参考网收长按菜单：6px 圆角+1px 暗品牌色边框+3px 内衬）：
 * 面板四周 2px 出水→170 高预算变 166，内衬 3px→内容 157×160：
 * 源胶囊 50×48/步 52（3 枚=156），右列 5×30=150，均可容纳。 ===== */
#define NP_PAD 3                 /* 面板内衬（圆角边框不被子项盖住） */
#define NP_W 163                 /* 面板宽（右缘留 2px 出水） */
#define NP_X (320 - NP_W - 2)    /* 面板 x（右侧 2px 出水） */
#define NP_PANEL_H 166           /* 面板高（上下各 2px 出水） */
#define NP_PANEL_Y 2
#define NP_CONTENT_W (NP_W - 2 * NP_PAD)       /* 157 */
#define NP_CONTENT_H (NP_PANEL_H - 2 * NP_PAD) /* 160 */
#define NP_SRC_W 50
#define NP_SRC_H 48
#define NP_SRC_Y0 0   /* 贴顶（原 7px 顶部空白=用户点名去除） */
#define NP_SRC_STEP 52
#define NP_CAT_X 51
#define NP_CAT_W (NP_CONTENT_W - NP_CAT_X) /* 106：4 汉字(64)+台数(24)+边距，不截断 */
#define NP_SBAR_W 3   /* 滚动指示条宽（贴内容右缘） */
/* 标题条已删（用户定案 2026-11-05）：预览源名由左列反白表达 */
#define NP_ROW_H 30
#define NP_ROWS 5
#define NP_AUTOCLOSE_MS 5000
/* 字体行高（lv_font line_height；垂直居中按真实行高算，不能用标称字号——
 * 2026-11-11 用户反馈图标/文字视觉不居中：cn_16=19、montserrat_16=18、
 * montserrat_10=11，行内可排版区=行高-底部 4px 绿条） */
#define NP_LH_CN16 19
#define NP_LH_SYM16 18
#define NP_LH_NUM10 11
#define NP_GATE_FREE_KB 4 /* 列表组合耗尽门：internal<4K 且 psFree<8K 才拦
                           * （与 RadioUiBandList.cpp BL_GATE_* 对账同值，§17.22 P1-2） */
#define NP_GATE_PS_KB 8

/* ===== 状态（层存活期有效；关闭全 NULL） ===== */
static lv_obj_t *s_layer = NULL;        /* layer_top 320×170 透明容器 */
static lv_obj_t *s_chip[NSRC_N];        /* 左源列胶囊 */
static lv_obj_t *s_chipLbl[NSRC_N];
static lv_obj_t *s_chipBar[NSRC_N];     /* 当前源 UI_OK 绿条 */
static lv_obj_t *s_empty = NULL;        /* 「未同步」空态行 */
static lv_obj_t *s_rows[NP_ROWS];       /* 右分类列行容器 */
static lv_obj_t *s_rowIco[NP_ROWS];     /* 刷新行图标（LV_SYMBOL_REFRESH；仅刷新行显示） */
static lv_obj_t *s_rowLbl[NP_ROWS];
static lv_obj_t *s_rowCnt[NP_ROWS];     /* 台数小字 / 刷新行「点按」提示 */
static lv_obj_t *s_rowBar[NP_ROWS];     /* 当前类 UI_OK 绿条 */
static lv_obj_t *s_sbar = NULL;         /* 右列滚动指示条 thumb（N>行数才显示） */
static lv_timer_t *s_autoTmr = NULL;    /* 5s 一次性自动关 */
static NetSrcPickCommitFn s_commit = NULL;
static int8_t s_lastVi[NSRC_N] = {-1, -1, -1}; /* 各源上次类视图 idx（页面反查传入） */
static uint8_t s_prevSrc = NSRC_RADIO;  /* 预览源（左列焦点） */
static int s_catFocus = 0;              /* 右列焦点视图 idx */
static int s_catWin = 0;                /* 右列窗口首 */
static uint8_t s_zone = 0;              /* 0=左源列 1=右分类列 */
#ifdef SIM_BUILD
static int s_simBlocked = 0;
void uiSimSetSrcPickerBlocked(int on) { s_simBlocked = on; }
#endif

static const char *SRC_NAME[NSRC_N] = {"订阅", "播客", "QTFM"};

/* 弹层显示/旋转顺序（用户定案 2026-11-09：订阅→播客→QTFM；数据层 NSRC_* 枚举不动） */
static const uint8_t SRC_ORDER[NSRC_N] = {NSRC_RADIO, NSRC_PODCAST, NSRC_QTFM};

static uint8_t srcOrderIdx(uint8_t src)
{
    for (uint8_t i = 0; i < NSRC_N; i++)
        if (SRC_ORDER[i] == src) return i;
    return 0;
}

/* 2.25.0：订阅/播客右列第 0 行=「刷新」特殊行（刷新当前源）；QTFM 无 */
static int catBase(uint8_t src)
{
    return (src == NSRC_RADIO || src == NSRC_PODCAST) ? 1 : 0;
}

/* ===== 小件 ===== */
static void npBase(lv_obj_t *o)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_radius(o, 0, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_CLICKABLE);
}

static lv_obj_t *npLabel(lv_obj_t *parent, int32_t x, int32_t y, int32_t w,
                         const lv_font_t *font, uint32_t color, lv_text_align_t align)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_obj_set_pos(lbl, x, y);
    lv_obj_set_width(lbl, w);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(lbl, align, 0);
    return lbl;
}

/* 文字下方 UI_OK 绿色选中条（当前源/类标记；用户定案 2026-11-05）。
 * 条区=项底独立槽（2026-11-05 二次整改：内容区/条区分离，每行等高平衡，
 * 绿条不侵入条目内容空间）——y=槽顶。
 * 条高 4px（2026-11-08 用户反馈「绿条只显示一半高」：3px 在非整数缩放/边界裁剪
 * 下易丢行显半截；4px 贴底丢 1 行仍显 3px） */
static lv_obj_t *npCurBar(lv_obj_t *parent, int32_t w, int32_t y)
{
    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_set_pos(bar, 0, y);
    lv_obj_set_size(bar, w, 4);
    npBase(bar);
    lv_obj_set_style_bg_color(bar, lv_color_hex(UI_OK), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(bar, 1, 0);
    return bar;
}

/* 预览源==实际当前源时，正在播类反查视图 idx（右列绿条判据）；否则 -1 不标 */
static int curViewIdx(void)
{
    if (s_prevSrc != netradio_get_src()) return -1;
    int cur = netradio_cur_cat();
    int n = netradio_src_cat_count(s_prevSrc);
    for (int i = 0; i < n; i++)
        if (netradio_src_cat_at(s_prevSrc, i) == cur) return i;
    return -1;
}

/* ===== 渲染（rebind 零对象删建） ===== */
static void repaintSrc(void)
{
    uint8_t curSrc = netradio_get_src();
    for (uint8_t i = 0; i < NSRC_N; i++)
    {
        uint8_t src = SRC_ORDER[i]; /* 槽位=显示序（本地→QTFM→订阅，用户定案） */
        bool focus = (src == s_prevSrc);
        bool cur = (src == curSrc);
        lv_obj_set_style_bg_color(s_chip[i], lv_color_hex(uiSelRowBg()), 0);
        lv_obj_set_style_bg_opa(s_chip[i], focus ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(s_chip[i], focus ? 0 : 1, 0);
        lv_obj_set_style_border_color(s_chip[i], lv_color_hex(uiHexPanelHi()), 0);
        lv_obj_set_style_text_color(s_chipLbl[i],
                                    lv_color_hex(focus ? uiSelRowFg() : uiHexFg()), 0);
        char nm[12];
        snprintf(nm, sizeof(nm), "%s", SRC_NAME[src]);
        lv_label_set_text(s_chipLbl[i], nm);
        if (cur) /* 绿条恒显=正在播项目的标记（不随焦点移动） */
            lv_obj_remove_flag(s_chipBar[i], LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_add_flag(s_chipBar[i], LV_OBJ_FLAG_HIDDEN);
    }
}

/* 右列窗口跟随：焦点恒钉 r=1（第二行），滚一格整窗平移一行、双向跟随
 * （bandlist 同款手感）。
 * 【实测 2026-11-05】初版只写上跟随（win<=focus-1），焦点越过窗底（第 6 项起）
 * 窗口原地不动=用户复现的「列表不跟着焦点」根因——改为窗口恒=focus-1 钳边界 */
static void clampWin(int n)
{
    if (s_catFocus < 0) s_catFocus = 0;
    if (s_catFocus >= n) s_catFocus = n - 1;
    s_catWin = s_catFocus - 1; /* 焦点钉 r=1（focus=0 时=-1→下方钳 0=钉顶） */
    if (s_catWin > n - NP_ROWS) s_catWin = n - NP_ROWS;
    if (s_catWin < 0) s_catWin = 0;
}

static void repaintCats(void)
{
    int base = catBase(s_prevSrc);
    int cnt = netradio_src_cat_count(s_prevSrc); /* 预览源名由左列反白表达，标题条冗余已删（用户定案） */
    int n = base + cnt;
    if (n <= 0)
    {
        for (int r = 0; r < NP_ROWS; r++)
            lv_obj_add_flag(s_rows[r], LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(s_empty, s_prevSrc == NSRC_PODCAST ? "未刷新" : "空目录");
        lv_obj_remove_flag(s_empty, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_sbar, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    /* 有刷新行但无分类：仍显示第 0 行，空态提示下移一行 */
    if (cnt == 0)
    {
        lv_label_set_text(s_empty, s_prevSrc == NSRC_PODCAST ? "未刷新" : "未配置");
        lv_obj_remove_flag(s_empty, LV_OBJ_FLAG_HIDDEN);
    }
    else
        lv_obj_add_flag(s_empty, LV_OBJ_FLAG_HIDDEN);
    clampWin(n);
    int curVi = curViewIdx();
    for (int r = 0; r < NP_ROWS; r++)
    {
        int vi = s_catWin + r;
        if (vi >= n)
        {
            lv_obj_add_flag(s_rows[r], LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_remove_flag(s_rows[r], LV_OBJ_FLAG_HIDDEN);
        bool isRefresh = (base && vi == 0);
        int cat = isRefresh ? -1 : netradio_src_cat_at(s_prevSrc, vi - base);
        bool focus = (s_zone == 1 && vi == s_catFocus);
        uint32_t fg = focus ? uiSelRowFg() : uiHexFg();
        lv_obj_set_style_bg_color(s_rows[r], lv_color_hex(uiSelRowBg()), 0);
        lv_obj_set_style_bg_opa(s_rows[r], focus ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(s_rowLbl[r], lv_color_hex(fg), 0);
        char nm[20];
        if (isRefresh)
            snprintf(nm, sizeof(nm), "%s", "刷新");
        else
            netSrcUtf8Truncate(netradio_cat_name(cat), nm, sizeof(nm), 4);
        lv_label_set_text(s_rowLbl[r], nm);
        if (isRefresh)
        {
            /* 刷新行：左图标（循环箭头）+ 右 chevron（可点按暗示）；无台数 */
            lv_obj_remove_flag(s_rowIco[r], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_text_color(s_rowIco[r],
                                        lv_color_hex(focus ? fg : uiHexBrand()), 0);
            lv_obj_set_x(s_rowLbl[r], 31); /* 图标右缘 23 + 8px 留白（用户反馈太挤） */
            lv_obj_set_style_text_font(s_rowCnt[r], &lv_font_montserrat_16, 0);
            lv_obj_set_width(s_rowCnt[r], 18);
            lv_obj_set_x(s_rowCnt[r], NP_CAT_W - 18);
            lv_obj_set_y(s_rowCnt[r], (NP_ROW_H - 4 - NP_LH_SYM16) / 2);
            lv_label_set_text(s_rowCnt[r], LV_SYMBOL_RIGHT);
            lv_obj_set_style_text_color(s_rowCnt[r],
                                        lv_color_hex(focus ? fg : uiHexBrandDim()), 0);
        }
        else
        {
            lv_obj_add_flag(s_rowIco[r], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_x(s_rowLbl[r], 8);
            lv_obj_set_style_text_font(s_rowCnt[r], &lv_font_montserrat_10, 0);
            lv_obj_set_width(s_rowCnt[r], 24);
            lv_obj_set_x(s_rowCnt[r], NP_CAT_W - 30);
            lv_obj_set_y(s_rowCnt[r], (NP_ROW_H - 4 - NP_LH_NUM10) / 2);
            char cntTxt[8] = {0};
            snprintf(cntTxt, sizeof(cntTxt), "%d", netradio_station_count(cat));
            lv_label_set_text(s_rowCnt[r], cntTxt);
            lv_obj_set_style_text_color(s_rowCnt[r],
                                        lv_color_hex(focus ? fg : uiHexFg2()), 0);
        }
        if (!isRefresh && curVi >= 0 && curVi == vi - base) /* 绿条=正在播分类 */
            lv_obj_remove_flag(s_rowBar[r], LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_add_flag(s_rowBar[r], LV_OBJ_FLAG_HIDDEN);
    }
    /* 滚动指示条窗位（N>行数才显示；thumb 高=行数占比、y=窗口首占比，最小 16px 可见） */
    int trackH = NP_ROWS * NP_ROW_H;
    if (n > NP_ROWS)
    {
        int thumbH = trackH * NP_ROWS / n;
        if (thumbH < 16) thumbH = 16;
        int thumbY = trackH * s_catWin / n;
        if (thumbY + thumbH > trackH) thumbY = trackH - thumbH;
        lv_obj_set_height(s_sbar, thumbH);
        lv_obj_set_y(s_sbar, thumbY);
        lv_obj_remove_flag(s_sbar, LV_OBJ_FLAG_HIDDEN);
    }
    else
        lv_obj_add_flag(s_sbar, LV_OBJ_FLAG_HIDDEN);
}

/* ===== 生命周期 ===== */
static void pickerTeardown(void)
{
    s_layer = NULL;
    for (int i = 0; i < NSRC_N; i++)
    {
        s_chip[i] = NULL;
        s_chipLbl[i] = NULL;
        s_chipBar[i] = NULL;
    }
    for (int r = 0; r < NP_ROWS; r++)
    {
        s_rows[r] = NULL;
        s_rowIco[r] = NULL;
        s_rowLbl[r] = NULL;
        s_rowCnt[r] = NULL;
        s_rowBar[r] = NULL;
    }
    s_empty = NULL;
    s_sbar = NULL;
}

static void pickerDeleteCb(lv_event_t *e)
{
    (void)e;
    pickerTeardown(); /* 层析构兜底（防悬空静态指针） */
    if (s_autoTmr) /* 残留 timer 兜删（层被外部删除而 timer 仍在的防死循环，bandlist 同款） */
    {
        lv_timer_del(s_autoTmr);
        s_autoTmr = NULL;
    }
    s_commit = NULL;
}

static void pickerGoWatch(const AppPage *next)
{
    (void)next;
    if (!s_layer) return; /* go_watch 单槽纪律：层空 no-op（陈旧注册无害） */
    netSrcPicker_close(); /* 切页无条件收盘（§17.22 P0-2） */
}

static void autoCb(lv_timer_t *t)
{
    (void)t;
    s_autoTmr = NULL; /* repeat_count=1 回调后自删——指针先摘防 teardown 二次删 */
    netSrcPicker_close(); /* 超时=取消零副作用；页面态由 refreshTimerCb 滞留清理归位 */
}

void netSrcPicker_close(void)
{
    if (s_autoTmr)
    {
        lv_timer_del(s_autoTmr);
        s_autoTmr = NULL;
    }
    if (s_layer)
    {
        lv_obj_t *lyr = s_layer;
        s_layer = NULL; /* 先摘防 DELETE 回调内递归 teardown 二次清 */
        pickerTeardown();
        s_commit = NULL;
        lv_obj_delete(lyr);
    }
    s_commit = NULL;
}

bool netSrcPicker_isOpen(void) { return s_layer != NULL; }

bool netSrcPicker_open(bool fromPlay, const int8_t lastVi[3], NetSrcPickCommitFn onCommit)
{
    if (s_layer) return true; /* 已开幂等（调用方不应重复 open，防御） */
    (void)fromPlay;
#ifdef SIM_BUILD
    if (s_simBlocked)
        return false;
#else
    uint32_t freeKb = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024;
    uint32_t psFreeKb = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024;
    if (freeKb < NP_GATE_FREE_KB && psFreeKb < NP_GATE_PS_KB)
    {
        fprintf(stderr, "[npick] gate blocked free=%u psFree=%u\n", freeKb, psFreeKb);
        return false;
    }
#endif
    for (uint8_t i = 0; i < NSRC_N; i++)
        s_lastVi[i] = lastVi[i];
    s_commit = onCommit;
    s_prevSrc = netradio_get_src();
    if (!netSrcValid(s_prevSrc)) s_prevSrc = NSRC_RADIO;
    s_zone = 1; /* 呼出即右列焦点（用户定案 2026-11-05：旋转=直接滚动分类，选中行/滚动条
                 * 立即可见；切源=顶行上旋回左列的低频路径） */
    s_catFocus = (s_lastVi[s_prevSrc] >= 0) ? s_lastVi[s_prevSrc] + catBase(s_prevSrc) : 0;
    s_catWin = 0;

#ifdef ARDUINO
    uiHeapWinOpen(); /* 创建窗：对象树临时全落 PSRAM（§17.21；直线段内无早退；sim 无此机制） */
#endif
    s_layer = lv_obj_create(lv_layer_top());
    if (s_layer)
    {
        lv_obj_set_pos(s_layer, 0, 0);
        lv_obj_set_size(s_layer, 320, 170);
        lv_obj_set_style_bg_opa(s_layer, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(s_layer, 0, 0);
        lv_obj_set_style_pad_all(s_layer, 0, 0);
        lv_obj_remove_flag(s_layer, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(s_layer, LV_OBJ_FLAG_CLICKABLE);

        /* 右缘面板（不透明；禁 transform/位图/动画——40KB 中间层禁令）
         * 2026-11-11：6px 圆角 + 1px 暗品牌色边框 + 3px 内衬（=网收长按菜单同款；
         * 内衬保证源胶囊/分类行不盖住圆角边框），面板四周 2px 出水让屏缘角可见 */
        lv_obj_t *panel = lv_obj_create(s_layer);
        lv_obj_set_pos(panel, NP_X, NP_PANEL_Y);
        lv_obj_set_size(panel, NP_W, NP_PANEL_H);
        lv_obj_set_style_bg_color(panel, lv_color_hex(uiHexPanel()), 0);
        lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(panel, 1, 0);
        lv_obj_set_style_border_color(panel, lv_color_hex(uiHexBrandDim()), 0);
        lv_obj_set_style_radius(panel, 6, 0);
        lv_obj_set_style_pad_all(panel, NP_PAD, 0);
        lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(panel, LV_OBJ_FLAG_CLICKABLE);

        for (uint8_t i = 0; i < NSRC_N; i++)
        {
            s_chip[i] = lv_obj_create(panel);
            lv_obj_set_pos(s_chip[i], 0, NP_SRC_Y0 + i * NP_SRC_STEP);
            lv_obj_set_size(s_chip[i], NP_SRC_W, NP_SRC_H);
            npBase(s_chip[i]);
            lv_obj_set_style_radius(s_chip[i], UI_RADIUS_ROW, 0);
            s_chipLbl[i] = npLabel(s_chip[i], 0, (NP_SRC_H - 4 - NP_LH_CN16) / 2, NP_SRC_W,
                                   uiFontSmall(), uiHexFg(), LV_TEXT_ALIGN_CENTER);
            s_chipBar[i] = npCurBar(s_chip[i], NP_SRC_W, NP_SRC_H - 4); /* 贴底 4px 条（y=48..52） */
            lv_obj_add_flag(s_chipBar[i], LV_OBJ_FLAG_HIDDEN);
        }
        /* 中缝 */
        lv_obj_t *gap = lv_obj_create(panel);
        lv_obj_set_pos(gap, NP_SRC_W, 0);
        lv_obj_set_size(gap, 1, NP_CONTENT_H);
        npBase(gap);
        lv_obj_set_style_bg_color(gap, lv_color_hex(uiHexPanelHi()), 0);
        lv_obj_set_style_bg_opa(gap, LV_OPA_COVER, 0);
        /* 右分类列 5 行（贴顶；预览源名由左列反白表达，标题条已删——用户定案 2026-11-05） */
        for (int r = 0; r < NP_ROWS; r++)
        {
            s_rows[r] = lv_obj_create(panel);
            lv_obj_set_pos(s_rows[r], NP_CAT_X, r * NP_ROW_H);
            lv_obj_set_size(s_rows[r], NP_CAT_W, NP_ROW_H);
            npBase(s_rows[r]);
            /* 刷新行图标（U+F021 循环箭头；montserrat 16 含符号区，cn_16 不含）：
             * 用户反馈「看不出刷新行可点按」——图标 + 右侧「点按」提示双强化 */
            s_rowIco[r] = npLabel(s_rows[r], 7, (NP_ROW_H - 4 - NP_LH_SYM16) / 2, 16,
                                  &lv_font_montserrat_16, uiHexBrand(), LV_TEXT_ALIGN_CENTER);
            lv_label_set_text(s_rowIco[r], LV_SYMBOL_REFRESH);
            lv_obj_add_flag(s_rowIco[r], LV_OBJ_FLAG_HIDDEN);
            s_rowLbl[r] = npLabel(s_rows[r], 8, (NP_ROW_H - 4 - NP_LH_CN16) / 2, NP_CAT_W - 34,
                                  uiFontSmall(), uiHexFg(), LV_TEXT_ALIGN_LEFT);
            s_rowCnt[r] = npLabel(s_rows[r], NP_CAT_W - 30, (NP_ROW_H - 4 - NP_LH_NUM10) / 2, 24,
                                  &lv_font_montserrat_10, uiHexFg2(), LV_TEXT_ALIGN_RIGHT);
            s_rowBar[r] = npCurBar(s_rows[r], NP_CAT_W, NP_ROW_H - 4); /* 贴底 4px 条（y=26..30） */
            lv_obj_add_flag(s_rowBar[r], LV_OBJ_FLAG_HIDDEN);
        }
        /* 未同步空态行 */
        s_empty = npLabel(panel, NP_CAT_X, 60, NP_CAT_W, uiFontSmall(),
                          uiHexFg2(), LV_TEXT_ALIGN_CENTER);
        lv_label_set_text(s_empty, "未同步");
        lv_obj_add_flag(s_empty, LV_OBJ_FLAG_HIDDEN);
        /* 右列滚动指示条 thumb（贴面板右缘；N>行数才显示，repaintCats 更新窗位） */
        s_sbar = lv_obj_create(panel);
        lv_obj_set_pos(s_sbar, NP_CONTENT_W - NP_SBAR_W, 0);
        lv_obj_set_size(s_sbar, NP_SBAR_W, NP_ROWS * NP_ROW_H);
        npBase(s_sbar);
        lv_obj_set_style_bg_color(s_sbar, lv_color_hex(uiHexBrandDim()), 0);
        lv_obj_set_style_bg_opa(s_sbar, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(s_sbar, 1, 0);
        lv_obj_add_flag(s_sbar, LV_OBJ_FLAG_HIDDEN);

        lv_obj_add_event_cb(s_layer, pickerDeleteCb, LV_EVENT_DELETE, NULL);
    }
#ifdef ARDUINO
    uiHeapWinClose(); /* 创建完立即归还（直线段纪律） */
#endif
    if (!s_layer)
        return false;

    app_ui_set_go_watch(pickerGoWatch);
    s_autoTmr = lv_timer_create(autoCb, NP_AUTOCLOSE_MS, NULL);
    lv_timer_set_repeat_count(s_autoTmr, 1);
    repaintSrc();
    repaintCats();
    fprintf(stderr, "[npick] open prev=%u focus=%d\n", (unsigned)s_prevSrc, s_catFocus);
    fflush(stderr);
    return true;
}

void netSrcPicker_onEvent(int evIn, int steps)
{
    if (!s_layer) return;
    DialEvent ev = (DialEvent)evIn;
    if (ev == DIAL_UP || ev == DIAL_DOWN) /* 按住旋转（HOLD_*）弹层内屏蔽防误触（方案 §3.1） */
    {
        bool fwd = (steps > 0);
        if (s_zone == 0)
        {
            uint8_t oi = srcOrderIdx(s_prevSrc); /* 旋转沿显示序循环（本地→QTFM→订阅） */
            s_prevSrc = SRC_ORDER[(oi + (fwd ? 1 : NSRC_N - 1)) % NSRC_N];
            s_catFocus = (s_lastVi[s_prevSrc] >= 0) ? s_lastVi[s_prevSrc] + catBase(s_prevSrc) : 0;
            s_catWin = 0;
        }
        else
        {
            int n = netradio_src_cat_count(s_prevSrc) + catBase(s_prevSrc);
            /* 双向回绕（用户定案 2026-11-08：顶项上旋回队尾/尾项下旋回第 1；
             * 原「顶行上旋回左列」切源入口删除——切源唯一入口=长按回退，口径统一） */
            if (n > 0)
            {
                if (fwd)
                    s_catFocus = (s_catFocus + 1 >= n) ? 0 : s_catFocus + 1;
                else
                    s_catFocus = (s_catFocus - 1 < 0) ? n - 1 : s_catFocus - 1;
            }
        }
        if (s_autoTmr)
            lv_timer_reset(s_autoTmr); /* 转动重置 5s（bandlist 同款） */
        repaintSrc();
        repaintCats();
    }
    else if (ev == DIAL_CLICK)
    {
        if (s_zone == 0)
        {
            int base = catBase(s_prevSrc);
            int cnt = netradio_src_cat_count(s_prevSrc);
            if (cnt == 1 && base == 0)
            { /* 单类源直落（方案 §3.2：省一次空层级） */
                NetSrcPickCommitFn cb = s_commit;
                netSrcPicker_close(); /* 先关层再 commit（bandlist 同序） */
                if (cb) cb(s_prevSrc, 0);
                return;
            }
            if (cnt + base > 0)
            {
                s_zone = 1; /* 确认源→焦点进右列（订阅/播客含刷新行；空态也可刷新） */
                if (s_autoTmr)
                    lv_timer_reset(s_autoTmr);
                repaintCats();
            }
        }
        else
        {
            int base = catBase(s_prevSrc);
            int n = netradio_src_cat_count(s_prevSrc) + base;
            int vi = s_catFocus;
            if (vi < 0 || vi >= n) vi = 0;
            NetSrcPickCommitFn cb = s_commit;
            int outVi = (base && vi == 0) ? -1 : vi - base; /* -1=刷新当前源 */
            netSrcPicker_close(); /* 先关层再 commit（bandlist 同序） */
            if (cb) cb(s_prevSrc, outVi);
            return;
        }
    }
    else if (ev == DIAL_DOUBLE_CLICK)
    {
        netSrcPicker_close(); /* 取消：零副作用（源未切流未断 NVS 未写） */
    }
    else if (ev == DIAL_LONG_PRESS)
    {
        /* 长按=层级回退（用户定案 2026-11-08）：分类→源→关闭（Android 返回键直觉） */
        if (s_zone == 1)
        {
            s_zone = 0; /* 焦点回播放源列（不关层） */
            if (s_autoTmr)
                lv_timer_reset(s_autoTmr);
            repaintSrc();
            repaintCats();
        }
        else
            netSrcPicker_close(); /* 源列长按=关闭 */
    }
}

/**
 * @file RadioUiMenu.cpp
 * @brief 全功能菜单（交互方案 v2 §3+§32+ETM 恢复：一级 21 项+二级动态列表，5 行窗口滚动）
 *
 * 交互（方案 §3.2）：旋转/HOLD=移动选中；短按=进入/确认/执行；长按=整层关闭；
 * 二级首行「< 返回」；列表选择类选中即生效回一级；执行型按各自语义。
 * 视觉：沿用青色实心圆角面板+黑字条目，选中行深蓝底白字（v19 校准样式）。
 */
#include "UiFont.h" /* uiFontSmall：密排豁免页恒 14 */
#include "RadioUiPriv.h"
#include "UiTheme.h"
#include "RadioUI.h" /* uiFreqFontApply（v2.17b 频率字体切换） */
#include "AppUI.h" /* app_ui_go_home */
#include "FavStore.h" /* 收藏去重查询/删（收藏功能补全方案 §2.1） */
#include "FavUI.h"    /* favUiAddRadio（复用添加命名链） */
#include <cstdio>
#include <cstdlib>
#include <cstring> /* §25 memset（s_subSlot 重置） */

LV_FONT_DECLARE(font_heart_24); /* 收藏心形（U+F004 单字形 24px；同族 font_heart_48 先例） */
LV_FONT_DECLARE(font_heart_18); /* 值列心形（18px；二轮优化：值列弃汉字改心形符号） */

/* ===== 一级菜单项 21 项（§36 插「算法」位 11；ETM 扫频恢复插位 17=频谱后（用户定案）；
 * 菜单排序方案 v1.1 §U6 顺序：调谐组→信号组→模式/波段→阈值→外观→工具页；
 * 音量/电台/后台/收藏/主页五位与自由值基线一致） =====
 * 自由值方案 §4.1：MI_LIGHT 删除（亮度入口收归设置页）；§32：MI_FONT/MI_VIEW/MI_SCALE
 * 一级直切（原「其他」SK_FX 二级退役）。位序依赖面=MI_ICONS 下标数组+外部旋格步数
 * （sim/钩子），switch 按名引用免疫位序 */
enum MenuId
{
    MI_VOL = 0, MI_STATION, MI_STEP, MI_BW, MI_GAIN,
    MI_DEN, MI_SQUELCH, MI_BFO, MI_MOD, MI_BAND, MI_SEEKTHR, MI_SEEKALGO,
    MI_FONT, MI_VIEW, MI_SCALE, MI_FIELD, MI_SPEC, MI_ETM, MI_BGPLAY, MI_FAV, MI_HOME, MI_N
};

/* ===== 二级列表类别 =====
 * 自由值方案 §3.4：SK_DEN/SK_SQUELCH 二级随「一级直进 ADJ 弹窗」退役；SK_LIGHT 随亮度入口删除；
 * v1.2 用户迭代：SK_GAIN 亦退役——增益=AGC 与手动 ATT 互斥单值，一级直进弹窗（同降噪/静噪） */
enum SubKind
{
    SK_NONE = 0, SK_STATION, SK_STEP, SK_BW,
    SK_SEEKTHR, SK_MOD
};/* §32：SK_FX 随「其他」二级退役（三项上移一级直切） */

/* ===== 几何常量（v2.2 菜单；renderRows 滚动条计算前移至此） ===== */
#define MENU_ROW_H 25
#define MENU_ROW_STEP 26
#define MENU_PANEL_W 196

/* ===== 运行态 ===== */
static lv_obj_t *menuPanel;
static lv_obj_t *menuRow[5];
static lv_obj_t *menuLbl[5];
static lv_obj_t *menuIcon[5]; /* 行图标（v2.2 需求 4；仅一级配图标，二级留空位对齐） */
static lv_obj_t *sbTrack, *sbThumb; /* 竖向滚动条（v2.4 反馈 2：主/二级菜单显示窗口位置） */
static lv_obj_t *menuValLbl[5];     /* 行当前值（v2.8 反馈 1：montserrat_14 小字居右） */
static uint32_t s_menuIdleAt = 0;   /* 菜单闲置计时（v2.8 反馈 3：5s 无操作整层关闭） */
#define MENU_IDLE_MS 5000

/* 一级图标（LVGL 内置 symbol，互审实测存在于 9.6；symbol 在 0xF000 私有区，
 * 必须挂内置 montserrat_24——font_cn_* 无该区字形，混用渲染空白） */
static const char *MI_ICONS[] = { /* 与 MenuId 严格同序（菜单排序方案 v1.1 §U6） */
    LV_SYMBOL_VOLUME_MAX, /* 音量 */
    LV_SYMBOL_LIST,       /* 电台 */
    LV_SYMBOL_PLUS,       /* 步进 */
    LV_SYMBOL_BARS,       /* 带宽 */
    LV_SYMBOL_UP,         /* 增益 */
    LV_SYMBOL_VOLUME_MID, /* 降噪 */
    LV_SYMBOL_MUTE,       /* 静噪 */
    LV_SYMBOL_CHARGE,     /* 拍频 */
    LV_SYMBOL_SETTINGS,   /* 模式 */
    LV_SYMBOL_AUDIO,      /* 波段 */
    LV_SYMBOL_TINT,       /* 搜台阈值（灵敏度/强度意象；六项优化方案 §A） */
    LV_SYMBOL_SHUFFLE,    /* 算法（「换一套算法」意象；§36。0xF074 在 9.6 内置 63 symbol
                           * 集且未被占用——SETTINGS=模式/AUDIO=波段/REFRESH=刻度均占） */
    LV_SYMBOL_EDIT,       /* 字体（书写意象；0xF304 cmap 有字形，互审核证） */
    LV_SYMBOL_VIDEO,      /* 界面（0xF008 有字形；GRID 不存在于 9.6 内置集，互审 P0-1） */
    LV_SYMBOL_REFRESH,    /* 刻度（原「其他」沿用） */
    LV_SYMBOL_BATTERY_2,  /* 场强（信号条意象；EYE_OPEN/CHARGE 已占用，附录 G.1） */
    LV_SYMBOL_IMAGE,      /* 频谱（瀑布意象；CHART 不在 9.6 内置集） */
    LV_SYMBOL_EYE_OPEN,   /* ETM（观察/发现电台意象；0xF06E 在 9.6 内置集且全仓无占用，
                           * 互审核证 lv_symbol_def.h:143+montserrat_24 有字形；恢复方案 D6） */
    LV_SYMBOL_PLAY,       /* 后台播放（v2.16§18） */
    "\xEF\x80\x84",       /* 收藏=heart U+F004（收藏功能补全 §2.4；UTF-8 EF 80 84，
                           * 挂 font_heart_24 专用字体——9.6 内置 63 symbol 无心形，
                           * montserrat 无该区字形混用渲染空白，renderRows 按行切字体） */
    LV_SYMBOL_HOME,       /* 返回主页 */
};
static_assert(sizeof(MI_ICONS) / sizeof(MI_ICONS[0]) == MI_N,
              "MI_ICONS 与 MenuId 失同步（收藏功能补全 §2.3：漏加项=renderRows 越界读）");
static int s_sel = 0;          /* 当前列表选中行 */
static int s_l1Sel = 0;        /* 一级菜单焦点（进二级前保存，返回时恢复——v2.6 反馈 2） */
static SubKind s_sub = SK_NONE;
static int s_rows = 0;         /* 当前列表条目数 */

/* 二级条目文本缓冲（lv_label_set_text 内部拷贝，无悬空；上限=3 固定+60 台——
 * §30.1 互审 P0-5 修正：原 22 差一，满载时越界写毁邻区；批2 60 槽随 RADIO_PRESET_N） */
#define SUB_ROWS_MAX (3 + RADIO_PRESET_N)
/* 批3-A #4（互审 P1-2/P1-5/P1-6）：三缓冲 BSS→PSRAM 单块（SubBuf 2331B；LVGL 单线程
 * buildSub 首调懒分配；SIM_BUILD 无 heap_caps 走 calloc——RadioUiWheel ARDUINO 分支先例；
 * struct 内数组成员保 sizeof 行语义（19 处 sizeof 消费点零改动）；分配失败 buildSub
 * 返回 false 收口（s_sub=SK_NONE+s_rows=0），防 NULL 写 */
struct SubBuf
{
    char text[SUB_ROWS_MAX][24];
    char val[SUB_ROWS_MAX][12];
    uint8_t slot[SUB_ROWS_MAX];
};
#ifdef ARDUINO
#include <esp_heap_caps.h>
static SubBuf *subBufAlloc(void)
{
    SubBuf *b = (SubBuf *)heap_caps_calloc(1, sizeof(SubBuf), MALLOC_CAP_SPIRAM);
    if (!b)
        b = (SubBuf *)calloc(1, sizeof(SubBuf));
    return b;
}
#else
static SubBuf *subBufAlloc(void) { return (SubBuf *)calloc(1, sizeof(SubBuf)); }
#endif
static SubBuf *s_subBuf = NULL;
#define s_subText (s_subBuf->text)
#define s_subVal (s_subBuf->val)
#define s_subSlot (s_subBuf->slot)
static bool s_delPend = false;   /* §25.6：删除确认态（行文本已覆盖为「删除 电台N？」） */
static int s_delPendRow = -1;    /* 确认态行号 */
static bool s_clearPend = false; /* 「全部删除」两段确认态（互审 3-7 对称防误删） */
static bool s_adjFromSub = false; /* ADJ 弹窗来源=二级列表（SK_SEEKTHR 行）：确认回二级；开弹窗置位/确认或整层关闭清位（弹窗值错位修复 §4） */

/* 供 uiAdjConfirm 消费：读后清位（一次性语义） */
bool uiMenuAdjFromSubTake(void)
{
    bool v = s_adjFromSub;
    s_adjFromSub = false;
    return v;
}

void uiMenuAdjFromSubClear(void)
{
    s_adjFromSub = false;
}
static uint16_t s_lastPresetVer = 0; /* §25：预置版本驱动列表重建（互审 P0-2） */
static bool s_delToastPend = false;  /* 删除命令已发，等 ver 变化兑现「已删除」toast */

/* 前置 */
static void backToL1(void);

/* ===== 二级列表构建：填 s_subText / s_rows（首行=返回；当前值行尾 " *"） =====
 * 批3-A #4（互审 P1-6）：返回 bool——缓冲分配失败时收口（s_sub=SK_NONE+s_rows=0），
 * 调用方（enterSub）不切 UST_SUB；重建点失败=空列表渲染（renderRows 对 s_rows==0 安全）
 * +ver 拍自然重试（LVGL 单线程无风暴）。 */
static bool buildSub(SubKind kind)
{
    if (!s_subBuf)
    {
        s_subBuf = subBufAlloc();
        if (!s_subBuf)
        {
            s_sub = SK_NONE;
            s_rows = 0;
            return false;
        }
    }
    s_sub = kind;
    RadioStatus st;
    radio_get_status(&st);
    int n = 0;
    memset(s_subSlot, 0, sizeof(s_subSlot)); /* §25：行→槽映射随构建重置 */
    memset(s_subVal, 0, sizeof(s_subVal));   /* §30.1：值列全量重置（防跨次重建残留旧频率渗入其他二级） */
    snprintf(s_subText[n++], sizeof(s_subText[0]), "返回"); /* v2.5：文字只写「返回」（不含 "<"，用户明确） */
    switch (kind)
    {
    case SK_STATION:
    {
        snprintf(s_subText[n++], sizeof(s_subText[0]), "自动搜索存台");
        snprintf(s_subText[n++], sizeof(s_subText[0]), "全部删除");
        uint32_t pf[RADIO_PRESET_N];
        radio_get_presets(st.band, pf); /* 批2（互审 C-P1-4）：单锁批读（原 60 槽逐槽取锁×2） */
        for (int p = 1; p <= RADIO_PRESET_N; p++)
        {
            uint32_t f = pf[p - 1];
            if (f == 0)
                continue;
            if (n >= SUB_ROWS_MAX) break; /* §30.1 互审 P0-5 护栏（SUB_ROWS_MAX=63≥3+60） */
            /* §30.1：行文字只留「电台N」（cn_24 大字），频率改值列小字
             * （视觉语言同一级菜单条目+值列；用户需求①）。s_subSlot[n]=槽号快照 */
            uint32_t di, df;
            int fd;
            radioFreqToDisplay(st.mod, f, di, df, fd);
            snprintf(s_subText[n], sizeof(s_subText[0]), "电台%d", p);
            if (fd == 0) /* AM/SSB：整数 kHz（fd 恒 0/2；三位小数为 radioFreqToDisplay 永不返回的历史死分支，§30.1 P2 注释修正） */
                snprintf(s_subVal[n], sizeof(s_subVal[0]), "%luk", (unsigned long)di);
            else
                snprintf(s_subVal[n], sizeof(s_subVal[0]), "%lu.%02luM", (unsigned long)di, (unsigned long)df);
            s_subSlot[n] = (uint8_t)p;
            n++;
        }
        break;
    }
    case SK_STEP:
    {
        const RadioBandInfo &b = RADIO_BANDS[st.band];
        for (int i = 0; i < radioStepCount(b); i++)
        {
            int len = snprintf(s_subText[n], sizeof(s_subText[0]), "%uk", b.steps[i]);
            if (b.steps[i] == st.stepKhz && len > 0)
                snprintf(s_subText[n] + len, sizeof(s_subText[0]) - len, " *");
            n++;
        }
        break;
    }
    case SK_BW:
    {
        int cnt = 0;
        const RadioBwOption *t = radioBwTable(st.mod, cnt);
        for (int i = 0; i < cnt; i++)
        {
            int len = snprintf(s_subText[n], sizeof(s_subText[0]), "%s", t[i].label);
            if (i == st.bwIdx && len > 0)
                snprintf(s_subText[n] + len, sizeof(s_subText[0]) - len, " *");
            n++;
        }
        break;
    }
    case SK_SEEKTHR: /* 首行「返回」已由公共序写出（六项优化方案 §A）；值列拆 s_subVal
                     * 居右小字（与一级菜单同格式，用户反馈 2026-10-12） */
    {
        static const char *L[4] = {"FM RSSI", "FM SNR", "AM RSSI", "AM SNR"};
        for (int i = 0; i < 4; i++)
        {
            snprintf(s_subText[n], sizeof(s_subText[0]), "%s", L[i]);
            snprintf(s_subVal[n], sizeof(s_subVal[0]), "%u", st.seekThr[i]);
            n++;
        }
        break;
    }
    case SK_MOD:
    {
        static const char *MODN[MOD_COUNT] = {"FM", "AM", "LSB", "USB"};
        for (int i = 0; i < MOD_COUNT; i++)
        {
            int len = snprintf(s_subText[n], sizeof(s_subText[0]), "%s", MODN[i]);
            if (i == st.mod && len > 0)
                snprintf(s_subText[n] + len, sizeof(s_subText[0]) - len, " *");
            n++;
        }
        break;
    }
    default:
        break;
    }
    s_rows = n;
    return true;
}

/* ===== 一级菜单文本（动态值） ===== */
static const char *menuText(int idx)
{
    static char buf[24];
    RadioStatus st;
    radio_get_status(&st);
    switch (idx)
    {
    case MI_VOL: return "音量";
    case MI_STATION: return "电台"; /* 标题固定（值在右侧小字，v2.10 修正） */
    case MI_BAND: return "波段";
    case MI_STEP: return "步进";
    case MI_BW: return "带宽";
    case MI_GAIN: return "增益";
    case MI_DEN: return "降噪";
    case MI_SQUELCH: return "静噪";
    case MI_SEEKTHR: return "阈值";
    case MI_SEEKALGO: return "算法"; /* §36：搜台算法双引擎切换（用户定名） */
    case MI_BFO: return "拍频";
    case MI_MOD: return "模式";
    case MI_FIELD: return "场强";
    case MI_SPEC: return "频谱";
    case MI_ETM: return "ETM"; /* ETM 扫频（恢复方案 D1：用户定案纯 ASCII 命名，零字体新增） */
    case MI_FONT: return "字体"; /* §32：原「其他→频率字体」上移一级直切 */
    case MI_VIEW: return "界面"; /* §32：原「其他→简约界面」上移一级直切 */
    case MI_SCALE: return "刻度"; /* §32：原「其他」改名（菜单内只剩刻度动画） */
    case MI_BGPLAY: return "后台"; /* v2.16§18；用户改名（原「后台播放」） */
    case MI_FAV: return "收藏"; /* 收藏功能补全 §2.1：当前频率切换收藏 */
    case MI_HOME: return "主页"; /* v3：由「返回主页」改名（用户定稿，两台统一） */
    }
    return "?";
}

/* ===== 一级菜单当前值（v2.8 反馈 1：montserrat_14 小字、行内居右；全 ASCII） ===== */
static const char *menuValue(int idx)
{
    static char buf[16];
    RadioStatus st;
    radio_get_status(&st);
    switch (idx)
    {
    case MI_VOL: snprintf(buf, sizeof(buf), "%u", st.volume); return buf;
    case MI_STATION:
    {
        /* v2.10 真机修正：语义改为频率实时反查——当前频率恰为某已存台 → 电台N；否则 手动。
         * 不依赖 searchMode/presetIdx（菜单选台路径 searchMode 仍是手动，曾误显示"手动"）；
         * 手动调频偏离台频率后自动回"手动"。 */
        int match = 0;
        if (st.presetIdx >= 1 && radio_get_preset(st.band, st.presetIdx) == st.freqKhz)
            match = st.presetIdx;
        if (!match)
            match = radio_preset_find_by_freq(st.band, st.freqKhz); /* 批2：单锁反查（原 60 槽逐槽取锁/200ms） */
        if (match)
            snprintf(buf, sizeof(buf), "电台%u", (unsigned)match);
        else
            snprintf(buf, sizeof(buf), "手动");
        return buf;
    }
    case MI_BAND: return RADIO_BANDS[st.band].name;
    case MI_STEP: snprintf(buf, sizeof(buf), "%uk", st.stepKhz); return buf;
    case MI_BW:
    {
        int cnt = 0;
        const RadioBwOption *t = radioBwTable(st.mod, cnt);
        return (st.bwIdx < cnt) ? t[st.bwIdx].label : "AUTO";
    }
    case MI_GAIN: /* 自由值方案 §3.4：AGC 或手动指数短码 */
        if (st.gainAgc) return "AGC";
        snprintf(buf, sizeof(buf), "ATT%u", st.gainVal);
        return buf;
    case MI_DEN:
        if (st.denDb == 0) return "关";
        snprintf(buf, sizeof(buf), "%udB", st.denDb);
        return buf;
    case MI_SQUELCH:
        if (st.squelchDb == 0) return "关";
        snprintf(buf, sizeof(buf), "%udB", st.squelchDb);
        return buf;
    case MI_SEEKTHR:
        /* 值列宽度惯例 ≤「电台10」72px（字体方案 §4.3#4）：紧凑 FM/AM RSSI 概要，
         * SNR 全值在二级页（六项优化方案 §A） */
        snprintf(buf, sizeof(buf), "%u/%u", st.seekThr[0], st.seekThr[2]);
        return buf;
    case MI_SEEKALGO:
        /* §36：值列=偏好镜像（生效点=下一次起扫；SSB 域起扫被谓词强制自研） */
        return radio_seek_algo_get() == RADIO_SEEK_ALGO_LIB ? "官方" : "自研";
    case MI_BFO:
        if (st.bfoHz < 0)
            snprintf(buf, sizeof(buf), "-%u.%luk", (unsigned)(-st.bfoHz / 1000), (unsigned long)(-st.bfoHz % 1000 / 100));
        else
            snprintf(buf, sizeof(buf), "+%u.%luk", (unsigned)(st.bfoHz / 1000), (unsigned long)(st.bfoHz % 1000 / 100));
        return buf;
    case MI_MOD:
    {
        static const char *MODN[MOD_COUNT] = {"FM", "AM", "LSB", "USB"};
        return MODN[st.mod % MOD_COUNT];
    }
    case MI_FIELD:
    case MI_SPEC: return ""; /* 功能入口项无状态值（附录 G；此前落兜底显示"?"——真机菜单"乱"主因之一） */
    case MI_ETM:
    {
        /* ETM 值列=上次结果条数（恢复方案 §4.3；「扫中」死态不设——扫描期间层内，
         * 菜单不可达，互审 P2-5） */
        int n = radio_etm_count();
        if (n <= 0) return "";
        snprintf(buf, sizeof(buf), "%d台", n);
        return buf;
    }
    case MI_FONT: return uiFreqFont() ? "数码" : "普通"; /* §32：0=普通(经典自绘)/非0=数码；值列即反馈 */
    case MI_VIEW: return uiSimpleView() ? "简约" : "完整"; /* §32：0=完整/1=简约 */
    case MI_SCALE: return uiScaleGetFx() == 0 ? "效果1" : "效果2"; /* 值列=当前动效（用户指认） */
    case MI_BGPLAY: return radio_bg_play_get() ? "开" : "关"; /* v2.16§18 值列=开关态（合流时被覆盖丢失） */
    case MI_FAV: /* 收藏功能补全 §2.1+二轮优化：值列=心形符号（已收藏显心/未收藏空白，
                  * 弃汉字「已收藏/未收藏」——用户 2026-10-18 定案）；字体随 renderRows 按行切 */
        return favStoreHasRadio(st.band, st.freqKhz) ? "\xEF\x80\x84" : "";
    case MI_HOME: return ""; /* 纯动作项无值（此前重复显示"主页"） */
    }
    return "?";
}

/* ===== 渲染（5 行窗口，选中行居中跟随；滚动条随窗口刷新） ===== */
static void renderRows(void)
{
    int win = 0;
    if (s_rows > 5)
    {
        win = s_sel - 2;
        if (win < 0) win = 0;
        if (win > s_rows - 5) win = s_rows - 5;
    }
    /* 竖向滚动条（v2.4 反馈 2）：thumb 高=窗口占比，y=窗口偏移占比；条目≤窗口时整条 */
    if (sbThumb)
    {
        const int trackH = MENU_ROW_STEP * 5;
        int th = trackH;
        int ty = 0;
        if (s_rows > 5)
        {
            th = trackH * 5 / s_rows;
            if (th < 12) th = 12;
            ty = (trackH - th) * win / (s_rows - 5);
        }
        lv_obj_set_size(sbThumb, 3, th);
        lv_obj_set_pos(sbThumb, 0, ty);
    }
    for (int r = 0; r < 5; r++)
    {
        int idx = win + r;
        if (idx >= s_rows) idx = -1;
        if (idx < 0)
        {
            lv_label_set_text(menuLbl[r], "");
            lv_label_set_text(menuIcon[r], "");
            lv_label_set_text(menuValLbl[r], "");
            lv_obj_set_style_bg_opa(menuRow[r], LV_OPA_TRANSP, 0);
            continue;
        }
        lv_label_set_text(menuLbl[r], (s_sub == SK_NONE) ? menuText(idx) : s_subText[idx]);
        bool sel = (idx == s_sel);
        lv_obj_set_style_bg_opa(menuRow[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        if (sel) lv_obj_set_style_bg_color(menuRow[r], lv_color_hex(uiSelRowBg()), 0);
        lv_obj_set_style_text_color(menuLbl[r], lv_color_hex(sel ? uiSelRowFg() : uiHexDim()), 0);
        /* 行值（v2.8：一级菜单值列居右小字；§30.1：二级电台行=s_subVal 频率小字，
         * 删除确认态行清空让确认文案独占视觉）。收藏行已收藏时按行切 font_heart_18
         * （二轮优化：值列心形符号；行标签五格复用，其余分支复位 cn_14） */
        if (s_sub == SK_NONE)
        {
            lv_label_set_text(menuValLbl[r], menuValue(idx));
            lv_obj_set_style_text_font(menuValLbl[r], idx == MI_FAV ? &font_heart_18 : uiFontSmall(), 0);
        }
        else if (s_delPend && idx == s_delPendRow)
        {
            lv_label_set_text(menuValLbl[r], "");
            lv_obj_set_style_text_font(menuValLbl[r], uiFontSmall(), 0);
        }
        else
        {
            lv_label_set_text(menuValLbl[r], s_subVal[idx]);
            lv_obj_set_style_text_font(menuValLbl[r], uiFontSmall(), 0);
        }
        /* §30.1 互审 P0-4：值列选中色联动（原仅创建时设黑一次，选中行黑字蓝底不可读）；
         * LCD 单色肤=反显纸字（uiSelRowFg，2026-10-26 选中形态统一） */
        lv_obj_set_style_text_color(menuValLbl[r], lv_color_hex(sel ? uiSelRowFg() : uiHexDim()), 0);
        /* 行图标（symbol 挂 montserrat_24，随选中黑/白）；二级首行=返回箭头（v2.4 反馈 1）。
         * 收藏行按行切 font_heart_24（收藏功能补全 §2.4：行标签五格复用，其余分支须复位字体） */
        if (s_sub == SK_NONE)
        {
            lv_label_set_text(menuIcon[r], MI_ICONS[idx]);
            lv_obj_set_style_text_font(menuIcon[r], idx == MI_FAV ? &font_heart_24 : &lv_font_montserrat_24, 0);
            lv_obj_set_style_text_color(menuIcon[r], lv_color_hex(sel ? uiSelRowFg() : uiHexDim()), 0);
        }
        else if (idx == 0)
        {
            lv_label_set_text(menuIcon[r], LV_SYMBOL_PREV); /* 返回行图标（文字仅「返回」两字） */
            lv_obj_set_style_text_font(menuIcon[r], &lv_font_montserrat_24, 0);
            lv_obj_set_style_text_color(menuIcon[r], lv_color_hex(sel ? uiSelRowFg() : uiHexDim()), 0);
        }
        else
        {
            lv_label_set_text(menuIcon[r], LV_SYMBOL_LIST); /* 通用列表项图标（v2.5：二级全行配图标） */
            lv_obj_set_style_text_font(menuIcon[r], &lv_font_montserrat_24, 0);
            lv_obj_set_style_text_color(menuIcon[r], lv_color_hex(sel ? uiSelRowFg() : uiHexDim()), 0);
        }
    }
}

/* ===== 打开/关闭 ===== */
void uiMenuFocusReset(void)
{
    s_l1Sel = 0; /* 串口测试钩子用（'z' 批量拨轮的 'r' 字符）：一级焦点归音量行——
                  * 盲转 N 格导航依赖已知起点（焦点恢复语义下二次开菜单会漂移） */
}

void uiMenuOpen(void)
{
    s_sub = SK_NONE;
    s_rows = MI_N;
    s_sel = 0;
    s_menuIdleAt = uiMillis(); /* 闲置计时起点（v2.8 反馈 3） */
    renderRows();
    lv_obj_clear_flag(menuPanel, LV_OBJ_FLAG_HIDDEN);
    uiUst = UST_MENU;
    uiUpdateModeIcon();
}

void uiMenuCloseAll(void)
{
    /* 长按整层关闭：轮盘态长按走此路径（radioOnEvent 长按 else 分支）——必须连带关轮盘层，
     * 否则 uiUst 已回 NORMAL 而 wheelLayer 残留 → uiWheelTick 提前返回、输入落回页面而
     * 轮盘僵在屏上（死界面；2026-10-10 丝滑化互审 P0 发现的既有缺陷，对齐网收页行为） */
    if (uiWheelIsOpen()) uiWheelClose(false);
    if (uiBandListIsOpen()) uiBandListClose(false); /* §17.22：长按整层关闭连带收兜底列表（同轮盘死界面防御） */
    if (uiEtmActive()) uiEtmClose(); /* 长按整层关闭连带收 ETM 层（互审 P1-7：弹窗开着长按键4→
                                      * uiMenuCloseAll 只收弹窗不收 ETM 层=覆盖层遗弃死界面；
                                      * uiEtmActive() 死接口自此启用） */
    uiAdjForceDismiss(); /* 整层关闭连带收 ADJ 弹窗+清模态哨兵（审核 P2-9：防残留吸附 NORMAL 输入） */
    lv_obj_add_flag(menuPanel, LV_OBJ_FLAG_HIDDEN);
    s_sub = SK_NONE;
    s_adjFromSub = false; /* 弹窗来源旗随整层关闭清位（防下次一级弹窗确认误回二级） */
    s_delPend = false; /* §25.6：复位点（互审 3-5：确认态不跨开关残留） */
    s_clearPend = false;
    uiUst = UST_NORMAL;
    uiUpdateModeIcon();
}

void uiMenuValueRefresh(void)
{
    if (uiUst != UST_MENU && uiUst != UST_SUB && uiUst != UST_ADJUST) return;
    if (lv_obj_has_flag(menuPanel, LV_OBJ_FLAG_HIDDEN)) return; /* NORMAL 长按调音量时面板隐藏，跳过 */
    renderRows();
}

/* §25.6：电台列表长按（RadioUI DIAL_LONG_PRESS UST_SUB 分支调用；返回 true=已消费不整层关闭）。
 * 同列表例外（显式）：仅「电台行」长按=删除确认，「返回/自动搜索存台/全部删除」行长按仍=
 * 整层关闭。两段确认：首长按=行文本覆盖「删除 电台N？」；再长按=执行（命令异步，行还原，
 * 列表/黄点由 presetVer 拍驱动）；短按/旋转/闲置关闭=取消（复位点见各处）。
 * DialEncoder 长按后 m_consumed 防补发 CLICK——首长按不会误触调台（互审 3-5 已验证） */
bool uiMenuLongPress(void)
{
    if (uiUst != UST_SUB || s_sub != SK_STATION) return false;
    s_menuIdleAt = uiMillis();
    if (s_delPend)
    {
        /* 再长按=执行：buildSub 快照映射取槽（互审 3-4，不做实时反查） */
        RadioStatus st;
        radio_get_status(&st);
        int slot = s_delPendRow >= 0 ? s_subSlot[s_delPendRow] : 0;
        s_delPend = false;
        s_delPendRow = -1;
        if (slot >= 1)
        {
            radio_cmd_preset_del(st.band, (uint8_t)slot);
            s_delToastPend = true; /* 「已删除」toast 等 ver 变化兑现（FS 失败 ver 不动，无成功反馈） */
        }
        buildSub(SK_STATION); /* 旧快照：行还原，ver 拍重建（互审 P0-2） */
        renderRows();
        return true;
    }
    int slot = s_subSlot[s_sel];
    if (slot == 0) return false; /* 非电台行=走全局整层关闭 */
    s_delPendRow = s_sel;
    s_delPend = true;
    snprintf(s_subText[s_sel], sizeof(s_subText[0]), "删除电台%d？", slot); /* ≤6 汉字（§30.1 去空格：156→144px 收纳行宽 146，存量截 ？ 尾 10px 顺带修复） */
    renderRows();
    return true;
}

/* §25（互审 P0-2）：预置版本 tick（refreshTimer 200ms 调）——ver 变化驱动电台列表重建；
 * 「已删除」toast 在此兑现；3s 未兑现（FS 写失败 ver 不动）静默撤 pend */
void uiMenuPresetVerTick(void)
{
    static bool s_verInit = false;
    RadioStatus st;
    radio_get_status(&st);
    if (!s_verInit)
    {
        s_verInit = true;
        s_lastPresetVer = st.presetVer;
        return;
    }
    if (st.presetVer == s_lastPresetVer) return;
    s_lastPresetVer = st.presetVer;
    if (s_delToastPend)
    {
        s_delToastPend = false;
        uiToast("已删除");
    }
    if (uiUst == UST_SUB && s_sub == SK_STATION)
    {
        s_delPend = false; /* 重建即离开确认态 */
        buildSub(SK_STATION);
        if (s_sel >= s_rows) s_sel = s_rows - 1;
        renderRows();
    }
}

/* 调整态同步当前二级行（v2.3 互审 P1-3：亮度值在 s_subText 快照里，旋转期间行须重建）。
 * 弹窗值错位修复（2026-10-12）：增益/降噪/静噪/音量/拍频为一级直进（s_sub==SK_NONE），
 * 原早退=弹窗旋转期间一级行值列零同步（只靠 200ms sig tick 兜底）——改为即时全行刷新 */
void uiMenuSyncAdjustRow(void)
{
    if (s_sub == SK_NONE)
    {
        uiMenuValueRefresh(); /* 一级行值列即时同步（menuValue 读快照，命令即回显后同刻一致） */
        return;
    }
    buildSub(s_sub); /* s_sel 保留（首行恒为返回，其余行序稳定） */
    renderRows();
}

/* ===== 导航 ===== */
void uiMenuNavigate(int d)
{
    if (s_rows <= 0) return;
    s_menuIdleAt = uiMillis();
    if (s_delPend || s_clearPend)
    { /* §25.6：确认态旋转=取消并移动光标（省一次再旋转） */
        s_delPend = false;
        s_clearPend = false;
        buildSub(SK_STATION); /* 仅 SK_STATION 会置 pend，s_sub 必为该值 */
    }
    s_sel = ((s_sel + d) % s_rows + s_rows) % s_rows;
    renderRows();
}

/* ===== 回一级（执行类确认后） ===== */
static void backToL1(void)
{
    s_sub = SK_NONE;
    s_rows = MI_N;
    s_sel = s_l1Sel; /* 恢复进入前的一级焦点（原为硬编码 0，v2.6 反馈 2） */
    s_delPend = false; /* §25.6：复位点 */
    s_clearPend = false;
    uiUst = UST_MENU;
    renderRows();
}

/* ===== 一级确认 ===== */
static void enterSub(SubKind kind)
{
    s_l1Sel = s_sel; /* 保存一级焦点（返回时恢复，v2.6 反馈 2） */
    s_delPend = false; /* §25.6：复位点 */
    s_clearPend = false;
    if (!buildSub(kind))
    {
        uiToast("内存不足"); /* 批3-A #4（互审 P1-6）：分配失败不切 UST_SUB，留一级 */
        return;
    }
    s_sel = 0;
    uiUst = UST_SUB;
    renderRows();
}

static void menuConfirmL1(int idx)
{
    RadioStatus st;
    radio_get_status(&st);
    switch (idx)
    {
    case MI_VOL:
        uiUst = UST_ADJUST;
        uiAdjShow(ADJ_VOL);
        break;
    case MI_STATION: enterSub(SK_STATION); break;
    case MI_BAND:
        uiMenuCloseAll(); /* 菜单收起，轮盘接管（取消/确认后均回 NORMAL） */
        uiWheelOpen();
        break;
    case MI_STEP: enterSub(SK_STEP); break;
    case MI_BW: enterSub(SK_BW); break;
    case MI_GAIN:
        uiUst = UST_ADJUST;
        uiAdjShow(ADJ_SK_GAIN); /* v1.2：AGC↔手动 ATT 互斥单值直进弹窗（同降噪/静噪；二级退役） */
        break;
    case MI_DEN:
        uiUst = UST_ADJUST;
        uiAdjShow(ADJ_SK_DEN); /* 单值直进弹窗（MI_VOL 先例；自由值方案 §3.4，SK_DEN 二级退役） */
        break;
    case MI_SQUELCH:
        uiUst = UST_ADJUST;
        uiAdjShow(ADJ_SK_SQL); /* 同上 */
        break;
    case MI_SEEKTHR: enterSub(SK_SEEKTHR); break;
    case MI_SEEKALGO:
    {
        /* §36：一级直切（NVS radio/seekalgo；radio_cmd_seek_algo 直写镜像+立即落盘）。
         * SSB 域切换仍允许——起扫谓词强制自研（§36.2.7，UI 零变化静默回落） */
        uint8_t algo = radio_seek_algo_get() == RADIO_SEEK_ALGO_LIB ? RADIO_SEEK_ALGO_CUSTOM
                                                                    : RADIO_SEEK_ALGO_LIB;
        radio_cmd_seek_algo(algo);
        uiMenuValueRefresh(); /* §36 真机反馈（2.23.91）：切换不弹 toast，值列即反馈 */
        break;
    }
    case MI_BFO:
        if (st.mod == MOD_LSB || st.mod == MOD_USB)
        {
            uiUst = UST_ADJUST;
            uiAdjShow(ADJ_BFO);
        }
        else
        {
            uiToast("仅 SSB 模式可用");
        }
        break;
    case MI_MOD: enterSub(SK_MOD); break;
    case MI_FIELD:
        uiMenuCloseAll();
        uiSigOpen(1); /* 场强=曲线视图直进（附录 G.1：SV_PLOT=1） */
        break;
    case MI_SPEC:
        uiMenuCloseAll();
        uiSigOpen(0); /* 频谱=瀑布视图直进（SV_WATERFALL=0） */
        break;
    case MI_ETM:
        uiMenuCloseAll();
        uiEtmOpen(); /* ETM 扫频页（恢复方案 §4.2；入口双门/拦截在 uiEtmOpen 内） */
        break;
    case MI_FONT:
    {
        /* §32：一级直切（NVS disp/freqfont；setter 钳 3→1 功能等价）；值列即反馈 */
        uiFreqFontSet(uiFreqFont() != 0 ? 0 : 3);
        uiFreqFontApply();
        uiMenuValueRefresh();
        break;
    }
    case MI_VIEW:
    {
        /* §32：一级直切简约播放页（NVS disp/simple，面板即时显隐） */
        uiSimpleToggle();
        uiMenuValueRefresh();
        break;
    }
    case MI_SCALE:
    {
        /* §32：一级直切刻度动画（uiScaleSetFx 内含 NVS+invalidate） */
        uiScaleSetFx(uiScaleGetFx() == 0 ? 1 : 0);
        uiMenuValueRefresh();
        break;
    }
    case MI_BGPLAY:
    {
        /* v2.16§18：一级项直接切换，值列即时反馈 */
        bool bg = !radio_bg_play_get();
        radio_cmd_bg_play(bg);
        uiToast(bg ? "后台开：返回主页继续收听" : "后台关");
        uiMenuValueRefresh();
        break;
    }
    case MI_FAV:
    {
        /* 收藏功能补全 §2.1+三轮优化：切换收藏（未收藏→收藏/已收藏→取消），
         * 成功**不弹 toast**（页内 SNR 区心形+值列心形已明示状态，用户 2026-10-18
         * 定案），仅保留错误提示（收藏已满）；非破坏性 toggle 不套两段确认（规范
         * §10）。一级值列非每拍全刷，确认后显式 uiMenuValueRefresh（MI_BGPLAY 先例） */
        if (favStoreHasRadio(st.band, st.freqKhz))
        {
            favStoreDelRadio(st.band, st.freqKhz);
        }
        else
        {
            FavAddResult r = favUiAddRadio(st.band, st.freqKhz);
            if (r == FAVA_FULL) uiToast("收藏已满");
        }
        uiMenuValueRefresh();
        break;
    }
    case MI_HOME:
        uiMenuCloseAll();
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
        break;
    }
}

/* ===== 二级确认 ===== */
static void subConfirm(int idx)
{
    RadioStatus st;
    radio_get_status(&st);
    if (idx == 0) { backToL1(); return; }

    switch (s_sub)
    {
    case SK_STATION:
        if (s_delPend) /* §25.6：删除确认态短按=取消还原（不调台） */
        {
            s_delPend = false;
            buildSub(SK_STATION);
            renderRows();
            break;
        }
        if (idx == 1) /* 自动搜索存台：立即关菜单 → NORMAL → 扫描（方案 §1 扫描态语义） */
        {
            uiMenuCloseAll();
            radio_cmd_autoscan();
        }
        else if (idx == 2) /* 全部删除（§25.5 互审 3-7：两段确认，对称防误删） */
        {
            if (!s_clearPend)
            {
                s_clearPend = true;
                snprintf(s_subText[idx], sizeof(s_subText[0]), "确认清空？");
                s_menuIdleAt = uiMillis();
                renderRows();
                break;
            }
            s_clearPend = false;
            radio_cmd_preset_clear();
            uiToast("已清空");
            buildSub(SK_STATION); /* 快照读旧数据无碍：ver 拍驱动重建（P0-2） */
            s_sel = 0;
            renderRows();
        }
        else /* 电台 n：buildSub 快照映射取槽 → 调到该台并关整层（互审 3-4：不做实时反查） */
        {
            int slot = s_subSlot[idx];
            if (slot >= 1)
            {
                radio_cmd_preset_load(slot);
                uiMenuCloseAll();
            }
        }
        break;
    case SK_STEP:
    {
        const RadioBandInfo &b = RADIO_BANDS[st.band];
        int i = idx - 1;
        if (i >= 0 && i < radioStepCount(b)) { radio_cmd_step(b.steps[i]); backToL1(); }
        break;
    }
    case SK_BW:
    {
        int cnt = 0;
        radioBwTable(st.mod, cnt);
        int i = idx - 1;
        if (i >= 0 && i < cnt) { radio_cmd_bw((uint8_t)i); backToL1(); }
        break;
    }
    case SK_SEEKTHR:
        if (idx >= 1 && idx <= 4)
        {
            static const AdjustKind K[4] = {ADJ_SK_FM_RSSI, ADJ_SK_FM_SNR, ADJ_SK_AM_RSSI, ADJ_SK_AM_SNR};
            s_adjFromSub = true; /* 弹窗来源=二级列表：确认后回二级而非一级（弹窗值错位修复 §4，2026-10-12） */
            uiUst = UST_ADJUST;
            uiAdjShow(K[idx - 1]); /* 显式映射（§3.4 P2-1：禁 ADJ_SK_FM_RSSI+idx 相对偏移） */
        }
        break;
    case SK_MOD:
    {
        int i = idx - 1;
        if ((i == MOD_LSB || i == MOD_USB) && !radio_ssb_enabled())
        {
            uiToast("SSB 不可用");
            break;
        }
        if (i >= 0 && i < MOD_COUNT)
        {
            if (i == MOD_LSB || i == MOD_USB)
                uiToast("SSB 载入中…"); /* patch 按需载入 ~1s（方案 §1.2）；快照 mod 到达即被刷新覆盖 */
            radio_cmd_mod((uint8_t)i);
            backToL1();
        }
        break;
    }
    default:
        break;
    }
}

void uiMenuConfirm(void)
{
    s_menuIdleAt = uiMillis();
    if (s_sub == SK_NONE)
        menuConfirmL1(s_sel);
    else
        subConfirm(s_sel);
}

/* 菜单闲置 5s 自动关闭（v2.8 反馈 3；200ms 刷新定时器调用；调整态有自己的 3s 语义不受影响） */
void uiMenuIdleTick(void)
{
    if (uiUst != UST_MENU && uiUst != UST_SUB) return;
    if (s_menuIdleAt != 0 && uiMillis() - s_menuIdleAt >= MENU_IDLE_MS)
        uiMenuCloseAll();
}

/* ===== 控件构建（页面创建时调用；v2.2 需求 4：白底、font_cn_22 大字、行图标） =====
 * font_cn_22 line_height 23：行高 25、行距 26（22px 后余量更大）；宽 190 容「返回主菜单」5 字+图标（互审 P0） */
void uiMenuPanelCreate(lv_obj_t *parent)
{
    menuPanel = lv_obj_create(parent);
    lv_obj_set_size(menuPanel, MENU_PANEL_W, MENU_ROW_STEP * 5 + 6);
    lv_obj_align(menuPanel, LV_ALIGN_TOP_LEFT, 6, 26); /* v2.3：顶栏底 24+2 间隙，不挡顶栏（用户反馈 1） */
    lv_obj_set_style_bg_color(menuPanel, lv_color_hex(uiHexPanel()), 0); /* 白底（用户指定） */
    lv_obj_set_style_bg_opa(menuPanel, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(menuPanel, 6, 0);
    lv_obj_set_style_border_color(menuPanel, lv_color_hex(uiHexBrandDim()), 0);
    lv_obj_set_style_border_width(menuPanel, 1, 0);
    lv_obj_set_style_pad_all(menuPanel, 3, 0);
    lv_obj_clear_flag(menuPanel, LV_OBJ_FLAG_SCROLLABLE);
    for (int r = 0; r < 5; r++)
    {
        menuRow[r] = lv_obj_create(menuPanel);
        lv_obj_set_size(menuRow[r], MENU_PANEL_W - 18, MENU_ROW_H); /* v2.5：右留滚动条独立列（隔离 10px） */
        lv_obj_set_pos(menuRow[r], 0, r * MENU_ROW_STEP);
        lv_obj_set_style_radius(menuRow[r], 3, 0);
        lv_obj_set_style_border_width(menuRow[r], 0, 0);
        lv_obj_set_style_pad_all(menuRow[r], 0, 0);
        lv_obj_set_style_bg_opa(menuRow[r], LV_OPA_TRANSP, 0);
        lv_obj_clear_flag(menuRow[r], LV_OBJ_FLAG_SCROLLABLE);
        /* 行图标（montserrat_24；二级留空但保留布局位） */
        menuIcon[r] = lv_label_create(menuRow[r]);
        lv_obj_set_style_text_font(menuIcon[r], &lv_font_montserrat_24, 0);
        lv_obj_set_style_text_color(menuIcon[r], lv_color_hex(uiHexDim()), 0);
        lv_obj_align(menuIcon[r], LV_ALIGN_LEFT_MID, 4, 0);
        lv_label_set_text(menuIcon[r], "");
        /* 条目文字（font_cn_22 大字，x=32 与图标空位对齐） */
        menuLbl[r] = lv_label_create(menuRow[r]);
        lv_obj_set_style_text_font(menuLbl[r], &font_cn_22, 0);
        lv_obj_set_style_text_color(menuLbl[r], lv_color_hex(uiHexDim()), 0);
        lv_obj_align(menuLbl[r], LV_ALIGN_LEFT_MID, 32, 0);
        lv_label_set_text(menuLbl[r], "");
        /* 行当前值（v2.8 小字居右；v2.10 字体改 font_cn_14——"手动/电台N"为中文值；
         * 大字档随档升 cn_24（值列最宽"电台10"72px，左缘 90 > 标签 ink 右缘 80 不撞，
         * 字体大小方案 §4.3#4） */
        menuValLbl[r] = lv_label_create(menuRow[r]);
        lv_obj_set_style_text_font(menuValLbl[r], uiFontSmall(), 0); /* 值列恒小号：大字档比条目小一号保层级（用户定四轮） */
        lv_obj_set_style_text_color(menuValLbl[r], lv_color_hex(uiHexDim()), 0);
        lv_obj_align(menuValLbl[r], LV_ALIGN_RIGHT_MID, -16, 0);
        lv_label_set_text(menuValLbl[r], "");
    }
    /* 竖向滚动条（面板右缘：暗灰轨道+青色 thumb） */
    sbTrack = lv_obj_create(menuPanel);
    lv_obj_set_size(sbTrack, 3, MENU_ROW_STEP * 5);
    lv_obj_align(sbTrack, LV_ALIGN_TOP_RIGHT, -2, 0);
    lv_obj_set_style_bg_color(sbTrack, lv_color_hex(uiHexPanelHi()), 0);
    lv_obj_set_style_bg_opa(sbTrack, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(sbTrack, 1, 0);
    lv_obj_set_style_border_width(sbTrack, 0, 0);
    lv_obj_set_style_pad_all(sbTrack, 0, 0);
    lv_obj_clear_flag(sbTrack, LV_OBJ_FLAG_SCROLLABLE);
    sbThumb = lv_obj_create(sbTrack);
    lv_obj_set_size(sbThumb, 3, MENU_ROW_STEP * 5);
    lv_obj_set_pos(sbThumb, 0, 0);
    lv_obj_set_style_bg_color(sbThumb, lv_color_hex(uiHexBrandDim()), 0);
    lv_obj_set_style_bg_opa(sbThumb, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(sbThumb, 1, 0);
    lv_obj_set_style_border_width(sbThumb, 0, 0);
    lv_obj_set_style_pad_all(sbThumb, 0, 0);
    lv_obj_clear_flag(sbThumb, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_add_flag(menuPanel, LV_OBJ_FLAG_HIDDEN);
}

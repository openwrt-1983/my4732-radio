/**
 * @file FavUI.cpp
 * @brief 收藏列表页实现（docs/物理按键与收藏方案.md §9.4；v1.6 交互规范对齐）
 *
 * 布局照设置页列表成规：标题+计数、5 行窗口+滚动条、toast、末行「返回」；
 * 空态=「暂无收藏」+「返回」两行（savednet 同形态）。
 * 手势（项目规范.md 交互惯例节）：旋转=移焦点 / 短按数据行=跳转收听 /
 * 长按数据行=两段删除（savednet 同款武装窗）/ 长按返回行与空态=回主页 /
 * 双击=无操作（不用于导航）。
 * 回放：radio 条目 go(radioPage)+band→tune（跨波段次序硬约束=先 band 后 tune，
 * consumeTuneSlot 要求 band==当前波段否则静默丢弃，互审 P0-2）；net 条目先校验
 * 存活（QTFM cid 反查 / 本地订阅按 id 反查），失效 toast 不自动删。
 */
#include "FavUI.h"
#include "UiFont.h"  /* 16px 标准档/恒小号访问器（2026-11-03 字号方案） */
#include "HwKeys.h"   /* 按键上下文（CTX_*，docs/物理按键与全场景绑定方案.md） */
#include "UiTheme.h"
#include "FavStore.h"
#include "RadioUI.h"
#include "Radio.h"
#include "RadioBands.h" /* RADIO_BANDS[].cn 波段名 */
#include "NetRadioUI.h"
#include "NetRadio.h"
#include "NetSrc.h"
#include "PodSub.h"       /* RSS 播客收藏回放校验（NRC_POD_CAT 虚拟段，2026-11-19） */
#include "ConfigStore.h" /* configGetNetIndex/Page：本地订阅台 id 反查 */
#ifndef SIM_BUILD
#include <esp_heap_caps.h> /* §7.31：favValidateTick 低水位让位门 */
#endif
#include <lvgl.h>
#include <string.h>
#include <stdio.h>

LV_FONT_DECLARE(font_cn_16);
LV_FONT_DECLARE(font_cn_22);
LV_FONT_DECLARE(font_favicons_18); /* 收藏行图标三字形（二轮优化：broadcast-tower/wifi/xmark，18px；
                                    * FontAwesome；LVGL 9.6 内置集无收音机语义 symbol） */

/* ===== 几何 ===== */
#define FAV_ROW_H 25
#define FAV_ROW_STEP 26
#define FAV_VIS 5
#define FAV_LIST_Y 30

static lv_obj_t *s_scr = NULL;
static lv_obj_t *s_titleLbl = NULL;
static lv_obj_t *s_cntLbl = NULL;         /* 右上计数 x/32 */
static lv_obj_t *s_rows[FAV_VIS];         /* 行对象池 */
static lv_obj_t *s_rowIcon[FAV_VIS];      /* 左图标（收音机/网收） */
static lv_obj_t *s_rowMain[FAV_VIS];      /* 主名 */
static lv_obj_t *s_rowSub[FAV_VIS];       /* 右副文本（波段+频率 / 源名） */
static lv_obj_t *s_emptyLbl = NULL;       /* 空态 */
static lv_obj_t *s_track = NULL, *s_thumb = NULL; /* 滚动条 */
static int s_focus = 0;
static int s_winStart = 0;
static int s_delPend = -1;                /* 两段删除待确认条（-1=无；焦点移动/3s 超时取消） */
static uint32_t s_delAt = 0;

/* ===== 失效标识（收藏功能补全方案 §4）=====
 * 校验结果按收藏下标对齐（RAM 不持久化，每次进页重算=永远新鲜）；
 * 本地/订阅走分步校验定时器：每 tick 一页（8 台）=至多一次全文流扫（ConfigStore
 * 分页读无文件偏移，PAGE 模式不提前结束——P0-4 成本模型），走完即停。
 * 生命周期四条：页删即清 / 走完即停 / 无 net 条目不建 / 回调 s_scr 守卫。 */
#define FAVV_UNKNOWN 0
#define FAVV_ALIVE 1
#define FAVV_DEAD 2
static uint8_t s_valid[FAV_MAX];
static lv_obj_t *s_rowDead[FAV_VIS];      /* 「失效」红字（副列右缘，副文本左移让位） */
static lv_timer_t *s_valTimer = NULL;
static NetCatEntry s_valCats[CFG_CAT_MAX];
static ConfigVersion s_valVer;
static int s_valCatN = 0;
static int s_valCat = 0;                  /* 当前类别下标（s_valCats） */
static int s_valPage = 0;                 /* 当前类别已读台数偏移 */
static int s_valPhase = 0;                /* 0=取类索引 1=逐类分页走 */

/* 一级返回栈已退役（v1.6 交互规范对齐：双击不用于导航，退出=长按返回行回主页，
 * 项目规范.md 交互惯例节） */

/* ===== toast（照 SettingsUI showToast 简版：居中面板 2s 自动消失） ===== */
static lv_obj_t *s_toast = NULL;
static lv_timer_t *s_toastTimer = NULL;

static void fav_toast_cb(lv_timer_t *t)
{
    (void)t;
    if (s_toast) lv_obj_add_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    s_toastTimer = NULL;
}

static void favToast(const char *msg)
{
    if (!s_scr) return;
    if (!s_toast)
    {
        s_toast = lv_obj_create(s_scr);
        lv_obj_set_size(s_toast, 180, 40);
        lv_obj_set_style_bg_color(s_toast, lv_color_hex(uiHexPanelHi()), 0);
        lv_obj_set_style_radius(s_toast, UI_RADIUS_PANEL, 0);
        lv_obj_set_style_border_width(s_toast, 0, 0);
        lv_obj_set_style_pad_all(s_toast, 0, 0);
        lv_obj_t *l = lv_label_create(s_toast);
        lv_obj_set_style_text_font(l, uiFontSmall(), 0); /* toast 留 14：动态文案长度不受控（180×40） */
        lv_obj_set_style_text_color(l, lv_color_hex(uiHexFg()), 0);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(l);
        lv_obj_center(s_toast);
    }
    lv_obj_t *l = lv_obj_get_child(s_toast, 0);
    lv_label_set_text(l, msg);
    lv_obj_remove_flag(s_toast, LV_OBJ_FLAG_HIDDEN);
    if (s_toastTimer) lv_timer_del(s_toastTimer);
    s_toastTimer = lv_timer_create(fav_toast_cb, 2000, NULL);
    lv_timer_set_repeat_count(s_toastTimer, 1);
}

/* ===== 收藏动作入口（FAV_ADD 钩子共用） ===== */
FavAddResult favUiAddRadio(uint8_t band, uint32_t freqKhz)
{
    FavItem it;
    memset(&it, 0, sizeof(it));
    it.type = 0;
    it.radio.band = band;
    it.radio.freqKhz = freqKhz;
    /* 名称：频率别名 > 预置名 > FM 表名 > 波段名+频率文本。
     * FAV_NAME_MAX=48 含终止符，别名 48B 不能原样塞入，统一走整字截断。 */
    char nm[64] = {0};
    bool named = radio_freq_alias_lookup(freqKhz, nm, sizeof(nm)) && nm[0];
    if (!named)
    {
        int pi = radio_preset_find_by_freq(band, freqKhz);
        const char *pn = pi ? radio_get_preset_name(band, pi) : "";
        if (pn && pn[0])
        {
            snprintf(nm, sizeof(nm), "%s", pn);
            named = true;
        }
    }
    if (!named)
        named = radio_fmname_lookup(freqKhz, nm, sizeof(nm)) && nm[0];
    if (!named)
    {
        char freq[24];
        if (freqKhz >= 100000u) /* ≥100MHz=FM 段按 MHz；SW/MW/LW 按 kHz */
            snprintf(freq, sizeof(freq), "%.1fMHz", freqKhz / 1000.0);
        else
            snprintf(freq, sizeof(freq), "%lukHz", (unsigned long)freqKhz);
        const char *bn = (band < BAND_COUNT) ? RADIO_BANDS[band].cn : "";
        char tmp[FAV_NAME_MAX];
        netSrcUtf8Truncate(bn, tmp, sizeof(tmp) - 16, 4); /* 波段名短截（防拼超） */
        snprintf(it.name, sizeof(it.name), "%s %s", tmp, freq);
    }
    else
    {
        char tmp[FAV_NAME_MAX];
        netSrcUtf8Truncate(nm, tmp, sizeof(tmp), FAV_NAME_MAX - 1);
        memcpy(it.name, tmp, sizeof(tmp));
    }
    return (FavAddResult)favStoreAdd(&it);
}

FavAddResult favUiAddNet(uint8_t src, uint16_t catId, uint32_t stnId, const char *name)
{
    if (!name || !name[0] || !netSrcValid(src)) return FAVA_BADCTX;
    FavItem it;
    memset(&it, 0, sizeof(it));
    it.type = 1;
    it.net.src = src;
    it.net.catId = catId;
    it.net.stnId = stnId;
    netSrcUtf8Truncate(name, it.name, sizeof(it.name), 15); /* UTF-8 整字截断（互审 P1-8） */
    return (FavAddResult)favStoreAdd(&it);
}

/* ===== net 条目回放校验（方案 §9.3；本地订阅=类索引+分页 id 反查，外部组合不动 ConfigStore） ===== */
static bool favResolveNet(const FavItem *it, int *catOut, int *idxOut)
{
    if (it->net.src == NSRC_QTFM)
    {
        bool okq = netradio_qtfm_lookup_cid(it->net.stnId, catOut, idxOut);
        if (!okq)
            fprintf(stderr, "[favres] qtfm cid=%lu miss\n",
                    (unsigned long)it->net.stnId);
        return okq;
    }
    if (it->net.src == NSRC_PODCAST)
    {
        /* RSS 播客（NRC_POD_CAT 虚拟段，2.25.0 三源模型）：ConfigStore 无此段，
         * 旧代码落到下方目录反查必判「电台已失效」=播客收藏不可回放的漏分支
         * （2026-11-19 宣传片取证）。改按 PodSub 当前快照校验主题/集仍在；
         * catOut 回真实类号（netradio_cmd_play 的 cat 语义=真实类，非视图 idx）。 */
        int fi = (int)it->net.catId - (int)NRC_POD_CAT;
        if (!netSrcIsPodCat((int)it->net.catId) || fi < 0 || fi >= podsub_feed_count())
        {
            fprintf(stderr, "[favres] pod cat=%u miss\n", (unsigned)it->net.catId);
            return false;
        }
        if (it->net.stnId >= (uint32_t)podsub_feed_ep_count(fi))
        {
            fprintf(stderr, "[favres] pod cat=%u ep=%lu miss\n",
                    (unsigned)it->net.catId, (unsigned long)it->net.stnId);
            return false;
        }
        *catOut = (int)it->net.catId;
        *idxOut = (int)it->net.stnId;
        return true;
    }
    NetCatEntry cats[CFG_CAT_MAX];
    int n = 0;
    ConfigVersion ver;
    if (!configGetNetIndex(cats, &n, &ver))
    {
        fprintf(stderr, "[favres] index fail (catN ram?)\n");
        return false;
    }
    for (int c = 0; c < n; c++)
    {
        if (cats[c].id != it->net.catId) continue;
        /* 类还在：类内分页扫台 id（门类在但台被删=失效）。
         * §7.33：count 只有 configGetNetIndex 内 readCatAll 整类全读成功才有值
         * （堆敏感：悬崖门/分配失败=count=0）——count=0 时退回 CFG_STN_MAX 硬
         * 上限继续分页扫（id 匹配不需要 count；真机实锤 count=0 → 循环跳过 →
         * 误判「电台已失效」=收藏跳网收不播的主残留路径）。 */
        int lim = cats[c].count > 0 ? cats[c].count : CFG_STN_MAX;
        NetStationRec page[8];
        for (int s = 0; s < lim; s += 8)
        {
            int got = 0;
            if (!configGetNetStationPage(cats[c].id, s, page, 8, &got))
            {
                if (s == 0)
                {
                    fprintf(stderr, "[favres] page0 fail (heap/FS)\n");
                    return false; /* 首页即失败=目录读不可用（堆/FS），判失效 */
                }
                break; /* 已扫过页=目录曾经可用，本页失败按类尽处理不误杀 */
            }
            for (int i = 0; i < got; i++)
                if ((uint16_t)page[i].id == (uint16_t)it->net.stnId)
                {
                    *catOut = c; /* 类 idx（netradio_cmd_play 的 cat 语义） */
                    *idxOut = s + i;
                    return true;
                }
            if (got < 8) break;
        }
        fprintf(stderr, "[favres] cat=%u count=%d no match stn=%lu\n",
                (unsigned)it->net.catId, cats[c].count,
                (unsigned long)it->net.stnId);
        return false;
    }
    fprintf(stderr, "[favres] cat %u deleted (n=%d)\n",
            (unsigned)it->net.catId, n);
    return false; /* 类已删（订阅同步/门户整类导入重映射，互审 P1-4：明确失效优于播错台） */
}

static void favPlay(int idx)
{
    const FavItem *it = favStoreGet(idx);
    if (!it) return;
    if (it->type == 0)
    {
        app_ui_go(&radioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        radio_cmd_band(it->radio.band);              /* 先切波段（互审 P0-2：tune 槽消费侧
                                                        band==s_band 否则静默丢弃） */
        radio_cmd_tune(it->radio.band, it->radio.freqKhz);
    }
    else
    {
        int cat = 0, si = 0;
        if (!favResolveNet(it, &cat, &si))
        {
            favToast("电台已失效");
            return;
        }
        /* §7.34 跳转竞态修复：先 pack 目标播放槽再切页——旧序「先 app_ui_go 后
         * cmd_play」，PAGE_ENTER 会清播放槽+挂「自动播上次台」，目标要么被清、
         * 要么排在上次台的 connect/退避（最长 5×3s）之后=先播/先重试错误台，
         * 目标台的节目迟迟不显示（真机日志实锤：跳转先起播 asiafm 上次台，
         * 重试后才到 qingting 目标）。新序目标槽先入，PAGE_ENTER 见槽非空不清
         * 不挂自动播（NetRadio.cpp 同步改），落地即播收藏目标。 */
        netradio_cmd_play(cat, si); /* latest-wins 槽（任务未起也可 pack；切页建任务后首拍消费） */
        netUiFocusPending(cat, si); /* 跳转落位：分类选中+焦点对准收藏台（三轮优化 #4） */
        app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
}

void favUiPlay(int idx) { favPlay(idx); } /* 公开入口（远程控制执行器共用；互审 P1-2） */

/* ===== 失效校验调度（§4）===== */
static void favRepaint(void); /* 前向：校验 tick 判死后重绘（实现在渲染段） */

/* 当前类走尽：仍未命中的该类收藏判死；返回有无状态变化 */
static bool favValidateCatDone(uint16_t catId)
{
    bool changed = false;
    int n = favStoreCount();
    for (int i = 0; i < n && i < FAV_MAX; i++)
    {
        const FavItem *it = favStoreGet(i);
        if (!it || it->type != 1 || it->net.src == NSRC_QTFM || it->net.catId != catId) continue;
        if (s_valid[i] == FAVV_UNKNOWN)
        {
            s_valid[i] = FAVV_DEAD; /* 类在而台不在（订阅同步/门户导入重映射，底座 §9.3 口径） */
            changed = true;
        }
    }
    return changed;
}

static void favValidateStop(void)
{
    if (s_valTimer)
    {
        lv_timer_del(s_valTimer);
        s_valTimer = NULL;
    }
}

static void favValidateTick(lv_timer_t *t)
{
    (void)t;
    if (!s_scr) return; /* 页删兜底（delete_cb 已删 timer，双保险防悬垂重绘） */
    /* §7.31 P0：低水位让位（largest<8K）——本校验是纯后台失效标美化，其目录
     * fopen 与网收 extmem 装载窗交错时踩 __sfp abort（fav→网收跳转必崩真机
     * 实锤，PC 0x40378117）。8K 宽门把交错窗整体关死：窗内 tick 直接跳过，
     * 页存活期间水位回升自然续走；favPlay 后页即将销毁，跳过零损失。 */
#ifndef SIM_BUILD /* sim 无 heap_caps（PC 堆不设限），门恒开走原逻辑 */
    if (heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) < 8192)
        return;
#endif
    if (s_valPhase == 0)
    {
        /* 起点 tick：类索引一遍（失败=本地/订阅目录不可用，无从校验→保持中性不判死） */
        s_valPhase = 1;
        if (!configGetNetIndex(s_valCats, &s_valCatN, &s_valVer) || s_valCatN <= 0)
            favValidateStop();
        return;
    }
    if (s_valCat >= s_valCatN)
    {
        favValidateStop(); /* 全部类别走完即停（生命周期 2） */
        return;
    }
    uint16_t catId = s_valCats[s_valCat].id;
    NetStationRec page[8];
    int got = 0;
    bool changed = false;
    if (configGetNetStationPage(catId, s_valPage, page, 8, &got) && got > 0)
    {
        int n = favStoreCount();
        for (int i = 0; i < n && i < FAV_MAX; i++)
        {
            const FavItem *it = favStoreGet(i);
            if (!it || it->type != 1 || it->net.src == NSRC_QTFM || it->net.catId != catId) continue;
            if (s_valid[i] != FAVV_UNKNOWN) continue;
            for (int k = 0; k < got; k++)
                if ((uint16_t)page[k].id == (uint16_t)it->net.stnId)
                {
                    s_valid[i] = FAVV_ALIVE;
                    changed = true;
                    break;
                }
        }
        s_valPage += got;
        if (got < 8) /* 类尽（本 tick 末页）：未命中者判死，进下一类 */
        {
            changed |= favValidateCatDone(catId);
            s_valCat++;
            s_valPage = 0;
        }
    }
    else /* 空页=类尽判死；读失败=本类不判死跳过（FS 异常时不误标） */
    {
        changed = favValidateCatDone(catId);
        s_valCat++;
        s_valPage = 0;
    }
    if (changed) favRepaint();
}

static void favValidateStart(void)
{
    int n = favStoreCount();
    bool needWalk = false;
    for (int i = 0; i < n && i < FAV_MAX; i++)
    {
        s_valid[i] = FAVV_UNKNOWN;
        const FavItem *it = favStoreGet(i);
        if (!it || it->type != 1) continue;
        if (it->net.src == NSRC_QTFM)
        {
            /* QTFM=固件 RAM 表微秒级：进页即判，首帧就带失效标（不占 tick） */
            int c = 0, x = 0;
            s_valid[i] = netradio_qtfm_lookup_cid(it->net.stnId, &c, &x) ? FAVV_ALIVE : FAVV_DEAD;
        }
        else
            needWalk = true;
    }
    if (!needWalk) return; /* 生命周期 3：无本地/订阅条目不建定时器 */
    s_valPhase = 0;
    s_valCat = 0;
    s_valPage = 0;
    s_valCatN = 0;
    s_valTimer = lv_timer_create(favValidateTick, 200, NULL);
}

/* ===== 渲染 =====
 * 行结构（v1.6 对齐 savednet 列表家族形态）：数据行 0..n-1 + 末行「返回」；
 * 空态=行 0「暂无收藏」+行 1「返回」（无中央 label）。总行数 n+1（空态恒 2）。 */
static int favRowsN(void)
{
    int n = favStoreCount();
    return n > 0 ? n + 1 : 2;
}
static bool favIsBackRow(int idx) { return idx >= favStoreCount(); } /* 返回行（含空态行 0/1） */

static void favRepaint(void)
{
    int n = favStoreCount();
    int rows = favRowsN();
    if (s_cntLbl)
    {
        char cb[16];
        snprintf(cb, sizeof(cb), "%d/%d", n, FAV_MAX);
        lv_label_set_text(s_cntLbl, cb);
    }
    if (s_emptyLbl)
        lv_obj_add_flag(s_emptyLbl, LV_OBJ_FLAG_HIDDEN); /* 空态改行表达（v1.6），中央 label 恒隐 */
    for (int v = 0; v < FAV_VIS; v++)
    {
        int idx = s_winStart + v;
        if (idx >= rows)
        {
            lv_obj_add_flag(s_rows[v], LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_remove_flag(s_rows[v], LV_OBJ_FLAG_HIDDEN);
        bool focused = (idx == s_focus);
        bool dead = (idx < FAV_MAX && s_valid[idx] == FAVV_DEAD); /* 失效标（§4；未校验=中性不标） */
        lv_obj_set_style_bg_opa(s_rows[v], focused ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(s_rows[v], lv_color_hex(focused ? uiHexBrand() : uiHexPanel()), 0);
        /* 规则 1a（风格统一方案 §3.4）：brand 实底块上的字=bg 槽（2026-10-26 宣纸样图
         * 抓出违例：原 fg 字在浅肤 brand=墨底上不可读→黑条；波段列表/设置按钮早已合规） */
        lv_obj_set_style_text_color(s_rowIcon[v], lv_color_hex(focused ? uiHexBg() : uiHexBrandDim()), 0);
        /* 失效行主名恒变暗（§4；焦点底上 dim 仍可读，聚焦态效果出图确认） */
        lv_obj_set_style_text_color(s_rowMain[v], lv_color_hex(dead ? uiHexDim() : (focused ? uiHexBg() : uiHexFg2())), 0);
        lv_obj_set_style_text_color(s_rowSub[v], lv_color_hex(focused ? uiHexBg() : uiHexDim()), 0);
        if (favIsBackRow(idx))
        {
            /* 返回行/空态行：返回行配返回图标（三轮优化：用户定案对齐收音机菜单
             * 返回行 LV_SYMBOL_PREV 惯例）；副列空，失效标隐 */
            lv_label_set_text(s_rowIcon[v], idx == 0 && n <= 0 ? "" : LV_SYMBOL_PREV);
            lv_obj_set_style_text_font(s_rowIcon[v], &lv_font_montserrat_14, 0);
            lv_label_set_text(s_rowSub[v], "");
            lv_obj_add_flag(s_rowDead[v], LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(s_rowMain[v], n > 0 ? "返回" : (idx == 0 ? "暂无收藏" : "返回"));
            lv_obj_set_width(s_rowMain[v], 254); /* 返回行无副列，恒全宽（防上一行收口残留） */
            continue;
        }
        const FavItem *it = favStoreGet(idx);
        /* 行图标（二轮优化：传统收音机=电波发射塔 U+F519/网收=无线信号 U+F1EB，
         * FontAwesome 三字形字体；原 AUDIO(喇叭)/WIFI 语义不清——用户 2026-10-18 定案） */
        lv_label_set_text(s_rowIcon[v], it->type == 0 ? "\xEF\x94\x99" : "\xEF\x87\xAB");
        lv_obj_set_style_text_font(s_rowIcon[v], &font_favicons_18, 0);
        lv_label_set_text(s_rowMain[v], it->name);
        char sub[28];
        if (it->type == 0)
        {
            if (it->radio.freqKhz >= 100000u) /* ≥100MHz=FM 段按 MHz；SW/MW/LW 按 kHz */
                snprintf(sub, sizeof(sub), "%.1fMHz", it->radio.freqKhz / 1000.0);
            else
                snprintf(sub, sizeof(sub), "%lukHz", (unsigned long)it->radio.freqKhz);
        }
        else
            snprintf(sub, sizeof(sub), "%s", netSrcName(it->net.src));
        lv_label_set_text(s_rowSub[v], sub);
        /* 主名宽度随副列实测宽收口（2026-11-03 标准档 16px）：内容区 302、主名左 38、
         * 副列右缘 300 → 254−subW（留 8px 呼吸）；失效行 ✗ 占 32px → 222−subW。
         * LONG_DOT 下超宽出省略号，绝不压副列/红叉（互审 P1-3）。 */
        {
            lv_obj_update_layout(s_rowSub[v]);
            int sw = (int)lv_obj_get_width(s_rowSub[v]);
            int mw = (dead ? 222 : 254) - sw;
            if (mw < 60) mw = 60;
            lv_obj_set_width(s_rowMain[v], mw);
        }
        /* 失效叉前缀（二轮优化：弃「失效」汉字，红 ✗ 前缀于右列文本前——用户定案；
         * 位置=副文本实测宽动态取，贴其左 14px 处） */
        if (dead)
        {
            lv_obj_update_layout(s_rowSub[v]);
            int sw = (int)lv_obj_get_width(s_rowSub[v]);
            lv_obj_align(s_rowDead[v], LV_ALIGN_RIGHT_MID, -(sw + 14), 0);
            lv_obj_set_style_text_color(s_rowDead[v], lv_color_hex(UI_RED), 0);
            lv_label_set_text(s_rowDead[v], "\xEF\x80\x8D");
            lv_obj_clear_flag(s_rowDead[v], LV_OBJ_FLAG_HIDDEN);
        }
        else
        {
            lv_obj_align(s_rowSub[v], LV_ALIGN_RIGHT_MID, -4, 0);
            lv_obj_add_flag(s_rowDead[v], LV_OBJ_FLAG_HIDDEN);
        }
    }
    /* 滚动条 */
    if (s_track && s_thumb)
    {
        if (rows <= FAV_VIS)
            lv_obj_add_flag(s_track, LV_OBJ_FLAG_HIDDEN);
        else
        {
            lv_obj_remove_flag(s_track, LV_OBJ_FLAG_HIDDEN);
            int h = 5 * FAV_ROW_H;
            int th = h * FAV_VIS / rows;
            if (th < 14) th = 14;
            lv_obj_set_height(s_thumb, th);
            lv_obj_set_y(s_thumb, (h - th) * s_winStart / (rows - FAV_VIS));
        }
    }
}

static void favMove(int steps)
{
    int rows = favRowsN();
    s_delPend = -1; /* 焦点移动取消待删除确认 */
    int nf = ((s_focus + steps) % rows + rows) % rows;
    if (nf == s_focus) return;
    s_focus = nf;
    if (s_focus < s_winStart) s_winStart = s_focus;
    if (s_focus >= s_winStart + FAV_VIS) s_winStart = s_focus - FAV_VIS + 1;
    favRepaint();
}

/* ===== 生命周期 ===== */
static void fav_delete_cb(lv_event_t *e)
{
    (void)e;
    if (s_toastTimer)
    {
        lv_timer_del(s_toastTimer);
        s_toastTimer = NULL;
    }
    favValidateStop(); /* 失效校验调度随页删清（生命周期 1；tick 内 s_scr 守卫双保险） */
    s_toast = NULL; /* 对象随屏销毁 */
    s_scr = NULL;
    s_delPend = -1;
}

static void fav_create(lv_obj_t *scr)
{
    s_scr = scr;
    lv_obj_set_style_bg_color(scr, lv_color_hex(uiHexBg()), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(scr, LV_SCROLLBAR_MODE_OFF);

    /* v1.6 交互规范：退出=长按返回行/空态长按（项目规范.md 交互惯例节）；
     * 旧「双击返回来源页」自创手势退役，s_from 返回栈已删 */

    s_titleLbl = lv_label_create(scr);
    lv_obj_set_style_text_font(s_titleLbl, &font_cn_22, 0);
    lv_obj_set_style_text_color(s_titleLbl, lv_color_hex(uiHexBrand()), 0);
    lv_label_set_text(s_titleLbl, "收藏");
    lv_obj_align(s_titleLbl, LV_ALIGN_TOP_LEFT, 6, 4);

    s_cntLbl = lv_label_create(scr);
    lv_obj_set_style_text_font(s_cntLbl, uiFontSmall(), 0);
    lv_obj_set_style_text_color(s_cntLbl, lv_color_hex(uiHexDim()), 0);
    lv_obj_align(s_cntLbl, LV_ALIGN_TOP_RIGHT, -10, 10);

    s_emptyLbl = lv_label_create(scr);
    lv_obj_set_style_text_font(s_emptyLbl, &font_cn_22, 0);
    lv_obj_set_style_text_color(s_emptyLbl, lv_color_hex(uiHexDim()), 0);
    lv_label_set_text(s_emptyLbl, "暂无收藏");
    lv_obj_center(s_emptyLbl);
    lv_obj_add_flag(s_emptyLbl, LV_OBJ_FLAG_HIDDEN); /* 空态改行表达（v1.6 对齐 savednet） */

    for (int v = 0; v < FAV_VIS; v++)
    {
        s_rows[v] = lv_obj_create(scr);
        lv_obj_set_size(s_rows[v], 306, FAV_ROW_H);
        lv_obj_set_pos(s_rows[v], 4, FAV_LIST_Y + v * FAV_ROW_STEP);
        lv_obj_set_style_radius(s_rows[v], UI_RADIUS_ROW, 0);
        lv_obj_set_style_border_width(s_rows[v], 0, 0);
        lv_obj_set_style_pad_all(s_rows[v], 2, 0);
        lv_obj_clear_flag(s_rows[v], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(s_rows[v], LV_SCROLLBAR_MODE_OFF);

        s_rowIcon[v] = lv_label_create(s_rows[v]);
        lv_obj_set_style_text_font(s_rowIcon[v], &lv_font_montserrat_14, 0);
        lv_obj_align(s_rowIcon[v], LV_ALIGN_LEFT_MID, 4, 0);

        s_rowMain[v] = lv_label_create(s_rows[v]);
        lv_obj_set_style_text_font(s_rowMain[v], uiFontBody(), 0);
        lv_obj_align(s_rowMain[v], LV_ALIGN_LEFT_MID, 36, 0); /* 36=23px 图标位（x4 起）+9px 呼吸间距（用户定案） */
        lv_label_set_long_mode(s_rowMain[v], LV_LABEL_LONG_DOT); /* 宽度在 render 按副列实测宽收口 */

        s_rowSub[v] = lv_label_create(s_rows[v]);
        lv_obj_set_style_text_font(s_rowSub[v], uiFontSmall(), 0); /* 副列=值列，恒小号 */
        lv_obj_align(s_rowSub[v], LV_ALIGN_RIGHT_MID, -4, 0);

        s_rowDead[v] = lv_label_create(s_rows[v]); /* 失效红 ✗（二轮优化：叉前缀贴右列文本左侧） */
        lv_obj_set_style_text_font(s_rowDead[v], &font_favicons_18, 0);
        lv_obj_set_style_text_color(s_rowDead[v], lv_color_hex(UI_RED), 0);
        lv_obj_align(s_rowDead[v], LV_ALIGN_RIGHT_MID, -4, 0);
        lv_label_set_text(s_rowDead[v], "");
    }

    s_track = lv_obj_create(scr);
    lv_obj_set_size(s_track, 3, 5 * FAV_ROW_H);
    lv_obj_set_pos(s_track, 314, FAV_LIST_Y);
    lv_obj_set_style_bg_color(s_track, lv_color_hex(uiHexPanelHi()), 0);
    lv_obj_set_style_radius(s_track, 1, 0);
    lv_obj_set_style_border_width(s_track, 0, 0);
    lv_obj_set_style_pad_all(s_track, 0, 0);
    s_thumb = lv_obj_create(s_track);
    lv_obj_set_size(s_thumb, 3, 40);
    lv_obj_set_style_bg_color(s_thumb, lv_color_hex(uiHexBrandDim()), 0);
    lv_obj_set_style_radius(s_thumb, 1, 0);
    lv_obj_set_style_border_width(s_thumb, 0, 0);
    lv_obj_set_style_pad_all(s_thumb, 0, 0);

    s_focus = 0;
    s_winStart = 0;
    s_delPend = -1;
    favValidateStart(); /* QTFM 进页即判（首帧带标）；本地/订阅分步走（§4） */
    favRepaint();
    lv_obj_add_event_cb(scr, fav_delete_cb, LV_EVENT_DELETE, NULL);
}

static void fav_on_event(DialEvent ev, int8_t steps)
{
    switch (ev)
    {
    case DIAL_UP:
    case DIAL_DOWN:
    case DIAL_HOLD_UP:
    case DIAL_HOLD_DOWN:
        favMove(steps > 0 ? (steps < 3 ? (int)steps : 3) : (steps > -3 ? (int)steps : -3));
        break;
    case DIAL_CLICK:
        s_delPend = -1;
        if (favIsBackRow(s_focus))
        {
            app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250); /* 返回行=回主页 */
            break;
        }
        if (favStoreCount() > 0)
            favPlay(s_focus); /* 数据行=跳转收听 */
        break;
    case DIAL_DOUBLE_CLICK:
        break; /* v1.6 交互规范：双击不用于导航（旧「返回来源页」自创手势退役） */
    case DIAL_LONG_PRESS: {
        /* 对齐 savednet 长按分派：数据行=两段删除（武装→再长按执行）；返回行/空态=退出 */
        int n = favStoreCount();
        if (n <= 0 || favIsBackRow(s_focus))
        {
            app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
            break;
        }
        if (s_delPend == s_focus && lv_tick_get() - s_delAt < 3000)
        {
            char msg[48];
            snprintf(msg, sizeof(msg), "已删除:%s", favStoreGet(s_focus)->name);
            msg[45] = msg[44] = msg[43] = '.'; /* 粗截尾（长名 toast 简版） */
            favStoreDel(s_focus);
            /* 失效标志随删同步搬移（互审 P1-5：防死标贴邻条；校验进行中删条同覆盖） */
            {
                int nn = favStoreCount();
                for (int i = s_focus; i < nn && i < FAV_MAX; i++) s_valid[i] = s_valid[i + 1];
                if (nn < FAV_MAX) s_valid[nn] = FAVV_UNKNOWN;
            }
            s_delPend = -1;
            if (s_focus >= favStoreCount() && s_focus > 0) s_focus--;
            if (s_winStart > s_focus) s_winStart = s_focus;
            favRepaint();
            favToast(msg);
        }
        else
        {
            s_delPend = s_focus; /* 第一按：武装（照 savednet/preset 两段删除先例） */
            s_delAt = lv_tick_get();
            favToast("再长按删除");
        }
        break;
    }
    default:
        break;
    }
}

const AppPage favPage = {fav_create, fav_on_event, NULL, CTX_FAV};

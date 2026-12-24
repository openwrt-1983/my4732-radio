/**
 * @file NetRadioUI.cpp
 * @brief 网络收音机页面（2026-09-27 布局 v4：RadioUI 顶栏 + 多行列表 + 状态底栏）
 *
 * 布局（320×170 横屏）：
 *   顶栏（对齐 RadioUI 坐标尺寸）[codec 44][NET 38][时钟 78][WIFI 26][音量 40][电池 48]
 *   主区 左=分类多行列表（5 汉字宽） 右=电台多行列表（滚动窗口 4 行，选中蓝底）
 *   底栏 [播放状态][码率/缓冲][播放时长][缓冲池条][计数]
 * 手势：旋转=移动选中（电台态停转 600ms 自动切台） 单击=播放暂停(分类态=确认播第1台)
 *       双击=波段轮盘（列表/播放页统一，改绑方案 §2.4）
 *       长按=主菜单 8 项：分类(二级直选)/音量/波段/后台/播放源/频谱/界面(偏好)/主页
 *       播放页回列表=菜单「界面」翻偏好（§10：分类确认在播放页语境留在播放页）
 * 纯 LVGL + NetRadio.h 访问器（板载时钟经 uiNetClockStr，SNTP 对时）。
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "NetRadioUI.h"
#include "UiTopbar.h" /* P1-5 顶栏右四件共享构建 */
#include "UiTheme.h"
#include "NetRadio.h"
#include "NetSrc.h" /* 播放源枚举与视图过滤（docs/网络收音机播放源与QTFM方案.md §3.2） */
#include "VolumeMapLogic.h" /* voladj_apply：音量弹窗步进纯函数（音量失灵 P0-1） */
#include "Radio.h"
#include "CastService.h" /* cast_arb_active（§13.8 功放闸守卫） */
#include "RadioUI.h" /* radioPage（波段弹窗跳转收音机页） */
#include "RadioUiHw.h"
#include "SubSync.h"    /* 2.26.2 播放中强制刷新（docs/播放中刷新订阅方案.md） */
#include "SubSyncUI.h"  /* 2.26.2 刷新进度弹窗 */
#include <lvgl.h>
#include <stdio.h>

#ifdef ARDUINO
#include <Arduino.h>
#include "WifiProv.h" /* 进页前收配网会话（首次引导首页=配网页的内存冲突，2026-09-28） */
#define NETDBG(...) LOG_PRINTF(__VA_ARGS__)
#else
#define NETDBG(...) ((void)0)
#endif

#include "NetRadioPlayUI.h" /* 播放页覆盖层（方案 docs/网络收音机播放页方案.md） */
#include "NetSrcPicker.h" /* 双击「源·类弹层」V4（docs/网收双击源类弹层方案.md） */
#include "RadioSub.h"     /* 2.25.0 弹层刷新行（订阅目录 TXT） */
#include "PodSub.h"       /* 2.25.0 弹层刷新行（播客） */
#include "NetLogo.h" /* 焦点台台标预取（docs/网络收音机台标图方案.md v2.21.5） */
#include "VolumeMap.h" /* 离页音量真源落盘（互审 P2-8） */
#include "UiFont.h"    /* 字体档位（电台行/菜单值列/调整弹窗，docs/字体大小切换方案.md §4.3#6） */
#include "HwKeys.h"  /* 物理按键动作池（物理按键与收藏方案 §5.2） */
#include "FavUI.h"   /* 收藏动作入口（FAV_ADD） */
#include "FavStore.h" /* 收藏去重查询/删（收藏功能补全方案 §2.2） */

LV_FONT_DECLARE(font_cn_16);
LV_FONT_DECLARE(font_mono_14); /* §26 定宽数字（DIN）：列表页播放时长 */
LV_FONT_DECLARE(font_mono_16); /* §26：列表页顶栏时钟 */
LV_FONT_DECLARE(font_cn_22);
LV_FONT_DECLARE(font_heart_24); /* 收藏心形（U+F004 单字形 24px；收藏功能补全 §2.4） */
LV_FONT_DECLARE(font_heart_18); /* 值列心形（18px；二轮优化：值列弃汉字改心形符号） */

/* 色板对齐 RadioUiPriv.h */

/* ===== 几何 ===== */
#define LIST_Y 26
#define LIST_H 118         /* y26..144（5 行） */
#define ROW_H 22
#define ROW_STRIDE 23
#define VIS_ST_MAX 5       /* 电台行对象数上限（数组维度；标准档 5 行全用） */
#define CAT_MAX_ROWS 4
/* 电台行档位几何（字体大小方案 §4.3#6）：大字档行盒 28/行距 29/可见 4 行
 * （y 2/31/60/89，底 117 ≤ 盒高 118）；ROW_H/ROW_STRIDE 宏保留给豁免的分类行 */
static int visSt(void)      { return uiFontBig() ? 4 : 5; } /* 用户定案 2026-11-03：标准档保 5 行（2+4×23+22=116≤118） */
static int stRowH(void)     { return uiFontBig() ? 28 : ROW_H; }
static int stStride(void)   { return uiFontBig() ? 29 : ROW_STRIDE; }
/* 分类列大字几何（用户定 2026-10-03 分类名称需要大字；QTFM 13 类均 3 字名=72px，
 * 标签宽放大字档 74 容纳）：标题条 16→22、行盒 22→26、行距 23→30、可见 4→3 行
 * （y 26/56/86，底 112 ≤ 盒高 118）；面板宽随档 catW()：标准 92 不变零回归，大字 112 容 4 字名（用户定三轮） */
static int visCat(void)     { return uiFontBig() ? 3 : CAT_MAX_ROWS; }
static int catRowH(void)    { return uiFontBig() ? 26 : ROW_H; }
static int catStride(void)  { return uiFontBig() ? 30 : ROW_STRIDE; }
static int catY0(void)      { return uiFontBig() ? 26 : 24; } /* 标准档 16px：标题条 20 +4 间隙（原 16+4） */
#define BOTTOM_Y 146
#define BOTTOM_H 22        /* 与顶栏同高 */
#define BUF_BAR_W 134 /* 2026-11-03：状态块 62→68 容「启动中.../WiFi连接中」不滚动，缓冲条让 6px（右缘 270 不动） */
#define CAT_W_STD 110      /* 左分类面板（标准档）：2.26.44 用户定案「分类:列表=35%:65%」——
                            * 110:204（工作区 314px）=35.0%:65.0%（原 126:188=40:60）；
                            * 内宽 110−22=88px=5 汉字（16px 档） */
#define ST_X_STD 96        /* 右列表起点（旧值；现行 stX()=catW()+4 动态，此宏未消费） */
/* 面板宽函数化（用户定 2026-10-03 三轮：大字分类须容 4 字名 96px）：
 * 2.26.44 35/65 定案后两档同宽 110（大字档 22px 字 → 内宽 96px=4 字）；
 * ST_X=catW()+4=114；右列 blk=204、行宽 194 */
static int catW(void) { return 110; } /* 2.26.44 两档统一 35% 列宽（原 126=40%） */
static int stX(void)  { return catW() + 4; }
static int stRowW(void) { return 320 - stX() - 2 - 10; } /* 电台行宽=box−10（右缘滚动条位） */

/* ===== 交互状态 ===== */
enum NetUiState : uint8_t { NU_NORMAL = 0, NU_MENU, NU_SUB, NU_ADJ, NU_PLAY, NU_PICK }; /* +NU_PICK 双击源类弹层（弹层方案 §3.3；NU_BANDLIST 已随 §17.22 NET 项退役） */
enum Mode : uint8_t { MODE_STATION = 0, MODE_CATEGORY };
enum MenuIdx : uint8_t { MI_CAT = 0, MI_SRC, MI_VOL, MI_UI, MI_SPEC, MI_BGP, MI_FAV, MI_HOME, MI_N }; /* 菜单排序方案 v1.1 §U7：分类/播放源/音量/波段/界面/频谱/后台/收藏/主页；界面与双击改绑方案 §2.1 +MI_CAT 分类(三期改名)/+MI_UI 界面偏好；MI_PLAY 播放页菜单入口除名（改偏好直达）；自由值方案 §4.2 MI_LIGHT 删除；收藏功能补全方案 §2.2 +MI_FAV（主页前）。位序依赖面=MENU_ICONS 下标数组+外部旋格步数（sim/钩子/'O'） */
/* L1 行图标（按条目索引；menuRepaint 滚窗渲染取用；与 MenuIdx 严格同序） */
static const char *MENU_ICONS[MI_N] = {
    LV_SYMBOL_LIST, /* 分类（三期改名 §10） */
    LV_SYMBOL_LIST, /* 播放源（方案 §6） */
    LV_SYMBOL_VOLUME_MAX,
    LV_SYMBOL_IMAGE, /* 界面（列表/播放页；9.6 存在 0xF03E，互审核） */
    LV_SYMBOL_AUDIO, /* 频谱风格（AUDIO 复用：音频可视化） */
    LV_SYMBOL_PLAY, /* v2.16 后台播放（PLAY 复用：9.6 无 REPLAY symbol） */
    "\xEF\x80\x84", /* 收藏=heart U+F004（收藏功能补全 §2.4；UTF-8 EF 80 84，挂
                     * font_heart_24 专用字体，menuRepaint 按行切字体——montserrat
                     * 无该区字形，混用渲染空白） */
    LV_SYMBOL_HOME
};
enum AdjKind : uint8_t { ADJV_VOL = 0 }; /* ADJV_LIGHT 随亮度入口删除退役（自由值方案 §4.2） */
enum SubKind : uint8_t { SUBK_SRC = 0, SUBK_CAT }; /* 二级菜单种类；SUBK_LIGHT 已退役（自由值方案 §4.2）；SUBK_CAT=分类直选（改绑方案 §9） */

/* ===== 控件 ===== */
/* fwd decl: fastTimerCb cites sub helpers before definition */
static void subBuild(void);
static void subRepaint(void);

static lv_obj_t *s_codecLbl = NULL;   /* [codec] 44x22 @(2,2) 黄底 */
static lv_obj_t *s_netBlk = NULL;     /* [NET] 38x22 @(48,2) */
static uint8_t s_netSig = 0xFF;       /* NET 两级色脏检查（0=暗 1=亮；2026-11-03） */
static lv_obj_t *s_clockLbl = NULL;   /* [时钟] 78x22 @(120,2) = RadioUI clockBlk */
static lv_obj_t *s_wifiBlk = NULL;    /* [WIFI] 26x22 @(200,2) = RadioUI wifiBlk */
static lv_obj_t *s_wifiCv = NULL;     /* WiFi 自绘图标 canvas（v2.23.198 四版） */
static lv_obj_t *s_wifiNumLbl = NULL;
static lv_obj_t *s_volIconLbl = NULL; /* [音量] 40x22 @(228,2) = RadioUI volBlk */
static lv_obj_t *s_volValLbl = NULL;
static UiBattGauge s_battGauge;       /* [电池] 48x22 @(270,2) 五段组件（标题栏方案 §C.3） */
static lv_obj_t *s_catBox = NULL;     /* 左分类列表 */
static lv_obj_t *s_catTitle = NULL;   /* 左栏标题条 label（当前播放源名，用户定 2026-10-02） */
static lv_obj_t *s_catRows[CAT_MAX_ROWS];
static lv_obj_t *s_catRowLbl[CAT_MAX_ROWS];
static int s_catRowsN = 0;
static lv_obj_t *s_stBox = NULL;      /* 右电台列表（滚动窗口） */
static lv_obj_t *s_stRows[VIS_ST_MAX];
static lv_obj_t *s_stRowLbl[VIS_ST_MAX];
static lv_obj_t *s_stPlay[VIS_ST_MAX];    /* 播放行图标（LV_SYMBOL_PLAY） */
static lv_obj_t *s_stFav[VIS_ST_MAX];     /* 收藏行右缘心形（三轮优化 #3：已收藏台标心） */
static lv_obj_t *s_stScroll = NULL;   /* 右列表滚动条 */
static lv_obj_t *s_stThumb = NULL;
static lv_obj_t *s_catScroll = NULL;  /* 左列表滚动条（分类超可见行数时显示） */
static lv_obj_t *s_catThumb = NULL;
static lv_obj_t *s_stateBlk = NULL;   /* 底栏播放状态 */
static lv_obj_t *s_stateLbl = NULL;
static lv_obj_t *s_timeLbl = NULL;    /* 底栏播放时长 */
static lv_obj_t *s_bufFill = NULL;    /* 缓冲池填充（底区即缓冲进度条） */
static lv_obj_t *s_peakL = NULL;      /* 左声道峰值柱（绿） */
static lv_obj_t *s_peakR = NULL;      /* 右声道峰值柱（亮青） */
static lv_obj_t *s_capL = NULL;       /* 左声道峰值帽（柱右端竖标，缓回落——UI 八项优化 2026-10-27 需求7，参考播放页 FFT 帽） */
static lv_obj_t *s_capR = NULL;       /* 右声道峰值帽 */
static int s_capWL = 0;               /* 左帽宽状态（px；跟随上升/每 tick -1 缓降） */
static int s_capWR = 0;               /* 右帽宽状态 */
static lv_obj_t *lv_cntLbl = NULL;    /* 计数角标 */
/* 主菜单（RadioUI 同款白面板）：L1 8 项 5 行窗口 + 竖向滚动条 + 播放源/分类二级 5 行窗口 + 调整弹窗 */
#define MENU_ROW_H 25
#define MENU_ROW_STEP 26
#define MENU_PANEL_W 196
#define MENU_VIS 5
static lv_obj_t *s_menuPanel = NULL;   /* L1：分类/音量/波段/后台/播放源/频谱/界面/主页 */
static lv_obj_t *s_mRows[MENU_VIS];
static lv_obj_t *s_mIcons[MENU_VIS];
static lv_obj_t *s_mLbls[MENU_VIS];
static lv_obj_t *s_mVals[MENU_VIS];
static lv_obj_t *s_mTrack = NULL, *s_mThumb = NULL; /* L1 竖向滚动条（RadioUI 同款） */

/* 二级面板（播放源/分类二级：返回+行集，5 行窗口 + 滚动条；方案 §3.6/§9） */
#define NSUB_VIS 5
/* 缓冲维度独立宏：SUB_TEXT_ROWS 仅作 s_subText 数组维度，容 QTFM 13 类+返回=14+余量 */
#define SUB_TEXT_ROWS 16
static_assert(QTFM_CAT_N + 1 <= SUB_TEXT_ROWS, "分类二级缓冲不足（QtfmStations 扩容须同步 SUB_TEXT_ROWS）");
static lv_obj_t *s_subPanel = NULL;
static lv_obj_t *s_sbRows[NSUB_VIS];
static lv_obj_t *s_sbIcons[NSUB_VIS];
static lv_obj_t *s_sbLbls[NSUB_VIS];
static lv_obj_t *s_sbVals[NSUB_VIS]; /* 二级值列（行值居右小字，与一级菜单同格式；全局走查 2026-10-12） */
static lv_obj_t *s_sbTrack = NULL, *s_sbThumb = NULL;
static char s_subText[SUB_TEXT_ROWS][24];
static char s_subVal[SUB_TEXT_ROWS][8]; /* 值列快照（居右小字，与一级菜单同格式；全局走查 2026-10-12） */
static int s_subFocus = 0;
static uint8_t s_subKind = SUBK_SRC; /* 二级种类（播放源/分类） */
static uint8_t s_l1Focus = 0;    /* 进二级前的一级焦点（返回恢复） */
static uint8_t s_adjReturn = NU_MENU; /* 调整弹窗返回目标（MENU/SUB，方案 §3.6） */

static lv_obj_t *s_adjPanel = NULL;    /* 调整弹窗（白底居中，同 RadioUI） */
static lv_obj_t *s_adjTag = NULL;
static lv_obj_t *s_adjVal = NULL;
static lv_obj_t *s_menuLbl = NULL;     /* 旧三行菜单兼容占位（不再使用） */

static lv_timer_t *s_refreshTimer = NULL;
static lv_timer_t *s_fastTimer = NULL;    /* 30ms 峰值柱动画 */
static uint32_t s_settleAt = 0;           /* 停转自动播锚点（uiMillis，0=无挂起） */
#define NET_SETTLE_MS 600                 /* 焦点停稳判定：连转打断计时，停稳即切台 */
static int s_wL = 0, s_wR = 0, s_wB = 0;  /* 峰值柱/缓冲条当前渲染宽度（插值） */
static uint32_t s_pageGen = 0;
static uint8_t s_uiState = NU_NORMAL;
static uint8_t s_menuReturn = NU_NORMAL; /* 菜单关闭返回态（从播放页呼出时回 NU_PLAY 覆盖层） */
static uint8_t s_pickReturn = NU_NORMAL; /* 源类弹层关闭返回态（弹层方案 §3.3 六点-f：open 时置位，close/落地/超时恢复） */
static bool s_pendingUiOpen = false; /* 进页直达旗（改绑方案 §2.2/P0-1：netCreate 置，refreshTimerCb 屏身份判定后开覆盖层——netCreate 期活动屏还是上一页，直接开会挂旧屏随切页动画删除） */
static uint8_t s_mode = MODE_STATION;
static uint8_t s_menuFocus = 0;
static uint8_t s_adjKind = ADJV_VOL;

static uint32_t s_menuAt = 0; /* 菜单闲置计时（5s 自动关，同 RadioUI） */
static uint32_t s_switchAt = 0;
static uint32_t s_adjAt = 0;  /* 调整弹窗计时（3s 自动关） */
static int s_catIdx = 0;      /* 视图内分类 idx（经 srcCatCur() 映射真实类，方案 §3.2） */
static int s_catWin = 0;      /* 左分类列表窗口起点（4 行滚窗，互审 P1-1） */
static int s_stIdx = 0;
static int s_winStart = 0;
static uint8_t s_srcLocal = NSRC_RADIO; /* 乐观播放源（本页唯一写者，切源即置；方案 §5 N3） */
static int s_volLocal = -1;   /* 乐观音量缓存（-1=无；调整态按完整 steps 累加，快照追上即清） */
static int8_t s_muteLocal = -1; /* 乐观静音覆盖（-1=无；0/1=已发命令待快照确认） */

/* 收藏跳转落位（三轮优化 #4，用户 2026-10-18）：跳转目标 (真实类, 台 idx) 挂起槽，
 * netCreate 消费一次。cmd_play 的类/台要到 doPlay 连接成功才落任务侧 cur_*，create
 * 既有的 cur_cat 反查链读到的是旧会话=落位错类错焦点；这里用跳转已知坐标直设视图 */
static int s_focusPendCat = -1; /* -1=无挂起 */
static int s_focusPendIdx = -1;

void netUiFocusPending(int cat, int idx)
{
    s_focusPendCat = cat;
    s_focusPendIdx = idx;
}

/* 跳转落位消费（netCreate 与页活跃 200ms tick 共用；只消费一次）。返回 true=本次消费。
 * 2026-11-14 用户报障根修：RC 远程点播/收藏回放时设备若已停在网收页，app_ui_go 为
 * no-op → netCreate 不跑 → 挂起焦点永不消费 → **声音切了但设备屏分类/节目表停在
 * 旧视图**。tick 侧兜消费覆盖「页已活跃」路径。 */
static bool applyFocusPending(void)
{
    if (s_focusPendCat < 0)
        return false;
    int cat = s_focusPendCat;
    s_focusPendCat = -1;
    s_stIdx = s_focusPendIdx;
    s_focusPendIdx = -1;
    static const uint8_t SRCS[3] = {NSRC_RADIO, NSRC_PODCAST, NSRC_QTFM};
    s_srcLocal = NSRC_RADIO;
    s_catIdx = 0;
    for (int si = 0; si < 3; si++)
    {
        bool found = false;
        int cc = netradio_src_cat_count(SRCS[si]);
        for (int vi = 0; vi < cc; vi++)
            if (netradio_src_cat_at(SRCS[si], vi) == cat)
            {
                s_srcLocal = SRCS[si];
                s_catIdx = vi;
                found = true;
                break;
            }
        if (found) break;
    }
    /* 分类滚窗对准目标（4 行窗：目标可见优先靠上） */
    s_catWin = (s_catIdx >= 4) ? s_catIdx - 3 : 0;
    return true;
}

/* ===== 六修 §2.A T5/T6 换台目标记忆（RAM 会话级；快照回填=只记成功播放过的台） ===== */
static void repaintLists(void); /* fwd decl：定义在列表区段（netUiTuneTo 引用） */
/* per-cat 类内上次台 idx：真实类 0..CFG_CAT_MAX-1 与 QTFM 虚拟类 NRC_QTFM_CAT..+13。
 * 分段判据显式防脏值（互审 P1-3）；真实段上界取 NRC_QTFM_CAT=120 宽容界（实际
 * CFG_CAT_MAX=8，快照 catIdx 源头域合法，脏值不可达，界内容忍零越界风险） */
static int16_t s_catLast[NRC_POD_CAT + NRC_POD_FEED_MAX]; /* -1=无记忆（首次访问懒初始化）
                                                           * 2.25.1 根修：原 133 项只覆盖真实类+QTFM，
                                                           * 播客虚拟类 160..163 越界写穿 s_settleAt
                                                           * （136<<16→停稳锚恒过期→每拍重播倒腾） */
static bool s_catLastInit = false;
static int16_t s_srcLastCat[NSRC_N] = {-1, -1, -1}; /* per-source 上次播放真实类 */
static int16_t s_srcLastIdx[NSRC_N] = {-1, -1, -1}; /* 类内台 idx */
static bool catIdValid(int cat)
{
    return (cat >= 0 && cat < NRC_QTFM_CAT) ||
           (cat >= NRC_QTFM_CAT && cat < NRC_QTFM_CAT + QTFM_CAT_N) ||
           netSrcIsPodCat(cat);
}
/* 切类/切源目标解析：该类上次播放过的台（使用时刻对 count 钳位，互审 P1-3），
 * 无记忆/越界回退 0（第一条电台） */
static int lastIdxOr0(int cat)
{
    if (!catIdValid(cat) || !s_catLastInit)
        return 0;
    if (cat < 0 || cat >= (int)(sizeof(s_catLast) / sizeof(s_catLast[0])))
        return 0; /* 越界硬守卫（新虚拟段扩类必须先扩数组） */
    int v = s_catLast[cat];
    int cnt = netradio_station_count(cat);
    if (v < 0 || v >= cnt)
        return 0;
    return v;
}
/* 快照回填：NP_PLAYING 且台位有效时记 per-cat last（含 favPlay/后台恢复等全部
 * 播放来源；页面关闭期间 bg 播放不记录=下次进页首拍回填，可接受） */
static void catLastFeed(const NetRadioStatus &st)
{
    if (!s_catLastInit)
    {
        for (int i = 0; i < (int)(sizeof(s_catLast) / sizeof(s_catLast[0])); i++)
            s_catLast[i] = -1;
        s_catLastInit = true;
    }
    if (st.playState == NP_PLAYING && st.stationIdx >= 0 && catIdValid(st.catIdx) &&
        st.catIdx >= 0 && st.catIdx < (int)(sizeof(s_catLast) / sizeof(s_catLast[0])))
        s_catLast[st.catIdx] = (int16_t)st.stationIdx;
}
/* per-source last 记录（切源离场时调用：仅记确实在播且属该源的坐标） */
static void srcLastFeed(uint8_t src, const NetRadioStatus &st)
{
    if (src < NSRC_N && st.src == src && st.stationIdx >= 0 && catIdValid(st.catIdx))
    {
        s_srcLastCat[src] = (int16_t)st.catIdx;
        s_srcLastIdx[src] = (int16_t)st.stationIdx;
    }
}
/* 切源/切类统一投播入口（六修总纲：先彻底停旧，再起新目标；目标不可播=只停不投）。
 * 落位：列表页窗口/焦点/播放页预览（互审 P2-4） */
static void netUiTuneTo(int cat, int idx, bool preview)
{
    netradio_cmd_stop_stream(); /* 先停旧（R1：原切源/切类入口零停流动作） */
    int cnt = netradio_station_count(cat);
    if (cat >= 0 && cnt > 0)
    {
        if (idx < 0 || idx >= cnt)
            idx = lastIdxOr0(cat);
        netradio_cmd_play(cat, idx);
        s_stIdx = idx;
        s_winStart = 0;
        if (s_stIdx > 0)
        {
            int vis = visSt();
            s_winStart = s_stIdx - vis + 1;
            if (s_winStart < 0) s_winStart = 0;
        }
        if (preview)
        {
            netPlayUI_setPreviewName(netradio_station_name(cat, idx));
            netPlayUI_setPreviewIdx(idx);
        }
    }
    else
    {
        s_stIdx = 0;
        s_winStart = 0;
    }
    repaintLists();
}

/* ===== 播放源视图映射（UI 侧薄封装；过滤实现在 NetRadio 层） ===== */
static uint8_t srcEff(void)
{
    uint8_t s = s_srcLocal;
    return netSrcValid(s) ? s : NSRC_RADIO;
}
static int srcCatCount(void) { return netradio_src_cat_count(srcEff()); }
static int srcCatAt(int vi) { return netradio_src_cat_at(srcEff(), vi); }
/* 当前选中视图类 → 真实分类 idx（越界回退 0；空视图返回 **-1**——弹层方案 §9
 * 前置修复（互审 P0-1 实证）：旧返 0 会让空源切换误播真实类 0 并经 cast_arb_take
 * 抢推送仲裁。-1 下游全链安全已核：rcCount/rcCatOk/station_count/name/cid/row_ids
 * 负守卫齐全，netUiTuneTo cat>=0 守卫只停不投，repaintLists cnt=0 右栏全隐） */
static int srcCatCur(void)
{
    int n = srcCatCount();
    if (n <= 0) return -1;
    if (s_catIdx < 0 || s_catIdx >= n) s_catIdx = 0;
    int c = srcCatAt(s_catIdx);
    return c >= 0 ? c : 0;
}

static void refreshTimerCb(lv_timer_t *t);

/* 前置声明：菜单/波段/调整弹窗机制定义在 refreshTimerCb 之后（超时联动需提前引用） */
static void menusCloseAll(void);
static void menuRepaint(void);
static void adjShow(bool show);
static void subBuild(void);   /* 子菜单构建（定义在后） */
static void subRepaint(void);
static void subOpenKind(uint8_t kind); /* 二级打开（SUBK_SRC/SUBK_CAT） */
static void netKeyToast(const char *msg); /* 按键 toast（实现在 netUiKeyAction 段；弹层门拦复用） */

/* ===== 小工具 ===== */
static lv_obj_t *make_blk(lv_obj_t *parent, lv_coord_t w, lv_coord_t h, lv_coord_t x,
                          lv_coord_t y, uint32_t bg)
{
    lv_obj_t *blk = lv_obj_create(parent);
    lv_obj_set_size(blk, w, h);
    lv_obj_set_pos(blk, x, y);
    lv_obj_set_style_radius(blk, 3, 0);
    lv_obj_set_style_pad_all(blk, 0, 0);
    lv_obj_set_style_border_width(blk, 0, 0);
    lv_obj_set_style_bg_color(blk, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(blk, LV_OPA_COVER, 0);
    lv_obj_remove_flag(blk, LV_OBJ_FLAG_SCROLLABLE);
    return blk;
}

static lv_obj_t *blk_label(lv_obj_t *blk, const char *txt)
{
    lv_obj_t *lbl = lv_label_create(blk);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(uiHexBg()) /* 规则1a:彩块字色=bg 槽 */, 0);
    lv_obj_center(lbl);
    lv_label_set_text(lbl, txt);
    return lbl;
}

static lv_obj_t *make_row(lv_obj_t *parent, lv_coord_t w, lv_coord_t h, lv_coord_t x, lv_coord_t y,
                          const lv_font_t *font)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_set_size(row, w, h);
    lv_obj_set_pos(row, x, y);
    lv_obj_set_style_radius(row, 3, 0);
    lv_obj_set_style_pad_hor(row, 6, 0);
    lv_obj_set_style_pad_ver(row, 0, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_bg_color(row, lv_color_hex(uiHexPanel()), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *lbl = lv_label_create(row);
    lv_obj_set_style_text_font(lbl, font, 0); /* 字体随调用点（字体大小方案新-P1-1：分类行豁免/电台行随档/菜单行无视觉使用） */
    lv_obj_set_style_text_color(lbl, lv_color_hex(uiHexFg2()), 0);
    lv_obj_center(lbl);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_width(lbl, w - 12);
    lv_label_set_text(lbl, "");
    return row;
}

/* ===== 列表区重绘（分类行/电台行/滚动条/计数角标） =====
 * 旋转事件路径的轻量刷新：只动列表选中与窗口，不碰顶栏/底栏快照
 * （每格全量 label 重排加重 LVGL 线程负载，拨轮跟手整改 2026-09-28）；
 * 200ms 全量定时器 refreshTimerCb 复用本函数。 */
static void repaintLists(void)
{
    if (!s_catBox) return;
    NetRadioStatus st;
    netradio_get_status(&st);

    /* --- 左：分类列表（视图过滤 + 4 行窗口 + 源标题条；选中行底色分焦点亮/暗蓝，
     * 边框统一弱化——用户定 2026-10-02，替代原黄/青强边框方案） --- */
    if (s_catTitle)
        lv_label_set_text(s_catTitle, netSrcName(srcEff()));
    {
        bool catFocused = (s_mode == MODE_CATEGORY);
        int cc = srcCatCount();
        if (s_catIdx >= cc) s_catIdx = cc - 1;
        if (s_catIdx < 0) s_catIdx = 0;
        if (s_catWin > s_catIdx) s_catWin = s_catIdx;
        if (s_catIdx > s_catWin + visCat() - 1) s_catWin = s_catIdx - visCat() + 1;
        if (s_catWin > cc - visCat()) s_catWin = cc - visCat();
        if (s_catWin < 0) s_catWin = 0;
        for (int r = 0; r < CAT_MAX_ROWS; r++) /* 上界=对象数恒 4；r≥visCat() 显式 hidden（防档位切换幽灵行） */
        {
            int vi = s_catWin + r;
            if (cc == 0)
            {
                /* 空视图提示行（互审 P2-6 口径；订阅源未同步 vs 本地无分类） */
                if (r == 0)
                {
                    lv_obj_remove_flag(s_catRows[0], LV_OBJ_FLAG_HIDDEN);
                    lv_obj_set_style_bg_color(s_catRows[0], lv_color_hex(uiHexPanel()), 0);
                    lv_obj_set_style_text_color(s_catRowLbl[0], lv_color_hex(uiHexDim()), 0);
                    lv_label_set_text(s_catRowLbl[0],
                                      srcEff() == NSRC_PODCAST ? "未刷新" : "空目录");
                }
                else
                    lv_obj_add_flag(s_catRows[r], LV_OBJ_FLAG_HIDDEN);
                continue;
            }
            if (r >= visCat() || vi >= cc)
            {
                lv_obj_add_flag(s_catRows[r], LV_OBJ_FLAG_HIDDEN);
                continue;
            }
            lv_obj_remove_flag(s_catRows[r], LV_OBJ_FLAG_HIDDEN);
            bool sel = (vi == s_catIdx);
            /* 六修 §2.C 选中三态化：选中（无论聚焦）=brandDim 底（四肤含 iPod 均可辨；
             * 弃 panelHi——iPod 肤与 panel 几乎同色）。
             * LCD 单色肤=收藏页反显形态（uiSelRowBg/Fg，2026-10-26 选中形态统一）。
             * 2026-11-05 用户反馈「灰度主题分类选中项太暗」根修：SelRowBg 反显块上
             * Fg2 半调字=低对比发暗——选中行字色统一 uiSelRowFg()（与节目列表对称；
             * 主次区分交给焦点区位置而非牺牲可读性） */
            lv_obj_set_style_bg_color(s_catRows[r],
                                      lv_color_hex(sel ? uiSelRowBg() : uiHexPanel()),
                                      0);
            lv_obj_set_style_text_color(s_catRowLbl[r],
                                        lv_color_hex(sel ? uiSelRowFg() : uiHexFg2()), 0);
            lv_label_set_text(s_catRowLbl[r], netradio_cat_name(srcCatAt(vi)));
        }
    }

    /* --- 右：电台列表滚动窗口（双向跟随焦点；真实类经视图映射；焦点=选中行亮蓝） --- */
    int realCat = srcCatCur();
    int cnt = netradio_station_count(realCat);
    const int vis = visSt();
    if (s_stIdx >= cnt) s_stIdx = cnt - 1;
    if (s_stIdx < 0) s_stIdx = 0;
    if (s_winStart > s_stIdx) s_winStart = s_stIdx;
    if (s_stIdx > s_winStart + vis - 1) s_winStart = s_stIdx - vis + 1;
    if (s_winStart > cnt - vis) s_winStart = cnt - vis;
    if (s_winStart < 0) s_winStart = 0;
    bool stFocused = (s_mode == MODE_STATION);
    for (int i = 0; i < VIS_ST_MAX; i++)
    {
        int idx = s_winStart + i;
        lv_obj_t *row = s_stRows[i];
        lv_obj_t *lbl = s_stRowLbl[i];
        if (i >= vis || idx >= cnt)
        {
            lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_remove_flag(row, LV_OBJ_FLAG_HIDDEN);
        bool sel = (idx == s_stIdx);
        bool playing = (sel && st.playState != NP_IDLE && st.playState != NP_PAUSED &&
                        st.catIdx == realCat && st.stationIdx == idx);
        /* 收藏行心形（三轮优化 #3）：逐行取稳定 id 查收藏态；命中时名字右让位防打点被盖 */
        uint16_t favCat = 0;
        uint32_t favStn = 0;
        bool faved = netradio_row_ids(realCat, idx, &favCat, &favStn) &&
                     favStoreHasNet(srcEff(), favCat, favStn);
        if (faved)
        {
            lv_obj_clear_flag(s_stFav[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_pad_right(lbl, 20, 0);
        }
        else
        {
            lv_obj_add_flag(s_stFav[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_pad_right(lbl, 0, 0);
        }
        lv_obj_set_style_bg_color(row,
                                  lv_color_hex(sel ? uiSelRowBg() : uiHexPanel()),
                                  0);
        /* 六修 §2.C 电台行三态化（对齐类别行）：选中（无论聚焦）=brandDim 底；
         * 字色=聚焦 Fg / 未聚焦 Fg2（原未聚焦选中=panel 底+Dim 字，与未选中不可辨）。
         * LCD 单色肤=收藏页反显形态（uiSelRowBg/Fg，2026-10-26 选中形态统一）。
         * 2026-11-05 用户反馈「灰度主题分类/节目选中项太暗」根修：SelRowBg 反显块上
         * Fg2 半调字=低对比发暗——选中行字色统一 uiSelRowFg()（反显块必须高对比字，
         * 两栏对称；主次区分交给焦点区位置而非牺牲可读性） */
        lv_obj_set_style_text_color(lbl, lv_color_hex(sel ? uiSelRowFg() : uiHexFg2()), 0);
        lv_label_set_text(lbl, netradio_station_name(realCat, idx));
        uiFontNoteMissing(lv_label_get_text(lbl), lv_obj_get_style_text_font(lbl, LV_PART_MAIN)); /* 附录 I：外部导入台名缺字检测 */
        /* 选中行跑马灯（用户定 2026-10-04 五轮）：超宽台名循环滚动不换行（短文本静止）；
         * 非选中行 LONG_DOT 截断（现状）。仅在模式变化时切换，防每帧重启动画。
         * 滚动速度用默认 anim_duration（v9 移除了 set_anim_speed API） */
        lv_label_long_mode_t wantMode = sel ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT;
        if (lv_label_get_long_mode(lbl) != wantMode)
            lv_label_set_long_mode(lbl, wantMode); /* 设宽后切模式（LONG_DOT 快照坑同源注意） */
        /* 播放行：图标占左侧 24px 让位区（图标居中，左右间隔对称） */
        lv_obj_set_style_pad_left(lbl, playing ? (uiFontBig() ? 32 : 24) : 0, 0); /* 大字档 m24 图标让位区 32（方案新-P2-5） */
        if (playing)
        {
            /* 图标颜色按数据流状态：有数据=绿 / 未获取到数据流=灰 */
            bool hasData = (st.playState == NP_PLAYING && st.bufferPct > 0);
            lv_obj_set_style_text_color(s_stPlay[i],
                                        lv_color_hex(hasData ? UI_OK : UI_GRAY), 0);
            lv_obj_remove_flag(s_stPlay[i], LV_OBJ_FLAG_HIDDEN);
        }
        else
            lv_obj_add_flag(s_stPlay[i], LV_OBJ_FLAG_HIDDEN);
    }

    /* --- 滚动条（列表超出可见范围时显示；行区已留宽度不覆盖） --- */
    {
        int trackY = 4, trackH = LIST_H - 8;
        if (cnt > 0)
        {
            /* 右列表：常显（107 > 4 行）。cnt=0（目录空：ConfigStore 挂载失败/门户
             * 未初始化）时跳过几何计算——trackH/cnt 除零=IntegerDivideByZero 真机
             * 崩溃（2026-09-28），改隐藏滚动条 */
            int th = vis * trackH / cnt;
            if (th < 12) th = 12;
            int maxOff = cnt - vis;
            int off = maxOff > 0 ? (s_winStart * (trackH - th) / maxOff) : 0;
            lv_obj_set_size(s_stThumb, 4, th);
            lv_obj_set_pos(s_stThumb, stRowW() + 4, trackY + off); /* 滑块固定右缘轨道列 */
            lv_obj_set_pos(s_stScroll, stRowW() + 4, trackY);
            lv_obj_remove_flag(s_stScroll, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(s_stThumb, LV_OBJ_FLAG_HIDDEN);
        }
        else
        {
            lv_obj_add_flag(s_stScroll, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_stThumb, LV_OBJ_FLAG_HIDDEN);
        }
        /* 左列表：视图分类数超可见行数才显示（cc>0 守卫防除零）；轨道对齐分类行区（标题条下方） */
        int cc = srcCatCount();
        if (cc > visCat())
        {
            /* 大字档标题条 22 高：轨道 y20→26、高 LIST_H-24→LIST_H-32（到面板底留 4） */
            const int cTrackY = uiFontBig() ? 26 : 20, cTrackH = uiFontBig() ? (LIST_H - 32) : (LIST_H - 24);
            int cth = visCat() * cTrackH / cc;
            if (cth < 12) cth = 12;
            int cmax = cc - visCat();
            int coff = s_catWin < cmax ? (s_catWin * (cTrackH - cth) / cmax) : (cTrackH - cth);
            lv_obj_set_size(s_catThumb, 4, cth);
            lv_obj_set_pos(s_catThumb, catW() - 8, cTrackY + coff);
            lv_obj_set_pos(s_catScroll, catW() - 8, cTrackY); /* 轨道同步定位（防创建值漂移） */
            lv_obj_remove_flag(s_catScroll, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(s_catThumb, LV_OBJ_FLAG_HIDDEN);
        }
        else
        {
            lv_obj_add_flag(s_catScroll, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_catThumb, LV_OBJ_FLAG_HIDDEN);
        }
    }

    /* --- 计数角标（恒显示：字体方案 §4.3#6 的减法隐藏已按用户 2026-10-11 决策恢复；
     * 底栏槽位固定无重叠（x2+w68 / x71+w62 / x136+w134 / x272+w46），label 恒 montserrat_14 无溢出面） --- */
    lv_obj_remove_flag(lv_obj_get_parent(lv_cntLbl), LV_OBJ_FLAG_HIDDEN);
    if (s_mode == MODE_STATION)
        lv_label_set_text_fmt(lv_cntLbl, "%d/%d", cnt > 0 ? s_stIdx + 1 : 0, cnt);
    else
        lv_label_set_text(lv_cntLbl, "");
}

/* ===== 200ms 轮询 ===== */
static lv_obj_t *s_netScr = NULL; /* §7.13 刀3：本页屏身份（netCreate 存/deleteCb 清） */

static void refreshTimerCb(lv_timer_t *t)
{
    (void)t;
    if (!s_catBox) return;
    /* 页已活跃时的跳转落位消费（RC 远程点播/收藏回放；netCreate 只在进页跑一次，
     * 页原就在=app_ui_go no-op → 挂起焦点永不消费 → 设备屏停在旧分类/旧节目表。
     * 声音已切但显示没切 = 2026-11-14 用户报障现场） */
    if (applyFocusPending())
    {
        s_winStart = s_stIdx - visSt() / 2;
        if (s_winStart < 0) s_winStart = 0;
        s_uiState = NU_NORMAL;
        s_mode = MODE_STATION;
        repaintLists();
    }
    /* 源类弹层超时/取消关闭后的状态归位（§17.22.6 P0-3 同款滞留清理；
     * 落地路径已在 netPickCommit 即时归位，此处兜取消/超时拍） */
    if (s_uiState == NU_PICK && !netSrcPicker_isOpen())
        s_uiState = s_pickReturn;
    /* §7.13 刀3 降级自愈：页面在但后端任务未跑（创建失败/defer/自删）→ 400ms 节流
     * 重试 page_enter（幂等：take 二次调用零副作用、gen 递增无害）。判据用
     * netradio_task_running 不靠返回值（互审 P1-4：连带兜「返回 gen 但任务随后
     * 自删」的隐性死态）。屏身份守卫（s_pendingUiOpen 同款）：netBandApply 跳
     * 收音机页的 400ms 淡出窗内不重建（防白装会话随即被 radioCreate 拆掉，码审 P1-3）。
     * **复活门 v2（2.26.8，取证 R1 实锤）**：cast_airplay_owning() 只覆盖
     * owner 在持/会话在播——preempt 尾部 release 会把 owner 交还成 NONE，其后的
     * SETUP 窗（client 连接/事件通道/PLAYING 前）owning=false，自愈就在这里把
     * 刚全停的网收复活（heal retry→page_enter→doPlay→audio up），吃掉推送会话
     * 内存=「Failed to create event port task」推流失声。改用推送窗口谓词
     * cast_push_window_active()（take 起点→真会话结束 release 全程）。 */
    if (s_netScr && lv_screen_active() == s_netScr && !cast_push_window_active() &&
        (s_pageGen == 0 || !netradio_task_running()))
    {
        static uint32_t s_healAt = 0;
        if (uiMillis() - s_healAt >= 400)
        {
            s_healAt = uiMillis();
            s_pageGen = netradio_cmd_page_enter();
            NETDBG("[NETRADIO] heal retry gen=%u task=%d\n",
                   (unsigned)s_pageGen, (int)netradio_task_running());
        }
    }
    /* 进页直达播放页（改绑方案 §2.2/P0-1）：netCreate 期 lv_screen_active() 仍是上一页
     * （app_ui_go 先 create 后 load、旧屏动画完自删），此时开覆盖层会挂旧屏→随动画删除→悬垂；
     * 置旗延到首个「活动屏=本页屏」的 200ms 节拍才开 */
    if (s_pendingUiOpen && lv_screen_active() == lv_obj_get_screen(s_catBox))
    {
        s_pendingUiOpen = false;
        if (!netPlayUI_isOpen())
        {
            netPlayUI_setPreviewName(NULL);
            netPlayUI_setPreviewIdx(-1);
            netPlayUI_open();
            /* §17.12.3：带盘跳入（§17.2-B）保持 NU_WHEEL——本行原无条件 NU_PLAY 是
             * 「能播但显示缺失/拨轮变切台」根因（盘活而网收状态机不知，直达链拆散
             * §17.9 不变式；互审全赋值点枚举=本行是最后一洞）；覆盖层照开、事件归盘 */
            s_uiState = NU_PLAY; /* 2026-11-05：轮盘/列表跨页在场态退役（入口已删） */
        }
    }
    uiWheelTick(); /* 轮盘停稳落地+3s 自动关闭兜底（幂等空转；2026-11-05 起网收页不再持盘） */
    netPlayUI_refresh(); /* 播放页覆盖层 200ms 全量刷新（未打开时空转返回） */
    NetRadioStatus st;
    netradio_get_status(&st);
    catLastFeed(st); /* 六修 §2.A T6：快照回填 per-cat last（只记成功播放过的台） */
    /* 乐观值确认/覆盖：任务快照追上乐观值 → 清缓存跟随快照；未追上 → 显示乐观值
     * （s_volLocal 按完整 steps 累加，修快速连转丢步；s_muteLocal 不再恒 false 覆盖真实静音态） */
    if (s_volLocal >= 0)
    {
        if (st.volume == (uint8_t)s_volLocal)
            s_volLocal = -1;
        else
            st.volume = (uint8_t)s_volLocal;
    }
    if (s_muteLocal >= 0)
    {
        bool real = st.muted;
        st.muted = s_muteLocal != 0;
        if (real == st.muted) s_muteLocal = -1;
    }

    /* --- 顶栏：codec/码率 合并块（NET 左侧全部剩余空间） --- */
    if (st.codec[0] && st.bitrateKbps)
        lv_label_set_text_fmt(s_codecLbl, "%s/%uK", st.codec, (unsigned)st.bitrateKbps);
    else if (st.codec[0])
        lv_label_set_text_fmt(s_codecLbl, "%s/--K", st.codec);
    else
        lv_label_set_text(s_codecLbl, "--");

    /* --- 顶栏：NET 指示（2026-11-03 固定 NET：错误只在底栏描述，不再显示 ERR/橙底。
     * 保留亮/暗两级中性色：会话活跃/连接中=亮档 data 底 + bg 字；其余=暗档 dataDim 底
     * + fg 字（浅肤 dataDim 上原 bg 字对比仅 1.5~1.7，fg 字九肤 4.3~8.9）。
     * NP_RECONNECT 归亮档：防自动重连时顶栏变暗、底栏却橙字报错自相矛盾） --- */
    {
        bool netActive = (st.playState == NP_PLAYING || st.playState == NP_PAUSED ||
                          st.playState == NP_CONNECTING || st.playState == NP_RECONNECT);
        if ((uint8_t)netActive != s_netSig)
        {
            s_netSig = (uint8_t)netActive;
            lv_obj_set_style_bg_color(s_netBlk,
                                      lv_color_hex(netActive ? uiHexData() : uiHexDataDim()), 0);
            lv_obj_set_style_text_color(lv_obj_get_child(s_netBlk, 0),
                                        lv_color_hex(netActive ? uiHexBg() : uiHexFg()), 0);
        }
    }

    /* --- 顶栏：时钟（RadioUI clockBlk 78x22 mont16） --- */
    {
        char ck[12];
        uiNetClockStr(ck, sizeof(ck));
        lv_label_set_text(s_clockLbl, ck);
    }

    /* --- 顶栏：WiFi 三态（v2.23.197：判据全局口径；绿块=已连 / 暗青+红「!」=开未连 /
     * 熄灭槽灰=关。v2.23.198 四版：自绘掩膜图标（图标色=块上 bg 色规则1a；衬底=块色）；
     * 无缓存每刷重设） --- */
    {
        uint8_t ws = uiWifiStateGlobal();
        uint8_t wl = uiWifiLevelGlobal();
        uint32_t blk = (ws == WIFI_ST_CONNECTED) ? UI_OK
                     : (ws == WIFI_ST_DISCONNECTED) ? uiHexDataDim() : LED_OFF_COL;
        lv_obj_set_style_bg_color(s_wifiBlk, lv_color_hex(blk), 0);
        if (ws == WIFI_ST_CONNECTED)
        {
            uiWifiIconDraw(s_wifiCv,
                           (wl >= 3) ? UIWIFI_SHAPE_T3 : (wl == 2) ? UIWIFI_SHAPE_T2 : UIWIFI_SHAPE_T1,
                           uiHexBg(), blk);
            lv_obj_add_flag(s_wifiNumLbl, LV_OBJ_FLAG_HIDDEN);
        }
        else if (ws == WIFI_ST_DISCONNECTED)
        {
            uiWifiIconDraw(s_wifiCv, UIWIFI_SHAPE_FAN, uiHexBg(), blk);
            lv_label_set_text(s_wifiNumLbl, "!");
            lv_obj_set_style_text_color(s_wifiNumLbl, lv_color_hex(0xFFFFFF), 0);
            lv_obj_set_style_bg_color(s_wifiNumLbl, lv_color_hex(UI_RED), 0);
            lv_obj_remove_flag(s_wifiNumLbl, LV_OBJ_FLAG_HIDDEN);
        }
        else
        {
            uiWifiIconDraw(s_wifiCv, UIWIFI_SHAPE_OFF, uiHexBg(), blk);
            lv_obj_add_flag(s_wifiNumLbl, LV_OBJ_FLAG_HIDDEN);
        }
    }

    /* --- 顶栏：音量图标（同 RadioUI：静音=MUTE） --- */
    lv_label_set_text(s_volIconLbl, st.muted ? LV_SYMBOL_MUTE : LV_SYMBOL_VOLUME_MAX);
    lv_label_set_text_fmt(s_volValLbl, "%d", st.volume);

    /* --- 顶栏：五段电池（同 RadioUI，标题栏方案 §C.3；组件内建脏检查） --- */
    uiBattGaugeUpdate(&s_battGauge, uiBatteryPct(),
                      uiBatteryCharging() || uiBatteryOnUsb(), uiBatteryValid());

    /* --- 列表区（分类/电台/滚动条/计数）由 repaintLists 统一重绘 --- */
    repaintLists();

    /* --- 底栏：播放状态 / 码率缓冲 / 时长 / 缓冲池 --- */
    {
        const char *stx;
        uint32_t bgc = uiHexData();
        if (st.errInfo[0] || st.playState == NP_RECONNECT)
        {
            /* §7.17/§7.32 + 2026-11-03 顶栏 NET 固定：底栏成为唯一错误通道。
             * 过程态（启动中…/重试 n/5/恢复 n/5/系统升级中）青底直显原文；真错误橙底：
             * 中文用户文案（含非 ASCII 字节）原文直显，纯英文内部串归「网络错误」。 */
            if (strncmp(st.errInfo, "恢复 ", 7) == 0 ||
                strncmp(st.errInfo, "重试 ", 7) == 0 ||
                strncmp(st.errInfo, "启动中", 9) == 0 ||
                strcmp(st.errInfo, "系统升级中") == 0)
            {
                stx = st.errInfo;
                bgc = uiHexData();
            }
            else
            {
                bool hasCn = false;
                for (const char *q = st.errInfo; *q; q++)
                    if ((uint8_t)*q >= 0x80) { hasCn = true; break; }
                stx = hasCn ? st.errInfo : "网络错误";
                bgc = UI_ORANGE;
            }
        }
        else if (st.playState == NP_PAUSED) { stx = "已暂停"; }
        else if (st.playState == NP_PLAYING) { stx = "播放中"; }
        else if (st.playState == NP_CONNECTING) { stx = "连接中..."; }
        else if (st.wifiState == NW_CONNECTING) { stx = "WiFi连接中"; }
        else { stx = "停止"; bgc = uiHexDataDim(); }
        lv_obj_set_style_bg_color(s_stateBlk, lv_color_hex(bgc), 0);
        lv_label_set_text(s_stateLbl, stx);
    }
    lv_label_set_text_fmt(s_timeLbl, "%02u:%02u:%02u",
                          (unsigned)(st.playSeconds / 3600),
                          (unsigned)((st.playSeconds / 60) % 60),
                          (unsigned)(st.playSeconds % 60));
    {
        int w = (int)((int32_t)(BUF_BAR_W - 2) * st.bufferPct / 100);
        if (w < 0) w = 0;
        if (w > BUF_BAR_W - 2) w = BUF_BAR_W - 2;
        lv_obj_set_width(s_bufFill, w);
    }

    /* --- 底栏条形动画由 fastTimerCb 驱动（30ms） --- */

    /* --- 菜单/弹窗超时与值联动（同 RadioUI：菜单 5s 闲置关，调整弹窗 3s 回来源） --- */
    uint32_t nowMs = uiMillis();
    if (s_uiState == NU_MENU || s_uiState == NU_SUB)
    {
        if (nowMs - s_menuAt > 5000) menusCloseAll();
        else if (s_uiState == NU_SUB)
        {
            subBuild(); /* 分类星标/行值联动（他处修改也如实反映） */
            subRepaint();
        }
        else menuRepaint(); /* 音量等值联动刷新 */
    }

    else if (s_uiState == NU_ADJ)
    {
        if (nowMs - s_adjAt > 3000)
        {
            adjShow(false);
            s_uiState = s_adjReturn; /* 回来源（MENU/SUB/直呼出的 NORMAL/PLAY） */
            if (s_uiState == NU_SUB) { subBuild(); subRepaint(); }
            else if (s_uiState == NU_MENU) menuRepaint();
            /* NU_NORMAL/NU_PLAY：列表/播放页由周期刷新定时器自绘，无需立即重绘 */
        }
        else if (s_adjKind == ADJV_VOL)
            lv_label_set_text_fmt(s_adjVal, "%d", st.volume);
        /* ADJV_LIGHT 分支已随亮度入口删除退役（自由值方案 §4.2；弹窗现仅音量一种） */
    }
}

/* ===== 30ms 快速定时器：峰值柱/缓冲条插值动画（丝滑） ===== */
/* 2026-11-05：netBandApply 挂起跳页协议整块退役（轮盘 NET 项删除，网收页不再
 * 落地传统波段——切换走主菜单；主菜单路径的停流/功放交还由既有页切换链负责） */
static void fastTimerCb(lv_timer_t *t)
{
    (void)t;
    if (!s_peakL) return;
    /* 停转自动播（交互校准 2026-09-29）：旋转只移焦点，停稳 600ms 切台——
     * 消除"每格一次 connect"的连环切台与命令死窗；菜单/调整/轮盘态不触发。
     * 六修 T6：MODE_CATEGORY（列表页切类）同挂本锚——停稳投播新类目标台
     * （上次播放过的台优先）；播放页 KA_CAT 立即播不经此锚 */
    if (s_settleAt && uiMillis() - s_settleAt >= NET_SETTLE_MS &&
        ((s_uiState == NU_NORMAL && s_mode == MODE_STATION) || s_uiState == NU_PLAY))
    {
        s_settleAt = 0;
        if (s_stIdx >= 0 && s_stIdx < netradio_station_count(srcCatCur()))
        {
            netradio_cmd_play(srcCatCur(), s_stIdx); /* 视图→真实类映射（方案 §3.2） */
            s_muteLocal = 0; /* 乐观解除静音（快照确认后清覆盖；显示跟随真实态） */
            netradio_cmd_mute(false);
        }
        /* v2.21.4：预览不在此清除——保持到快照翻新（doPlay 入口即翻名）由 PlayUI
         * 自动确认清除，杜绝"新名→闪回旧名→新名"的快照滞后窗口 */
    }
    else if (s_settleAt && uiMillis() - s_settleAt >= NET_SETTLE_MS &&
             s_uiState == NU_NORMAL && s_mode == MODE_CATEGORY)
    {
        /* 六修 T6 分类停稳投播：先停旧（netUiTuneTo 内 stop_stream）再播新类
         * 目标台（lastIdxOr0 优先）；0 台类=只停（互审 P1-2） */
        s_settleAt = 0;
        netUiTuneTo(srcCatCur(), -1, false);
    }
    NetRadioStatus st;
    netradio_get_status(&st);
    if (s_volLocal >= 0) st.volume = (uint8_t)s_volLocal;
    /* 目标宽度 */
    int tl = 0, tr = 0, tb = 0;
    if (st.playState == NP_PLAYING) { /* 仅数据流正常时跟随电平，其余衰减到 0 */
        uint8_t l = 0, r = 0;
        netradio_get_levels(&l, &r);
        tl = (int)((int32_t)(BUF_BAR_W - 2) * l / 100);
        tr = (int)((int32_t)(BUF_BAR_W - 2) * r / 100);
    }
    tb = (int)((int32_t)(BUF_BAR_W - 2) * st.bufferPct / 100);
    /* 插值：每 tick 向目标靠拢 40%（约 4~5 tick 收敛，视觉平滑） */
    s_wL += (tl - s_wL) * 2 / 5;
    s_wR += (tr - s_wR) * 2 / 5;
    s_wB += (tb - s_wB) * 2 / 5;
    if (s_wL < 0) s_wL = 0;
    if (s_wR < 0) s_wR = 0;
    if (s_wB < 0) s_wB = 0;
    lv_obj_set_width(s_peakL, s_wL);
    lv_obj_set_width(s_peakR, s_wR);
    lv_obj_set_width(s_bufFill, s_wB);
    /* 峰值帽（需求7）：跟随上升、每 tick -1px 缓降（20ms tick=50px/s，慢于播放页 FFT
     * 帽 100px/s=「缓慢回落」；不低于当前柱宽）。右缘钉峰值位（x=1+capW-2）；capW<2
     * 时 x=1 缩进条内=天然隐藏。非播放态 tl/tr=0 → 帽随柱归零路径成立 */
    if (s_wL >= s_capWL) s_capWL = s_wL;
    else if (s_capWL > 0) s_capWL--;
    if (s_capWL < s_wL) s_capWL = s_wL;
    if (s_wR >= s_capWR) s_capWR = s_wR;
    else if (s_capWR > 0) s_capWR--;
    if (s_capWR < s_wR) s_capWR = s_wR;
    lv_obj_set_x(s_capL, 1 + (s_capWL > 2 ? s_capWL - 2 : 0));
    lv_obj_set_x(s_capR, 1 + (s_capWR > 2 ? s_capWR - 2 : 0));
    lv_obj_set_width(s_capL, s_capWL > 2 ? 2 : 0); /* capW<2 隐藏（互审 P1-4：残线/残点钳制） */
    lv_obj_set_width(s_capR, s_capWR > 2 ? 2 : 0);

    netPlayUI_tick(); /* 播放页覆盖层 30ms 渲染（未打开时空转返回） */
}

/* ===== 主菜单（RadioUI 同款白面板风格） =====
 * L1：音量/波段/播放页/亮度/主页（图标+文字+值列，选中蓝底白字）
 * 波段二级：返回/NET(当前)/20 传统波段，选传统波段→切收音机页
 * 音量/亮度：白底居中调整弹窗（旋转调值即时生效，短按确认，3s 超时回菜单） */ 
static void menuShow(bool show)
{
    if (!s_menuPanel) return;
    if (show)
    {
        lv_obj_remove_flag(s_menuPanel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_menuPanel); /* 覆盖播放页覆盖层之上（同屏 z 序） */
    }
    else
        lv_obj_add_flag(s_menuPanel, LV_OBJ_FLAG_HIDDEN);
}

static void adjShow(bool show)
{
    if (!s_adjPanel) return;
    if (show)
    {
        lv_obj_remove_flag(s_adjPanel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_adjPanel);
    }
    else
        lv_obj_add_flag(s_adjPanel, LV_OBJ_FLAG_HIDDEN);
}

/* L1 行重绘（RadioUI 同款：选中蓝底白字，值列小字；5 行窗口 + 右缘竖向滚动条） */
static void menuRepaint(void)
{
    NetRadioStatus st;
    netradio_get_status(&st);
    /* 窗口：选中行居中跟随（同 RadioUI renderRows / 二级 subRepaint） */
    int win = 0;
    if (MI_N > MENU_VIS)
    {
        win = s_menuFocus - 2;
        if (win < 0) win = 0;
        if (win > MI_N - MENU_VIS) win = MI_N - MENU_VIS;
    }
    /* 竖向滚动条：thumb 高=窗口占比，y=窗口偏移占比；条目≤窗口时整条 */
    if (s_mThumb)
    {
        const int trackH = MENU_ROW_STEP * MENU_VIS;
        int th = trackH, ty = 0;
        if (MI_N > MENU_VIS)
        {
            th = trackH * MENU_VIS / MI_N;
            if (th < 12) th = 12;
            ty = (trackH - th) * win / (MI_N - MENU_VIS);
        }
        lv_obj_set_size(s_mThumb, 3, th);
        lv_obj_set_pos(s_mThumb, 0, ty);
    }
    for (int r = 0; r < MENU_VIS; r++)
    {
        if (!s_mRows[r]) continue;
        int idx = win + r;
        if (idx >= MI_N)
        {
            lv_label_set_text(s_mLbls[r], "");
            lv_label_set_text(s_mVals[r], "");
            lv_label_set_text(s_mIcons[r], "");
            lv_obj_set_style_bg_opa(s_mRows[r], LV_OPA_TRANSP, 0);
            continue;
        }
        char txt[24] = "";
        char val[16] = "";
        bool valHeart = false; /* 二轮优化：值列心形符号时按行切 font_heart_18 */
        if (idx == MI_CAT)
        {
            /* 分类（三期改名 §10，原「切换分类」）：值列=视图焦点分类名，UTF-8 安全截 4 汉字
             * （val 仅 16B，门户类名上限 48B 防压条目文字，互审 P2-2） */
            snprintf(txt, sizeof(txt), "分类");
            const char *cn = netradio_cat_name(srcCatCur());
            int used = 0, chars = 0;
            while (cn && cn[used] && chars < 4)
            {
                if ((cn[used] & 0xC0) != 0x80) chars++; /* 首字节才计字符 */
                used++;
            }
            while (cn && cn[used] && (cn[used] & 0xC0) == 0x80) used++; /* 补齐末字符续字节 */
            if (used > 0) snprintf(val, sizeof(val), "%.*s", used, cn);
            else snprintf(val, sizeof(val), "--");
        }
        else if (idx == MI_VOL) { snprintf(txt, sizeof(txt), "音量"); snprintf(val, sizeof(val), "%d", st.volume); }
        else if (idx == MI_BGP) { snprintf(txt, sizeof(txt), "后台"); snprintf(val, sizeof(val), "%s", netradio_bg_playing() ? "开" : "关"); } /* v2.16§18；用户改名 */
        else if (idx == MI_SRC) { snprintf(txt, sizeof(txt), "播放源"); snprintf(val, sizeof(val), "%s", netSrcName(srcEff())); } /* 方案 §6 */
        else if (idx == MI_SPEC) { snprintf(txt, sizeof(txt), "频谱"); snprintf(val, sizeof(val), "%s", netradio_spec_style() ? "山脊" : "柱状"); } /* 频谱风格方案 §2.1 案 C */
        else if (idx == MI_UI) { snprintf(txt, sizeof(txt), "界面"); snprintf(val, sizeof(val), "%s", netradio_ui_pref() ? "播放页" : "列表"); } /* 值列=持久偏好非现态（改绑方案 §2.2，互审 P2-3） */
        else if (idx == MI_FAV)
        {
            /* 收藏功能补全 §2.2+二轮优化：值列=心形符号（已收藏显心/未收藏与无在播
             * 均空白，弃汉字与「--」——用户 2026-10-18 定案）；字体随行尾 valHeart 切换 */
            snprintf(txt, sizeof(txt), "收藏");
            uint16_t c = 0;
            uint32_t s = 0;
            if (st.stationIdx >= 0 && netradio_cur_ids(&c, &s) && favStoreHasNet(st.src, c, s))
            {
                snprintf(val, sizeof(val), "%s", "\xEF\x80\x84");
                valHeart = true;
            }
        }
        else if (idx == MI_HOME) { snprintf(txt, sizeof(txt), "主页"); } /* v3：由「返回主页」改名（两台统一） */
        bool sel = (idx == s_menuFocus);
        lv_obj_set_style_bg_opa(s_mRows[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        if (sel) lv_obj_set_style_bg_color(s_mRows[r], lv_color_hex(uiSelRowBg()), 0);
        lv_obj_set_style_text_color(s_mLbls[r], lv_color_hex(sel ? uiSelRowFg() : uiHexDim()), 0);
        lv_label_set_text(s_mLbls[r], txt);
        lv_obj_set_style_text_color(s_mVals[r], lv_color_hex(sel ? uiSelRowFg() : uiHexDim()), 0);
        lv_label_set_text(s_mVals[r], val);
        /* 收藏行值列心形按行切字体（二轮优化；行标签复用，其余行复位 cn_14） */
        lv_obj_set_style_text_font(s_mVals[r], valHeart ? &font_heart_18 : uiFontSmall(), 0);
        lv_label_set_text(s_mIcons[r], MENU_ICONS[idx]);
        /* 收藏行按行切 font_heart_24（收藏功能补全 §2.4；行标签复用，其余行复位 montserrat） */
        lv_obj_set_style_text_font(s_mIcons[r], idx == MI_FAV ? &font_heart_24 : &lv_font_montserrat_24, 0);
        lv_obj_set_style_text_color(s_mIcons[r], lv_color_hex(sel ? uiSelRowFg() : uiHexDim()), 0);
    }
}

/* ===== 二级子菜单（种类参数化，互审 P1-6；SUBK_LIGHT 已退役，自由值方案 §4.2） ===== */

/* 当前行数：播放源 4（返回/三源）；分类 1+视图类数（§9，QTFM=14） */
static int subRowsN(void)
{
    if (s_subKind == SUBK_CAT) return 1 + srcCatCount();
    return NSRC_N + 1;
}

/* 二级行文本（按种类重建；当前值行尾 " *" 星标，ASCII 互审 P1-2） */
static void subBuild(void)
{
    memset(s_subVal, 0, sizeof(s_subVal)); /* 值列全量重置（跨次重建防残留） */
    if (s_subKind == SUBK_CAT)
    {
        /* 分类直选（改绑方案 §9）：行 0=返回；行 1..N=当前源视图分类，4 汉字截断
         * （互审 P1-7 像素预算：cn_24 行盒≈134px），星标=当前/上次选中分类（cur_cat 经视图反查，
         * 互审 P2-1 措辞：任务侧记忆含开机恢复，非「正在播放」） */
        int n = 0;
        snprintf(s_subText[n++], sizeof(s_subText[0]), "返回");
        int curCat = netradio_cur_cat();
        int cc = srcCatCount();
        for (int i = 0; i < cc && n < SUB_TEXT_ROWS; i++)
        {
            char nm[16];
            netSrcUtf8Truncate(netradio_cat_name(srcCatAt(i)), nm, sizeof(nm), 4);
            snprintf(s_subText[n++], sizeof(s_subText[0]), "%s%s",
                     nm, (srcCatAt(i) == curCat) ? " *" : "");
        }
        return;
    }
    if (s_subKind == SUBK_SRC)
    {
        int n = 0;
        snprintf(s_subText[n++], sizeof(s_subText[0]), "返回");
        for (uint8_t s = 0; s < NSRC_N; s++)
            snprintf(s_subText[n++], sizeof(s_subText[0]), "%s%s",
                     netSrcName(s), (s == srcEff()) ? " *" : "");
    }
}

/* 二级 5 行窗口重绘（选中蓝底白字 + 滚动条；行数随种类） */
static void subRepaint(void)
{
    int rowsN = subRowsN();
    int win = 0;
    if (rowsN > NSUB_VIS)
    {
        win = s_subFocus - 2;
        if (win < 0) win = 0;
        if (win > rowsN - NSUB_VIS) win = rowsN - NSUB_VIS;
    }
    const int trackH = 26 * NSUB_VIS;
    int th = trackH, ty = 0;
    if (th > 0 && rowsN > NSUB_VIS)
    {
        th = trackH * NSUB_VIS / rowsN;
        if (th < 12) th = 12;
        ty = (trackH - th) * win / (rowsN - NSUB_VIS);
    }
    if (s_sbThumb)
    {
        lv_obj_set_size(s_sbThumb, 3, th);
        lv_obj_set_pos(s_sbThumb, 0, ty);
    }
    for (int r = 0; r < NSUB_VIS; r++)
    {
        int idx = win + r;
        bool sel = (idx == s_subFocus);
        lv_obj_set_style_bg_opa(s_sbRows[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        if (sel) lv_obj_set_style_bg_color(s_sbRows[r], lv_color_hex(uiSelRowBg()), 0);
        lv_label_set_text(s_sbLbls[r], idx < rowsN ? s_subText[idx] : "");
        lv_obj_set_style_text_color(s_sbLbls[r], lv_color_hex(sel ? uiSelRowFg() : uiHexDim()), 0);
        lv_label_set_text(s_sbVals[r], idx < rowsN ? s_subVal[idx] : ""); /* 值列（SUBK_LIGHT 退役后暂无写点恒空；机制保留备二级行值复用，审核 P2-1） */
        lv_obj_set_style_text_color(s_sbVals[r], lv_color_hex(sel ? uiSelRowFg() : uiHexDim()), 0);
        lv_label_set_text(s_sbIcons[r], idx >= rowsN ? "" : (idx == 0 ? LV_SYMBOL_PREV : LV_SYMBOL_LIST));
        lv_obj_set_style_text_color(s_sbIcons[r], lv_color_hex(sel ? uiSelRowFg() : uiHexDim()), 0);
    }
}

static void subOpenKind(uint8_t kind)
{
    s_settleAt = 0;       /* 二级同样取消挂起的停转切台 */
    s_l1Focus = s_menuFocus;
    s_subKind = kind;
    subBuild();
    s_subFocus = 0;
    if (kind == SUBK_CAT)
    {
        /* 用户拍板 B：初始焦点=当前分类行（行 0=返回，分类行偏移 +1；钳尾防越界） */
        int rowsN = subRowsN();
        s_subFocus = (s_catIdx + 1 < rowsN) ? (s_catIdx + 1) : (rowsN - 1);
    }
    s_uiState = NU_SUB;
    s_menuAt = uiMillis();
    menuShow(false); /* 一级藏、二级现（同一落点等宽面板，无重叠感） */
    lv_obj_remove_flag(s_subPanel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_subPanel); /* 覆盖层之上 */
    subRepaint();
}

static void subBackToMenu(void)
{
    s_menuFocus = s_l1Focus; /* 恢复进二级前的一级焦点（方案 §3.6） */
    s_uiState = NU_MENU;
    s_menuAt = uiMillis();
    lv_obj_add_flag(s_subPanel, LV_OBJ_FLAG_HIDDEN);
    menuShow(true);
    menuRepaint();
}

static void menuEnter(void)
{
    s_settleAt = 0; /* 进菜单取消挂起的停转切台 */
    s_menuReturn = (s_uiState == NU_PLAY) ? NU_PLAY : NU_NORMAL; /* 覆盖层内呼出：关闭后回播放页 */
    s_uiState = NU_MENU;
    s_menuFocus = 0;
    s_menuAt = uiMillis();
    menuShow(true);
    menuRepaint();
}
static void menusCloseAll(void)
{
    s_uiState = s_menuReturn; /* 从播放页呼出→回 NU_PLAY；列表页呼出→回 NU_NORMAL */
    menuShow(false);
    adjShow(false);
    if (s_subPanel) lv_obj_add_flag(s_subPanel, LV_OBJ_FLAG_HIDDEN);
    netSrcPicker_close(); /* 弹层一并收（防覆盖层遗弃死界面，§17.22 纪律；幂等） */
}

/* 播放源切换（方案 §6 + 六修 §2.A T5 语义变更）：用户定案 2026-10-25——切源=
 * 换台级意图：先彻底停旧流，再播新源下目标类目标台（该源上次播放过的电台优先，
 * 无记忆=第一类第一条）。v1 旧语义「不断流——切源只换浏览视图」废弃。
 * v2：QTFM 多分类（32 省）切过去落分类列表直接见省结构；单类源维持落台列表 */
static void srcSwitchTo(uint8_t ns)
{
    uint8_t old = srcEff();
    ns = netSrcValid(ns) ? ns : NSRC_RADIO;
    if (ns != old)
    {
        NetRadioStatus st;
        netradio_get_status(&st);
        srcLastFeed(old, st); /* 离场前记旧源上次播放坐标（只在播且属旧源才记） */
    }
    s_srcLocal = ns;
    netradio_cmd_set_src(s_srcLocal);
    s_catWin = 0;
    s_mode = (s_srcLocal == NSRC_QTFM && srcCatCount() > 1) ? MODE_CATEGORY : MODE_STATION;
    /* 目标类解析：per-source last 反查当前源视图（真实类遍历 srcCatAt；QTFM 段
     * 直算 vi=lastCat-120）；越界/无记录/反查失败=视图 0 类（第一条电台） */
    int vi = 0, idx = -1;
    int lastCat = (s_srcLastCat[ns] >= 0) ? s_srcLastCat[ns] : -1;
    if (lastCat >= 0)
    {
        int cc = srcCatCount();
        if (lastCat >= NRC_QTFM_CAT && lastCat < NRC_QTFM_CAT + QTFM_CAT_N &&
            ns == NSRC_QTFM)
        {
            int qv = lastCat - NRC_QTFM_CAT;
            if (qv < cc) { vi = qv; idx = s_srcLastIdx[ns]; }
        }
        else if (ns != NSRC_QTFM)
        {
            for (int i = 0; i < cc; i++)
                if (srcCatAt(i) == lastCat) { vi = i; idx = s_srcLastIdx[ns]; break; }
        }
    }
    s_catIdx = vi;
    bool inPlay = (s_uiState == NU_PLAY);
    netUiTuneTo(srcCatCur(), idx, inPlay); /* 先停旧→播新源目标（count=0=只停，互审 P1-2） */
}

/* ===== 双击「源·类弹层」落地链（弹层方案 §3.2/§3.3，预览制单次提交） ===== */

/* 弹层落地（netSrcPicker 回调）：切源+切类+投播一次完成；vi=用户选的分类视图 idx。
 * 同类重播=真重连（禁 no-op 守卫，SUBK_CAT 先例 :1350）；idx=-1 走 lastIdxOr0
 * （该类上次台）；空视图类只停（P0-1 修复后 srcCatCur=-1 安全路径）。 */
static void srcSwitchToCat(uint8_t ns, int vi)
{
    uint8_t old = srcEff();
    ns = netSrcValid(ns) ? ns : NSRC_RADIO;
    if (ns != old)
    {
        NetRadioStatus st;
        netradio_get_status(&st);
        srcLastFeed(old, st); /* 离场前记旧源上次播放坐标 */
    }
    s_srcLocal = ns;
    netradio_cmd_set_src(s_srcLocal);
    s_catWin = 0;
    s_mode = MODE_STATION; /* 弹层选类=「进该类看台」：回列表页焦点直落电台列表
                            * （对齐既有 SUBK_CAT 确认语义 :1453；原 MODE_CATEGORY
                            * 偏离=用户反馈「选完分类焦点应在列表框」） */
    int cc = srcCatCount();
    if (vi < 0 || vi >= cc) vi = 0;
    s_catIdx = vi;
    s_settleAt = 0; /* 停稳锚清（互审 P1-2 b：防关闭回原态后 fastTimerCb 补投播旧焦点台） */
    bool inPlay = (s_pickReturn == NU_PLAY);
    netUiTuneTo(srcCatCur(), -1, inPlay);
}

/* 2.26.2 刷新完成回调：目录已由 radioSubSyncOnce 内 netradio_catalog_reload() 换版，
 * 重绘当前视图并让预测/焦点跟随新数据（页面已离开时由 UI 层守卫跳过）。 */
static void subSyncDoneCb(bool ok)
{
    (void)ok;
    repaintLists();
    refreshTimerCb(NULL);
}

/* netSrcPicker onCommit 落地回调：落地即归位（关层已在 picker 内先行，bandlist 同序） */
static void netPickCommit(uint8_t src, int viewIdx)
{
    if (viewIdx < 0) /* 2.25.0 右列第 0 行「刷新」：只刷新当前源，不切源/不停流 */
    {
        uint8_t kind = (src == NSRC_PODCAST) ? SUB_KIND_POD : SUB_KIND_RADIO;
        /* 2.26.2：播放中强制刷新——当次执行 + 进度弹窗 + 结果反馈
         * （docs/播放中刷新订阅方案.md；暂停本地播放，完成后自动恢复） */
        bool started = subSyncUI_start(kind, subSyncDoneCb);
        if (!started && subSyncForceActive())
            netKeyToast("刷新进行中");
        s_uiState = s_pickReturn;
        refreshTimerCb(NULL);
        return;
    }
    srcSwitchToCat(src, viewIdx);
    s_uiState = s_pickReturn;
    refreshTimerCb(NULL); /* 即时刷新落位（列表/播放页预览） */
}

/* 双击呼出弹层（列表页/播放页共用）：per-source last 反查视图 idx 传入
 * （保「切源回上次台」，照搬 srcSwitchTo 反查口径）；门拦 toast 页面编排。 */
static void netPickOpen(void)
{
    if (netSrcPicker_isOpen())
    {
        netSrcPicker_close(); /* 弹层开着再双击=取消（防御；事件路由已保证不会到这） */
        return;
    }
    int8_t lastVi[NSRC_N];
    NetRadioStatus st;
    netradio_get_status(&st);
    for (uint8_t s = 0; s < NSRC_N; s++)
    {
        lastVi[s] = -1;
        int lastCat = s_srcLastCat[s];
        /* 正在播的类优先于 per-source last（用户定案 2026-11-05：弹窗默认=当前
         * 播放源+分类——开机后未切过源时 s_srcLastCat=-1，焦点曾落第 1 类而非
         * 正在播的分类） */
        if (st.src == s && st.catIdx >= 0 && catIdValid(st.catIdx))
            lastCat = st.catIdx;
        if (lastCat < 0) continue;
        int cc = netradio_src_cat_count(s);
        if (lastCat >= NRC_QTFM_CAT && lastCat < NRC_QTFM_CAT + QTFM_CAT_N && s == NSRC_QTFM)
        {
            int qv = lastCat - NRC_QTFM_CAT;
            if (qv < cc) lastVi[s] = (int8_t)qv;
        }
        else if (s != NSRC_QTFM)
        {
            for (int i = 0; i < cc; i++)
                if (netradio_src_cat_at(s, i) == lastCat) { lastVi[s] = (int8_t)i; break; }
        }
    }
    s_settleAt = 0; /* 停稳锚清（互审 P1-2 b） */
    s_pickReturn = (s_uiState == NU_PLAY) ? NU_PLAY : NU_NORMAL; /* 落位记忆（§3.3 六点-f） */
    if (netSrcPicker_open(s_uiState == NU_PLAY, lastVi, netPickCommit))
        s_uiState = NU_PICK;
    else
        netKeyToast("资源不足"); /* 列表门拦（NP_GATE 双耗尽）零副作用 */
}

/* 按住旋转直呼音量调整弹窗（对齐 RadioUI HOLD 音量；用户需求 2026-10-11）：
 * from=回跳态（NU_NORMAL 列表页 / NU_PLAY 播放页）。切 NU_ADJ=天然模态——后续旋转
 * （含松开后的普通拨动）全归弹窗，短按/长按确认、3s 超时回来源，杜绝穿透切台 */
static void volAdjOpenDirect(uint8_t from)
{
    s_settleAt = 0; /* 取消挂起的停转切台（按住旋转调音量后停稳不该切台） */
    s_uiState = NU_ADJ;
    s_adjKind = ADJV_VOL;
    s_adjReturn = from;
    s_adjAt = uiMillis();
    s_volLocal = -1; /* 进调整态：乐观基值重新取快照 */
    lv_label_set_text(s_adjTag, "音量");
    adjShow(true);
    fastTimerCb(NULL); /* 立即刷新弹窗数值 */
}

/* 菜单确认（L1） */
static void netKeyToast(const char *msg); /* 前置：实现在 netUiKeyAction 段（收藏功能补全 §2.2 菜单 toggle 复用） */
static void menuConfirmL1(void)
{
    if (s_menuFocus == MI_VOL)
    {
        volAdjOpenDirect(NU_MENU); /* s_settleAt 菜单态本无挂起，清一次无害 */
    }
    /* 2026-11-05：原 MI_BAND「波段」分支删除（菜单项退役——轮盘 NET 项删除，
     * 网收↔收音机切换走主菜单应用图标） */
    else if (s_menuFocus == MI_CAT)
    {
        /* 分类二级直选（改绑方案 §9，三期改名「分类」）：菜单内直选分类，不经列表页左栏。
         * 空视图守卫：仅关菜单、不动覆盖层（互审 P1-2 存量修复：原路径已 close 覆盖层
         * 却因 s_menuReturn=NU_PLAY 留下状态错位） */
        if (srcCatCount() > 0)
            subOpenKind(SUBK_CAT);
        else
            menusCloseAll();
    }
    else if (s_menuFocus == MI_UI)
    {
        /* 界面偏好（改绑方案 §2.2）：翻转持久偏好并即时应用 */
        bool toPlay = (netradio_ui_pref() == 0);
        netradio_cmd_ui_pref(toPlay ? 1 : 0);
        menusCloseAll();
        if (toPlay)
        {
            netPlayUI_setPreviewName(NULL); /* 照抄原 MI_PLAY 打开支路：清旋转预览残显（互审 P2-1） */
            netPlayUI_setPreviewIdx(-1);
            netPlayUI_open();
            s_uiState = NU_PLAY;
        }
        else
        {
            netPlayUI_close();
            s_uiState = NU_NORMAL; /* 显式回列表 */
            refreshTimerCb(NULL);
        }
    }
    else if (s_menuFocus == MI_SRC)
    {
        subOpenKind(SUBK_SRC); /* 播放源二级（方案 §6：三选一，当前源星标） */
    }
    else if (s_menuFocus == MI_BGP)
    {
        /* v2.16§18：后台播放开关（值列即时反馈; 本页无 uiToast） */
        netradio_cmd_bg_play(!netradio_bg_playing());
    }
    else if (s_menuFocus == MI_SPEC)
    {
        /* 频谱风格切换（值列即时反馈；播放页 tick 对账重画，频谱风格方案 §3.2） */
        netradio_cmd_spec_style(netradio_spec_style() ? 0 : 1);
    }
    else if (s_menuFocus == MI_FAV)
    {
        /* 收藏功能补全 §2.2+三轮优化：切换收藏=在播台（与 KA_FAV_ADD 收集口径一致，
         * 非焦点台），成功**不弹 toast**（播放页心形+列表行心形已明示状态，用户
         * 2026-10-18 定案），仅保留错误提示；本分支必须位于尾部 else(MI_HOME) 兜底
         * 之前（互审实锤：漏分支落兜底=误触回主页）。本页 menuRepaint 每拍全刷 */
        NetRadioStatus st;
        netradio_get_status(&st);
        uint16_t catId = 0;
        uint32_t stnId = 0;
        if (st.stationIdx < 0 || !netradio_cur_ids(&catId, &stnId))
            netKeyToast("无在播电台");
        else if (favStoreHasNet(st.src, catId, stnId))
        {
            favStoreDelNet(st.src, catId, stnId);
        }
        else
        {
            FavAddResult r = favUiAddNet(st.src, catId, stnId, st.stationName);
            if (r == FAVA_FULL) netKeyToast("收藏已满");
            else if (r == FAVA_BADCTX) netKeyToast("收藏失败");
        }
    }
    else /* MI_HOME */
    {
        menusCloseAll();
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
    }
}

/* 调整弹窗确认（回 adjReturn：MENU/SUB/直呼出的 NORMAL/PLAY） */
static void adjConfirm(void)
{
    adjShow(false);
    s_uiState = s_adjReturn;
    if (s_uiState == NU_SUB)
    {
        subBuild(); /* 源/分类星标可能已变，重建 */
        subRepaint();
    }
    else if (s_uiState == NU_MENU)
        menuRepaint();
    /* NU_NORMAL/NU_PLAY：由周期刷新定时器自绘 */
}

/* ===== 拨轮事件 ===== */
static void netOnEvent(DialEvent ev, int8_t steps)
{
    switch (s_uiState)
    {
    case NU_NORMAL:
        if (ev == DIAL_HOLD_UP || ev == DIAL_HOLD_DOWN)
        {
            volAdjOpenDirect(NU_NORMAL); /* 按住旋转=音量（对齐收音机页；进 NU_ADJ 模态） */
        }
        else if (ev == DIAL_UP || ev == DIAL_DOWN)
        {
            if (s_mode == MODE_STATION)
            {
                int n = netradio_station_count(srcCatCur());
                if (n <= 0) break;
                s_stIdx = (s_stIdx + (steps > 0 ? 1 : n - 1)) % n;
                s_settleAt = uiMillis(); /* 停转自动播：焦点先行，停稳 600ms 由 fastTimerCb 切台 */
                /* 焦点台预取（v2.21.5）：settle+连台窗口并行下载台标；latest-wins 快速旋掠
                 * 不浪费（在途被新焦点抢占）；未连网不发（防连吃传输失败触发 kill switch） */
                NetRadioStatus pst;
                netradio_get_status(&pst);
                if (pst.wifiState == NW_CONNECTED)
                    netlogo_request(netradio_station_cid(srcCatCur(), s_stIdx));
            }
            else /* MODE_CATEGORY */
            {
                int n = srcCatCount();
                if (n <= 0) break; /* 目录空/读失败：防 %0 除零（v3.1 加固） */
                s_catIdx = (s_catIdx + (steps > 0 ? 1 : n - 1)) % n;
                /* 六修 T6：切类=换台级意图——停稳 600ms 投播该类目标台（与台列表
                 * settle 同款，连转不连环 connect；KA_CAT_PREV/NEXT 列表页同挂此锚） */
                s_settleAt = uiMillis();
            }
            repaintLists(); /* 轻量刷新：旋转高频路径只重绘列表区（全量走 200ms 定时器） */
        }
        else if (ev == DIAL_CLICK)
        {
            if (s_mode == MODE_STATION)
                netradio_cmd_playpause(); /* 播放/暂停 */
            else
            {
                /* 确认分类：播目标台（六修 T6：上次播放过的台优先；先停旧经
                 * netUiTuneTo；0 台=只停不投——§9 互审 P2-5 同源加固） */
                int rc = srcCatCur();
                netUiTuneTo(rc, -1, false);
                s_mode = MODE_STATION;
                refreshTimerCb(NULL);
            }
        }
        else if (ev == DIAL_DOUBLE_CLICK)
        {
            /* 双击=右缘「源·类弹层」呼出（弹层方案 §1；2026-11-05 用户选版 V4） */
            netPickOpen();
        }
        else if (ev == DIAL_LONG_PRESS)
        {
            menuEnter();
        }
        break;

    case NU_PICK:
        /* 源类弹层态：事件全转发（弹层内语义见 netSrcPicker_onEvent）。
         * 超时/取消关闭后的 ≤200ms 滞留窗：判空归位，关闭拍事件丢弃（§17.22.6 P0-3 同款） */
        if (!netSrcPicker_isOpen())
        {
            s_uiState = s_pickReturn;
            break;
        }
        netSrcPicker_onEvent((int)ev, steps);
        break;

    case NU_MENU:
        if (ev == DIAL_UP || ev == DIAL_HOLD_UP || ev == DIAL_DOWN || ev == DIAL_HOLD_DOWN)
        {
            s_menuFocus = (uint8_t)((s_menuFocus + (steps > 0 ? 1 : MI_N - 1)) % MI_N);
            s_menuAt = uiMillis();
            menuRepaint();
        }
        else if (ev == DIAL_CLICK)
        {
            s_menuAt = uiMillis();
            menuConfirmL1();
        }
        else if (ev == DIAL_LONG_PRESS)
        {
            menusCloseAll();
        }
        break;

    case NU_SUB: /* 二级（按 s_subKind 分派：播放源 / 分类，互审 P1-6+§9；SUBK_LIGHT 已退役） */
        if (ev == DIAL_UP || ev == DIAL_HOLD_UP || ev == DIAL_DOWN || ev == DIAL_HOLD_DOWN)
        {
            int rowsN = subRowsN();
            if (s_subKind == SUBK_CAT)
            {
                /* 分类二级：按 steps 幅度取模（拍板 C：14 行 QTFM 快转跟手；仅新面板不动既有手感） */
                int f = s_subFocus + steps;
                s_subFocus = ((f % rowsN) + rowsN) % rowsN;
            }
            else
                s_subFocus = (s_subFocus + (steps > 0 ? 1 : rowsN - 1)) % rowsN;
            s_menuAt = uiMillis();
            subRepaint();
        }
        else if (ev == DIAL_CLICK)
        {
            s_menuAt = uiMillis();
            if (s_subKind == SUBK_CAT)
            {
                /* 分类直选确认（§9.1 3b+§10 三期分流，独立早退）：
                 * rc=视图 idx→真实类映射（§9互审 P0-2：QTFM=120+i，绝不传行号）。
                 * 分流判据=s_menuReturn（与落点同源，§10互审 P2-2）：播放页呼出=留播放页直接切台；
                 * 列表页呼出=原逻辑落电台列表。同台重播=真重连（拍板 B 用户知情接受；
                 * 禁加朴素 no-op 守卫——cmd_play 兼担退避停播恢复红线，§10互审 P1-4） */
                if (s_subFocus == 0)
                    subBackToMenu();
                else
                {
                    int rc = srcCatAt(s_subFocus - 1);
                    if (rc >= 0 && netradio_station_count(rc) > 0)
                    {
                        bool fromPlay = (s_menuReturn == NU_PLAY);
                        s_catIdx = s_subFocus - 1; /* 左栏窗口 repaintLists 自动跟随（:291 钳位） */
                        s_mode = MODE_STATION;
                        s_settleAt = 0;
                        /* 六修 T6：分类直选=换台级意图——先停旧再播目标台（上次
                         * 播放过的优先，拍板 A 语义升级；原 idx0）。同台重播=真重连
                         * （拍板 B；cmd_play 兼担退避停播恢复红线，§10互审 P1-4） */
                        netUiTuneTo(rc, -1, fromPlay); /* fromPlay=乐观预览新类目标台名（§10 P2-1 同源） */
                        menusCloseAll();
                        if (fromPlay)
                            s_uiState = NU_PLAY; /* 显式置态与判据同源（§10互审 P2-2；覆盖层未动） */
                        else
                        {
                            if (netPlayUI_isOpen())
                                netPlayUI_close(); /* 列表分支兜底（正常路径覆盖层本就不在） */
                            s_uiState = NU_NORMAL;
                        }
                        refreshTimerCb(NULL);
                    }
                    else
                        subBackToMenu(); /* 0 台/越界分类：不播不切，仅回一级（§9互审 P2-5） */
                }
                break;
            }
            if (s_subKind == SUBK_SRC)
            {
                /* 播放源三选一（方案 §6）：行0=返回，行1..3=本地/订阅/QTFM */
                if (s_subFocus == 0)
                    subBackToMenu();
                else
                {
                    uint8_t ns = (uint8_t)(s_subFocus - 1);
                    srcSwitchTo(ns);
                    menusCloseAll();
                    refreshTimerCb(NULL);
                }
                break;
            }
        }
        else if (ev == DIAL_LONG_PRESS)
        {
            menusCloseAll();
        }
        break;

    case NU_ADJ:
        if (ev == DIAL_UP || ev == DIAL_HOLD_UP || ev == DIAL_DOWN || ev == DIAL_HOLD_DOWN)
        {
            s_adjAt = uiMillis();
            /* 音量弹窗乐观本地累加（方案 §3.7）：基值取快照一次，此后按完整 steps 累加
             * （修存量缺陷：原每事件重读异步快照且只看 steps 符号，快速连转丢步；
             * ADJV_LIGHT 亮度分支已随亮度入口删除退役，自由值方案 §4.2） */
            NetRadioStatus st;
            netradio_get_status(&st);
            if (s_volLocal < 0) s_volLocal = st.volume;
            int v = voladj_apply(s_volLocal, steps); /* 方向因子修复（音量失灵 P0-1：原 (steps>0?steps:-steps) 丢负向=只升不降卡 31） */
            s_volLocal = v;
            netradio_cmd_volume(v); /* 即时生效（弹窗经快照+乐观值刷新） */
        }
        else if (ev == DIAL_CLICK || ev == DIAL_LONG_PRESS)
        {
            adjConfirm();
        }
        break;

    case NU_PLAY: /* 播放页覆盖层：旋转=切台（停转自动播）/ 按住旋转=音量 / 单击=播放暂停 / 双击=波段轮盘 / 长按=菜单 */
        if (ev == DIAL_HOLD_UP || ev == DIAL_HOLD_DOWN)
        {
            volAdjOpenDirect(NU_PLAY); /* 按住旋转=音量（同列表页；进 NU_ADJ 模态） */
        }
        else if (ev == DIAL_UP || ev == DIAL_DOWN)
        {
            int n = netradio_station_count(srcCatCur());
            if (n > 0)
            {
                s_stIdx = (s_stIdx + (steps > 0 ? 1 : n - 1)) % n;
                s_settleAt = uiMillis(); /* 停稳 600ms 由 fastTimerCb 切台（同列表页语义） */
                netPlayUI_setPreviewName(netradio_station_name(srcCatCur(), s_stIdx)); /* 旋转即时反馈焦点台名 */
                netPlayUI_setPreviewIdx(s_stIdx); /* 序号同步预览 */
                /* 焦点台预取（v2.21.5，同列表页：wifiState 门 + latest-wins 抢占） */
                NetRadioStatus pst;
                netradio_get_status(&pst);
                if (pst.wifiState == NW_CONNECTED)
                    netlogo_request(netradio_station_cid(srcCatCur(), s_stIdx));
            }
        }
        else if (ev == DIAL_CLICK)
            netradio_cmd_playpause();
        else if (ev == DIAL_DOUBLE_CLICK)
        {
            /* 播放页双击=右缘「源·类弹层」呼出（弹层方案 §1；落位记忆 s_pickReturn） */
            netPickOpen();
        }
        else if (ev == DIAL_LONG_PRESS)
            menuEnter();
        break;
    }
}

/* ===== 删除清理 ===== */
/* 按键 toast（实现见 netRadioPage 定义后 netUiKeyAction 段；声明前置供删除清理） */
static lv_obj_t *s_kToast = NULL;
static lv_timer_t *s_kToastTimer = NULL;

static void netDeleteCb(lv_event_t *e)
{
    (void)e;
    s_netScr = NULL; /* §7.13 刀3：屏亡即止自愈（timer 随屏删，双保险） */
    if (s_kToastTimer) /* 按键 toast timer：对象随屏销毁，timer 必须先清（防野指针回调） */
    {
        lv_timer_del(s_kToastTimer);
        s_kToastTimer = NULL;
    }
    s_kToast = NULL;
    netSrcPicker_close(); /* 页删收盘（弹层挂 layer_top 不随页销毁，须显式关；幂等） */
    if (s_refreshTimer)
    {
        lv_timer_del(s_refreshTimer);
        s_refreshTimer = NULL;
    }
    if (s_fastTimer)
    {
        lv_timer_del(s_fastTimer);
        s_fastTimer = NULL;
    }
    netPlayUI_destroy(); /* v2 播放页：清覆盖层引用防悬垂（对象随屏销毁） */
    s_pendingUiOpen = false; /* 页已删：清进页直达旗防跨页残留（netCreate 会按偏好重置） */
    volmap_flush(); /* 音量真源离页落盘（方案 §3.7.1，互审 P2-8） */
    netradio_cmd_page_leave(s_pageGen);
}

/* ===== 页面创建 ===== */
static void netCreate(lv_obj_t *scr)
{
    s_netScr = scr; /* §7.13 刀3：屏身份（自愈守卫用） */
    NETDBG("[NETRADIO] netCreate: begin\n");
    lv_obj_t *s = scr;
    lv_obj_set_style_bg_color(s, lv_color_hex(uiHexBg()), 0);
    lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_event_cb(s, netDeleteCb, LV_EVENT_DELETE, NULL);

#ifdef ARDUINO
    /* 配网会话收尾前置（2026-09-28 真机教训）：首次引导时首页=配网页，SoftAP+DHCP
     * 占 ~20K 内部 RAM。旧屏 DELETE→wifiProvStop 要等切页动画末才触发，而本页
     * netradio_cmd_page_enter 立即起任务并装载 I2S——顺序上必然先于收尾，热点未
     * 释放即 Audio 初始化 → 堆耗尽 → I2S DMA/I2C 分配失败空指针崩溃重启。
     * 故主动停配网并等 phase=IDLE（收尾通常 <500ms，上限 3s 防卡死）。 */
    {
        WifiProvSnap snap;
        wifiProvPoll(&snap);
        if (snap.phase != WPROV_IDLE)
        {
            wifiProvStop();
            uint32_t t0 = millis();
            while (millis() - t0 < 3000)
            {
                vTaskDelay(pdMS_TO_TICKS(20));
                wifiProvPoll(&snap);
                if (snap.phase == WPROV_IDLE)
                    break;
            }
        }
    }
#endif

    s_pageGen = netradio_cmd_page_enter();
    NETDBG("[NETRADIO] page_enter gen=%u%s\n", (unsigned)s_pageGen,
           s_pageGen ? "" : " (FAIL:任务创建失败,页面降级)");
    /* 进页恢复（互审 R1：cur_cat 反查视图内索引，不再钳 0——QTFM 上次台 120 也能对上）。
     * 收藏跳转/RC 点播挂起（三轮优化 #4 + 2026-11-14 页活跃消费）优先：跳转目标坐标
     * 直设源/类/焦点（doPlay 异步，cur_* 链在 create 时点读到的是旧会话） */
    if (applyFocusPending())
    {
        /* 消费完成（分类滚窗已在函数内对准） */
    }
    else
    {
        s_srcLocal = netradio_get_src();
        if (!netSrcValid(s_srcLocal)) s_srcLocal = NSRC_RADIO;
        {
            int cc = srcCatCount();
            int curCat = netradio_cur_cat();
            s_catIdx = 0;
            for (int i = 0; i < cc; i++)
                if (srcCatAt(i) == curCat) { s_catIdx = i; break; }
            s_catWin = 0;
        }
        s_stIdx = netradio_cur_station();
        if (s_stIdx < 0) s_stIdx = 0;
    }
    s_winStart = s_stIdx - visSt() / 2;
    if (s_winStart < 0) s_winStart = 0;
    s_volLocal = -1;
    s_muteLocal = -1;
    s_uiState = NU_NORMAL;
    s_mode = MODE_STATION; /* QTFM 视图 1 类，默认即台列表（方案 §6） */

    /* --- 顶栏（对齐 RadioUI 坐标尺寸） --- */
    s_codecLbl = blk_label(make_blk(s, 76, 22, 2, 2, UI_WARN), "--");
    lv_obj_set_style_text_color(s_codecLbl, lv_color_hex(UI_ON_WARN), 0); /* 状态黄块字恒深（规则 1a 限定） */      /* [codec/码率] */
    lv_obj_align(s_codecLbl, LV_ALIGN_LEFT_MID, 4, 0); /* 左对齐固定防抖 */
    s_netBlk = make_blk(s, 38, 22, 80, 2, uiHexDataDim());                      /* [NET] 全栏 2px 等距 */
    s_netSig = 0xFF; /* 页重建首刷强制：静态签名跨页残留会跳过设色，创建默认暗档+旧字色 */
    {
        lv_obj_t *l = lv_label_create(s_netBlk);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(uiHexBg()) /* 规则1a:彩块字色=bg 槽 */, 0);
        lv_obj_center(l);
        lv_label_set_text(l, "NET");
    }
    /* 右四件（时钟/WiFi/音量/电池）：P1-5 顶栏合并，共享构建 UiTheme/UiTopbar（本页原注释自证对齐 RadioUI 坐标） */
    UiTopbar tb;
    uiThemeTopbarRight(s, &tb);
    s_clockLbl = lv_obj_get_child(tb.clock, 0);
    s_wifiBlk = tb.wifi;
    s_wifiCv = tb.wifiIcon; /* 自绘图标 canvas（UiTopbar 创建，初始=关态） */
    s_wifiNumLbl = tb.wifiNum;
    s_volIconLbl = tb.volIcon;
    s_volValLbl = tb.volVal;
    s_battGauge = tb.battGauge; /* 值拷贝（结构体纯 lv_obj_t* 集合） */

    /* --- 左：分类列表（x2 w92：标题条=当前源名 + 4 行分类；固定建满 4 行，显隐由 repaint
     * 按视图控制——切源/目录变化行数会变，创建期固定行数（互审 P1-1）。
     * 焦点语义 v2（用户定 2026-10-02）：选中行底色亮/暗蓝区分焦点，边框统一 1px 弱化 --- */
    s_catBox = make_blk(s, catW(), LIST_H, 2, LIST_Y, uiHexBg());
    lv_obj_set_style_border_color(s_catBox, lv_color_hex(uiHexDataDim()), 0);
    lv_obj_set_style_border_width(s_catBox, 1, 0);
    {
        /* 标准标题栏画法（用户定 2026-10-02 二稿）：全宽通边上左右零留空、直角；label
         * 定尺寸=条尺寸+文本水平居中（上下由行盒在 16px 条内自然居中） */
        lv_obj_t *tb = make_blk(s_catBox, catW(), uiFontBig() ? 22 : 20, 0, 0, uiHexDataDim());
        lv_obj_set_style_radius(tb, 0, 0);
        s_catTitle = lv_label_create(tb); /* 存 label 指针（存块对象传 lv_label_set_text 会崩，gdb 实证） */
        lv_obj_set_style_text_font(s_catTitle, uiFontBody(), 0); /* 大字档 cn_24 / 标准档 cn_16（用户定 2026-10-03 分类大字） */
        lv_obj_set_style_text_color(s_catTitle, lv_color_hex(uiHexFg()), 0);
        lv_obj_set_style_text_align(s_catTitle, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_size(s_catTitle, catW(), uiFontBig() ? 24 : 20); /* 标准档 16px 行盒 19：20 条内居中；大字：24/22 */
        lv_obj_set_pos(s_catTitle, 0, uiFontBig() ? -1 : 0); /* 大字档 -1：25 行盒在 22 条内 1/2px；标准档 0 居中 */
        lv_label_set_text(s_catTitle, "");
    }
    s_catRowsN = CAT_MAX_ROWS; /* 行对象恒建满 4（数组维度），大字档只显 3——渲染循环控制 */
    for (int i = 0; i < s_catRowsN; i++)
    {
        s_catRows[i] = make_row(s_catBox, catW() - 10, catRowH(), 2, catY0() + i * catStride(), uiFontBody());
        s_catRowLbl[i] = lv_obj_get_child(s_catRows[i], 0);
        lv_obj_set_width(s_catRowLbl[i], uiFontBig() ? (catW() - 14) : (CAT_W_STD - 22)); /* 大字 98 容 4 字名 96px（用户定三轮） */
        /* 2.26.42 用户定案：分类名超长不显省略号、显示最多汉字（LLVGL 原生方案）——
         * WRAP + 下方钳高单行：CJK 每字皆可断行，第一行排满整字，溢出字进第二行
         * 被控件高度裁掉（不可见）＝天然整字级截断，零手工截断、绝不切半字。
         * CLIP 模式不可用：其绘制=像素矩形裁剪（lv_label.c 绘制层 _clip_area）会切
         * 半个汉字；DOT=省略号（用户不要）。右列电台名保持 make_row 默认 DOT
         * （原样零变更）。钳高原注释（v9 LONG_DOT 先 wrap 两行半截防御）继续成立 */
        lv_label_set_long_mode(s_catRowLbl[i], LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_height(s_catRowLbl[i], catRowH()); /* 固定高：LONG_DOT 在 v9 会先 wrap，钳高后 5+ 字名收成单行"…"而非两行半截 */
        lv_obj_set_style_text_align(s_catRowLbl[i], LV_TEXT_ALIGN_CENTER, 0);
        if (i >= visCat())
            lv_obj_add_flag(s_catRows[i], LV_OBJ_FLAG_HIDDEN);
    }
    s_catScroll = make_blk(s_catBox, 4, uiFontBig() ? (LIST_H - 24) : (LIST_H - 28), catW() - 8,
                           uiFontBig() ? 20 : 24, uiHexPanelHi()); /* 轨道对齐分类行区：标准档 16px 标题条 20 → y24/高−28；大字档保持 20/24 */
    s_catThumb = make_blk(s_catBox, 4, 24, catW() - 8, 4, uiHexData());

    /* --- 右：电台列表（x96 w222，滚动窗口；右缘留滚动条位；边框统一 1px 弱化）。
     * 行对象恒建 VIS_ST_MAX 个（大字档只显 4，第 5 个 hidden——数组/渲染解耦防幽灵行） --- */
    s_stBox = make_blk(s, 320 - stX() - 2, LIST_H, stX(), LIST_Y, uiHexBg());
    lv_obj_set_style_border_color(s_stBox, lv_color_hex(uiHexDataDim()), 0);
    lv_obj_set_style_border_width(s_stBox, 1, 0);
    for (int i = 0; i < VIS_ST_MAX; i++)
    {
        s_stRows[i] = make_row(s_stBox, stRowW(), stRowH(), 2, 2 + i * stStride(), uiFontBody());
        s_stRowLbl[i] = lv_obj_get_child(s_stRows[i], 0);
        lv_obj_set_height(s_stRowLbl[i], stRowH()); /* 钳高（对齐分类行先例）：v9 LONG_DOT 仅在文本高>内容高时打点，无钳高超长名 wrap 成两行半截（六项优化方案 §E） */
        s_stPlay[i] = lv_label_create(s_stRows[i]);
        if (uiFontBig())
        {
            /* 大字档播放图标 m24 + 让位区 32（28 高行内 m14 显小；方案新-P2-5） */
            lv_obj_set_style_text_font(s_stPlay[i], &lv_font_montserrat_24, 0);
        }
        else
        {
            lv_obj_set_style_text_font(s_stPlay[i], &lv_font_montserrat_14, 0);
        }
        lv_obj_set_style_text_color(s_stPlay[i], lv_color_hex(UI_OK), 0); /* 绿=播放中 */
        lv_obj_align(s_stPlay[i], LV_ALIGN_LEFT_MID, 6, 0);
        lv_label_set_text(s_stPlay[i], LV_SYMBOL_PLAY);
        lv_obj_add_flag(s_stPlay[i], LV_OBJ_FLAG_HIDDEN);
        /* 收藏行右缘心形（三轮优化 #3）：已收藏台恒显（品牌色跟肤），盖在行右缘 */
        s_stFav[i] = lv_label_create(s_stRows[i]);
        lv_obj_set_style_text_font(s_stFav[i], &font_heart_18, 0);
        lv_obj_set_style_text_color(s_stFav[i], lv_color_hex(uiHexBrand()), 0);
        lv_obj_align(s_stFav[i], LV_ALIGN_RIGHT_MID, -6, 0);
        lv_label_set_text(s_stFav[i], "\xEF\x80\x84");
        lv_obj_add_flag(s_stFav[i], LV_OBJ_FLAG_HIDDEN);
        if (i >= visSt())
            lv_obj_add_flag(s_stRows[i], LV_OBJ_FLAG_HIDDEN);
    }
    s_stScroll = make_blk(s_stBox, 4, LIST_H - 8, stRowW() + 4, 4, uiHexPanelHi());
    s_stThumb = make_blk(s_stBox, 4, 24, stRowW() + 4, 4, uiHexData());

    /* --- 底栏（y146 h22，与顶栏同高）：状态(窄) / 时长 / 缓冲池条 --- */
    s_stateBlk = make_blk(s, 68, BOTTOM_H, 2, BOTTOM_Y, uiHexData()); /* 62→68：短过程态/错误文案放得下（2026-11-03） */
    s_stateLbl = lv_label_create(s_stateBlk);
    /* 2026-11-05 修换行（用户报"启动中..."换行）：原 uiFontBody() 大字档 22px 下
     * "启动中..."=3×22+3×7=87px>68px 块宽溢出换行（DOT 模式对 CJK 溢出的行为
     * 不保证单行）。字体改 uiFontSmall()（cn_16 恒定，两档归一后不受大字档影响）
     * =63px<68px 完整显示；long_mode 换 CLIP=任何超宽文案硬裁不换行（DOT 弃用：
     * 其 CJK 截断路径在 9.6 + 本仓 lv_label.c 补丁下不可靠）。用户 2026-11-03
     * "不跑马灯、固定位置"定案不变 */
    lv_obj_set_style_text_font(s_stateLbl, uiFontSmall(), 0);
    lv_obj_set_style_text_color(s_stateLbl, lv_color_hex(uiHexBg()) /* 规则1a:彩块字色=bg 槽 */, 0);
    lv_obj_set_width(s_stateLbl, 68); /* 状态块内宽 */
    lv_label_set_long_mode(s_stateLbl, LV_LABEL_LONG_MODE_CLIP); /* 超宽硬裁不换行 */
    lv_obj_set_style_text_align(s_stateLbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(s_stateLbl);
    lv_label_set_text(s_stateLbl, "停止");
    s_timeLbl = blk_label(make_blk(s, 62, BOTTOM_H, 71, BOTTOM_Y, uiHexData()), "00:00:00"); /* x 65→71：让状态块 6px */
    lv_obj_set_style_text_font(s_timeLbl, &font_mono_14, 0); /* §26：定宽数字 */
    lv_obj_align(s_timeLbl, LV_ALIGN_LEFT_MID, 2, 0); /* 左对齐固定防抖；用户校准：文字再左移 2px（块不动，避开状态块） */
    {
        /* 底轨与填充同圆角样式，填充 1px 内缩 */
        lv_obj_t *bufBlk = make_blk(s, BUF_BAR_W, BOTTOM_H, 136, BOTTOM_Y, uiHexPanel()); /* x 130→136：时长块右移 6px 后保持 3px 间隙 */
        lv_obj_set_style_radius(bufBlk, 3, 0);
        s_bufFill = lv_obj_create(bufBlk);
        lv_obj_set_size(s_bufFill, 0, 6);
        lv_obj_set_pos(s_bufFill, 1, 15);
        lv_obj_set_style_bg_color(s_bufFill, lv_color_hex(uiHexDataDim()), 0);
        lv_obj_set_style_bg_opa(s_bufFill, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(s_bufFill, 2, 0);
        lv_obj_set_style_border_width(s_bufFill, 0, 0);
        lv_obj_set_style_pad_all(s_bufFill, 0, 0);
        lv_obj_remove_flag(s_bufFill, LV_OBJ_FLAG_SCROLLABLE);
        /* L/R 峰值柱（横向双行：上=左声道绿 / 下=右声道亮青，宽度随电平） */
        s_peakL = lv_obj_create(bufBlk);
        lv_obj_set_size(s_peakL, 0, 6);
        lv_obj_set_pos(s_peakL, 1, 1);
        lv_obj_set_style_bg_color(s_peakL, lv_color_hex(UI_OK), 0);
        lv_obj_set_style_bg_opa(s_peakL, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(s_peakL, 1, 0);
        lv_obj_set_style_border_width(s_peakL, 0, 0);
        lv_obj_set_style_pad_all(s_peakL, 0, 0);
        lv_obj_remove_flag(s_peakL, LV_OBJ_FLAG_SCROLLABLE);
        s_peakR = lv_obj_create(bufBlk);
        lv_obj_set_size(s_peakR, 0, 6);
        lv_obj_set_pos(s_peakR, 1, 8);
        lv_obj_set_style_bg_color(s_peakR, lv_color_hex(UI_WARN), 0); /* 黄=右声道（绿/黄电平表配对） */
        lv_obj_set_style_bg_opa(s_peakR, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(s_peakR, 1, 0);
        lv_obj_set_style_border_width(s_peakR, 0, 0);
        lv_obj_set_style_pad_all(s_peakR, 0, 0);
        lv_obj_remove_flag(s_peakR, LV_OBJ_FLAG_SCROLLABLE);
        /* 峰值帽（需求7）：柱右端 2×6 竖标（互审 P1-4 横柱轴对称形态），固定宽动 x——
         * 右缘钉在峰值位（x=1+capW-2），跟随上升/缓降；capW<2 收进条内不可见=天然隐藏。
         * 建 L/R 柱之后=z 顶层（柱端到帽位时亮标盖柱端=到达感）。色=uiHexFg（暗肤白亮、
         * 浅肤深墨随肤；正显 LCD 肤与柱同色系=单色纪律，帽仅超出柱端段可见） */
        s_capL = lv_obj_create(bufBlk);
        lv_obj_set_size(s_capL, 2, 6);
        lv_obj_set_pos(s_capL, 1, 1);
        lv_obj_set_style_bg_color(s_capL, lv_color_hex(uiHexFg()), 0);
        lv_obj_set_style_bg_opa(s_capL, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(s_capL, 1, 0);
        lv_obj_set_style_border_width(s_capL, 0, 0);
        lv_obj_set_style_pad_all(s_capL, 0, 0);
        lv_obj_remove_flag(s_capL, LV_OBJ_FLAG_SCROLLABLE);
        s_capR = lv_obj_create(bufBlk);
        lv_obj_set_size(s_capR, 2, 6);
        lv_obj_set_pos(s_capR, 1, 8);
        lv_obj_set_style_bg_color(s_capR, lv_color_hex(uiHexFg()), 0);
        lv_obj_set_style_bg_opa(s_capR, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(s_capR, 1, 0);
        lv_obj_set_style_border_width(s_capR, 0, 0);
        lv_obj_set_style_pad_all(s_capR, 0, 0);
        lv_obj_remove_flag(s_capR, LV_OBJ_FLAG_SCROLLABLE);
        /* 状态量随对象重建清零（互审 P2-11：s_w* 从不复位=重开页残留旧宽/旧帽长挂） */
        s_wL = s_wR = s_wB = 0;
        s_capWL = s_capWR = 0;
    }
    {
        lv_obj_t *cntBlk = make_blk(s, 46, BOTTOM_H, 272, BOTTOM_Y, uiHexPanel());
        lv_cntLbl = lv_label_create(cntBlk);
        lv_obj_set_style_text_font(lv_cntLbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(lv_cntLbl, lv_color_hex(uiHexFg2()), 0);
        lv_obj_center(lv_cntLbl);
        lv_label_set_text(lv_cntLbl, "");
    }

    /* --- 主菜单三件套（RadioUI 同款白面板风格，默认隐藏） ---
     * L1：分类/音量/波段/后台/播放源/频谱/界面/主页 8 项，5 行窗口 + 右缘竖向滚动条（图标24 + 文字24 + 值14）
     * 二级：返回+播放源(4)/分类(1+N) 5 行窗口 + 灰轨青滑块（亮度二级已退役，自由值方案 §4.2）
     * 调整弹窗：白底 140×76 居中（音量，旋转调值短按确认） */
    s_menuPanel = make_blk(s, MENU_PANEL_W, MENU_ROW_STEP * MENU_VIS + 6, 6, 26, uiHexPanel());
    lv_obj_set_style_radius(s_menuPanel, 6, 0);
    lv_obj_set_style_border_color(s_menuPanel, lv_color_hex(uiHexBrandDim()), 0);
    lv_obj_set_style_border_width(s_menuPanel, 1, 0);
    lv_obj_set_style_pad_all(s_menuPanel, 3, 0);
    lv_obj_add_flag(s_menuPanel, LV_OBJ_FLAG_HIDDEN);
    for (int r = 0; r < MENU_VIS; r++)
    {
        s_mRows[r] = make_row(s_menuPanel, MENU_PANEL_W - 18, MENU_ROW_H, 0, r * MENU_ROW_STEP, &font_cn_16);
        s_mIcons[r] = lv_label_create(s_mRows[r]);
        lv_obj_set_style_text_font(s_mIcons[r], &lv_font_montserrat_24, 0);
        lv_obj_set_style_text_color(s_mIcons[r], lv_color_hex(uiHexDim()), 0);
        lv_obj_align(s_mIcons[r], LV_ALIGN_LEFT_MID, 4, 0);
        lv_label_set_text(s_mIcons[r], MENU_ICONS[r]); /* 初值；滚窗渲染按条目覆盖 */
        s_mLbls[r] = lv_label_create(s_mRows[r]);
        lv_obj_set_style_text_font(s_mLbls[r], &font_cn_22, 0);
        lv_obj_set_style_text_color(s_mLbls[r], lv_color_hex(uiHexDim()), 0);
        lv_obj_align(s_mLbls[r], LV_ALIGN_LEFT_MID, 32, 0);
        lv_label_set_text(s_mLbls[r], "");
        s_mVals[r] = lv_label_create(s_mRows[r]);
        lv_obj_set_style_text_font(s_mVals[r], uiFontSmall(), 0); /* v2.16 值列首现中文；恒小号：两档都比条目小一号保层级（用户定四轮） */
        lv_obj_set_style_text_color(s_mVals[r], lv_color_hex(uiHexDim()), 0);
        lv_obj_align(s_mVals[r], LV_ALIGN_RIGHT_MID, -16, 0);
        lv_label_set_text(s_mVals[r], "");
    }
    /* L1 竖向滚动条（面板右缘：暗灰轨道+青色 thumb，同二级/RadioUI；menuRepaint 按窗口占比刷新） */
    s_mTrack = make_blk(s_menuPanel, 3, MENU_ROW_STEP * MENU_VIS, 0, 0, uiHexPanelHi());
    lv_obj_align(s_mTrack, LV_ALIGN_TOP_RIGHT, -2, 0);
    s_mThumb = make_blk(s_mTrack, 3, MENU_ROW_STEP * MENU_VIS, 0, 0, uiHexBrandDim());
    /* 亮度二级面板（RadioUI 同款白面板：9 行 5 行窗口 + 灰轨青滑块，默认隐藏） */
    s_subPanel = make_blk(s, MENU_PANEL_W, MENU_ROW_STEP * NSUB_VIS + 6, 6, 26, uiHexPanel());
    lv_obj_set_style_radius(s_subPanel, 6, 0);
    lv_obj_set_style_border_color(s_subPanel, lv_color_hex(uiHexBrandDim()), 0);
    lv_obj_set_style_border_width(s_subPanel, 1, 0);
    lv_obj_set_style_pad_all(s_subPanel, 3, 0);
    lv_obj_add_flag(s_subPanel, LV_OBJ_FLAG_HIDDEN);
    for (int r = 0; r < NSUB_VIS; r++)
    {
        s_sbRows[r] = make_row(s_subPanel, MENU_PANEL_W - 18, MENU_ROW_H, 0, r * MENU_ROW_STEP, &font_cn_16);
        s_sbIcons[r] = lv_label_create(s_sbRows[r]);
        lv_obj_set_style_text_font(s_sbIcons[r], &lv_font_montserrat_24, 0);
        lv_obj_set_style_text_color(s_sbIcons[r], lv_color_hex(uiHexDim()), 0);
        lv_obj_align(s_sbIcons[r], LV_ALIGN_LEFT_MID, 4, 0);
        lv_label_set_text(s_sbIcons[r], LV_SYMBOL_LIST);
        s_sbLbls[r] = lv_label_create(s_sbRows[r]);
        lv_obj_set_style_text_font(s_sbLbls[r], &font_cn_22, 0);
        lv_obj_set_style_text_color(s_sbLbls[r], lv_color_hex(uiHexDim()), 0);
        lv_obj_align(s_sbLbls[r], LV_ALIGN_LEFT_MID, 32, 0);
        lv_label_set_text(s_sbLbls[r], "");
        s_sbVals[r] = lv_label_create(s_sbRows[r]);
        lv_obj_set_style_text_font(s_sbVals[r], uiFontSmall(), 0); /* 值列恒小号（一级菜单同款） */
        lv_obj_set_style_text_color(s_sbVals[r], lv_color_hex(uiHexDim()), 0);
        lv_obj_align(s_sbVals[r], LV_ALIGN_RIGHT_MID, -12, 0);
        lv_label_set_text(s_sbVals[r], "");
    }
    {
        s_sbTrack = make_blk(s_subPanel, 3, MENU_ROW_STEP * NSUB_VIS, 0, 0, uiHexPanelHi());
        lv_obj_align(s_sbTrack, LV_ALIGN_TOP_RIGHT, -2, 0);
        lv_obj_set_style_radius(s_sbTrack, 1, 0);
        lv_obj_set_style_border_width(s_sbTrack, 0, 0);
        lv_obj_set_style_pad_all(s_sbTrack, 0, 0);
        s_sbThumb = make_blk(s_sbTrack, 3, MENU_ROW_STEP * NSUB_VIS, 0, 0, uiHexBrandDim());
        lv_obj_set_style_radius(s_sbThumb, 1, 0);
        lv_obj_set_style_border_width(s_sbThumb, 0, 0);
        lv_obj_set_style_pad_all(s_sbThumb, 0, 0);
    }

    /* 调整弹窗（音量/亮度；同 RadioUI 白底居中 140×76 深青边框） */
    s_adjPanel = make_blk(s, 140, 76, 90, 58, uiHexPanel());
    lv_obj_align(s_adjPanel, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_radius(s_adjPanel, 6, 0);
    lv_obj_set_style_border_color(s_adjPanel, lv_color_hex(uiHexBrandDim()), 0);
    lv_obj_set_style_border_width(s_adjPanel, 1, 0);
    lv_obj_set_style_pad_all(s_adjPanel, 6, 0);
    lv_obj_add_flag(s_adjPanel, LV_OBJ_FLAG_HIDDEN);
    s_adjTag = lv_label_create(s_adjPanel);
    lv_obj_set_style_text_font(s_adjTag, uiFontSmall(), 0); /* tag 恒小号：值 m24，层级分明（用户定四轮） */
    lv_obj_set_style_text_color(s_adjTag, lv_color_hex(uiHexFg2()), 0);
    lv_obj_align(s_adjTag, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_label_set_text(s_adjTag, "音量");
    s_adjVal = lv_label_create(s_adjPanel);
    lv_obj_set_style_text_font(s_adjVal, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(s_adjVal, lv_color_hex(uiHexBrand()), 0);
    lv_obj_center(s_adjVal);
    lv_label_set_text(s_adjVal, "0");

    s_refreshTimer = lv_timer_create(refreshTimerCb, 200, NULL);
    s_fastTimer = lv_timer_create(fastTimerCb, 20, NULL); /* 50Hz（A/B 消融已证 FPS 无罪，恢复丝滑档②） */
    s_settleAt = 0; /* 页面新建：清残留锚点（静态量跨页存续） */
    /* 2026-11-05：原「轮盘带盘跳入收编+hook 注册」块删除（keep-open/hook 链随
     * NET 项退役；盘不可再跨页存活，恒常规进页） */
    s_uiState = NU_NORMAL;
    s_menuReturn = NU_NORMAL;
    /* 进页直达（改绑方案 §2.2）：偏好=播放页置旗，refreshTimerCb 首个「活动屏=本页」节拍开
     * 覆盖层（此处直调 refreshTimerCb 时活动屏还是上一页，屏身份判定不满足=P0-1 防悬垂）。
     * 无兜底（用户拍板 E）：进页自动播上次台保证播放页非空 */
    s_pendingUiOpen = (netradio_ui_pref() == 1);
    refreshTimerCb(NULL);
    NETDBG("[NETRADIO] create scr=%p gen=%u\n", (void *)scr, (unsigned)s_pageGen);
}

bool netUiKeyAction(uint8_t act); /* 前置：钩子实现在本定义之后（AppPage 引用） */
/* 按键上下文（页+模式）：轮盘/列表 overlay 优先 → 网收列表/播放页 */
static uint8_t netUiCtxMode(void)
{
    if (uiWheelIsOpen() || uiBandListIsOpen() || netSrcPicker_isOpen()) return CTX_WHEEL;
    return (s_uiState == NU_PLAY) ? CTX_NET_PLAY : CTX_NET_LIST;
}

const AppPage netRadioPage = {netCreate, netOnEvent, netUiKeyAction, CTX_NET_LIST, netUiCtxMode};

/* ===== 物理按键动作钩子（docs/物理按键与收藏方案.md §5.2 行为矩阵） =====
 * 模态总规则：菜单/二级态仅 KA_MENU=关菜单；调整弹窗/轮盘态全忽略。
 * FAV_ADD 收藏对象=正在播放的台（netradio_get_status 在播台，非焦点台）。
 * s_kToast/s_kToastTimer 声明前置在 netDeleteCb 段（页删清 timer 防野指针）。 */
static void netk_toast_cb(lv_timer_t *t)
{
    (void)t;
    if (s_kToast) lv_obj_add_flag(s_kToast, LV_OBJ_FLAG_HIDDEN);
    s_kToastTimer = NULL;
}

static void netKeyToast(const char *msg)
{
    lv_obj_t *scr = lv_screen_active();
    if (!scr) return;
    if (!s_kToast || lv_obj_get_parent(s_kToast) != scr)
    {
        /* 首次或换屏后重建（挂当前活动屏；页删除时对象随屏销毁，timer 由页删清 or 一次性） */
        s_kToast = lv_obj_create(scr);
        lv_obj_set_size(s_kToast, 180, 40);
        lv_obj_set_style_bg_color(s_kToast, lv_color_hex(uiHexPanelHi()), 0);
        lv_obj_set_style_radius(s_kToast, UI_RADIUS_PANEL, 0);
        lv_obj_set_style_border_width(s_kToast, 0, 0);
        lv_obj_set_style_pad_all(s_kToast, 0, 0);
        lv_obj_t *l = lv_label_create(s_kToast);
        lv_obj_set_style_text_font(l, uiFontSmall(), 0); /* toast 留 14：动态文案长度不受控 */
        lv_obj_set_style_text_color(l, lv_color_hex(uiHexFg()), 0);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(l);
        lv_obj_center(s_kToast);
    }
    lv_obj_t *l = lv_obj_get_child(s_kToast, 0);
    lv_label_set_text(l, msg);
    lv_obj_remove_flag(s_kToast, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_kToast); /* 播放页覆盖层/菜单之上 */
    if (s_kToastTimer) lv_timer_del(s_kToastTimer);
    s_kToastTimer = lv_timer_create(netk_toast_cb, 2000, NULL);
    lv_timer_set_repeat_count(s_kToastTimer, 1);
}

bool netUiKeyAction(uint8_t act)
{
    if (s_uiState == NU_PICK && act != KA_MENU)
        return true; /* 源类弹层态物理键全忽略（模态总规则同轮盘态；KA_MENU 分支下有同款守卫） */
    switch (act)
    {
    case KA_FAV_ADD:
        if (s_uiState != NU_NORMAL && s_uiState != NU_PLAY) return true;
        {
            NetRadioStatus st;
            netradio_get_status(&st);
            uint16_t catId = 0;
            uint32_t stnId = 0;
            if (st.stationIdx < 0 || !netradio_cur_ids(&catId, &stnId))
            {
                netKeyToast("无在播电台");
                return true;
            }
            FavAddResult r = favUiAddNet(st.src, catId, stnId, st.stationName);
            if (r == FAVA_OK) netKeyToast("已收藏电台");
            else if (r == FAVA_DUP) netKeyToast("已收藏过");
            else if (r == FAVA_FULL) netKeyToast("收藏已满");
            else netKeyToast("收藏失败");
        }
        return true;
    case KA_FAV_TOGGLE: /* 收藏/取消收藏在播电台（键1 长按出厂默认；同菜单「收藏」口径） */
        if (s_uiState != NU_NORMAL && s_uiState != NU_PLAY) return true;
        {
            NetRadioStatus st;
            netradio_get_status(&st);
            uint16_t catId = 0;
            uint32_t stnId = 0;
            if (st.stationIdx < 0 || !netradio_cur_ids(&catId, &stnId))
            {
                netKeyToast("无在播电台");
                return true;
            }
            if (favStoreHasNet(st.src, catId, stnId))
            {
                if (favStoreDelNet(st.src, catId, stnId)) netKeyToast("已取消收藏");
            }
            else
            {
                FavAddResult r = favUiAddNet(st.src, catId, stnId, st.stationName);
                if (r == FAVA_OK) netKeyToast("已收藏电台");
                else if (r == FAVA_DUP) netKeyToast("已收藏过");
                else if (r == FAVA_FULL) netKeyToast("收藏已满");
                else netKeyToast("收藏失败");
            }
        }
        return true;
    case KA_PREV:
    case KA_NEXT:
    {
        int dir = (act == KA_NEXT) ? 1 : -1;
        if (s_uiState == NU_PLAY)
        {
            /* 播放页=上/下一台并立即播（按键=立即播，不经 600ms 停稳） */
            int n = netradio_station_count(srcCatCur());
            if (n <= 0) return true;
            s_settleAt = 0;
            s_stIdx = (s_stIdx + (act == KA_NEXT ? 1 : n - 1)) % n;
            netradio_cmd_play(srcCatCur(), s_stIdx);
            s_muteLocal = 0;
            netradio_cmd_mute(false);
            netPlayUI_setPreviewName(NULL);
            netPlayUI_setPreviewIdx(-1);
            return true;
        }
        if (s_uiState != NU_NORMAL) return true;
        /* 列表页=焦点上/下一台（与拨轮旋转同语义，不自动播；互审 P1-9） */
        if (s_mode != MODE_STATION) return true;
        int n = netradio_station_count(srcCatCur());
        if (n <= 0) return true;
        s_stIdx = (s_stIdx + (dir > 0 ? 1 : n - 1)) % n;
        s_settleAt = uiMillis(); /* 停转自动播：焦点先行，停稳 600ms 切台 */
        NetRadioStatus pst;
        netradio_get_status(&pst);
        if (pst.wifiState == NW_CONNECTED)
            netlogo_request(netradio_station_cid(srcCatCur(), s_stIdx));
        repaintLists();
        return true;
    }
    case KA_CAT_PREV:
    case KA_CAT_NEXT:
        {
            if (s_uiState != NU_NORMAL && s_uiState != NU_PLAY) return true;
            int n = srcCatCount();
            if (n <= 0) return true;
            s_settleAt = 0;
            int dir = (act == KA_CAT_NEXT) ? 1 : -1;
            s_catIdx = (s_catIdx + dir + n) % n; /* 视图内分类循环（真实类经 srcCatCur 映射） */
            if (s_uiState == NU_PLAY)
            {
                /* 播放页：切到相邻分类并播其目标台（六修 T6：上次播放过的台优先，
                 * 与「上一个/下一个电台」保持同层语义；先停旧经 netUiTuneTo） */
                netUiTuneTo(srcCatCur(), -1, true); /* -1=内部走 lastIdxOr0 并落位预览 */
                s_muteLocal = 0;
                netradio_cmd_mute(false);
            }
            /* 列表页（NU_NORMAL）：六修 T6=切类也是换台级意图——挂 600ms 停稳后
             * 由 fastTimerCb 投播（与台列表手感一致，防按键连发连环 connect） */
            else
            {
                s_settleAt = uiMillis();
            }
            repaintLists();
        }
        return true;
    case KA_MENU:
        if (s_uiState == NU_PICK) return true; /* 弹层态物理键忽略（长按拨轮=关弹层，DIAL 路径） */
        if (s_uiState == NU_MENU || s_uiState == NU_SUB) { menusCloseAll(); return true; } /* 再按关菜单 */
        if (s_uiState == NU_NORMAL || s_uiState == NU_PLAY) menuEnter();
        return true;
    case KA_PAGE_SWAP:
        if (s_uiState != NU_NORMAL && s_uiState != NU_PLAY) return true;
        {
            /* 持久翻 uipref+切视图（与菜单「界面」确认动作完全同路；用户拍板 D4=切换后保存） */
            bool toPlay = (netradio_ui_pref() == 0);
            netradio_cmd_ui_pref(toPlay ? 1 : 0);
            s_settleAt = 0;
            if (toPlay)
            {
                if (s_uiState == NU_NORMAL)
                {
                    netPlayUI_setPreviewName(NULL);
                    netPlayUI_setPreviewIdx(-1);
                    netPlayUI_open();
                }
                s_uiState = NU_PLAY;
            }
            else
            {
                netPlayUI_close();
                s_uiState = NU_NORMAL;
                refreshTimerCb(NULL);
            }
        }
        return true;
    case KA_PLAYPAUSE:
        if (s_uiState != NU_NORMAL && s_uiState != NU_PLAY) return true;
        netradio_cmd_playpause();
        return true;
    default:
        return false; /* SEEK_* 等本页无语义 → 回 AppUI 兜底 */
    }
}

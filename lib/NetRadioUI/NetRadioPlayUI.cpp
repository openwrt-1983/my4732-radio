/**
 * @file NetRadioPlayUI.cpp
 * @brief 网络收音机 · 当前频道播放页实现（v2.2：全屏覆盖含顶栏隐藏；台标 64×66 v2.21.3；FFT 贴底 78px）
 *
 * 布局（全屏覆盖层，顶栏随覆盖自动隐藏；层内坐标；v2.21.3 台标放大+序号移位）：
 *   台标 64×66 @(10,20)（高至原序号行下缘 y86）  台名 @(80,20) 宽 202（超宽跑马灯，右缘 282）
 *   节目信息 @(80,48) 宽 158（右让位序号）        序号 [n/总] @(242,48) 右缘钉 310（时长上方）
 *   格式/状态/时长 @(80/158/238,70)，时间右对齐钉 310
 *   FFT 24 柱 320×78 @(0,92)（贴底边；柱 11px/缝 2px/左右对称边距 5px）
 *
 * 数据（全只读）：netradio_get_status / netradio_get_spectrum（库 v2-7 内置 FFT 24 段）
 * 渲染约定：频谱仅 NP_PLAYING 时跟随数据，其余状态 300ms 衰减到 0（同列表页 VU 口径）。
 */
#include "NetRadioPlayUI.h"
#include "UiTheme.h"
#include "NetRadio.h"
#include "NetLogo.h"
/* FFT 清屏色=图窗底（winBg）：暗肤黑底（恒等）、iPod 银=浅 LCD 底（用户定稿 FFT 随肤）；
 * 独立 565 换算实现（定义点在 RGB565 宏之前） */
static uint16_t fftClearColor(void)
{
    uint32_t c = uiHexWinBg();
    return (uint16_t)((((c >> 16) & 0xF8) << 8) | ((((c) >> 8) & 0xFC) << 3) | (((c) & 0xFF) >> 3));
}
 /* 台标瓦片（docs/网络收音机台标图方案.md v1.2；本模块只读 request/ready/tile） */
#include "AppUI.h"
#include "RadioUiHw.h" /* uiBatteryPct/uiBatteryCharging/uiMillis（ARDUINO=真电量；sim=radio_stub 假体） */
#include "UiBattGauge.h" /* 迷你五段电量组件（标题栏方案 §C.4） */
#include "RadioUI.h"   /* uiWheelIsOpen（§14.9：轮盘存活期 FFT 冻结——底层降刷新，用户授权） */
#include "NetSrcPicker.h" /* netSrcPicker_isOpen（弹层方案 §3.3：弹层存活期 FFT 同冻结） */
#include "UiFont.h"    /* uiFontNoteMissing（附录 I 缺字上报检测） */
#include "FavStore.h"  /* 在播台收藏态查询=页内心形（收藏功能补全方案 §3） */
#include <string.h>
#ifdef SIM_BUILD
#include <stdlib.h>              /* sim：FFT 画布回退 malloc（见 build() 注记） */
#define SIM_FREE(p) free(p)
#else
#define SIM_FREE(p) lv_free(p)
#endif
#include <stdio.h>

LV_FONT_DECLARE(font_cn_16);
LV_FONT_DECLARE(font_mono_14); /* §26 定宽数字（DIN Next Light）：播放时长 */
LV_FONT_DECLARE(font_cn_22);
LV_FONT_DECLARE(font_cn_40); /* 台标首字子集（tools/gen_fonts.sh FIRST_CHARS 生成） */
LV_FONT_DECLARE(font_heart_24); /* 收藏心形（U+F004 单字形；收藏功能补全方案 §3.1） */

/* 与 NetRadioUI 同值的配色（本模块独立编译单元，避免跨文件宏依赖） */

/* 覆盖层几何：v2.2 用户校准——全屏覆盖（顶栏随覆盖自动隐藏），FFT 贴底边 */
#define PLAY_TOP 0
#define PLAY_W 320
#define PLAY_H 170

/* FFT 区（贴底边：92+78=170；柱 24×11 + 缝 23×2 + 两侧边距 5 = 320 整除，左右对称） */
#define FFT_X 0
#define FFT_Y 92
#define FFT_W 320
#define FFT_H 78
#define FFT_N NET_SPECTRUM_BANDS /* 24 */
#define FFT_BAR_W 11
#define FFT_BAR_X0 5             /* 首柱 x（对称边距 5px，均步 13） */
#define FFT_BAR_PITCH 13
#define FFT_BAR_MAXH 68 /* 柱体最大高度（顶部留峰值帽空间） */
#define FFT_CAP_H 3

/* 信息块纵向：上方净空 92px 内按黄金分割留白（上 20 / 下 12，块高约 60） */
#define HERO_Y 20

/* 跑马灯速度（px/s，对齐 RadioUI rdsMarquee 100px/s 的一半，长文本更从容） */
#define MARQ_PX_S 60
#define NAME_CLIP_W 170  /* 台名裁剪窗（x80..x250；收藏功能补全 §3.1 收窄 32px 让位心形+电量：
                          * 心形 x254..（24px glyph），电量 288..309 不动仍贴右缘。勿实测，见 marqueeSync 注释 */
#define TITLE_CLIP_W 158 /* 节目信息裁剪窗（x80..x238，右让位序号 [n/总] 4px） */
#define IDX_X 242        /* 序号 [n/总]：时长上方行（y48），右缘钉 310（与时长右对齐同列） */
#define IDX_W 68

/* 迷你电池（台名行右侧）：外壳 18×10 + 尖端 3×6 + 内填充 16×8，右缘贴 x309 */
#define BAT_X 288
#define BAT_Y 28
#define BAT_TIP_W 3

static lv_obj_t *s_layer = NULL; /* 覆盖层根（NULL=未打开） */
static lv_obj_t *s_tile = NULL;  /* 台标块 */
static lv_obj_t *s_tileLbl = NULL;
static lv_obj_t *s_tileCanvas = NULL; /* 台标图 canvas（缓冲直指 NetLogo LRU 瓦片，方案 §3） */
static uint32_t s_tileKey = 0;        /* 当前显示边界 key（实际播放台；0=无图） */
static uint32_t s_tileKeyAt = 0;      /* key 稳定计时起点（uiMillis；600ms 后才 request） */
static bool s_tileReq = false;        /* 本 key 已发起 request */
static const uint16_t *s_tileShown = NULL; /* canvas 已接缓冲的指针（防无缓冲渲染/重复 set） */
static lv_obj_t *s_nameClip = NULL, *s_nameLbl = NULL;
static lv_obj_t *s_favLbl = NULL;  /* 收藏心形（台名行右侧，§3.1） */
static int8_t s_favShown = -1;     /* 心形签名（-1=未知强制首刷） */
static lv_obj_t *s_titleClip = NULL, *s_titleLbl = NULL;
static lv_obj_t *s_metaCodec = NULL, *s_metaState = NULL, *s_metaTime = NULL;
static UiBattGauge s_battGauge; /* 台名行迷你五段电量（标题栏方案 §C.4，组件值嵌入零 malloc） */
static lv_obj_t *s_idxLbl = NULL;                        /* 台标下 [n/总] 序号 */
static lv_obj_t *s_topTrack = NULL, *s_topFill = NULL;   /* 顶部 1px 缓冲条 */
static lv_obj_t *s_fftCanvas = NULL;                     /* FFT 单 canvas（D.4 修复） */
static uint16_t *s_fftBuf = NULL;                        /* canvas 缓冲（lv_malloc→PSRAM>16K 规则） */
static uint32_t *s_fftCan = NULL;                        /* 2.23.90 取证 canary（buf 尾后 16B 魔数） */
static int s_hBar[FFT_N] = {0};  /* 柱高（插值状态） */
static int s_hCap[FFT_N] = {0};  /* 峰值帽高度（缓降） */

/* ---- 山脊线风格（docs/网络收音机频谱风格方案.md §3；选型 demo sim/spectrum_demo.cpp 移植）---- */
#define RIDGE_LAYERS 6
#define RIDGE_PTS 96
#define RIDGE_FRAME_DIV 1 /* 出帧分频：每拍出帧=50fps 同柱状（v2.23.9 的 60ms/16.7fps 真机观感顿挫；
                           * 50fps 负载≈柱状同款 memset+invalidate 结构已真机验证无碍，方案 §3.1） */
#define RIDGE_PUSH_DIV 7  /* 推层分频：20ms×7=140ms（≈demo 已确认观感 144ms，互审 P1-6） */
static_assert(NET_SPECTRUM_BANDS == 24, "ridge 插值写死 24 段（频谱风格方案 §3）");
static uint8_t s_ridgeSnap[RIDGE_LAYERS][RIDGE_PTS]; /* 历史层快照（BSS 静态，禁堆分配） */
static int s_ridgeBeat = 0;   /* 20ms 拍计数（出帧/推层分频） */
static uint8_t s_styleCur = 0xFF; /* 生效风格缓存（0xFF=未对账，首 tick 对账；§3.2） */
static uint8_t s_lastState = 0xFF; /* 状态行文案缓存（防每 200ms 重设文本） */
static char s_lastName[48] = "";
static char s_preview[48] = ""; /* 焦点台名预览（旋转停转窗口内；空=用真实播放台名） */
static bool s_previewHold = false;  /* 停转切台受理中：预览保持到快照确认（修"名回跳"） */
static uint32_t s_previewAt = 0;    /* 预览设定时戳（确认超时兜底） */
static int s_previewIdx = -1;  /* 焦点台序号预览（-1=用真实播放序号） */

/* ---- monogram 哈希调色板（12 色，暗底友好） ---- */
static const uint32_t kPalette[12] = {
    0xE05A5A, 0xE0A34A, 0xD8C341, 0x7FBF4F, 0x4FBF7F, 0x4FA8BF,
    0x5A7FE0, 0x8A5AE0, 0xC05AE0, 0xE05A9C, 0x9C6B4A, 0x6B8F9C};

static uint32_t nameHash(const char *s)
{
    uint32_t h = 2166136261u; /* FNV-1a */
    while (*s)
    {
        h ^= (uint8_t)*s++;
        h *= 16777619u;
    }
    return h;
}

/* 取首字（UTF-8 安全）：ASCII 取 1 字节；汉字取首个多字节序列 */
static void firstGlyph(const char *name, char *out, size_t outSz, bool *isAscii)
{
    out[0] = 0;
    *isAscii = true;
    if (!name || !name[0] || outSz < 5)
        return;
    unsigned char c = (unsigned char)name[0];
    if (c < 0x80)
    {
        out[0] = (char)c;
        out[1] = 0;
        return;
    }
    int n = (c >= 0xF0) ? 4 : (c >= 0xE0) ? 3 : 2;
    n--; /* 续字节个数 */
    if ((size_t)n + 1 >= outSz)
        return;
    memcpy(out, name, (size_t)n + 1);
    out[n + 1] = 0;
    *isAscii = false;
}

/* ---- 字形探测降级链（D.1）：门户自建台名可为任意汉字，cn_24/40 是精选窄集。
 * 探测字码点在字体中是否存在（lv_font_get_glyph_dsc，cmap 二分），不存在逐级降级，
 * 子集外字降为可读小号字而非方块。全局 fallback 链列为后续可选（方案附录 D）。 ---- */
static uint32_t utf8ToCp(const char *s)
{
    unsigned char c = (unsigned char)s[0];
    if (c < 0x80) return c;
    if (c >= 0xF0) return ((uint32_t)(c & 0x07) << 18) | ((uint32_t)(s[1] & 0x3F) << 12) | ((uint32_t)(s[2] & 0x3F) << 6) | (uint32_t)(s[3] & 0x3F);
    if (c >= 0xE0) return ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) | (uint32_t)(s[2] & 0x3F);
    return ((uint32_t)(c & 0x1F) << 6) | (uint32_t)(s[1] & 0x3F);
}

static bool fontHasGlyph(const lv_font_t *f, uint32_t cp)
{
    lv_font_glyph_dsc_t d;
    return f && lv_font_get_glyph_dsc(f, &d, cp, 0);
}

/* 台标首字选字体：ASCII=montserrat_48；汉字 40→24→14 逐级探测 */
static const lv_font_t *pickTileFont(const char *g, bool isAscii)
{
    if (isAscii) return &lv_font_montserrat_48;
    uint32_t cp = utf8ToCp(g);
    const lv_font_t *chain[3] = {&font_cn_40, &font_cn_22, &font_cn_16};
    for (int i = 0; i < 3; i++)
        if (fontHasGlyph(chain[i], cp))
            return chain[i];
    return &font_cn_16;
}

/* 台名整串是否全在 cn_24 内（否则整名降 14px） */
static bool fontHasAll(const char *s, const lv_font_t *f)
{
    while (*s)
    {
        int n = ((unsigned char)*s >= 0xF0) ? 4 : ((unsigned char)*s >= 0xE0) ? 3 : ((unsigned char)*s >= 0x80) ? 2 : 1;
        if (!fontHasGlyph(f, utf8ToCp(s)))
            return false;
        s += n;
    }
    return true;
}

/* ---- 跑马灯（对齐 RadioUI rdsClip 机制：裁剪容器 + 右进左出单份循环） ---- */
static void marqueeCb(void *var, int32_t v)
{
    lv_obj_set_x((lv_obj_t *)var, (lv_coord_t)v);
}

static void marqueeSync(lv_obj_t *clip, lv_obj_t *lbl, const char *txt, lv_coord_t clipW)
{
    if (strcmp(lv_label_get_text(lbl), txt) == 0)
        return; /* 文本未变：不重启动画（避免 200ms 全量刷新打断滚动） */
    lv_label_set_text(lbl, txt);
    uiFontNoteMissing(txt, lv_obj_get_style_text_font(lbl, LV_PART_MAIN)); /* 附录 I：文本变更时检测缺字（外部台名/流标题；内置文案无缺字多跑无害） */
    lv_anim_del(lbl, marqueeCb);
    lv_obj_set_x(lbl, 0);
    (void)clip;
    lv_point_t sz;
    lv_text_get_size(&sz, txt, lv_obj_get_style_text_font(lbl, LV_PART_MAIN), 0, 0, 0, LV_TEXT_FLAG_EXPAND);
    /* 注意：clipW 必须由调用方传编译期常量——新建容器在首帧布局前
     * lv_obj_get_width() 返回 0，会让短文本误判超宽而错误滚动（实测 cw=0 坑） */
    if (sz.x <= clipW)
    {
        lv_obj_set_x(lbl, 0); /* 短文本静止左对齐（数字/短名不抖） */
        return;
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, lbl);
    lv_anim_set_exec_cb(&a, marqueeCb);
    lv_anim_set_values(&a, clipW, -sz.x);
    lv_anim_set_time(&a, (uint32_t)((clipW + sz.x) * 1000 / MARQ_PX_S));
    lv_anim_set_path_cb(&a, lv_anim_path_linear);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_repeat_delay(&a, 1200); /* 尾部停顿后重进 */
    lv_anim_start(&a);
}

/* ---- 小工具 ---- */
static lv_obj_t *mkBox(lv_obj_t *parent, int w, int h, int x, int y, uint32_t bg, int radius)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_style_bg_color(o, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static lv_obj_t *mkClip(lv_obj_t *parent, int w, int h, int x, int y)
{
    lv_obj_t *o = mkBox(parent, w, h, x, y, uiHexPanel(), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_clip_corner(o, true, 0);
    return o;
}

/* ---- 构建 ---- */
static void build(void)
{
    s_layer = mkBox(lv_screen_active(), PLAY_W, PLAY_H, 0, PLAY_TOP, uiHexBg(), 0);

    /* 顶部 1px 缓冲条（v2.4：灰底 + 灰填充，贴屏顶全宽） */
    s_topTrack = mkBox(s_layer, 320, 1, 0, 0, uiHexPanelHi(), 0);
    s_topFill = mkBox(s_topTrack, 0, 1, 0, 0, uiHexDim(), 0);

    /* 台标块 + 首字（左缘 10px；v2.21.3 放大 64×66，底缘对齐时长行下缘 y86） */
    s_tile = mkBox(s_layer, NETLOGO_TILE_W, NETLOGO_TILE_H, 10, HERO_Y, LED_OFF_COL, 8);
    lv_obj_set_style_clip_corner(s_tile, true, 0); /* 台标图方形 canvas 随圆角裁（方案 §3 复核 P1-3） */
    s_tileLbl = lv_label_create(s_tile);
    lv_obj_set_style_text_color(s_tileLbl, lv_color_hex(uiHexFg()), 0);
    lv_label_set_text(s_tileLbl, "?");
    lv_obj_center(s_tileLbl);
    /* 台标图 canvas（缓冲未接前隐藏；首字 label 常驻其下） */
    s_tileCanvas = lv_canvas_create(s_tile);
    lv_obj_set_pos(s_tileCanvas, 0, 0);
    lv_obj_add_flag(s_tileCanvas, LV_OBJ_FLAG_HIDDEN);

    /* 台名（font_cn_22，超宽跑马灯；窗口收窄让位右侧心形+电量图标） */
    s_nameClip = mkClip(s_layer, NAME_CLIP_W, 26, 80, HERO_Y);
    s_nameLbl = lv_label_create(s_nameClip);
    lv_obj_set_style_text_font(s_nameLbl, &font_cn_22, 0);
    lv_obj_set_style_text_color(s_nameLbl, lv_color_hex(uiHexFg()), 0);
    lv_label_set_long_mode(s_nameLbl, LV_LABEL_LONG_CLIP);
    lv_label_set_text(s_nameLbl, "");

    /* 收藏心形（收藏功能补全 §3.1）：台名窗右 4px、电量左 10px；随在播台收藏态显隐 */
    s_favLbl = lv_label_create(s_layer);
    lv_obj_set_style_text_font(s_favLbl, &font_heart_24, 0);
    lv_obj_set_style_text_color(s_favLbl, lv_color_hex(uiHexBrand()), 0);
    lv_obj_set_pos(s_favLbl, 254, 21);
    lv_label_set_text(s_favLbl, "\xEF\x80\x84");
    lv_obj_add_flag(s_favLbl, LV_OBJ_FLAG_HIDDEN);

    /* 节目信息（正文/16px 档，跑马灯；右让位序号 [n/总]——v2.21.3 用户定版） */
    /* 16px 归一（2026-11-03 用户反馈二）：状态「播放中/已暂停」cn_16 与同行
     * montserrat_14/mono_14 同 y 顶对齐会基线沉底 4px → 上移 4px 做基线对齐；
     * 台名裁剪盒同步上移 2px 让位（26..46 vs 状态墨迹 45..61，台名墨迹 ≤41 不叠） */
    s_titleClip = mkClip(s_layer, TITLE_CLIP_W, 20, 80, HERO_Y + 26);
    s_titleLbl = lv_label_create(s_titleClip);
    lv_obj_set_style_text_font(s_titleLbl, uiFontBody(), 0);
    lv_obj_set_style_text_color(s_titleLbl, lv_color_hex(uiHexData()), 0);
    lv_label_set_long_mode(s_titleLbl, LV_LABEL_LONG_CLIP);
    lv_label_set_text(s_titleLbl, "— —");

    /* 格式 / 状态 / 时长（时间右对齐钉在 x310，与左缘 10px 对称） */
    s_metaCodec = lv_label_create(s_layer);
    lv_obj_set_style_text_font(s_metaCodec, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_metaCodec, lv_color_hex(UI_WARN), 0);
    lv_obj_set_pos(s_metaCodec, 80, HERO_Y + 50); /* v2.21.3 文本列随台标加宽右移 */
    lv_label_set_text(s_metaCodec, "[--]");
    s_metaState = lv_label_create(s_layer);
    /* 2026-11-05 同列表页修换行/压字：原 uiFontBody() 大字档 22px 下"启动中..."=87px
     * （x158 起）压到 x238 的时间 label。改 uiFontSmall()（cn_16 恒定）=63px 到
     * x221 不压；宽 80（158→238 可用域）+CLIP 硬裁=任何超宽文案不换行不越界 */
    lv_obj_set_style_text_font(s_metaState, uiFontSmall(), 0); /* 状态文案为汉字（播放中/缓冲中/已暂停…），cn_16 中文能力在 */
    lv_obj_set_style_text_color(s_metaState, lv_color_hex(UI_GRAY), 0);
    lv_obj_set_pos(s_metaState, 158, HERO_Y + 46); /* cn_16 基线 y+16 = mono 基线 y+12 @+50 → 上移 4 */
    lv_obj_set_width(s_metaState, 80); /* 到 x238（时间列起点）止 */
    lv_label_set_long_mode(s_metaState, LV_LABEL_LONG_MODE_CLIP); /* 超宽硬裁不换行 */
    lv_label_set_text(s_metaState, "");
    s_metaTime = lv_label_create(s_layer);
    lv_obj_set_style_text_font(s_metaTime, &font_mono_14, 0); /* §26：定宽数字，秒跳不再左右晃 */
    lv_obj_set_style_text_color(s_metaTime, lv_color_hex(uiHexFg2()), 0);
    lv_obj_set_pos(s_metaTime, 238, HERO_Y + 50);
    lv_obj_set_width(s_metaTime, 72);
    lv_obj_set_style_text_align(s_metaTime, LV_TEXT_ALIGN_RIGHT, 0); /* 右缘钉 310 */
    lv_label_set_text(s_metaTime, "00:00:00");

    /* 迷你电量（台名行右缘）：五段组件 20×11 原位（标题栏方案 §C.4，1红/2黄/3+绿/充电绿
     * 全局统一口径）。组件对象绝对定位兄弟排布（本处历史注释的 border 平移坑已收进组件），
     * 容器只做位移动锚（透明 20×11 @BAT_X,BAT_Y） */
    lv_obj_t *battBox = mkBox(s_layer, 20, 11, BAT_X, BAT_Y, (int)uiHexBg(), 0) /* 规则1a */;
    lv_obj_set_style_bg_opa(battBox, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(battBox, 0, 0);
    uiBattGaugeInit(&s_battGauge, battBox, 20, 11);

    /* 序号 [n/总]（montserrat_14；v2.21.3 移至播放时长上方，右缘与时长同列钉 310） */
    s_idxLbl = lv_label_create(s_layer);
    lv_obj_set_style_text_font(s_idxLbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_idxLbl, lv_color_hex(uiHexDim()), 0);
    lv_obj_set_pos(s_idxLbl, IDX_X, HERO_Y + 28);
    lv_obj_set_width(s_idxLbl, IDX_W);
    lv_obj_set_style_text_align(s_idxLbl, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_text(s_idxLbl, "");

    /* FFT 频谱区（D.4 修复：单 canvas 替代 48 柱对象）。
     * 原实现 48 个 lv_obj 各占数百字节【内部】RAM（LVGL CLIB malloc 仅 >16K 进
     * PSRAM），播放页一开 int 20K→6K → WiFi/lwip 分配失败 → IDLE0 饿死 →
     * task_wdt 5s 重启（2026-09-30 真机 backtrace 实证）。canvas 缓冲 49KB
     * 经 >16K 规则入 PSRAM，内部 RAM 仅一个对象开销 */
#ifdef SIM_BUILD
    /* sim headless：lv_malloc(49K) 实测返回 NULL（真机 CLIB/PSRAM 路径无此问题），
     * 换 malloc 保证模拟器出图/宣传视频里频谱可见 */
    s_fftBuf = (uint16_t *)malloc(FFT_W * FFT_H * 2);
#else
    s_fftBuf = (uint16_t *)lv_malloc(FFT_W * FFT_H * 2);
#endif
    if (s_fftBuf)
    {
        uint16_t clr0 = fftClearColor();
        for (size_t i = 0; i < (size_t)FFT_W * FFT_H; i++)
            s_fftBuf[i] = clr0;
        s_fftCanvas = lv_canvas_create(s_layer);
        lv_canvas_set_buffer(s_fftCanvas, s_fftBuf, FFT_W, FFT_H, LV_COLOR_FORMAT_RGB565);
        lv_obj_set_pos(s_fftCanvas, FFT_X, FFT_Y);
        /* 2.23.90 取证 canary（四崩：野指针=像素值形态，FFT buf 为 PSRAM 大块写端之一）：
         * 尾后独立 16B 魔数块，tick 周期校验（同 lvgl 线程，破损打日志 flush 防吞） */
#ifdef SIM_BUILD
        s_fftCan = (uint32_t *)malloc(16);
#else
        s_fftCan = (uint32_t *)lv_malloc(16);
#endif
        if (s_fftCan)
            s_fftCan[0] = s_fftCan[1] = s_fftCan[2] = s_fftCan[3] = 0xC2A5A9E1u;
    }
}

/* ---- 状态文案 ---- */
static void stateText(uint8_t st, const char *err, uint8_t wifi, const char **txt, uint32_t *color)
{
    if (st == NP_PLAYING) { *txt = "播放中"; *color = UI_OK; }
    else if (st == NP_CONNECTING) { *txt = "缓冲中"; *color = UI_WARN; }
    else if (st == NP_RECONNECT) { *txt = "重连中"; *color = UI_ORANGE; }
    else if (st == NP_PAUSED) { *txt = "已暂停"; *color = UI_GRAY; }
    else if (err && err[0])
    {
        /* 六修 §2.B：过程态前缀（启动中…/重试 n/5/恢复 n/5）直显+UI_WARN（与
         * 缓冲中一致）——过程≠故障；其余英文内部串仍归「网络错误」橙（对齐列表页口径） */
        if (strncmp(err, "恢复 ", 7) == 0 || strncmp(err, "重试 ", 7) == 0 ||
            strncmp(err, "启动中", 9) == 0)
        { *txt = err; *color = UI_WARN; }
        else
        { *txt = "网络错误"; *color = UI_ORANGE; } /* v2.4：错误信息中文化（对齐列表页口径） */
    }
    else if (st == NP_IDLE && wifi == NW_CONNECTING) { *txt = "连接中"; *color = UI_WARN; } /* §11.1：连接窗不再误显已停止（对齐列表页） */
    else if (st == NP_IDLE && wifi != NW_CONNECTED) { *txt = "网络错误"; *color = UI_ORANGE; } /* §11.1：未连网停止=网络错误（用户感官） */
    else { *txt = "已停止"; *color = UI_RED; }
}

/* ---- 200ms 全量刷新 ---- */
void netPlayUI_refresh(void)
{
    if (!s_layer)
        return;
    NetRadioStatus st;
    netradio_get_status(&st);
    /* 预览确认（v2.21.4 修"切台名回跳"）：停转切台下令后预览不清除，保持显示到
     * 快照翻新（task doPlay 入口即翻名）或 4s 超时兜底——否则快照滞后窗口会闪回旧台名 */
    if (s_preview[0] && s_previewHold &&
        (strcmp(st.stationName, s_preview) == 0 ||
         (uint32_t)(uiMillis() - s_previewAt) > 4000))
    {
        s_preview[0] = 0;
        s_previewIdx = -1;
        s_previewHold = false;
    }
    /* 台名：停转窗口中显示焦点台名预览（旋转即时反馈），否则显示真实播放台名。
     * 兜底（§11.1 互审 P0-1 归并）：预览与快照台名皆空（冷启快照 -1/-1、doPlay 未受理）
     * → 按任务侧选中记忆 cur_cat/cur_station 解析选中台名——报障场景快照身份恒 -1，
     * 不可作兜底源；三处消费者（台名/[n/总]/首字）统一用同一组索引（互审 P1-3） */
    const char *name = s_preview[0] ? s_preview : st.stationName;
    int fbCat = -1, fbStn = -1;
    if (!name[0])
    {
        fbCat = netradio_cur_cat();
        fbStn = netradio_cur_station();
        if (fbCat >= 0 && fbStn >= 0)
            name = netradio_station_name(fbCat, fbStn); /* static 缓冲立即被拷贝，契约内 */
    }

    /* 台名 + 台标（台名变化才重算 monogram） */
    if (strcmp(s_lastName, name) != 0)
    {
        snprintf(s_lastName, sizeof(s_lastName), "%s", name);
        char g[8];
        bool isAscii = true;
        firstGlyph(name, g, sizeof(g), &isAscii);
        if (g[0])
        {
            lv_obj_set_style_bg_color(s_tile, lv_color_hex(uiMonoMap(kPalette[nameHash(name) % 12])), 0);
            lv_obj_set_style_text_font(s_tileLbl, pickTileFont(g, isAscii), 0); /* 40→24→14 探测降级 */
            lv_label_set_text(s_tileLbl, g);
        }
        else
        {
            lv_obj_set_style_bg_color(s_tile, lv_color_hex(LED_OFF_COL), 0);
            lv_obj_set_style_text_font(s_tileLbl, &lv_font_montserrat_48, 0);
            lv_label_set_text(s_tileLbl, "?");
        }
        lv_obj_center(s_tileLbl);
        /* 台名字体：整串在 cn_24 内用 24px，否则降 14px（门户自建台名兜底） */
        lv_obj_set_style_text_font(s_nameLbl, fontHasAll(name, &font_cn_22) ? &font_cn_22 : &font_cn_16, 0);
    }
    /* 台标图（台标图方案 §3）：显示边界=实际播放台 key（快照派生，非预览名/焦点）；
     * key 变化即藏图回首字（防残留上一台图标）；同 key 稳定 ≥600ms 才 request（P1-5 本地自测）；
     * ready 后 canvas 缓冲直指 LRU 瓦片（RGB565 原生序，与 FFT canvas 同序，P1-1/P1-2） */
    {
        uint32_t key = netradio_station_cid(st.catIdx, st.stationIdx);
        uint32_t now = uiMillis();
        if (key != s_tileKey)
        {
            s_tileKey = key;
            s_tileKeyAt = now;
            s_tileReq = false;
        }
        if (key && !s_tileReq && (uint32_t)(now - s_tileKeyAt) >= 600)
        {
            netlogo_request(key);
            s_tileReq = true;
        }
        const uint16_t *pix = key ? netlogo_tile(key) : NULL;
        if (pix && s_tileCanvas)
        {
            if (pix != s_tileShown) /* 槽指针会话内稳定；换台/重开才需重接 */
            {
                lv_obj_add_flag(s_tileCanvas, LV_OBJ_FLAG_HIDDEN); /* 先藏再换缓冲（P1-1 撕裂防御） */
                lv_canvas_set_buffer(s_tileCanvas, (void *)pix, NETLOGO_TILE_W, NETLOGO_TILE_H, LV_COLOR_FORMAT_RGB565);
                s_tileShown = pix;
            }
            lv_obj_remove_flag(s_tileCanvas, LV_OBJ_FLAG_HIDDEN);
        }
        else if (s_tileShown) /* 无图可显（key=0/失效/未就绪）：藏图回首字 */
        {
            lv_obj_add_flag(s_tileCanvas, LV_OBJ_FLAG_HIDDEN);
            s_tileShown = NULL;
        }
        /* 邻台预热（v2.21.5）：当前台台标就绪后空闲预取下一台（回绕）——单步拨台秒显。
         * request 幂等（ready/负缓存即返）；焦点台 request 随时可抢占在途邻台（nlStop）；
         * wifiState 门防未连网预取连吃传输失败触发 kill switch */
        if (st.wifiState == NW_CONNECTED && key != NETLOGO_KEY_NONE && netlogo_ready(key))
        {
            int cnt = netradio_station_count(st.catIdx);
            if (cnt > 1)
                netlogo_request(netradio_station_cid(st.catIdx, (st.stationIdx + 1) % cnt));
        }
    }
    marqueeSync(s_nameClip, s_nameLbl, name[0] ? name : "未选择电台", NAME_CLIP_W);

    /* 收藏心形（收藏功能补全 §3.2）：在播台已收藏→显示；签名变化才碰对象。
     * toggle 后经菜单 200ms tick 跟随 */
    {
        uint16_t c = 0;
        uint32_t s = 0;
        int8_t fv = (st.stationIdx >= 0 && netradio_cur_ids(&c, &s) && favStoreHasNet(st.src, c, s)) ? 1 : 0;
        if (fv != s_favShown)
        {
            s_favShown = fv;
            if (fv) lv_obj_clear_flag(s_favLbl, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(s_favLbl, LV_OBJ_FLAG_HIDDEN);
        }
    }

    /* 台标下序号 [n/总]：旋转预览期跟焦点，否则跟真实播放台；兜底态跟选中台（§11.1 三处统一） */
    {
        char ibuf[16];
        int idx = (s_previewIdx >= 0) ? s_previewIdx : st.stationIdx;
        int total = netradio_station_count(st.catIdx);
        if (s_previewIdx < 0 && fbCat >= 0) /* 兜底解析生效：快照身份 -1 时序号随选中台 */
        {
            idx = fbStn;
            total = netradio_station_count(fbCat);
        }
        if (idx >= 0 && idx < total && total > 0)
            snprintf(ibuf, sizeof(ibuf), "[%d/%d]", idx + 1, total);
        else
            ibuf[0] = 0;
        lv_label_set_text(s_idxLbl, ibuf);
    }

    /* 节目信息 */
    marqueeSync(s_titleClip, s_titleLbl, st.streamTitle[0] ? st.streamTitle : "— —", TITLE_CLIP_W);

    /* 格式 / 状态 / 时长 */
    char cbuf[20];
    snprintf(cbuf, sizeof(cbuf), "[%s %uK]", st.codec[0] ? st.codec : "--", (unsigned)st.bitrateKbps);
    lv_label_set_text(s_metaCodec, cbuf);
    const char *stx = "";
    uint32_t stc = UI_GRAY;
    stateText(st.playState, st.errInfo, st.wifiState, &stx, &stc);
    lv_label_set_text(s_metaState, stx); /* 文本 set 幂等；色随态 */
    lv_obj_set_style_text_color(s_metaState, lv_color_hex(stc), 0);
    s_lastState = st.playState;
    uint32_t sec = st.playSeconds;
    char tbuf[12];
    snprintf(tbuf, sizeof(tbuf), "%02u:%02u:%02u", (unsigned)(sec / 3600), (unsigned)(sec / 60 % 60), (unsigned)(sec % 60));
    lv_label_set_text(s_metaTime, tbuf);

    /* 迷你电量刷新（200ms；五段全局口径，组件内建脏检查） */
    uiBattGaugeUpdate(&s_battGauge, uiBatteryPct(),
                      uiBatteryCharging() || uiBatteryOnUsb(), uiBatteryValid());
}

/* ---- 30ms 渲染（canvas 软件绘制：频谱/峰值帽/顶部缓冲条插值） ---- */
#define RGB565(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
#define RGB565_U32(c) RGB565(((c) >> 16) & 0xFF, ((c) >> 8) & 0xFF, (c) & 0xFF)


static void fftFill(int x, int y, int w, int h, uint16_t c)
{
    if (!s_fftBuf || x < 0 || y < 0 || w <= 0 || h <= 0)
        return;
    if (x + w > FFT_W) w = FFT_W - x;
    if (y + h > FFT_H) h = FFT_H - y;
    if (w <= 0 || h <= 0) return;
    for (int yy = y; yy < y + h; yy++)
    {
        uint16_t *row = s_fftBuf + yy * FFT_W + x;
        for (int xx = 0; xx < w; xx++)
            row[xx] = c;
    }
}

/* 风格切换/首对账：两套动画状态全复位+画布全清（方案 §3.2 单写者切换，互留残迹防御） */
static void styleSwitchReset(uint8_t styleNew)
{
    for (int i = 0; i < FFT_N; i++) { s_hBar[i] = 0; s_hCap[i] = 0; }
    memset(s_ridgeSnap, 0, sizeof(s_ridgeSnap)); /* 山脊历史层清零（防跨会话带层） */
    s_ridgeBeat = 0;
    s_styleCur = styleNew;
    if (s_fftBuf)
    {
        fftFill(0, 0, FFT_W, FFT_H, fftClearColor());
        if (s_fftCanvas)
            lv_obj_invalidate(s_fftCanvas);
    }
}

/* 山脊线一帧（方案 §3）：采样→96 点三次锐化插值+平滑→快照 0；推层拍先 memmove 历史；
 * 绘制 k=5→0 每层先黑填充 baseY..78（遮旧层下部=前后景深）再 2px 折线。
 * 非 live：快照写 0（≈1s 塌平成平轨，与柱状「目标置 0 衰减仍画」同源，§3.3）。 */
static void ridgeDraw(bool live, bool doPush)
{
    if (!s_fftBuf || !s_fftCanvas)
        return;
    uint8_t cur[RIDGE_PTS];
    if (live)
    {
        uint8_t spec[FFT_N];
        netradio_get_spectrum(spec, FFT_N);
        for (int i = 0; i < RIDGE_PTS; i++)
        {
            float f = (float)i / (RIDGE_PTS - 1) * (FFT_N - 1);
            int seg = (int)f;
            float fr = f - seg;
            int j2 = seg + 1 < FFT_N ? seg + 1 : seg;
            int v = (int)(spec[seg] * (1 - fr) + spec[j2] * fr);
            cur[i] = (uint8_t)(v * v * v / 65025); /* 三次锐化：峰陡谷深（int 不溢出） */
        }
        for (int p = 0; p < 2; p++)
        {
            uint8_t t2[RIDGE_PTS];
            memcpy(t2, cur, sizeof(t2));
            for (int i = 1; i < RIDGE_PTS - 1; i++)
                cur[i] = (uint8_t)((t2[i - 1] + t2[i] * 2 + t2[i + 1]) / 4);
        }
    }
    else
    {
        memset(cur, 0, sizeof(cur));
    }
    if (doPush)
        memmove(s_ridgeSnap[1], s_ridgeSnap[0], sizeof(uint8_t) * RIDGE_PTS * (RIDGE_LAYERS - 1));
    memcpy(s_ridgeSnap[0], cur, RIDGE_PTS);

    const uint16_t *col = uiSkinRidge(); /* 山脊渐变随皮肤（UiTheme kSkins[skin].ridge） */
    fftFill(0, 0, FFT_W, FFT_H, fftClearColor());
    for (int k = RIDGE_LAYERS - 1; k >= 0; k--)
    {
        int baseY = 72 - k * 9;
        for (int y = baseY; y < FFT_H; y++)
            fftFill(0, y, FFT_W, 1, fftClearColor());
        int prevX = 0, prevY = 0;
        for (int i = 0; i < RIDGE_PTS; i++)
        {
            int x = i * (FFT_W - 1) / (RIDGE_PTS - 1);
            int y = baseY - s_ridgeSnap[k][i] * 36 / 255;
            if (i > 0)
            {
                for (int xx = prevX; xx <= x; xx++)
                {
                    int yy = prevY + (y - prevY) * (xx - prevX) / (x - prevX);
                    if (yy >= 0 && yy < FFT_H)
                    {
                        s_fftBuf[yy * FFT_W + xx] = col[k];
                        if (yy + 1 < FFT_H)
                            s_fftBuf[(yy + 1) * FFT_W + xx] = col[k];
                    }
                }
            }
            prevX = x;
            prevY = y;
        }
    }
    lv_obj_invalidate(s_fftCanvas);
}

void netPlayUI_tick(void)
{
    if (!s_layer)
        return;
    /* 2.23.90 canary 校验（越界写实锤网；flush 防崩溃吞日志） */
    if (s_fftCan && (s_fftCan[0] != 0xC2A5A9E1u || s_fftCan[3] != 0xC2A5A9E1u))
    {
        fprintf(stderr, "[netplay] CANARY BROKEN fftbuf v0=%08X v3=%08X\n",
                (unsigned)s_fftCan[0], (unsigned)s_fftCan[3]);
        fflush(stderr);
    }
    /* 轮盘存活期 FFT 冻结（§14.9，2026-10-10 用户授权「降低底部功能刷新率」）：
     * 320×78 高频 invalidate 是轮盘透明层下最大的底层动区，冻结后滚动帧脏区只剩轮盘动区 */
    if (uiWheelIsOpen() || uiBandListIsOpen() || netSrcPicker_isOpen()) /* §17.22 P2-2+弹层方案 §3.3：兜底列表/源类弹层存活期同冻结 */
        return;
    /* 风格对账（方案 §3.2）：变化即两套状态复位+画布全清 */
    uint8_t styleReq = netradio_spec_style();
    if (s_styleCur == 0xFF || styleReq != s_styleCur)
        styleSwitchReset(styleReq);

    NetRadioStatus st;
    netradio_get_status(&st);
    bool live = (st.playState == NP_PLAYING);

    if (s_styleCur == 1)
    {
        /* 山脊态：柱状画布块整段跳过（单写者互斥，方案 §3.1），分频出帧 */
        s_ridgeBeat++;
        if (s_ridgeBeat % RIDGE_FRAME_DIV == 0)
            ridgeDraw(live, s_ridgeBeat % RIDGE_PUSH_DIV == 0);
    }
    else
    {
    uint8_t spec[FFT_N];
    netradio_get_spectrum(spec, FFT_N);

    for (int i = 0; i < FFT_N; i++)
    {
        int target = live ? (2 + (int)spec[i] * (FFT_BAR_MAXH - 2) / 255) : 0;
        s_hBar[i] += (target - s_hBar[i]) * 11 / 20; /* 55%/tick 收敛（v2.4 丝滑档①：50Hz 数据源配快显影；原 40%） */
        if (s_hBar[i] < 0) s_hBar[i] = 0;
        if (s_hBar[i] > FFT_BAR_MAXH) s_hBar[i] = FFT_BAR_MAXH;

        /* 峰值帽：跟随上升、每 tick 缓降 2px（不低于柱顶） */
        if (s_hBar[i] >= s_hCap[i]) s_hCap[i] = s_hBar[i];
        else { s_hCap[i] -= 2; if (s_hCap[i] < s_hBar[i]) s_hCap[i] = s_hBar[i]; }
        if (s_hCap[i] < 0) s_hCap[i] = 0;
    }

    /* 整帧软件绘制到 canvas：清底 → 柱（<3px 不画，避免虚线感）→ 帽（常显，B 案双色） */
    if (s_fftBuf)
    {
        fftFill(0, 0, FFT_W, FFT_H, fftClearColor()); /* 清屏=图窗底（winBg 随肤） */
        uint16_t capC = live ? RGB565_U32(uiHexWinFg()) : RGB565_U32(uiHexDim()); /* 帽=winFg 随肤（浅 LCD 底上深帽） */
        for (int i = 0; i < FFT_N; i++)
        {
            int x = FFT_BAR_X0 + i * FFT_BAR_PITCH;
            if (s_hBar[i] >= 3)
            {
                int pct = s_hBar[i] * 100 / FFT_BAR_MAXH;
                uint32_t col = (pct < 45) ? uiHexData() : (pct < 80) ? UI_OK : UI_WARN;
                uint16_t c565 = RGB565((col >> 16) & 0xFF, (col >> 8) & 0xFF, col & 0xFF);
                fftFill(x, FFT_H - 1 - s_hBar[i], FFT_BAR_W, s_hBar[i], c565);
            }
            /* 峰值帽常显（D.3 B 案）：播放白 / 非播放暗；hCap=0 时钉在基线上方 1px */
            fftFill(x, FFT_H - 1 - FFT_CAP_H - s_hCap[i], FFT_BAR_W, FFT_CAP_H, capC);
        }
        lv_obj_invalidate(s_fftCanvas);
    }
    } /* s_styleCur==0 柱状分支（单写者互斥） */

    /* 顶部 1px 缓冲条（v2.4）：宽度=bufferPct 插值（灰底灰填充，贴屏顶） */
    {
        static int s_wTop = 0;
        int tt = st.bufferTotalKB ? (int)((int32_t)320 * st.bufferPct / 100) : 0;
        s_wTop += (tt - s_wTop) * 2 / 5;
        if (s_wTop < 0) s_wTop = 0;
        lv_obj_set_width(s_topFill, s_wTop);
    }
}

/* ---- 生命周期 ---- */
void netPlayUI_open(void)
{
    if (s_layer)
    {
        lv_obj_move_foreground(s_layer);
        netPlayUI_refresh();
        return;
    }
    build();
    netPlayUI_refresh();
    netPlayUI_tick();
}

void netPlayUI_close(void)
{
    if (!s_layer)
        return;
    lv_obj_del(s_layer);
    if (s_fftBuf) { SIM_FREE(s_fftBuf); }
    if (s_fftCan) { SIM_FREE(s_fftCan); s_fftCan = NULL; } /* 2.23.90 canary 同寿命 */
    s_fftBuf = NULL;
    s_fftCanvas = NULL;
    s_layer = NULL;
    /* 清空静态引用（防悬垂） */
    s_tile = s_tileLbl = NULL;
    s_nameClip = s_nameLbl = s_titleClip = s_titleLbl = NULL;
    s_favLbl = NULL;
    s_favShown = -1;
    s_metaCodec = s_metaState = s_metaTime = NULL;
    memset(&s_battGauge, 0, sizeof(s_battGauge)); /* 页面对象已随 screen 销毁，句柄清零防野 */
    s_idxLbl = NULL;
    s_topTrack = s_topFill = NULL;
    s_tileCanvas = NULL; /* canvas 随层销毁；瓦片缓冲归 NetLogo LRU 所有，此处只清引用 */
    s_tileKey = 0;
    s_tileReq = false;
    s_tileShown = NULL;
    s_previewIdx = -1;
    for (int i = 0; i < FFT_N; i++) { s_hBar[i] = 0; s_hCap[i] = 0; }
    memset(s_ridgeSnap, 0, sizeof(s_ridgeSnap)); /* 山脊历史层清零（防跨会话带层） */
    s_ridgeBeat = 0;
    s_styleCur = 0xFF; /* 下次 open 重新对账（频谱风格方案 §3.2） */
    s_lastName[0] = 0;
    s_preview[0] = 0;
    s_previewHold = false;
    s_lastState = 0xFF;
}

void netPlayUI_destroy(void)
{
    /* 页面销毁路径：LVGL 会自行随屏销毁对象，自有 canvas 缓冲须自释放，余下清引用防悬垂 */
    if (s_fftBuf) { SIM_FREE(s_fftBuf); }
    if (s_fftCan) { SIM_FREE(s_fftCan); s_fftCan = NULL; } /* 2.23.90 canary 同寿命 */
    s_fftBuf = NULL;
    s_fftCanvas = NULL;
    s_layer = NULL;
    s_tile = s_tileLbl = NULL;
    s_tileCanvas = NULL; /* 瓦片缓冲归 NetLogo LRU，只清引用（含跨会话静态，防新开页跳过 set_buffer） */
    s_tileKey = 0;
    s_tileReq = false;
    s_tileShown = NULL;
    s_nameClip = s_nameLbl = s_titleClip = s_titleLbl = NULL;
    s_favLbl = NULL;
    s_favShown = -1;
    s_metaCodec = s_metaState = s_metaTime = NULL;
    memset(&s_battGauge, 0, sizeof(s_battGauge)); /* 页面对象已随 screen 销毁，句柄清零防野 */
    s_idxLbl = NULL;
    s_topTrack = s_topFill = NULL;
    s_previewIdx = -1;
    for (int i = 0; i < FFT_N; i++) { s_hBar[i] = 0; s_hCap[i] = 0; }
    memset(s_ridgeSnap, 0, sizeof(s_ridgeSnap)); /* 山脊历史层清零（防跨会话带层） */
    s_ridgeBeat = 0;
    s_styleCur = 0xFF; /* 下次 open 重新对账（频谱风格方案 §3.2） */
    s_lastName[0] = 0;
    s_preview[0] = 0;
    s_previewHold = false;
    s_lastState = 0xFF;
}

bool netPlayUI_isOpen(void) { return s_layer != NULL; }

void netPlayUI_setPreviewName(const char *name)
{
    if (name && name[0])
    {
        snprintf(s_preview, sizeof(s_preview), "%s", name);
        s_previewHold = true; /* 旋转预览：保持到快照确认/超时（settle 不再显式清除） */
        s_previewAt = uiMillis();
    }
    else
    {
        s_preview[0] = 0;
        s_previewHold = false; /* 显式 NULL=立即清（菜单开页等路径） */
    }
    if (s_layer)
        netPlayUI_refresh();
}

void netPlayUI_setPreviewIdx(int idx)
{
    s_previewIdx = idx;
    if (s_layer)
        netPlayUI_refresh();
}

/**
 * @file RadioUI.cpp
 * @brief 收音机页面主文件（交互方案 v2.1：三搜索模式/HOLD 音量/全功能菜单/波段轮盘）
 *
 * 布局（320×170，v19 第 3~10 轮像素校准成果，保留不动）：
 *   顶栏：实心圆角块（波段族黄块 / 调制青块 / 模式图标青块 / 时钟 / 音量 / 电池）
 *   主区：七段码大频率 + 单位 + 立体声图标 + RDS 台名；右侧 SNR/RSSI/BW/STEP 信息块
 *   底部：刻度尺（档位由 RadioLogic radioScaleSpan 纯函数给出）
 * v2 交互（docs/收音机交互方案v2.md）：
 *   - 三搜索模式（AUTO/MANUAL/PRESET）短按循环，顶栏图标三态联动（v2.14 起扫描中常显）
 *   - HOLD_*（按住旋转）=音量 ±（每格一发），白底黑字居中弹窗 3s 隐藏
 *   - 双击=波段横向轮盘；长按=全功能菜单（RadioUiMenu/RadioUiWheel 文件）
 *   - BOOT/POWER 物理键音量保留（20ms 轮询连发）
 * 文件拆分：RadioUiMenu.cpp（菜单）/ RadioUiWheel.cpp（轮盘）/ RadioUiPriv.h（共享头）
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "RadioUI.h"
#include "UiTheme.h"
#include "RadioUiPriv.h"
#include "UiTopbar.h" /* P1-5 顶栏右四件共享构建 */
#include "StationNames.h" /* FM 频率→台名表（配置文件支持 v2.1：RDS 无效时兜底显示） */
#include "NetRadio.h" /* v2.16§18：进收音机页终结网收（含后台）；netradio.h 无 lvgl 依赖 */
#include "CastService.h" /* cast_arb_take/CAST_OWNER_RADIO 登记（音频推送终极形态方案.md §6.5） */
#include "VolumeMap.h"    /* 全局音量真源读同步（方案 §3.7.1） */
#include "Brightness.h"   /* v2.17§21.2：搜台期间保屏常亮（brightness_activity_ping） */
#include "TuneAccel.h"    /* §33 手动调谐拨轮加速 */
#include "HwKeys.h"      /* 物理按键动作池（物理按键与收藏方案 §5.1） */
#include "FavUI.h"       /* 收藏动作入口（FAV_ADD） */
#include "FavStore.h"    /* 收藏态查询=页内心形指示（收藏功能补全方案 §3） */
#include <lvgl.h>
#include <cstdio>
#include <cstring>
#include <cstdlib> /* stereoTint malloc（sim g++ 严格声明检查） */

LV_IMAGE_DECLARE(stereo_icon); /* 立体声图标位图（bootstrap-icons broadcast） */
LV_FONT_DECLARE(font_heart_18); /* 收藏心形（U+F004 单字形 18px；收藏功能补全方案 §3.1 方案B） */

/* 立体声位图跟肤（winFg）：白色域运行期重映射（同轮盘 tint 模式）；白=R/G/B 全高 */
static uint8_t *s_stereoTint = NULL;
static int s_stereoTintSkin = -1;
static lv_image_dsc_t s_stereoDsc;
static const void *stereoTintedSrc(void)
{
    int skin = (int)uiSkinGet();
    if (s_stereoTintSkin == skin && s_stereoTint)
        return s_stereoDsc.data;
    uint32_t wf = uiHexWinFg();
    if (!s_stereoTint)
    {
        s_stereoTint = (uint8_t *)malloc(stereo_icon.data_size);
        if (!s_stereoTint)
            return &stereo_icon; /* v2.23.211 修复：必须回描述符指针，裸像素指针会被当符号/文件路径解析（w=h=0 不渲染） */
    }
    memcpy(s_stereoTint, stereo_icon.data, stereo_icon.data_size);
    size_t nPx = stereo_icon.data_size / 3; /* 像素数=data_size/3（RGB565A8；/2 会越界写 A8 alpha） */
    if (uiSkinIsLcd())
    {
        /* LCD 单色肤：整图标染页面墨色剪影（alpha 保形）——图标主体是经典青
         * #00D8F0 族，原「近白→winFg」检测罩不住彩色主体，灰度肤下仍透青
         * （2026-10-26 用户反馈）；墨色剪影与段码条/选中块同一墨语言 */
        uint32_t fg = uiHexFg();
        uint16_t q = (uint16_t)((((fg >> 16) & 0xF8) << 8) | ((((fg >> 8) & 0xFC)) << 3) | ((fg & 0xF8) >> 3));
        for (size_t i = 0; i < nPx; i++)
        {
            s_stereoTint[i * 2] = (uint8_t)(q & 0xFF);
            s_stereoTint[i * 2 + 1] = (uint8_t)(q >> 8);
        }
    }
    else
    {
        for (size_t i = 0; i < nPx; i++)
        {
            uint16_t p = (uint16_t)(s_stereoTint[i * 2] | (s_stereoTint[i * 2 + 1] << 8));
            uint32_t r8 = p >> 8, g8 = (p >> 3) & 0xFC, b8 = (p << 3) & 0xF8;
            if (r8 < 0xE0 || g8 < 0xE0 || b8 < 0xE0)
                continue;
            uint16_t q = (uint16_t)(((wf >> 19) << 11) | (((wf >> 10) & 0x3F) << 5) | ((wf >> 3) & 0x1F));
            s_stereoTint[i * 2] = (uint8_t)(q & 0xFF);
            s_stereoTint[i * 2 + 1] = (uint8_t)(q >> 8);
        }
    }
    s_stereoDsc = stereo_icon;
    s_stereoDsc.data = s_stereoTint;
    s_stereoTintSkin = skin;
    return &s_stereoDsc; /* v2.23.211 修复：lv_image_set_src 要描述符指针；旧码回 .data 裸像素指针=首字节被判 SYMBOL→w=h=0（立体声图标 v2.23.109 起消失根因） */
}

#ifndef ARDUINO
#include <cstdarg>
/* 崩溃定位打印（stderr 需显式 flush，段丢失时才可见） */
static void dbg(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    fflush(stderr);
}
#define DBG(...) dbg(__VA_ARGS__)
#else
#define DBG(...) ((void)0)
#endif

/* ===== 共享状态（RadioUiPriv.h 声明） ===== */
RadioUiState uiUst = UST_NORMAL;
lv_obj_t *uiModeIconObj = NULL;

/* 真机渲染二分备用路径：1=大频率用 montserrat_48 标签（禁自绘七段码） */
#define RADIOUI_FREQ_LABEL 0

/* ===== 自绘七段码（纯白平头实心段；v19 校准尺寸） ===== */
#define SEG_W 30
#define SEG_H 54
#define SEG_T 10
#define SEG_GAP 3
#define FREQ_X 32
#define FREQ_Y 46
#define STEREO_ICON_W 30
static int s_freqX = FREQ_X;
static const uint8_t SEG_TABLE[10] = {
    0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};
static char s_freqStr[12] = "---";

static void drawSegH(lv_layer_t *layer, lv_coord_t x, lv_coord_t y, lv_coord_t w, lv_coord_t t)
{
    lv_draw_rect_dsc_t rd;
    lv_draw_rect_dsc_init(&rd);
    rd.bg_color = lv_color_hex(uiHexWinFg());
    rd.bg_opa = LV_OPA_COVER;
    rd.radius = 1;
    rd.border_width = 0;
    lv_area_t ar = {x, y, x + w - 1, y + t - 1};
    lv_draw_rect(layer, &rd, &ar);
}

static void drawSegV(lv_layer_t *layer, lv_coord_t x, lv_coord_t y, lv_coord_t h, lv_coord_t t)
{
    lv_draw_rect_dsc_t rd;
    lv_draw_rect_dsc_init(&rd);
    rd.bg_color = lv_color_hex(uiHexWinFg());
    rd.bg_opa = LV_OPA_COVER;
    rd.radius = 1;
    rd.border_width = 0;
    lv_area_t ar = {x, y, x + t - 1, y + h - 1};
    lv_draw_rect(layer, &rd, &ar);
}

static void drawSegDigit(lv_layer_t *layer, lv_coord_t x, lv_coord_t y, uint8_t seg)
{
    lv_coord_t hHalf = SEG_H / 2;
    if (seg & 0x01) drawSegH(layer, x + 1, y, SEG_W - 2, SEG_T);                    /* a 顶 */
    if (seg & 0x40) drawSegH(layer, x + 1, y + hHalf - SEG_T / 2, SEG_W - 2, SEG_T);/* g 中 */
    if (seg & 0x08) drawSegH(layer, x + 1, y + SEG_H - SEG_T, SEG_W - 2, SEG_T);    /* d 底 */
    if (seg & 0x20) drawSegV(layer, x, y + 1, hHalf + SEG_T / 2 - 1, SEG_T);        /* f 左上 */
    if (seg & 0x10) drawSegV(layer, x, y + hHalf - SEG_T / 2 + 1, hHalf + SEG_T / 2 - 1, SEG_T);/* e 左下 */
    if (seg & 0x02) drawSegV(layer, x + SEG_W - SEG_T, y + 1, hHalf + SEG_T / 2 - 1, SEG_T);    /* b 右上 */
    if (seg & 0x04) drawSegV(layer, x + SEG_W - SEG_T, y + hHalf - SEG_T / 2 + 1, hHalf + SEG_T / 2 - 1, SEG_T); /* c 右下 */
}

static void freqDrawCb(lv_event_t *e)
{
    lv_obj_t *obj = (lv_obj_t *)lv_event_get_target(e);
    lv_layer_t *layer = (lv_layer_t *)lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    /* 频率窗底=主题底色（§41 用户定稿：窗底跟肤走——推翻 §3.4「恒定深底」；
     * 看图反馈再定稿：1px 边框一并去除——窗底已融入页底，孤立边框线视觉
     * 突兀，四皮肤全无框，数字直接浮在页面底上） */
    {
        lv_draw_rect_dsc_t rd;
        lv_draw_rect_dsc_init(&rd);
        rd.bg_color = lv_color_hex(uiHexBg());
        rd.bg_opa = LV_OPA_COVER;
        rd.border_width = 0;
        lv_draw_rect(layer, &rd, &a);
    }
    lv_coord_t x = a.x1, y = a.y1;
    for (const char *p = s_freqStr; *p; p++)
    {
        if (*p >= '0' && *p <= '9')
        {
            drawSegDigit(layer, x, y, SEG_TABLE[*p - '0']);
            x += SEG_W + SEG_GAP;
        }
        else if (*p == '.')
        {
            lv_draw_rect_dsc_t rd;
            lv_draw_rect_dsc_init(&rd);
            rd.bg_color = lv_color_hex(uiHexWinFg());
            rd.bg_opa = LV_OPA_COVER;
            rd.radius = 1;
            rd.border_width = 0;
            lv_area_t ar = {x, y + SEG_H - SEG_T, x + SEG_T - 1, y + SEG_H - 1};
            lv_draw_rect(layer, &rd, &ar);
            x += SEG_T + SEG_GAP;
        }
    }
}

/* ===== 模式图标四态（青底块内黑图形；交互方案 §4.4） =====
 * 0=MANUAL 放大镜 / 1=AUTO 圆环+A / 2=PRESET 三横线 / 3=菜单·轮盘旗；v2.14 扫描中常显不闪烁 */
static uint8_t s_modeIcon = 0xFF;
static void modeIconDrawCb(lv_event_t *e)
{
    lv_layer_t *layer = (lv_layer_t *)lv_event_get_layer(e);

    lv_area_t a;
    lv_obj_get_coords(uiModeIconObj, &a);
    lv_coord_t x = a.x1, y = a.y1;
    lv_draw_rect_dsc_t rd;
    lv_draw_rect_dsc_init(&rd);
    rd.bg_color = lv_color_hex(uiHexBg()) /* 规则1a:彩块字色=bg 槽 */;
    rd.bg_opa = LV_OPA_COVER;
    rd.border_width = 0;
    lv_draw_line_dsc_t ld;
    lv_draw_line_dsc_init(&ld);
    ld.color = lv_color_hex(uiHexBg()) /* 规则1a:彩块字色=bg 槽 */;
    ld.width = 2;

    if (s_modeIcon == 3)
    {
        /* 燕尾旗（菜单/轮盘态）：黑旗杆+黑旗面，缺口用块底青色切出 */
        rd.radius = 1;
        lv_area_t pole = {x + 6, y + 1, x + 8, y + 20};
        lv_draw_rect(layer, &rd, &pole);
        lv_draw_triangle_dsc_t tri;
        memset(&tri, 0, sizeof(tri));
        tri.color = lv_color_hex(uiHexBg()) /* 规则1a:彩块字色=bg 槽 */;
        tri.opa = LV_OPA_COVER;
        lv_point_precise_t v1 = {x + 10, y + 2}, v2 = {x + 10, y + 12}, v3 = {x + 23, y + 7};
        tri.p[0] = v1; tri.p[1] = v2; tri.p[2] = v3;
        lv_draw_triangle(layer, &tri);
        lv_draw_triangle_dsc_t notch;
        memset(&notch, 0, sizeof(notch));
        notch.color = lv_color_hex(uiHexData());
        notch.opa = LV_OPA_COVER;
        lv_point_precise_t n1 = {x + 23, y + 7}, n2 = {x + 18, y + 5}, n3 = {x + 18, y + 9};
        notch.p[0] = n1; notch.p[1] = n2; notch.p[2] = n3;
        lv_draw_triangle(layer, &notch);
    }
    else if (s_modeIcon == 1)
    {
        /* AUTO 圆环+A：细环（外径 18×18，线宽 2）内撑满大写 A——A=Auto、环=循环运转。
         * v2.16b 六候选选型（sim autoicon 场景出图对比），用户三稿定稿：环细一点、A 大而居中；
         * 几何与 sim/main.cpp drawAutoIconCand case4 同源。
         * 线段方帽向外扩 1px 已计入坐标：A 墨迹实际 x9..20 y5..16（12×12），
         * 在孔 x8..21 y4..17 内四周各留 1px 缝 */
        rd.radius = LV_RADIUS_CIRCLE;
        lv_area_t ring = {x + 6, y + 2, x + 23, y + 19};
        lv_draw_rect(layer, &rd, &ring);
        lv_draw_rect_dsc_t hole;
        lv_draw_rect_dsc_init(&hole);
        hole.bg_color = lv_color_hex(uiHexData());
        hole.bg_opa = LV_OPA_COVER;
        hole.radius = LV_RADIUS_CIRCLE;
        hole.border_width = 0;
        lv_area_t hr = {x + 8, y + 4, x + 21, y + 17};
        lv_draw_rect(layer, &hole, &hr);
        /* A 三线（ld.width=2 方帽）：左腿/右腿/横杠，顶点共享 (14,6) */
        ld.p1.x = x + 14; ld.p1.y = y + 6;
        ld.p2.x = x + 10; ld.p2.y = y + 15;
        lv_draw_line(layer, &ld);
        ld.p1.x = x + 14; ld.p1.y = y + 6;
        ld.p2.x = x + 19; ld.p2.y = y + 15;
        lv_draw_line(layer, &ld);
        ld.p1.x = x + 11; ld.p1.y = y + 10;
        ld.p2.x = x + 18; ld.p2.y = y + 10;
        lv_draw_line(layer, &ld);
    }
    else if (s_modeIcon == 2)
    {
        /* PRESET 三横线（列表） */
        lv_area_t r1 = {x + 4, y + 4, x + 24, y + 5};
        lv_area_t r2 = {x + 4, y + 10, x + 24, y + 11};
        lv_area_t r3 = {x + 4, y + 16, x + 24, y + 17};
        rd.radius = 1;
        lv_draw_rect(layer, &rd, &r1);
        lv_draw_rect(layer, &rd, &r2);
        lv_draw_rect(layer, &rd, &r3);
    }
    else
    {
        /* MANUAL 放大镜（沿用 v19 图形） */
        rd.radius = LV_RADIUS_CIRCLE;
        lv_area_t ring = {x + 6, y + 2, x + 19, y + 15};
        lv_draw_rect(layer, &rd, &ring);
        lv_draw_rect_dsc_t hole;
        lv_draw_rect_dsc_init(&hole);
        hole.bg_color = lv_color_hex(uiHexData());
        hole.bg_opa = LV_OPA_COVER;
        hole.radius = LV_RADIUS_CIRCLE;
        hole.border_width = 0;
        lv_area_t hr = {x + 9, y + 5, x + 16, y + 12};
        lv_draw_rect(layer, &hole, &hr);
        ld.p1.x = x + 18; ld.p1.y = y + 14;
        ld.p2.x = x + 24; ld.p2.y = y + 20;
        lv_draw_line(layer, &ld);
    }
}

/* 搜索模式 → 图形 id（§4.4）：SM_MANUAL→0 放大镜 / SM_AUTO→1 圆环+A / SM_PRESET→2 三横线 */
static uint8_t iconOfMode(uint8_t mode)
{
    switch (mode)
    {
    case SM_AUTO: return 1;
    case SM_PRESET: return 2;
    default: return 0; /* SM_MANUAL 放大镜 */
    }
}

static uint8_t currentModeIcon(void)
{
    if (uiUst == UST_MENU || uiUst == UST_SUB || uiUst == UST_ADJUST || uiUst == UST_BANDWHEEL ||
        uiUst == UST_BANDLIST) /* §17.22：兜底列表同属菜单族图标 */
        return 3;
    RadioStatus st;
    radio_get_status(&st);
    return iconOfMode(st.searchMode); /* 扫描中同图常显（v2.14 去闪烁） */
}

static bool s_radioPageAlive = false; /* 收音机页存活（轮盘跨页呼出守卫） */
void uiUpdateModeIcon(void)
{
    /* 页面存活守卫：轮盘可被网络收音机页跨页呼出，此时收音机页控件（含
     * uiModeIconObj）可能已随屏销毁，invalidate 悬空指针=SEGV（实测崩溃点） */
    if (!s_radioPageAlive) return;
    uint8_t m = currentModeIcon();
    if (m != s_modeIcon)
    {
        s_modeIcon = m;
        if (uiModeIconObj) lv_obj_invalidate(uiModeIconObj);
    }
}

/* ===== 刻度尺自绘（档位由 RadioLogic 纯函数给出） ===== */
static lv_obj_t *scaleObj;
/* ===== 刻度尺丝滑滚动（v2.9 反馈 1）：显示频率向真实频率缓动 =====
 * scaleDrawCb 一律读 s_scaleDispKhz（动画插值值），指针固定中心、刻度带平滑横移；
 * 同波段小差距从当前显示值续接 180ms ease-out 追赶（搜台/连转表现为连续滑动）；
 * 大差距（切波段）直接落位不做跨全波段长滚 */
static uint32_t s_scaleDispKhz = 94500; /* 当前显示频率（动画插值值） */
static uint32_t s_scaleFrom, s_scaleTo;
static uint32_t s_scaleAnimSentinel = 0;
/* ===== 效果 2（v2.12）：指针跟随 + 15% 边界触发滚动 ===== */
static uint8_t s_animFx = 0;            /* 0=效果1 指针居中 / 1=效果2 指针跟随+边界滚动（NVS disp.animfx） */
static uint32_t s_scaleWinKhz = 94500;  /* 窗口中心频率（效果 2） */
static uint32_t s_winFrom, s_winTo;     /* 窗口缓动起止（与 disp 动画同曲线同长同步起步） */
static void scaleAnimCb(void *var, int32_t v)
{
    (void)var;
    s_scaleDispKhz = (uint32_t)((int64_t)s_scaleFrom + ((int64_t)s_scaleTo - (int64_t)s_scaleFrom) * v / 1000);
    if (s_animFx == 1)
        s_scaleWinKhz = (uint32_t)((int64_t)s_winFrom + ((int64_t)s_winTo - (int64_t)s_winFrom) * v / 1000);
    if (scaleObj) lv_obj_invalidate(scaleObj);
}
/* §25：预置台批读缓存（refreshTimer 200ms 单次锁批读；绘制回调零取锁——
 * autoscanStore 持锁做 FS 写期间逐槽取锁会卡帧，拨轮丢格历史教训） */
static uint32_t s_scalePresets[RADIO_PRESET_N];
static uint16_t s_scalePresetVer = 0xFFFF;
static uint8_t s_scalePresetBand = 0xFF;
static bool s_scalePresetsValid = false;

/* ===== §34.8 界外跟手保持+停拨回弹（用户定稿交互，2026-10-13） =====
 * 拨过边界（rawTarget 意图越界）时显示偏移 s_holdOfs 跟手推进（真实频率仍 clamp
 * 界内，Radio 层零改动），持续拨动保持不回弹；停拨 ≥450ms（§33 加速停顿门同口径：
 * ≤400ms 间隙=连续拨动）触发 384ms 衰减振荡回弹；反向拨动立即跟手回界。
 * 行程上限=端帽外再半格（hi+2×half，即 108.0→边线 108.5→最远 109.0）。
 * 效果 1=偏移只叠窗口（指针恒居中、整条带+端帽被顶出弹回）；
 * 效果 2=偏移同步叠窗口与指针（指针停在 15% 边界随带顶出弹回）。 */
#define RADIO_HOLD_RELEASE_MS 450 /* 停拨判定=释放（§33 加速停顿门同源） */
static int32_t s_holdOfs = 0;      /* 界外保持偏移幅值 kHz（0=界内；方向见 s_holdDir） */
static int32_t s_holdDir = 1;      /* 越界方向 ±1 */
static uint32_t s_holdEdge = 0;    /* 边界锚=建立 hold 时的真实频率（clamp 终值）；refresh 实变比对用 */
static uint32_t s_holdLastMs = 0;  /* 最后一次界外拨动时刻（uiMillis 差值法回绕安全） */
static int32_t s_springA = 0;      /* 回弹弹簧幅值 kHz（0=空闲；触发时=释放时刻 holdOfs） */
static int32_t s_springDir = 1;    /* 回弹方向 ±1 */
static uint32_t s_springT0 = 0;    /* 回弹起点时刻 */
static uint32_t s_springSentinel = 0;

static void springAnimCb(void *var, int32_t v)
{
    (void)var;
    (void)v;
    if (scaleObj) lv_obj_invalidate(scaleObj);
}

static void springAnimReadyCb(lv_anim_t *a)
{
    (void)a;
    s_springA = 0; /* 播完清幅值（springOfsNow 时域自愈之外的状态收敛，refresh 方向判定依赖准确性） */
}

static void springAnimStart(void)
{
    lv_anim_del(&s_springSentinel, springAnimCb);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_springSentinel);
    lv_anim_set_exec_cb(&a, springAnimCb);
    lv_anim_set_values(&a, 0, 1000);
    lv_anim_set_time(&a, RADIO_SPRING_MS);
    lv_anim_set_ready_cb(&a, springAnimReadyCb);
    lv_anim_start(&a);
}

static void springAnimStop(void)
{
    s_springA = 0;
    lv_anim_del(&s_springSentinel, springAnimCb);
}

/* 弹簧偏移 kHz（draw 侧取用；过期/空闲返回 0——uiMillis 差值法回绕安全，t0=0 合法） */
static int64_t springOfsNow(void)
{
    if (s_springA <= 0) return 0;
    uint32_t msIn = (uint32_t)(uiMillis() - s_springT0);
    if (msIn >= RADIO_SPRING_MS) return 0;
    return radioSpringOfsKhz((int32_t)msIn, s_springA) * s_springDir;
}

/* keyTimerCb 20ms 节拍：停拨超时=释放 → 触发回弹弹簧（冲程=释放时刻的越界偏移） */
static void uiSpringHoldTick(void)
{
    if (s_holdOfs <= 0) return;
    uint32_t now = uiMillis();
    if ((uint32_t)(now - s_holdLastMs) < RADIO_HOLD_RELEASE_MS) return;
    s_springDir = s_holdDir;
    s_springA = s_holdOfs;
    s_springT0 = now;
    s_holdOfs = 0;
    springAnimStart();
}

/* 拨轮越界格推进（uiNormalRotate SM_MANUAL 调用；rawTarget 意图判据免 stale snapshot） */
static void uiHoldBump(const RadioStatus &st, int dir, int na)
{
    const RadioBandInfo &b = RADIO_BANDS[st.band];
    int64_t rawTarget = (int64_t)st.freqKhz + (int64_t)dir * (int64_t)na * st.stepKhz;
    bool over = (dir > 0) ? (rawTarget > (int64_t)b.hiKhz) : (rawTarget < (int64_t)b.loKhz);
    if (!over)
    {
        /* 反向拨=立即跟手回界：保持中反向清 hold；回弹中反向也清（不等 refresh
         * 200ms 兜底——期间旧向振荡与新向追赶叠加打架） */
        bool against = (s_holdOfs > 0 && dir != s_holdDir) ||
                       (s_springA > 0 && dir != s_springDir);
        if (against)
        {
            s_holdOfs = 0;
            springAnimStop();
            if (scaleObj) lv_obj_invalidate(scaleObj);
        }
        return;
    }
    RadioScaleSpan sp = radioScaleSpan(st.mod, st.band);
    int32_t cap = (int32_t)sp.halfKhz * 2; /* 行程上限=端帽外再半格 */
    int64_t carry = springOfsNow() * s_springDir; /* 回弹中再拨=从当前位置继续顶出 */
    if (carry < 0) carry = 0;                     /* 负半周过冲不折算 */
    int32_t nof = (int32_t)carry + s_holdOfs + (int32_t)((int64_t)na * st.stepKhz);
    if (dir < 0 && nof > (int32_t)st.freqKhz) nof = (int32_t)st.freqKhz; /* P0-1：下界 dispF 不出负 */
    if (s_holdOfs <= 0 || s_holdDir != dir)
    {
        s_holdDir = dir;
        s_holdOfs = 0;
    }
    s_holdOfs = nof > cap ? cap : nof;
    s_holdEdge = (dir > 0) ? radioAlignDown(st.band, st.stepKhz, b.hiKhz) : b.loKhz;
    s_holdLastMs = uiMillis();
    springAnimStop(); /* 新推进取消未完回弹 */
    if (scaleObj) lv_obj_invalidate(scaleObj); /* freqKhz 不变 refresh 不刷，事件侧直刷（拨轮事件=LVGL 上下文） */
}

static void scaleDrawCb(lv_event_t *e)
{
    lv_obj_t *obj = (lv_obj_t *)lv_event_get_target(e);
    lv_layer_t *layer = (lv_layer_t *)lv_event_get_layer(e);
    RadioStatus st;
    radio_get_status(&st);

    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    lv_coord_t w = lv_area_get_width(&a);

    RadioScaleSpan sp = radioScaleSpan(st.mod, st.band);
    /* §34.8 界外偏移=保持(hold)+回弹(spring)，总偏移叠加：
     * 效果 1（s_animFx==0）只叠窗口——指针恒屏中心、整条带+端帽被顶出弹回；
     * 效果 2（s_animFx==1）窗口/指针同步叠加——指针相对带静止（停在 15% 边界）随带顶出弹回 */
    int64_t totalOfs = (s_holdOfs > 0 ? (int64_t)s_holdOfs * s_holdDir : 0) + springOfsNow();
    uint32_t winC;
    int64_t ptrF = 0; /* 效果 2 指针频率（含总偏移） */
    if (s_animFx == 1)
    {
        int64_t wc = (int64_t)s_scaleWinKhz + totalOfs;
        if (wc < 0) wc = 0; /* P0-1：下界负值穿透 uint32 防护 */
        winC = (uint32_t)wc;
        ptrF = (int64_t)s_scaleDispKhz + totalOfs;
    }
    else
    {
        int64_t wc = (int64_t)s_scaleDispKhz + totalOfs;
        if (wc < 0) wc = 0;
        winC = (uint32_t)wc;
    }
    uint32_t leftFreq = winC > sp.spanKhz / 2 ? winC - sp.spanKhz / 2 : 0;

#define TICK_MINOR_H 7  /* v2.9：三档各 +2px（用户反馈刻度表加高；标签盒/蓝带随宏自动跟随） */
#define TICK_HALF_H 10
#define TICK_MAJOR_H 13
    lv_coord_t baseY = a.y2;
    lv_coord_t bandTop = a.y2 - 30; /* §34.9 条带顶（31 行条带贴底不变；对象加高 6px 供带外三角） */

    /* 指针 x（效果 1=恒屏中心，刻度带相对指针滑动；效果 2=跟随显示频率，clamp 窗口内）。
     * v2.12 原版语义（§34.8 修复：上一版 if/else 装反致两效果互换） */
    int32_t px0 = a.x1 + w / 2;
    if (s_animFx == 1)
    {
        int64_t rel = ptrF - (int64_t)leftFreq;
        if (rel < 0) rel = 0;
        if (rel > (int64_t)sp.spanKhz) rel = sp.spanKhz;
        px0 = a.x1 + (int32_t)((int64_t)w * rel / (int64_t)sp.spanKhz);
        if (px0 < a.x1 + 1) px0 = a.x1 + 1;
        if (px0 > a.x2 - 1) px0 = a.x2 - 1;
    }

    /* v2.17b 半透明底色带常驻（刻度线/标签/指针共同底色）；P2.5 跟肤 data 主色；
     * §34.9 收窄到端帽内（用户定稿：界外不铺底带——推翻 §34.3「整尺宽保留」；
     * 带界=波段界±半格即刻度线绘制区间，±2px 包住 3px 端帽线；ALL 左界钳 lo
     * 与 radioScaleRange 同口径） */
    const RadioBandInfo &bd = RADIO_BANDS[st.band];
    int64_t capL = (int64_t)bd.loKhz - (int64_t)sp.halfKhz; /* 端帽原始频率（<0=ALL 左侧无帽） */
    int64_t capR = (int64_t)bd.hiKhz + (int64_t)sp.halfKhz;
    int64_t bandL = capL < 0 ? (int64_t)bd.loKhz : capL;    /* 底带左界（=刻度区间） */
    int32_t pxL = (int32_t)((bandL - (int64_t)leftFreq) * w / (int64_t)sp.spanKhz);
    int32_t pxR = (int32_t)((capR - (int64_t)leftFreq) * w / (int64_t)sp.spanKhz);
    {
        int32_t xL = a.x1 + (pxL > 0 ? pxL : 0) - 2;
        int32_t xR = a.x1 + (pxR < w ? pxR : w) + 2;
        if (xL < a.x1) xL = a.x1;
        if (xR > a.x2) xR = a.x2;
        if (xL <= xR) /* xL>xR=窗口全在界外（频率 clamp 界内不可达，防御性） */
        {
            lv_draw_rect_dsc_t rd;
            lv_draw_rect_dsc_init(&rd);
            rd.bg_color = lv_color_hex(uiHexData());
            rd.bg_opa = LV_OPA_30;
            rd.border_width = 0;
            rd.radius = 0;
            lv_area_t za = {xL, bandTop, xR, a.y2}; /* 31 行条带贴底：底行直贴屏幕边缘（矩形闭区间） */
            lv_draw_rect(layer, &rd, &za);
        }
    }

    lv_draw_line_dsc_t ld;
    lv_draw_line_dsc_init(&ld);
    lv_draw_label_dsc_t ldsc;
    lv_draw_label_dsc_init(&ldsc);
    ldsc.color = lv_color_hex(uiHexDataHi());
    ldsc.font = &font_scale_16;
    ldsc.align = LV_TEXT_ALIGN_CENTER; /* 盒内居中：文本中心恒对齐刻度线 */
    /* draw task 延迟执行，text 缓冲必须 static（悬空致整页渲染损坏） */
    static char buf[12];
    /* §34.8 端帽（界外半格处全高边界竖线，无横杠）；§34.9 顶到 bandTop（对象加高后
     * 「条带顶」≠对象顶）。lo−half<0 侧不画（BAND_ALL，P0-1）；窗口外不画（显式跳过省一笔） */
    {
        int64_t caps[2] = {capL, capR}; /* 与底带同源（§34.9 公共化，防两处漂移） */
        ld.width = 3;
        ld.color = lv_color_hex(uiHexDataHi());
        for (int ci = 0; ci < 2; ci++)
        {
            if (caps[ci] < 0) continue;
            int64_t rel = caps[ci] - (int64_t)leftFreq;
            if (rel < 0 || rel > (int64_t)sp.spanKhz) continue;
            int32_t cx = a.x1 + (int32_t)(rel * w / (int64_t)sp.spanKhz);
            ld.p1.x = cx; ld.p1.y = bandTop;
            ld.p2.x = cx; ld.p2.y = baseY + 1;
            lv_draw_line(layer, &ld);
        }
    }
    /* §34 刻度循环区间裁剪：波段界±半格∩窗口（int64 防 BAND_ALL lo−half 下溢；
     * f0>f1=窗口完全在界外 → firstTick 起点即超上界，零绘制无死循环） */
    RadioScaleRange rng = radioScaleRange(RADIO_BANDS[st.band].loKhz, RADIO_BANDS[st.band].hiKhz,
                                          sp.halfKhz, leftFreq, sp.spanKhz);
    uint32_t firstTick = (uint32_t)((rng.f0 / sp.minorKhz) * sp.minorKhz);
    if (firstTick < rng.f0) firstTick += sp.minorKhz;
    for (uint32_t f = firstTick;; f += sp.minorKhz)
    {
        if ((int64_t)f > rng.f1) break;
        int32_t x = a.x1 + (int32_t)((int64_t)(f - leftFreq) * w / (int64_t)sp.spanKhz);
        if (x < a.x1 || x > a.x2) break;
        bool major = (f % sp.majorKhz == 0);
        bool half = (!major && (f % sp.halfKhz == 0));
        lv_coord_t h = major ? TICK_MAJOR_H : (half ? TICK_HALF_H : TICK_MINOR_H);
        ld.p1.x = x; ld.p1.y = baseY - h + 1;
        ld.p2.x = x; ld.p2.y = baseY + 1; /* LVGL 线段半开区间：多画 1px 才贴最底行 */
        ld.color = lv_color_hex(uiHexDataHi()); /* T2 用户定稿：次刻度与主刻线同色（主次靠长短区分）；dataDim 原被 A1 提亮的底带吃掉对比 */
        ld.width = 2;
        lv_draw_line(layer, &ld);
        if (major)
        {
            if (st.mod == MOD_FM) snprintf(buf, sizeof(buf), "%lu.%lu", (unsigned long)(f / 1000), (unsigned long)(f % 1000 / 100));
            else snprintf(buf, sizeof(buf), "%lu", (unsigned long)f);
            /* §34.8 用户定稿：标签中心恒钉在刻度柱上，无条件绘制——越出屏幕的部分由
             * LVGL 裁切自然半截显示（「整盒在屏内才画」与贴边滑动两版方案均废弃） */
            lv_area_t ta = {x - 28, baseY - TICK_MAJOR_H - 14, x + 28, baseY - TICK_MAJOR_H}; /* 盒宽 56、盒高 14：font_scale_16 行高（v2.9） */
            ldsc.text = buf;
            lv_draw_label(layer, &ldsc, &ta);
        }
    }
    /* v2.14 指针顶部小倒三角（实心，随效果 1/2 的 px0 联动）；§34.9 移到条带
     * 上方（下角尖贴条带上缘、完全带外——原带内悬浮位废弃） */
    lv_draw_triangle_dsc_t ptri;
    memset(&ptri, 0, sizeof(ptri));
    ptri.color = lv_color_hex(UI_ORANGE);
    ptri.opa = LV_OPA_COVER;
    ptri.p[0].x = px0 - 4; ptri.p[0].y = bandTop - 5;
    ptri.p[1].x = px0 + 4; ptri.p[1].y = bandTop - 5;
    ptri.p[2].x = px0;     ptri.p[2].y = bandTop; /* 尖落带顶行：光栅化 0 宽行采样不到，悬空 1px 会露出空隙 */
    lv_draw_triangle(layer, &ptri);
    ld.p1.x = px0; ld.p1.y = bandTop; /* §34.9 竖线全高贯穿条带（原 baseY-23 为带内三角让位，已拆） */
    ld.p2.x = px0; ld.p2.y = baseY + 1;
    ld.color = lv_color_hex(UI_ORANGE);
    ld.width = 3;
    lv_draw_line(layer, &ld);
    /* §25：台位黄点（3×3，最后画——否则被指针竖线 1:1 盖住[正播台=指针正中最常见]）。
     * 几何（互审 P0-3 核算）：y∈[baseY-15, baseY-13]——major 刻度顶 baseY-12、标签盒底
     * baseY-13、数字墨迹不下探到 baseY-15 行；指针三角已移带外（§34.9）无叠。
     * x 用本帧 leftFreq（与刻度线同步）；越窗跳过（radioScaleXOf 先过滤再减防 uint32 下溢） */
    {
        lv_draw_rect_dsc_t yd;
        lv_draw_rect_dsc_init(&yd);
        yd.bg_color = lv_color_hex(UI_SCALE_DOT);
        yd.bg_opa = LV_OPA_COVER;
        yd.radius = LV_RADIUS_CIRCLE;
        yd.border_width = 0;
        for (int p = 0; p < RADIO_PRESET_N; p++)
        {
            if (!s_scalePresetsValid) break;
            uint32_t f = s_scalePresets[p];
            if ((int64_t)f < bandL || (int64_t)f > capR) continue; /* §34.9 互审 P2-4：带外存台点（门户可导入任意频率）不画——底带收窄后会悬在界外空白上 */
            int xo = radioScaleXOf(f, leftFreq, sp.spanKhz, w);
            if (xo < 0) continue;
            lv_coord_t x = a.x1 + xo;
            if (x < a.x1 + 1) x = a.x1 + 1;
            if (x > a.x2 - 1) x = a.x2 - 1;
            lv_area_t pa = {x - 1, baseY - 15, x + 1, baseY - 13};
            lv_draw_rect(layer, &yd, &pa);
        }
    }
#undef TICK_MINOR_H
#undef TICK_HALF_H
#undef TICK_MAJOR_H
}

/* ===== 刻度尺动画效果接口（v2.12；菜单「其他设置」调用） ===== */
uint8_t uiScaleGetFx(void) { return s_animFx; }

void uiScaleSetFx(uint8_t fx)
{
    if (fx > 1) return;
    s_animFx = fx;
    uiAnimFxSet(fx);              /* NVS 持久化 */
    s_scaleWinKhz = s_scaleDispKhz; /* 窗口重置到当前显示位置（防指针跳变） */
    s_holdOfs = 0;    /* §34.8：切效果清界外保持（新效果偏移载体不同） */
    springAnimStop(); /* §34 P1-5：清回弹残留（防新效果下错向冲程一帧） */
    if (scaleObj) lv_obj_invalidate(scaleObj);
}

/* ===== 提示浮层（居中深灰底白字，2s 自动消失） ===== */
static lv_obj_t *toastPanel;
static lv_obj_t *toastLbl;
static uint32_t s_toastAt = 0;
static bool s_toastOn = false; /* 哨兵补丁（v2.14）：uiMillis()==0 是合法时间戳（sim inject 期），
                                * 单靠 s_toastAt!=0 判"显示中"会让 toast 永不超时隐藏 */

void uiToast(const char *msg)
{
    lv_label_set_text(toastLbl, msg);
    lv_obj_clear_flag(toastPanel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_to_index(toastPanel, -1);
    s_toastAt = uiMillis();
    s_toastOn = true;
}

void uiToastTick(void)
{
    if (s_toastOn && uiMillis() - s_toastAt > 2000)
    {
        if (toastPanel) lv_obj_add_flag(toastPanel, LV_OBJ_FLAG_HIDDEN); /* NULL 守卫：屏删竞态窗内 tick */
        s_toastOn = false;
    }
}

/* toast 悬空卫生（同 adjPanelDeleteCb，2026-10-14） */
static void toastPanelDeleteCb(lv_event_t *e)
{
    (void)e;
    toastPanel = NULL;
    toastLbl = NULL;
    s_toastOn = false;
}

/* ===== 调整弹窗（白底黑字居中；音量/拍频/阈值/自由值共用，3s 自动隐藏） ===== */
lv_obj_t *uiAdjPanel = NULL; /* 调整弹窗面板（RadioUiPriv.h 共享） */
static lv_obj_t *adjTag;   /* 标签（音量/拍频/阈值/增益等） */
static lv_obj_t *adjBig;   /* 大数字 */
static lv_obj_t *adjBar;   /* 进度条填充（音量/自由值用） */
static lv_obj_t *adjBarBg; /* 进度条底 */
/* 挂屏静态指针销毁卫生（2026-10-14 轮盘切页漂移崩根因修复）：弹窗/toast 挂收音机屏，
 * 轮盘切页屏销毁时静态指针悬空——跨页访问者（uiWheelOpenAt 呼起隐藏弹窗、keyTimerCb
 * 全局 tick 的 3s/2s 超时隐藏）随即踩野指针（真机实锤：2.23.84 两次崩溃，其一栈顶=
 * uiWheelOpenAt→lv_obj_add_flag(uiAdjPanel) LoadProhibited，另一 heap free assert 为
 * 踩坏堆后的漂移形态；80 版起三种漂移崩同源）。LVGL 官方模式：LV_EVENT_DELETE 回调
 * 清指针，无论屏删/父删都同步失效（回调本体定义于 s_adjOn 之后） */
static AdjustKind s_adjKind = ADJ_VOL;
static uint32_t s_adjAt = 0;
static bool s_adjOn = false; /* 同 s_toastOn 哨兵补丁：uiMillis()==0 合法 */
static void adjPanelDeleteCb(lv_event_t *e)
{
    (void)e;
    uiAdjPanel = NULL;
    adjTag = NULL;
    adjBig = NULL;
    adjBar = NULL;
    adjBarBg = NULL;
    s_adjOn = false; /* 全局 tick 门同步失效（uiAdjTick 对 NULL 早退） */
}
/* 下标=AdjustKind 枚举值，顺序严格一致（音量/拍频/阈值四行/自由值三行/步进） */
#define ADJ_COUNT 10
static const char *ADJ_TAG[ADJ_COUNT] = {"音量", "拍频",
                                 "FM RSSI", "FM SNR", "AM RSSI", "AM SNR",
                                 "增益", "降噪", "静噪", "步进"}; /* 阈值=六项优化 §A；增益/降噪/静噪=自由值方案 §3.4；
                                                                    * 步进=ETM 键3 长按（2026-10-29） */
static_assert(ADJ_COUNT == 10 && sizeof(ADJ_TAG) / sizeof(*ADJ_TAG) == ADJ_COUNT,
              "ADJ_TAG 表必须与 AdjustKind 枚举一一对应");

/* 弹窗大数字统一写入口（唯一写点防对齐漂移）：
 * 字体——数字走 m48；「AGC」降一号走 m24（用户反馈 48 过大）；「关」走 cn_24（m48 无中文字形）。
 * x=22=数字位（TOP_MID 右移让位 tag，v2.7 口径）；y 补偿——24px 字体与 48px 数字共享视觉
 * 中心（m48 顶 y6 中心≈30，m24/cn_24 顶须 y18 → y+12），否则小字悬顶成「左上角」（用户反馈）。
 * 字体仅变化时重设防每帧标脏 */
static void adjBigSet(const char *txt, const lv_font_t *f, lv_coord_t x, lv_coord_t y)
{
    if (lv_obj_get_style_text_font(adjBig, LV_PART_MAIN) != f)
        lv_obj_set_style_text_font(adjBig, f, 0);
    lv_label_set_text(adjBig, txt);
    lv_obj_align(adjBig, LV_ALIGN_TOP_MID, x, y);
}

static void adjRefresh(void)
{
    RadioStatus st;
    radio_get_status(&st);
    if (s_adjKind == ADJ_VOL)
    {
        char b[8];
        snprintf(b, sizeof(b), "%u", st.volume); /* 全局音量 0-31（方案 §3.7） */
        adjBigSet(b, &lv_font_montserrat_48, 22, 0);
        lv_obj_set_width(adjBar, lv_pct(st.volume * 100 / 31));
        lv_obj_clear_flag(adjBarBg, LV_OBJ_FLAG_HIDDEN);
    }
    else if (s_adjKind == ADJ_BFO)
    {
        int hz = st.bfoHz;
        char b[12];
        if (hz < 0)
            snprintf(b, sizeof(b), "-%u.%lu", (unsigned)(-hz / 1000), (unsigned long)(-hz % 1000 / 100));
        else
            snprintf(b, sizeof(b), "+%u.%lu", (unsigned)(hz / 1000), (unsigned long)(hz % 1000 / 100));
        adjBigSet(b, &lv_font_montserrat_48, 22, 0);
        lv_obj_add_flag(adjBarBg, LV_OBJ_FLAG_HIDDEN); /* 拍频无进度条 */
    }
    else if (s_adjKind >= ADJ_SK_FM_RSSI && s_adjKind <= ADJ_SK_AM_SNR)
    {
        /* 搜台阈值（值 0-127；用户确认加进度条：分母 127 与音量/降噪同款）——显式分派（§3.4 P2-1，禁相对偏移） */
        uint8_t v;
        switch (s_adjKind)
        {
        case ADJ_SK_FM_RSSI: v = st.seekThr[0]; break;
        case ADJ_SK_FM_SNR: v = st.seekThr[1]; break;
        case ADJ_SK_AM_RSSI: v = st.seekThr[2]; break;
        default: v = st.seekThr[3]; break;
        }
        char b[8];
        snprintf(b, sizeof(b), "%u", v);
        adjBigSet(b, &lv_font_montserrat_48, 22, 0);
        lv_obj_set_width(adjBar, lv_pct(v * 100 / RADIO_SEEK_THR_MAX));
        lv_obj_clear_flag(adjBarBg, LV_OBJ_FLAG_HIDDEN);
    }
    else if (s_adjKind == ADJ_SK_STEP)
    {
        /* 步进档位（ETM 键3 长按，2026-10-29）：显示当前档值；档位进度条仅 >2 档显示
         * （互审 P0-1：LW steps={9}→cnt=1，「i/(cnt-1)」除零开窗即崩；2 档 0/100% 无信息量同隐藏） */
        const RadioBandInfo &b = RADIO_BANDS[st.band];
        int cnt = radioStepCount(b);
        char bb[12];
        snprintf(bb, sizeof(bb), "%luk", (unsigned long)st.stepKhz);
        adjBigSet(bb, &lv_font_montserrat_24, 22, 12); /* 值带「k」走 m24，y+12 落数字位（AGC/关先例） */
        if (cnt > 2)
        {
            int i = radioStepIndex(b, st.stepKhz);
            if (i < 0) i = 0; /* 异常态夹首档 */
            lv_obj_set_width(adjBar, lv_pct(i * 100 / (cnt - 1)));
            lv_obj_clear_flag(adjBarBg, LV_OBJ_FLAG_HIDDEN);
        }
        else
            lv_obj_add_flag(adjBarBg, LV_OBJ_FLAG_HIDDEN);
    }
    else if (s_adjKind == ADJ_SK_GAIN)
    {
        /* v1.2 用户迭代：AGC↔手动 ATT 互斥单值——AGC 态显示「AGC」（ASCII 走 m48）、无进度条 */
        if (st.gainAgc)
        {
            adjBigSet("AGC", &lv_font_montserrat_24, 22, 12); /* 降一号（用户反馈 48 过大），落数字位 */
            lv_obj_add_flag(adjBarBg, LV_OBJ_FLAG_HIDDEN);
        }
        else
        {
            char b[8];
            snprintf(b, sizeof(b), "%u", st.gainVal);
            adjBigSet(b, &lv_font_montserrat_48, 22, 0);
            lv_obj_set_width(adjBar, lv_pct(st.gainVal * 100 / radioGainMaxOf(st.mod)));
            lv_obj_clear_flag(adjBarBg, LV_OBJ_FLAG_HIDDEN);
        }
    }
    else /* ADJ_SK_DEN/SQL：0 显示「关」不显示 0（v1.2 用户迭代），条随空 */
    {
        int v, max;
        if (s_adjKind == ADJ_SK_DEN) { v = st.denDb; max = RADIO_DEN_MAX; }
        else { v = st.squelchDb; max = radioSqlMaxOf(st.mod); }
        if (v == 0)
            adjBigSet("关", &font_cn_22, 22, 12); /* cn_24：m48 无中文字形；落数字位不悬顶（用户反馈） */
        else
        {
            char b[8];
            snprintf(b, sizeof(b), "%u", v);
            adjBigSet(b, &lv_font_montserrat_48, 22, 0);
        }
        lv_obj_set_width(adjBar, lv_pct(v * 100 / max));
        lv_obj_clear_flag(adjBarBg, LV_OBJ_FLAG_HIDDEN);
    }
    lv_label_set_text(adjTag, ADJ_TAG[s_adjKind]);
    uiMenuSyncAdjustRow(); /* 二级列表中的调整行同步（v2.3 互审 P1-3） */
}

void uiAdjShow(AdjustKind kind)
{
    s_adjKind = kind;
    adjRefresh();
    lv_obj_clear_flag(uiAdjPanel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(uiAdjPanel); /* move_to_index(-1) 在 LVGL9 无效（弹窗被后建层盖住实测） */
    s_adjAt = uiMillis();
    s_adjOn = true;
}

void uiAdjValue(int dir)
{
    RadioStatus st;
    radio_get_status(&st);
    if (s_adjKind == ADJ_VOL)
    {
        int v = st.volume + dir;
        if (v < 0) v = 0;
        if (v > 31) v = 31; /* 全局音量上限（方案 §3.7） */
        radio_cmd_volume(v);
    }
    else if (s_adjKind == ADJ_BFO)
    {
        radio_cmd_bfo(radioBfoClamp((int32_t)st.bfoHz + dir * RADIO_BFO_STEP_HZ));
    }
    else if (s_adjKind >= ADJ_SK_FM_RSSI && s_adjKind <= ADJ_SK_AM_SNR)
    {
        /* 搜台阈值 ±1 即时投递（显式分派 §3.4 P2-1；扫描中命令被丢弃 → 投递前 seeking 快照给反馈） */
        uint8_t kind;
        int v;
        switch (s_adjKind)
        {
        case ADJ_SK_FM_RSSI: kind = 0; v = st.seekThr[0]; break;
        case ADJ_SK_FM_SNR: kind = 1; v = st.seekThr[1]; break;
        case ADJ_SK_AM_RSSI: kind = 2; v = st.seekThr[2]; break;
        default: kind = 3; v = st.seekThr[3]; break;
        }
        v += dir;
        if (v < 0) v = 0;
        if (v > RADIO_SEEK_THR_MAX) v = RADIO_SEEK_THR_MAX;
        radio_cmd_seek_thr(kind, (uint8_t)v);
        if (st.seeking)
            uiToast("搜台中，稍后生效");
    }
    else if (s_adjKind == ADJ_SK_STEP)
    {
        /* 步进档位（ETM 键3 长按，2026-10-29）：档位型表内 ±dir 即时投递（回显在任务侧
         * RCMD_STEP 命中后写快照——adjRefresh 读到即动）。守卫（互审 P0-1/P1-2）：
         * 扫描中任务侧丢弃 → 就地 toast（是丢弃不是延迟，勿用「稍后生效」）；
         * 单档位波段（LW）无可调；当前值不在表内（异常态）夹首档再 ± */
        if (st.seeking)
        {
            uiToast("扫描中不能改步进");
            return;
        }
        const RadioBandInfo &b = RADIO_BANDS[st.band];
        int cnt = radioStepCount(b);
        if (cnt <= 1)
        {
            uiToast("本波段步进固定");
            return;
        }
        int i = radioStepIndex(b, st.stepKhz);
        if (i < 0) i = 0;
        int ni = i + dir; /* dir=格数（连拨多格），非 ±1 */
        if (ni < 0) ni = 0;
        if (ni > cnt - 1) ni = cnt - 1;
        if (ni != i)
            radio_cmd_step(b.steps[ni]);
    }
    else /* ADJ_SK_GAIN/DEN/SQL：自由值 ±1 即时投递（域上限按当前 mod，命令侧同规则兜底） */
    {
        int v, max;
        switch (s_adjKind)
        {
        case ADJ_SK_GAIN:
            /* v1.2 互斥序列：AGC ↔ ATT0 ↔ … ↔ ATT上限（AGC 在最"增"端）——
             * AGC 态仅往衰减方向（dir>0）出手动到 0；手动 0 再减=回 AGC。
             * 快照滞后时连转可能重复发同值命令（幂等无害，终值正确，同音量弹窗妥协） */
            if (st.gainAgc)
            {
                if (dir > 0) radio_cmd_gain(0);
            }
            else
            {
                int v = (int)st.gainVal + dir;
                if (v < 0)
                    radio_cmd_gain(RADIO_GAIN_AGC);
                else if (v > (int)radioGainMaxOf(st.mod))
                    radio_cmd_gain((uint8_t)radioGainMaxOf(st.mod));
                else
                    radio_cmd_gain((uint8_t)v);
            }
            break;
        case ADJ_SK_DEN:
            v = st.denDb + dir;
            if (v < 0) v = 0;
            if (v > RADIO_DEN_MAX) v = RADIO_DEN_MAX;
            radio_cmd_den((uint8_t)v);
            break;
        case ADJ_SK_SQL:
            max = radioSqlMaxOf(st.mod);
            v = st.squelchDb + dir;
            if (v < 0) v = 0;
            if (v > max) v = max;
            radio_cmd_squelch((uint8_t)v);
            break;
        default:
            break; /* 兜底显式空：未来尾部新增 kind 不得静默落 SQL 分支（审核 P2-8） */
        }
    }
    adjRefresh();
    s_adjAt = uiMillis(); /* 触发即刷新 3s 计时 */
    s_adjOn = true;
}

void uiAdjForceDismiss(void)
{
    if (uiAdjPanel)
        lv_obj_add_flag(uiAdjPanel, LV_OBJ_FLAG_HIDDEN);
    s_adjOn = false; /* 清模态哨兵：防整层关闭后 NORMAL 输入被残留弹窗吸附（审核 P2-9） */
    s_adjAt = 0;
}

void uiAdjConfirm(void)
{
    lv_obj_add_flag(uiAdjPanel, LV_OBJ_FLAG_HIDDEN);
    s_adjOn = false; /* 清哨兵：NORMAL 态模态判据（s_adjOn）随确认失效，防"弹窗已隐藏旋转仍被拦" */
    s_adjAt = 0;
    if (uiUst == UST_ADJUST)
    {
        bool fromSub = uiMenuAdjFromSubTake(); /* 阈值弹窗来源=二级：确认回二级列表（焦点保留）；原无条件回一级=层级跳错（弹窗值错位修复 §4） */
        uiMenuSyncAdjustRow(); /* fromSub：重建二级快照（s_sel 保留）；一级：行值列即时刷新 */
        uiUst = fromSub ? UST_SUB : UST_MENU;
        uiMenuValueRefresh();
        uiEtmAdjClosed(); /* ETM 来源（键2/3 长按打开）：覆盖回 ETM 层当前视图 */
    }
}

void uiAdjTick(void)
{
    if (s_adjOn && uiMillis() - s_adjAt > 3000)
    {
        if (uiAdjPanel) lv_obj_add_flag(uiAdjPanel, LV_OBJ_FLAG_HIDDEN); /* NULL 守卫：屏删竞态窗内 tick */
        s_adjAt = 0;
        s_adjOn = false;
        if (uiUst == UST_ADJUST)
        {
            uiMenuSyncAdjustRow(); /* 重建二级快照 */
            uiUst = UST_MENU;      /* 3s 超时回菜单（不关整层，方案 §3.2） */
            uiMenuValueRefresh();
            uiEtmAdjClosed(); /* ETM 来源：覆盖回 ETM 层当前视图 */
        }
    }
}

/* ===== 搜索模式（NORMAL 态旋转语义 + 短按循环） ===== */
static TuneAccel s_tuneAccel; /* §33 手动调谐加速（连击渐进升档；按压沿/切模式清零） */

static void uiPresetMove(int dir, int n)
{
    RadioStatus st;
    radio_get_status(&st);
    if (radio_get_preset_count(st.band) == 0)
    {
        uiToast("无电台信息"); /* 空列表旋转重弹提示（互审 P1：反馈闭环） */
        return;
    }
    /* §30.3：改 radio_get_presets 批读（原逐槽 20 次取锁，与 autoscanStore 持锁
     * FS 写互卡丢格；单锁整表快照语义等价，互审确认项）。dir 种子语义原样保留
     * （互审 P0-2），不引入频率兜底 */
    uint32_t freqs[RADIO_PRESET_N];
    radio_get_presets(st.band, freqs);
    int slots[RADIO_PRESET_N], cnt = 0;
    for (int p = 0; p < RADIO_PRESET_N; p++)
        if (freqs[p] != 0) slots[cnt++] = p + 1;
    /* v2.10 修正：未选时正向首转=第 1 个台（原 pos=0 再 +1 跳成第 2 个），反向首转=最后一个 */
    int pos = (dir > 0) ? -1 : 0;
    if (st.presetIdx >= 1)
    {
        for (int i = 0; i < cnt; i++)
            if (slots[i] == st.presetIdx) { pos = i; break; }
    }
    pos = ((pos + dir * n) % cnt + cnt) % cnt;
    radio_cmd_preset_load(slots[pos]);
}

static void uiNormalRotate(int dir, int n)
{
    RadioStatus st;
    radio_get_status(&st);
    switch (st.searchMode)
    {
    case SM_AUTO:
        radio_cmd_seek(dir > 0); /* 自动搜索：一次触发（扫描持续，旋转=取消） */
        break;
    case SM_MANUAL:
    {
        /* 手动：按格数放大步进，本地累加后一次投递（调谐槽合并连转）。
         * §33 加速：n 先经 TuneAccel 连击放大（快拨 ×2/×4/×8，停顿 150ms/
         * 反转减半回落）；逐格循环保留 lo 下拨环绕跳顶语义（互审 P1-1） */
        int na = s_tuneAccel.feed(dir, n, uiMillis());
#ifndef ARDUINO
        fprintf(stderr, "[tuneaccel] dir=%d n=%d conn=%d na=%d\n",
                dir, n, s_tuneAccel.conn(), na);
#endif
        uint32_t f = st.freqKhz;
        for (int i = 0; i < na; i++)
            f = radioAlignDown(st.band, st.stepKhz,
                               f + (dir > 0 ? (uint32_t)st.stepKhz : 0u - (uint32_t)st.stepKhz));
        radio_cmd_tune(st.band, f);
        uiHoldBump(st, dir, na); /* §34.8：越界跟手保持/停拨回弹/反向拨回立即清 */
        break;
    }
    case SM_PRESET:
        uiPresetMove(dir, n);
        break;
    }
}

static void uiCycleSearchMode(void)
{
    s_tuneAccel.reset(); /* §33：切模式清连击（模式语义切换，不带加速残留） */
    RadioStatus st;
    radio_get_status(&st);
    uint8_t nm = (st.searchMode + 1) % SM_COUNT; /* AUTO → MANUAL → PRESET（用户定义顺序） */
    static const char *NAME[SM_COUNT] = {"自动搜索", "手动搜索", "电台列表"};
    /* §40 R3（用户定稿）：空列表切「电台列表」不进站——提醒后回落自动搜索，
     * 循环退化「自动↔手动」两位；「站进空列表」仅剩残留路径（列表中删光存台），
     * 由 uiNormalRotate 空列表旋转提示兜底 */
    if (nm == SM_PRESET && radio_get_preset_count(st.band) == 0)
    {
        nm = SM_AUTO;
        uiToast("无列表 已切自动搜索");
    }
    else
        uiToast(NAME[nm]);
    radio_cmd_search_mode(nm);
    uiUpdateModeIcon();
}

/* ===== 顶栏/信息块控件 ===== */
static lv_obj_t *bandGrp[2];
static lv_obj_t *bandGrpLbl[2];
static lv_obj_t *clockLbl, *clockBlk;
static lv_obj_t *volIconLbl, *volLbl;
static UiBattGauge s_battGauge; /* 五段电池句柄（UiTopbar 按值嵌入拷出；标题栏方案 §C.3） */
static lv_obj_t *wifiBlk, *wifiCv, *wifiNumLbl;  /* WiFi 块/自绘图标 canvas/角标（v2.23.198 四版） */
static uint8_t s_wifiState = 0xFF;               /* 态缓存（避免每帧重设文本） */
static uint32_t s_lastFreq = 0; /* 频率变化检测（v2.17b 上移：uiFreqFontApply 强制重排用） */
static lv_obj_t *freqObj;
static lv_obj_t *freqFontLbl; /* v2.17b：数码风格频率 label */
LV_FONT_DECLARE(font_seg_7seg); /* 7segment（torinak，SIL OFL）71px 校准：数字墨迹 54px 与段码等高 */
LV_FONT_DECLARE(font_mono_16); /* §26 定宽数字（DIN Next Light，与刻度尺同源）：顶栏时钟 */

/* 数码风格字体（0=经典自绘段码；非 0=数码。定稿用户选型 7segment，
 * 其余候选（DSEG/SevenSegment/Digital-7/DS-Digital）已裁，NVS 遗留值统一落数码 */
static const lv_font_t *segFontById(uint8_t id)
{
    (void)id;
    return &font_seg_7seg;
}

/* ===== §31 简约播放页（只显频率+频道名；「其他→简约界面」开关，NVS disp/simple） =====
 * 全屏黑底覆盖层 simplePanel（建于菜单前=菜单/轮盘/调整/toast 均在其上）。
 * 频率 font_seg_7seg 71px（用户定稿数码风）居中，单位 MHz/kHz 随调制模式，
 * 频道名 cn_14 青色居中（v3 用户定稿小字；台名链精简版独立实现，不触碰主 RDS 链）。
 * 手势语义不变（旋转调谐/短按切模式/双击轮盘/长按菜单） */
static lv_obj_t *simplePanel, *simpleFreqLbl, *simpleUnitLbl, *simpleNameLbl, *simpleStereoObj;
static lv_obj_t *simpleFavLbl;        /* 收藏心形（简约页右上角，方案B 同款；§3.1） */
static int8_t s_simpleFav = -1;       /* 收藏签名（-1=未知强制首刷） */
/* §31 v3（用户反馈）：频率 scale 放大（71px 字体墨迹 54px 偏小；360/256=1.4x→墨迹 76px
 * 接近 mockup 定稿比例；段码笔画为矩形块，位图放大锯齿可忽略）；单位与频率渲染盒
 * 底边对齐；立体声图标同主界面布局（单位正上方，30×20，st.stereo 显隐） */
#define SIMPLE_FREQ_ZOOM 360 /* 256=100% */
#define SIMPLE_FREQ_TOP 35   /* 频率渲染盒顶 y（§31.4 整体下移 5%：26→35，+9px≈屏高 5%；出图量测校准） */
static uint32_t s_simpleFreq = 0xFFFFFFFF; /* 签名缓存（互审 P1-6：另并 mod——单位/格式由 mod 决定，防御性同口径） */
static uint8_t s_simpleMod = 0xFF;
static char s_simpleName[64] = "";         /* 频道名缓存（64B=21 汉字+…，同 nb 口径） */
static uint8_t s_simpleSeeking = 0xFF;     /* 搜台态签名（扫描文字与台名互切） */
static int8_t s_simpleStereo = -1;         /* 立体声签名 */

/* v2.17b：频率大字双风格应用（0=经典自绘七段码 / 1..5=数码候选字体；NVS "disp/freqfont"） */
void uiFreqFontApply(void)
{
    if (!freqObj || !freqFontLbl) return;
    bool dseg = (uiFreqFont() != 0);
    lv_obj_set_style_text_font(freqFontLbl, segFontById(uiFreqFont()), 0);
    if (dseg)
    {
        lv_label_set_text(freqFontLbl, s_freqStr);
        lv_obj_add_flag(freqObj, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(freqFontLbl, LV_OBJ_FLAG_HIDDEN);
    }
    else
    {
        lv_obj_clear_flag(freqObj, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(freqFontLbl, LV_OBJ_FLAG_HIDDEN);
    }
    s_lastFreq = 0xFFFFFFFFu; /* 强制下拍重算频率组位置（两种风格宽度口径不同） */
}

/* ===== §31 简约播放页：开关应用 + 200ms 刷新（RadioUiMenu「其他」调用 apply/toggle） ===== */
void uiSimpleApply(void)
{
    if (!simplePanel) return;
    if (uiSimpleView())
        lv_obj_clear_flag(simplePanel, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(simplePanel, LV_OBJ_FLAG_HIDDEN);
    /* 签名复位：重开面板立即按当前状态重画（防旧值一帧）。s_simpleStereo 必须
     * 复位（互审 P0-2：对象随页重建带 HIDDEN，缓存留存则 stereo 态未翻转时图标
     * 永不显示——v2.15b/§30.9 幽灵缓存同型）；本函数在 build 路径即调用 */
    s_simpleFreq = 0xFFFFFFFF;
    s_simpleMod = 0xFF;
    s_simpleName[0] = '\0';
    s_simpleSeeking = 0xFF;
    s_simpleStereo = -1;
    s_simpleFav = -1;
}

void uiSimpleToggle(void)
{
    uiSimpleViewSet(uiSimpleView() ? 0 : 1);
    uiSimpleApply();
}

/* 简约层刷新（refreshTimerCb 每拍调；签名变化才碰 label——频率 71px 全屏重画昂贵） */
static void simpleRefresh(const RadioStatus &st)
{
    if (!simplePanel || lv_obj_has_flag(simplePanel, LV_OBJ_FLAG_HIDDEN)) return;
    /* 搜台态签名（扫描文字与台名互切；普通 seek 不出扫描文字） */
    uint8_t seeking = (st.seeking && st.seekAuto) ? 1 : 0;
    if (st.freqKhz != s_simpleFreq || st.mod != s_simpleMod || seeking != s_simpleSeeking)
    {
        s_simpleFreq = st.freqKhz;
        s_simpleMod = st.mod;
        s_simpleSeeking = seeking;
        uint32_t di, df;
        int fd;
        radioFreqToDisplay(st.mod, st.freqKhz, di, df, fd);
        char fb[16];
        if (fd == 0) snprintf(fb, sizeof(fb), "%lu", (unsigned long)di);
        else snprintf(fb, sizeof(fb), "%lu.%02lu", (unsigned long)di, (unsigned long)df);
        lv_label_set_text(simpleFreqLbl, fb);
        lv_label_set_text(simpleUnitLbl, fd == 0 ? "kHz" : "MHz");
        /* 布局按「渲染盒」口径（scale 后视觉尺寸；label 布局盒不变，渲染以盒中心缩放，
         * 故 label_pos = 渲染目标 + (渲染尺寸-布局尺寸)/2）。组居中含右侧单位列
         * （主界面同法）；单位底边对齐频率渲染底边（用户反馈 v3） */
        lv_obj_update_layout(simpleFreqLbl);
        lv_obj_update_layout(simpleUnitLbl);
        /* transform_scale 的 pivot=label 左上角（实测：SIMPLE_FREQ_TOP+(hr-h0)/2 起点
         * 时墨迹底=T + hr - (hr-h0)/2 ≠公式——按左上原点语义定位：label 布局盒左上=
         * 渲染盒左上，渲染底=SIMPLE_FREQ_TOP+hr） */
        int w0 = (int)lv_obj_get_width(simpleFreqLbl);
        int uw = (int)lv_obj_get_width(simpleUnitLbl);
        int uh = (int)lv_obj_get_height(simpleUnitLbl);
        int wr = w0 * SIMPLE_FREQ_ZOOM / 256, hr = (int)lv_obj_get_height(simpleFreqLbl) * SIMPLE_FREQ_ZOOM / 256;
        int groupW = wr + 8 + uw;
        int fx = (320 - groupW) / 2;                 /* 组左缘 */
        int fyBot = SIMPLE_FREQ_TOP + hr;            /* 频率渲染底 */
        lv_obj_set_pos(simpleFreqLbl, fx, SIMPLE_FREQ_TOP);
        lv_obj_set_pos(simpleUnitLbl, fx + wr + 8, fyBot - uh + 3); /* +3 实测：按墨迹底对齐（montserrat 行盒底部空隙补偿） */
        lv_obj_set_pos(simpleStereoObj, fx + wr + 8 + (uw - STEREO_ICON_W) / 2,
                       SIMPLE_FREQ_TOP + 10);        /* 主界面同款：单位正上方 */
        lv_obj_align(simpleNameLbl, LV_ALIGN_TOP_MID, 0, fyBot + 6); /* 频道名贴频率渲染底 */
        /* 频道名同拍重取（频率变了反查台名可能变） */
        s_simpleName[0] = '\0';
    }
    /* 频道名（台名链精简版：用户名 > RDS RT/PS > 内置表 > （列表）电台N；扫描文字优先）。
     * nb 64B（互审 P1-4：原 40B 使 63 阈值截断成死代码且硬截可切半个 UTF-8 字） */
    char nb[64];
    const char *nm = nb;
    if (seeking)
        snprintf(nb, sizeof(nb), "扫描中 · 已发现 %u 台", (unsigned)st.autoscanFound);
    else
    {
        const char *userName = "";
        {
            int um = 0;
            if (st.presetIdx >= 1 && radio_get_preset(st.band, st.presetIdx) == st.freqKhz)
                um = st.presetIdx;
            if (!um)
                um = radio_preset_find_by_freq(st.band, st.freqKhz); /* 批2：单锁反查（原逐槽取锁） */
            if (um)
                userName = radio_get_preset_name(st.band, um);
        }
        char fmImp[64];
        char al[64];
        const char *alias = radio_freq_alias_lookup(st.freqKhz, al, sizeof(al)) ? al : "";
        nm = alias[0]                                   ? alias
             : userName[0]                              ? userName
             : st.rdsText[0]                            ? st.rdsText
             : (st.rdsValid && st.rdsName[0])           ? st.rdsName
             : (radio_fmname_lookup(st.freqKhz, fmImp, sizeof(fmImp)) ? fmImp
             : radio_station_name((st.freqKhz / 100) * 100));
        if ((!nm || !nm[0]) && st.searchMode == SM_PRESET)
        {
            int match = 0;
            if (st.presetIdx >= 1 && radio_get_preset(st.band, st.presetIdx) == st.freqKhz)
                match = st.presetIdx;
            for (int p = 1; p <= RADIO_PRESET_N && match == 0; p++)
            {
                uint32_t pf = radio_get_preset(st.band, p);
                if (pf != 0 && pf == st.freqKhz) match = p;
            }
            if (match)
            {
                snprintf(nb, sizeof(nb), "电台%u", (unsigned)match);
                nm = nb; /* 互审 P0-1：必须自指——否则尾部 strncpy(nb,nm) 用上层空结果覆盖刚写的电台N */
            }
            else
                nm = "";
        }
        if (!nm) nm = "";
        if (st.seeking && !st.seekAuto && !nm[0])
        {
            /* §37：普通搜台空名频点显示扫频进度（同主界面口径；瀑布被信号页遮蔽不显，
             * 互审 P2-6/P1-4 简约页同窗补齐）。nm=nb 自指（1127 行 P0-1 同款） */
            snprintf(nb, sizeof(nb), "搜索中 · %u/%u 点",
                     (unsigned)(st.seekDone + 1 > st.seekTotal ? st.seekTotal : st.seekDone + 1),
                     (unsigned)st.seekTotal);
            nm = nb;
        }
        if (nm != nb) /* 上层链结果：拷入 nb 统一比较 */
        {
            strncpy(nb, nm, sizeof(nb) - 1);
            nb[sizeof(nb) - 1] = '\0';
        }
    }
    /* §31 超宽截断：按渲染宽度（字节阈值对中英混合失配——55B 纯 ASCII 行渲染
     * 385px 仍超屏，simplefm 场景实拍）。逐 UTF-8 字回退至 ≤296px 补省略号；
     * 简约页不做跑马灯——保持静。仅签名变化拍执行，量宽循环 ≤30 次可忽略 */
    lv_point_t nsz;
    lv_text_get_size(&nsz, nb, uiFontBody(), 0, 0, 0, LV_TEXT_FLAG_EXPAND);
    if (nsz.x > 310)
    {
        while (nb[0] && nsz.x > 296)
        {
            int cut = (int)strlen(nb) - 1;
            while (cut > 0 && ((unsigned char)nb[cut] & 0xC0) == 0x80) cut--; /* 回退到整字头 */
            nb[cut] = '\0';
            lv_text_get_size(&nsz, nb, uiFontBody(), 0, 0, 0, LV_TEXT_FLAG_EXPAND);
        }
        strcat(nb, "…");
    }
    if (strcmp(nb, s_simpleName) != 0)
    {
        strncpy(s_simpleName, nb, sizeof(s_simpleName) - 1);
        s_simpleName[sizeof(s_simpleName) - 1] = '\0';
        lv_label_set_text(simpleNameLbl, s_simpleName);
    }
    /* 立体声图标（主界面同条件 st.stereo；AM/SSB 恒 false 无需 mod 判断） */
    if ((int8_t)(st.stereo ? 1 : 0) != s_simpleStereo)
    {
        s_simpleStereo = st.stereo ? 1 : 0;
        if (s_simpleStereo)
            lv_obj_clear_flag(simpleStereoObj, LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_add_flag(simpleStereoObj, LV_OBJ_FLAG_HIDDEN);
    }
    /* 收藏心形（收藏功能补全 §3.1：简约页右上角与完整页同语义） */
    {
        int8_t fv = favStoreHasRadio(st.band, st.freqKhz) ? 1 : 0;
        if (fv != s_simpleFav)
        {
            s_simpleFav = fv;
            if (fv)
                lv_obj_clear_flag(simpleFavLbl, LV_OBJ_FLAG_HIDDEN);
            else
                lv_obj_add_flag(simpleFavLbl, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static lv_obj_t *freqUnitLbl;
static lv_obj_t *stereoIconObj;
static lv_obj_t *favHeartLbl;      /* 收藏心形（完整页顶部空带右侧，方案B §3.1） */
static bool s_lastFaved = false;   /* 心形签名（create 复位 false；已收藏首拍 false≠true 必显） */
static lv_obj_t *rdsClip; /* RDS 跑马灯裁剪容器（v2.14b：限制在左侧可用区，不撞信息块） */
static lv_obj_t *rdsLbl;
static lv_obj_t *rdsBadgeLbl; /* §30.9：列表模式 [当前台/总台数] 徽章（独立 label 与台名共存，MHz 下方） */

static bool s_badgeSigValid = false; /* §30.9 徽章签名哨兵（create 复位块归零——v2.15b 幽灵缓存教训） */
static uint8_t s_badgeSigMode = 0xFF;
static int16_t s_badgeSigIdx = -1;
static uint32_t s_badgeSigFreq = 0;
static uint16_t s_badgeSigVer = 0xFFFF;
static lv_obj_t *infoRow[4];
static lv_obj_t *infoLbl[2][2]; /* 仅 BW/STEP 两行用（行 2/3） */
/* ===== SNR/RSSI LED 电平条（v2.11 参考用户图；v2.11b 改对象段模式）=====
 * 真机教训：draw 回调+invalidate 的局部重绘在真机 partial 渲染下不可靠（PC 可见真机全灰）。
 * 对象段模式：每段实体 obj，改色=style setter 自带重绘（电池填充同款已验证路径） */
#define LED_SEG_W 3
#define LED_SEG_GAP 2
#define LED_SEG_N 14       /* v2.13：3*14+2*13=68，行宽 72 左右各留 2px（14 段为 v2.11 原案，
                            * 行加宽后贴边问题不复存在；点亮数映射走本宏自动跟随） */
#define LED_SEG_H 12
#define INFO_ROW_W 72      /* 信息块四行统一宽度（v2.13：LED 行与 BW/ST 行等宽，用户要求） */
static lv_obj_t *snrSeg[LED_SEG_N], *rssiSeg[LED_SEG_N];
static int s_ledSnrCnt = 0, s_ledRssiCnt = 0;
static lv_obj_t *notReadyLbl;
static lv_timer_t *s_refreshTimer = NULL;
static lv_timer_t *s_keyTimer = NULL;
static uint32_t s_pageGen = 0;

/* BOOT/POWER 物理键已下线（2026-10-23）：GPIO0 改作物理键3，音量入口保留拨轮按住旋转
 * （docs/物理按键与全场景绑定方案.md §3.2）。原 s_k* 状态量与 20ms 轮询段一并移除。 */

/* ===== 缓存（减重绘） ===== */
static uint8_t s_lastBand = 0xFF;
static uint8_t s_lastMod = 0xFF;
static char s_lastRds[68] = "";     /* 显示串缓存（v2.14：须容 RT 64B——截断缓存会致 strcmp 恒不等，
                                     * 每 200ms 重置跑马灯动画，滚动永远走不起来） */
static uint32_t s_lastShowFreq = 0; /* 台名兜底刷新守卫（freq 变化即重绘） */
static char s_lastClock[12] = "";   /* 顶栏时钟串缓存（v2.14：变化才 set_text） */
static int16_t s_lastRssi = -1, s_lastSnr = -1;
static uint8_t s_lastVol = 0xFF, s_lastStep = 0xFF;
static uint8_t s_lastBwSig = 0xFF; /* BW 值签名 (mod<<4)|bwIdx（v2.13；文件级供首刷复位） */
static bool s_lastMute = false, s_lastStereo = false;

/* ===== 小工具：SNR/RSSI LED 电平条行（v2.11，参考用户图；纯条无文字） ===== */
static lv_obj_t *makeLedRow(lv_obj_t *parent, int y, lv_obj_t **segs, uint32_t litCol)
{
    bool monoLight = uiSkinIsLcdLight(); /* LCD 正显肤：段码条反极性——熄段隐没（与底同色）、
                                          * 亮段实墨、边框中灰（参考图信号柱形态；
                                          * 原亮/熄双中灰阶在纸底上拉不开，2026-10-26 用户反馈） */
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_set_size(row, INFO_ROW_W, 18); /* v2.13：与 BW/ST 行同宽同位（用户要求四行等宽） */
    lv_obj_set_pos(row, 0, y);
    lv_obj_set_style_bg_color(row, lv_color_hex(monoLight ? uiHexBg() : uiHexWinBg()), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(row, lv_color_hex(monoLight ? uiHexDim() : uiHexWinEdge()), 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_radius(row, 3, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    for (int i = 0; i < LED_SEG_N; i++)
    {
        segs[i] = lv_obj_create(row);
        lv_obj_set_size(segs[i], LED_SEG_W, LED_SEG_H);
        lv_obj_set_pos(segs[i], 1 + i * (LED_SEG_W + LED_SEG_GAP), 3); /* 内容区含边框偏移：1+边框1=屏上距行缘 2px，两侧对称 */
        lv_obj_set_style_bg_color(segs[i], lv_color_hex(monoLight ? uiHexBg() : uiHexWinEdge()), 0);
        lv_obj_set_style_bg_opa(segs[i], LV_OPA_COVER, 0);
        lv_obj_set_style_radius(segs[i], 1, 0);
        lv_obj_set_style_border_width(segs[i], 0, 0);
        lv_obj_set_style_pad_all(segs[i], 0, 0);
        lv_obj_clear_flag(segs[i], LV_OBJ_FLAG_SCROLLABLE);
    }
    (void)litCol;
    return row;
}

/* 点亮段数变化 → 逐段改色（style setter 自带重绘；只改变化区间）。
 * LCD 正显肤：亮段=实墨 uiHexFg()（极性反转见 makeLedRow 注）；熄段=隐没 */
static void ledSetCnt(lv_obj_t **segs, uint32_t litCol, int oldCnt, int newCnt)
{
    if (oldCnt == newCnt) return;
    bool monoLight = uiSkinIsLcdLight();
    uint32_t lit = monoLight ? uiHexFg() : litCol;
    uint32_t off = monoLight ? uiHexBg() : uiHexWinEdge();
    int lo = oldCnt < newCnt ? oldCnt : newCnt;
    int hi = oldCnt < newCnt ? newCnt : oldCnt;
    for (int i = lo; i < hi && i < LED_SEG_N; i++)
        lv_obj_set_style_bg_color(segs[i], lv_color_hex(i < newCnt ? lit : off), 0);
}

/* ===== 小工具：BW/STEP 数码管标签行（v2.13：灰底白字无汉字，取代 v2.8 中文标签） =====
 * 布局 [BW][ AUTO]：标签块=label 自带背景（22×14 深灰块、白字 montserrat_10）；
 * 值 montserrat_10 纯白（=UI_SEG 同七段码；v2.14 由 m14 降一号），LV_ALIGN_CENTER
 * 居中（style 驱动，文本变宽自动重居中，无 draw 回调——遵守 v2.11 真机教训）。
 * 四行统一 72 等宽（v2.13），值块 46px 容 m10 "AUTO"≈27px 余量充足 */
#define TAGROW_TAG_W 22
#define TAGROW_TAG_H 14
#define TAGROW_VAL_W 46 /* 行内布局：1+22+2+46+1=72 */
#define TAGROW_VAL_X 25
static lv_obj_t *makeTagRow(lv_obj_t *parent, int y, const char *tag)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_set_size(row, INFO_ROW_W, 18);
    lv_obj_set_pos(row, 0, y);
    lv_obj_set_style_bg_color(row, lv_color_hex(uiHexWinEdge()), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_radius(row, 3, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *l = lv_label_create(row); /* child0：标签块（label 自带深灰背景） */
    lv_obj_set_size(l, TAGROW_TAG_W, TAGROW_TAG_H);
    lv_obj_set_pos(l, 1, 2);
    lv_label_set_text(l, tag);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_10, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(uiHexWinFg()), 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_bg_color(l, lv_color_hex(uiHexWinBg()), 0);
    lv_obj_set_style_bg_opa(l, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(l, 2, 0);
    lv_obj_set_style_border_width(l, 0, 0);
    lv_obj_set_style_pad_all(l, 0, 0);
    lv_obj_set_style_pad_top(l, 1, 0); /* m10 行高 11px 在 14px 块内光学垂直居中 */
    lv_obj_t *vb = lv_obj_create(row); /* child1：值块（黑底分区，与标签块同色） */
    lv_obj_set_size(vb, TAGROW_VAL_W, TAGROW_TAG_H);
    lv_obj_set_pos(vb, TAGROW_VAL_X, 2);
    lv_obj_set_style_bg_color(vb, lv_color_hex(uiHexWinBg()), 0);
    lv_obj_set_style_bg_opa(vb, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(vb, 2, 0);
    lv_obj_set_style_border_width(vb, 0, 0);
    lv_obj_set_style_pad_all(vb, 0, 0);
    lv_obj_clear_flag(vb, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *v = lv_label_create(vb); /* 值文本：块内居中（文本变宽自动重居中）；
                                        * v2.14 降为 m10（行高 12<块高 14，光学垂直居中） */
    lv_obj_set_style_text_font(v, &lv_font_montserrat_10, 0);
    lv_obj_set_style_text_color(v, lv_color_hex(uiHexWinFg()), 0);
    lv_obj_align(v, LV_ALIGN_CENTER, 0, 0);
    lv_label_set_text(v, "--");
    return row;
}

/* ===== RDS 跑马灯（v2.14b 自制） =====
 * 弃 LV_LABEL_LONG_MODE_SCROLL_CIRCULAR：其循环拼接内置 3 空格间隔（左侧空白不可控），
 * 且全宽 316 滚动与右侧信息块（ST 行 y114-132 与信息条 y112-128 重叠）冲突。
 * 改为裁剪容器内右进左出单份循环，限制在左侧 236px 可用区（与频率组同区，右缘 238
 * < 信息块左缘 240），速度 100px/s 自控 */
#define RDS_CLIP_W 236
/* §30.9 徽章分子口径：0=轮转序号（1..N 连续）、1=槽号（可跳号，与菜单「电台N」对应；
 * 用户尚未终选，默认序号——改这里即可切换，勿再在函数内 #define） */
#define SCALE_BADGE_BYSLOT 0
static void rdsMarqueeCb(void *var, int32_t v)
{
lv_obj_set_x((lv_obj_t *)var, (lv_coord_t)v);
}

/* ===== 200ms 刷新 ===== */
static void refreshTimerCb(lv_timer_t *)
{
    RadioStatus st;
    radio_get_status(&st);

    /* v2.17§21.2 交互 1：自动搜索期间保屏常亮（200ms 打点；配网全程常亮同款先例）。
     * 结束/取消后停喂，熄屏倒计时自落点时刻自然重计——「搜索完成后再做黑屏逻辑」 */
    if (st.seeking) brightness_activity_ping();

    if (st.ready) lv_obj_add_flag(notReadyLbl, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_clear_flag(notReadyLbl, LV_OBJ_FLAG_HIDDEN);



    uiToastTick();
    uiAdjTick();
    uiWheelTick();   /* 轮盘 3s 无操作自动确认（v2.2 需求 3） */
    uiMenuIdleTick(); /* 菜单闲置 5s 自动关闭（v2.8 反馈 3） */
    uiToolsTick();   /* 信号曲线重绘 / ETM 扫频进度推进与完成转场（恢复方案 §4.2） */
    s_animFx = uiAnimFx(); /* 效果同步（真机 NVS 读取轻量；外部注入/跨页修改即时生效） */
    bool bandChanged = (st.band != s_lastBand); /* v2.12 P0：先判后更（原在更新后恒 false） */
    uiUpdateModeIcon();

    /* 波段族/调制双标签 + 单位 */
    if (st.band != s_lastBand || st.mod != s_lastMod)
    {
        s_lastBand = st.band;
        s_lastMod = st.mod;
        s_holdOfs = 0;    /* §34.8：切波段清界外保持（新波段边界无关） */
        springAnimStop(); /* 回弹亦弃（弹簧是旧边界语境的产物） */
        /* §40 R3 扩展（互审 P1-1，用户原话「当前频段没有列表→切自动搜索」）：
         * bandSwitch 不重置模式——列表模式切到空列表波段是一线主路径（VHF 有台→
         * 轮盘切 SW 空段），与主动切模式同口径回落；开机记忆 PRESET+空波段首拍同此 */
        if (st.searchMode == SM_PRESET && radio_get_preset_count(st.band) == 0)
        {
            radio_cmd_search_mode(SM_AUTO);
            uiToast("无列表 已切自动搜索");
        }
        static const char *MODN[MOD_COUNT] = {"FM", "AM", "LSB", "USB"};
        lv_label_set_text(bandGrpLbl[0], RADIO_BANDS[st.band].name); /* v2.4 反馈 5：波段简写（SW1/40M…）取代波段族 */
        lv_label_set_text(bandGrpLbl[1], MODN[st.mod % MOD_COUNT]);
        lv_label_set_text(freqUnitLbl, st.mod == MOD_FM ? "MHz" : "kHz");
        lv_obj_invalidate(scaleObj);
    }

    if (st.freqKhz != s_lastFreq)
    {
        /* §34.8：hold 只在贴墙拨动期间有效——反向实变（回拨/反向跳台）清；
         * 同向实变若新频率仍=边界锚（本次连拨的历史爬坡被 refresh 补检）则保持，
         * 否则（跳台/搜台落点非边界）清 */
        if (s_holdOfs > 0)
        {
            int dirSign = (st.freqKhz > s_lastFreq) ? 1 : -1;
            if (dirSign != s_holdDir || st.freqKhz != s_holdEdge)
            {
                s_holdOfs = 0;
            }
        }
        if (s_springA > 0)
        {
            int dirSign = (st.freqKhz > s_lastFreq) ? 1 : -1; /* 先判后更：用旧 s_lastFreq 定方向 */
            if (dirSign != s_springDir) springAnimStop(); /* §34 P1-2 收窄：仅反向变化清回弹（同向=历史 tune 消化不误杀） */
        }
        s_lastFreq = st.freqKhz;
        uint32_t i, fr;
        int fd;
        radioFreqToDisplay(st.mod, st.freqKhz, i, fr, fd);
        char buf[16];
        if (fd == 0) snprintf(buf, sizeof(buf), "%lu", (unsigned long)i);
        else if (fd == 2) snprintf(buf, sizeof(buf), "%lu.%02lu", (unsigned long)i, (unsigned long)fr);
        else snprintf(buf, sizeof(buf), "%lu.%03lu", (unsigned long)i, (unsigned long)fr);
        strncpy(s_freqStr, buf, sizeof(s_freqStr) - 1);
        s_freqStr[sizeof(s_freqStr) - 1] = '\0';
#if RADIOUI_FREQ_LABEL
        lv_label_set_text(freqObj, s_freqStr);
#else
        lv_obj_invalidate(freqObj);
#endif
        if (freqFontLbl) lv_label_set_text(freqFontLbl, s_freqStr); /* 数码风格同步（隐藏时 set 无代价） */
        /* 频率组（数字+单位+立体声图标）在信息块左侧可用区内自动居中。
         * v2.17b：数码风格按 label 实宽取位（段码宏口径不适用） */
        int freqW = 0;
        bool dsegOn = (uiFreqFont() != 0);
        if (dsegOn)
        {
            lv_obj_update_layout(freqFontLbl);
            freqW = (int)lv_obj_get_width(freqFontLbl);
        }
        else
            for (const char *p = s_freqStr; *p; p++)
                freqW += (*p == '.') ? (SEG_T + SEG_GAP) : (SEG_W + SEG_GAP);
        if (!dsegOn) freqW -= SEG_GAP;
        int unitW = (int)lv_obj_get_width(freqUnitLbl);
        if (unitW < STEREO_ICON_W) unitW = STEREO_ICON_W;
        const int AVAIL_L = 2, AVAIL_W = 236;
        int groupW = freqW + 6 + unitW;
        int fx = AVAIL_L + (groupW < AVAIL_W ? (AVAIL_W - groupW) / 2 : 0);
        int ux = fx + freqW + 6;
        if (ux + unitW > AVAIL_L + AVAIL_W) ux = AVAIL_L + AVAIL_W - unitW;
        s_freqX = fx;
        lv_obj_set_pos(freqObj, fx, FREQ_Y);
        if (dsegOn) lv_obj_set_pos(freqFontLbl, fx, 46); /* 墨迹 54px 与段码等高（58px 字号校准），顶对齐 y46-1 */  /* 数码大字随组居中 */
        lv_obj_set_pos(freqUnitLbl, ux, FREQ_Y + SEG_H - 16);
        lv_obj_set_pos(stereoIconObj, ux + (unitW - STEREO_ICON_W) / 2, FREQ_Y + SEG_H - 48);
        /* 刻度尺滚动动画（v2.9）：小差距缓动续接，大差距/切波段直接落位 */
        {
            uint32_t diff = st.freqKhz > s_scaleDispKhz ? st.freqKhz - s_scaleDispKhz
                                                        : s_scaleDispKhz - st.freqKhz;
            lv_anim_del(&s_scaleAnimSentinel, scaleAnimCb);
    lv_anim_del(rdsLbl, rdsMarqueeCb); /* RDS 跑马灯清理（v2.14b） */
            if (bandChanged || diff > 3000)
            {
                s_scaleDispKhz = st.freqKhz;
                s_scaleWinKhz = st.freqKhz; /* v2.12：落位同步重置窗口 */
                lv_obj_invalidate(scaleObj);
            }
            else if (diff > 0)
            {
                s_scaleFrom = s_scaleDispKhz;
                s_scaleTo = st.freqKhz;
                /* 效果 2：窗口一次定标——把 to 钳入 [win±0.35span]，与 disp 同曲线同长同步起步
                 *（互审 P1-3：可证明指针全程不越 15% 线） */
                if (s_animFx == 1)
                {
                    s_winFrom = s_scaleWinKhz;
                    RadioScaleSpan spx = radioScaleSpan(st.mod, st.band);
                    int64_t half = (int64_t)spx.spanKhz / 2, trig = (int64_t)spx.spanKhz * 35 / 100;
                    int64_t relTo = (int64_t)s_scaleTo - (int64_t)s_scaleWinKhz;
                    if (relTo > trig) s_winTo = (uint32_t)((int64_t)s_scaleTo - trig);
                    else if (relTo < -trig) s_winTo = (uint32_t)((int64_t)s_scaleTo + trig);
                    else s_winTo = s_scaleWinKhz;
                    if (s_winTo < half) s_winTo = half; /* 窗口下缘不低于 0 */
                }
                else
                {
                    s_winFrom = s_winTo = s_scaleWinKhz;
                }
                lv_anim_t a;
                lv_anim_init(&a);
                lv_anim_set_var(&a, &s_scaleAnimSentinel);
                lv_anim_set_exec_cb(&a, scaleAnimCb);
                lv_anim_set_values(&a, 0, 1000);
                lv_anim_set_time(&a, 180);
                lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
                lv_anim_start(&a);
            }
            else
            {
                lv_obj_invalidate(scaleObj);
            }
        }
    }
    /* 顶栏时钟（v2.14 NTP 规则）：已存 WiFi 凭据且系统时间有效（SNTP 已同步）→
     * uiNetClockStr（真实秒走时）；否则固定 00:00:00。RDS CT 仍由驱动采集但不再驱动顶栏。
     * 串缓存 diff：仅变化秒才 set_text */
    {
        char tb[12];
        if (uiWifiCredsStored() && uiNetClockValid())
            uiNetClockStr(tb, sizeof(tb));
        else
            snprintf(tb, sizeof(tb), "00:00:00");
        if (strcmp(tb, s_lastClock) != 0)
        {
            strcpy(s_lastClock, tb);
            lv_label_set_text(clockLbl, tb);
        }
    }
    /* §25：搜台完成下降沿 toast（互审 P0-1：completed 由驱动 stop/round 出口置位，
     * cancel/离页=false 不弹；普通搜台 seekAuto=false 不弹「发现 N 台」——非存台流程）。
     * §40 R1（用户定稿 D1=A/D2=A）：完成后列表非空即切「电台列表」模式（全重复替换
     * 扫描 found=0 也切），频率/选中不动（§35 收尾已回触发台、高亮=最近存台槽）；
     * 列表空=模式不动（R2）。三分支单条 toast（同浮层连发互相覆盖） */
    {
        static bool s_wasSeeking = false;
        if (s_wasSeeking && !st.seeking && st.seekAuto && st.seekCompleted)
        {
            char tb[40];
            if (st.autoscanFull)
            {
                /* 批2（互审 C-P2-1）：满表分支——原文案会让满表扫描误报「未发现新台」。
                 * 满表=列表 60 台非空，§40「非空切列表」语义照走 */
                radio_cmd_search_mode(SM_PRESET);
                snprintf(tb, sizeof(tb), "列表已满(%d) 未存新台", RADIO_PRESET_N);
            }
            else if (radio_get_preset_count(st.band) > 0)
            {
                radio_cmd_search_mode(SM_PRESET); /* 图标 refresh 下拍联动（uiUpdateModeIcon） */
                if (st.autoscanFound > 0)
                    snprintf(tb, sizeof(tb), "发现 %u 台 已切列表", (unsigned)st.autoscanFound);
                else
                    snprintf(tb, sizeof(tb), "未发现新台 已切列表");
            }
            else
                snprintf(tb, sizeof(tb), "未发现电台");
            uiToast(tb);
        }
        s_wasSeeking = st.seeking;
    }
    /* §25：预置台批读缓存（黄点数据源；ver/band 变化才重读+重画） */
    if (!s_scalePresetsValid || st.band != s_scalePresetBand || st.presetVer != s_scalePresetVer)
    {
        radio_get_presets(st.band, s_scalePresets);
        s_scalePresetBand = st.band;
        s_scalePresetVer = st.presetVer;
        s_scalePresetsValid = true;
        if (scaleObj) lv_obj_invalidate(scaleObj);
    }
    /* §25：预置版本驱动电台列表重建（互审 P0-2：删除/存台/清空/门户提交是异步入队，
     * buildSub 同步读必见旧数据；ver 变化在 200ms 拍统一重建+「已删除」toast） */
    uiMenuPresetVerTick();
    /* §30.9：列表模式台数徽章（独立 label 与台名共存，MHz 下方；黑底不透明，
     * 跑马灯文字从其下穿过）。显隐条件：列表模式 && 非搜台态（互审 P0-1：扫描/
     * 搜台时台名区让位给进度文字，徽章黑底会遮末字）&& locate 命中。
     * 签名缓存（mode/idx/freq/ver，含隐藏路径也更新——防每拍重算）；哨兵在
     * create 复位块归零（v2.15b 幽灵缓存教训）。分子口径见 SCALE_BADGE_BYSLOT */
    if (rdsBadgeLbl)
    {
        int bpos = 0, btotal = 0;
        bool on = (st.searchMode == SM_PRESET) && !st.seeking && s_scalePresetsValid &&
                  radioPresetLocate(s_scalePresets, st.presetIdx, st.freqKhz, &bpos, &btotal);
#if SCALE_BADGE_BYSLOT /* 槽号口径：presetIdx 有效即用（locate 命中保证可定位） */
        if (on && st.presetIdx >= 1)
            bpos = st.presetIdx;
        else
            on = false;
#endif
        if (!s_badgeSigValid || s_badgeSigMode != st.searchMode || s_badgeSigIdx != st.presetIdx ||
            s_badgeSigFreq != st.freqKhz || s_badgeSigVer != st.presetVer)
        {
            s_badgeSigValid = true;
            s_badgeSigMode = st.searchMode;
            s_badgeSigIdx = st.presetIdx;
            s_badgeSigFreq = st.freqKhz;
            s_badgeSigVer = st.presetVer;
            if (on)
            {
                char bbuf[12]; /* 本拍内消费（set_text 拷贝），栈缓冲安全 */
                snprintf(bbuf, sizeof(bbuf), "[%d/%d]", bpos, btotal);
                lv_point_t sz;
                lv_text_get_size(&sz, bbuf, uiFontBody(), 0, 0, 0, LV_TEXT_FLAG_EXPAND);
                /* 中心对齐 MHz（v4 已验收公式，勿再动）：set_pos 后 coords 延迟到布局
                 * 刷新（同拍 get_x/width 拿旧值），先 update_layout；-2=rdsClip.x（建
                 * 于 x=2，改位须同步） */
                lv_obj_update_layout(freqUnitLbl);
                int bx = lv_obj_get_x(freqUnitLbl) + (int)lv_obj_get_width(freqUnitLbl) / 2
                         - 2 - (int)sz.x / 2;
                lv_label_set_text(rdsBadgeLbl, bbuf);
                lv_obj_set_width(rdsBadgeLbl, sz.x);
                lv_obj_set_x(rdsBadgeLbl, bx);
                lv_obj_clear_flag(rdsBadgeLbl, LV_OBJ_FLAG_HIDDEN);
            }
            else
            {
                lv_label_set_text(rdsBadgeLbl, "");
                lv_obj_add_flag(rdsBadgeLbl, LV_OBJ_FLAG_HIDDEN);
            }
        }
    }
    /* §31 简约播放页刷新（签名缓存；面板隐藏时零开销） */
    simpleRefresh(st);
    /* RDS 信息条（v2.14）：三级优先 RT(rdsText) > PS(rdsName) > 存储频率名（反查表），
     * 列表模式追加末级兜底「电台N」（选中台号/频率反查，同菜单口径）。
     * 超宽走 LVGL SCROLL_CIRCULAR 跑马灯（永不换行），短文本沿用与频率组居中对齐；
     * 签名缓存（串+频率）防重复 set_text 重置滚动动画 */
    {
        char scan[36];
        const char *show;
        char fall[12];
        if (st.seeking && st.seekAuto)
        {
            /* §25.8（用户定稿）/§37（2026-10-15 部分修订）：autoscan 显示「已发现 N 台」
             * 进度文字（与刻度黄点渐现呼应）；普通搜台 §25.8 原口径「不显示百分比、
             * 保留台名反查链」——§37 保留台名优先、在其空窗补「搜索中 · x/y 点」进度
             * （见链尾兜底处） */
            snprintf(scan, sizeof(scan), "扫描中 · 已发现 %u 台", (unsigned)st.autoscanFound);
            show = scan;
        }
        else
        {
        /* 台名四级链（门户方案 §B，决策①）：用户名 > RDS RT/PS > 内置频率表 > 电台N
         * （§30.9：徽章不再接管 show——台名链恢复 v2.23.5 原样，徽章改独立 label
         * rdsBadgeLbl 与台名共存，见下方刷新块） */
        const char *userName = "";
        {
            int um = 0;
            if (st.presetIdx >= 1 && radio_get_preset(st.band, st.presetIdx) == st.freqKhz)
                um = st.presetIdx;
            if (!um)
                um = radio_preset_find_by_freq(st.band, st.freqKhz); /* 批2：单锁反查（原逐槽取锁） */
            if (um)
                userName = radio_get_preset_name(st.band, um);
        }
        char fmImp[64]; /* 文本导入的 FM 台名表（三级半） */
        char al[64];
        const char *alias = radio_freq_alias_lookup(st.freqKhz, al, sizeof(al)) ? al : "";
        /* §25.8 修复：此处赋值外层 show（原 const char *show= 重复声明遮蔽外层——
         * 普通搜台时台名链写内层、外层野指针 UB，RDS 条显示栈残留串"97.90"） */
        show = alias[0]                                          ? alias
                          : userName[0]                          ? userName
                          : st.rdsText[0]                         ? st.rdsText
                          : (st.rdsValid && st.rdsName[0])        ? st.rdsName
                          : (radio_fmname_lookup(st.freqKhz, fmImp, sizeof(fmImp)) ? fmImp
                          : radio_station_name((st.freqKhz / 100) * 100)); /* 50k 步进取整 100k 网格 */
        if (!show || !show[0])
        {
            if (st.searchMode == SM_PRESET)
            {
                int match = 0;
                if (st.presetIdx >= 1 && radio_get_preset(st.band, st.presetIdx) == st.freqKhz)
                    match = st.presetIdx;
                for (int p = 1; p <= RADIO_PRESET_N && match == 0; p++)
                {
                    uint32_t pf = radio_get_preset(st.band, p);
                    if (pf != 0 && pf == st.freqKhz) match = p;
                }
                if (match)
                {
                    /* 台名四级链（门户方案 §B）：用户名 > RDS > 内置表 > 电台N */
                    const char *un = radio_get_preset_name(st.band, match);
                    if (un[0])
                        show = un;
                    else
                    {
                        snprintf(fall, sizeof(fall), "电台%u", (unsigned)match);
                        show = fall;
                    }
                }
            }
        }
        if (!show) show = "";
        if (st.seeking && !st.seekAuto && !show[0])
        {
            /* §37：普通搜台空名频点显示扫频进度（数据源=seekDone/seekTotal 快照，
             * 官方分支 libSeekStep 逐拍发布 radioSeekSweepPos，自研随步递增）。有台名
             * 仍优先（§25.8 台名链保留；部分取代其「普通搜台不显示百分比」半句，
             * 用户 2026-10-15）。瀑布/选频暂停被信号页不透明覆盖层遮蔽，此分支不显
             * （互审 P2-6）。x=min(seekDone+1,seekTotal) 防自研收尾瞬态 x=y+1（P2-2） */
            snprintf(scan, sizeof(scan), "搜索中 · %u/%u 点",
                     (unsigned)(st.seekDone + 1 > st.seekTotal ? st.seekTotal : st.seekDone + 1),
                     (unsigned)st.seekTotal);
            show = scan;
        }
        }
        if (strcmp(show, s_lastRds) != 0 || (!st.seeking && st.freqKhz != s_lastShowFreq))
        {
            strncpy(s_lastRds, show, sizeof(s_lastRds) - 1);
            s_lastRds[sizeof(s_lastRds) - 1] = '\0';
            s_lastShowFreq = st.freqKhz;
            lv_label_set_text(rdsLbl, show);
            lv_anim_del(rdsLbl, rdsMarqueeCb); /* 换文本先停旧动画 */
            /* 宽度实测（随档位字体；短文本容器内静止居中，超宽右进左出循环） */
            lv_point_t sz;
            lv_text_get_size(&sz, show, uiFontBody(), 0, 0, 0, LV_TEXT_FLAG_EXPAND);
            if (sz.x <= RDS_CLIP_W)
            {
                lv_obj_set_width(rdsLbl, RDS_CLIP_W);
                /* 短文本静止居中（v2.14b 原行为；§30.9 徽章改独立 label，此处不再有分支） */
                lv_obj_set_x(rdsLbl, (RDS_CLIP_W - sz.x) / 2);
                lv_obj_update_layout(rdsLbl);
            }
            else
            {
                /* 右进左出单份循环（100px/s）：从容器右缘滑入、左缘滑出后重来 */
                lv_obj_set_width(rdsLbl, sz.x);
                lv_anim_t a;
                lv_anim_init(&a);
                lv_anim_set_var(&a, rdsLbl);
                lv_anim_set_exec_cb(&a, rdsMarqueeCb);
                lv_anim_set_values(&a, RDS_CLIP_W, -sz.x);
                lv_anim_set_time(&a, (uint32_t)(RDS_CLIP_W + sz.x) * 10);
                lv_anim_set_path_cb(&a, lv_anim_path_linear);
                lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
                lv_anim_start(&a);
            }
        }
    }
    if (st.rssi != s_lastRssi)
    {
        s_lastRssi = st.rssi;
        /* v2.11：RSSI → LED 点亮段数（绿） */
        int n = (int)((int32_t)LED_SEG_N * st.rssi / RSSI_MAX);
        if (n < 0) n = 0;
        if (n > LED_SEG_N) n = LED_SEG_N;
        ledSetCnt(rssiSeg, LED_RSSI_COL, s_ledRssiCnt, n);
        s_ledRssiCnt = n;
    }
    if (st.snr != s_lastSnr)
    {
        s_lastSnr = st.snr;
        /* v2.11：SNR → LED 点亮段数（黄） */
        int n = (int)((int32_t)LED_SEG_N * st.snr / SNR_MAX);
        if (n < 0) n = 0;
        if (n > LED_SEG_N) n = LED_SEG_N;
        ledSetCnt(snrSeg, LED_SNR_COL, s_ledSnrCnt, n);
        s_ledSnrCnt = n;
    }
    /* BW 值（按调制模式取表；签名缓存减重绘，v2.13——值域 0..0x36 与 0xFF 初值不撞车） */
    {
        uint8_t sig = (uint8_t)((st.mod << 4) | st.bwIdx);
        if (sig != s_lastBwSig)
        {
            int cnt = 0;
            const RadioBwOption *t = radioBwTable(st.mod, cnt);
            s_lastBwSig = sig;
            lv_label_set_text(infoLbl[2][1], (st.bwIdx < cnt) ? t[st.bwIdx].label : "AUTO");
        }
    }
    if (st.stepKhz != s_lastStep)
    {
        s_lastStep = st.stepKhz;
        lv_label_set_text_fmt(infoLbl[3][1], "%u",
                              (unsigned)(st.mod == MOD_FM ? st.stepKhz / 10 : st.stepKhz));
    }
    if (st.volume != s_lastVol)
    {
        s_lastVol = st.volume;
        lv_label_set_text_fmt(volLbl, "%u", st.volume);
        uiMenuValueRefresh();
    }
    { /* v2.7：带宽/增益/降噪/静噪/拍频/模式变化联动主菜单当前值行
       * 自由值方案 §3.4 P1-3：拆双签名——旧单 sig 位段装不下新字段（39 位>32），
       * 且旧 squelchIdx<<10 与 bfoHz<<12 位段重叠（既有隐患顺手消灭） */
        static uint32_t s_lastParamSig = 0xFFFFFFFF;
        static uint32_t s_lastParamSig2 = 0xFFFFFFFF;
        static uint32_t s_lastParamSig3 = 0xFFFFFFFF;
        static uint32_t s_lastParamSig4 = 0xFFFFFFFF;
        uint32_t sig = (uint32_t)st.mod | ((uint32_t)st.bwIdx << 2) |
                       ((uint32_t)(int16_t)st.bfoHz << 5);
        uint32_t sig3 = (uint32_t)(st.gainAgc ? 1 : 0) | ((uint32_t)st.gainVal << 1) |
                        ((uint32_t)st.denDb << 7) | ((uint32_t)st.squelchDb << 12);
        uint32_t sig2 = (uint32_t)st.searchMode | ((uint32_t)st.presetIdx << 3) |
                        ((uint32_t)st.presetVer << 8); /* 电台行值联动（v2.10）+§25 预置版本 */
        uint32_t sig4 = (uint32_t)st.seekThr[0] | ((uint32_t)st.seekThr[1] << 8) |
                        ((uint32_t)st.seekThr[2] << 16) | ((uint32_t)st.seekThr[3] << 24);
        /* sig4：搜台阈值四字段（弹窗值错位修复 §3——原三签名不含 seekThr，阈值改动不触发
         * 一级「阈值」概要行刷新；sig3 位段已满 17 位+阈值 4×7 放不下，独立第四签名） */
        if (sig != s_lastParamSig || sig2 != s_lastParamSig2 || sig3 != s_lastParamSig3 ||
            sig4 != s_lastParamSig4)
        {
            s_lastParamSig = sig;
            s_lastParamSig2 = sig2;
            s_lastParamSig3 = sig3;
            s_lastParamSig4 = sig4;
            uiMenuValueRefresh();
        }
    }
    /* 五段电池（标题栏方案 §C.3）：填充条/百分比文本退役；USB 悬浮并入充电形态
     * （battery_pct() 恒 100=五绿段+闪电）；组件内建签名脏检查，无需页面级缓存 */
    uiBattGaugeUpdate(&s_battGauge, uiBatteryPct(),
                      uiBatteryCharging() || uiBatteryOnUsb(), uiBatteryValid());
    bool stereo = st.stereo;
    if (stereo != s_lastStereo)
    {
        s_lastStereo = stereo;
        if (stereo) lv_obj_clear_flag(stereoIconObj, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(stereoIconObj, LV_OBJ_FLAG_HIDDEN);
    }
    /* 收藏心形（收藏功能补全 §3.2）：当前 band+freq 已收藏→顶部空带显示（方案B）。
     * O(32) 查询每拍无性能顾虑；签名变化才碰对象。toggle 后 ≤200ms 跟随 */
    {
        bool faved = favStoreHasRadio(st.band, st.freqKhz);
        if (faved != s_lastFaved)
        {
            s_lastFaved = faved;
            if (faved) lv_obj_clear_flag(favHeartLbl, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(favHeartLbl, LV_OBJ_FLAG_HIDDEN);
        }
    }
    bool mute = st.muted;
    if (mute != s_lastMute)
    {
        s_lastMute = mute;
        lv_label_set_text(volIconLbl, mute ? LV_SYMBOL_MUTE : LV_SYMBOL_VOLUME_MAX);
        /* §31-无声 S2：静音态图标深红（可视告警；音量块琥珀底，琥珀字会隐形——
         * v2 修正）。恢复常规黑，顶栏布局不动 */
        lv_obj_set_style_text_color(volIconLbl, lv_color_hex(mute ? UI_RED : uiHexBg()) /* 规则1a */, 0);
    }
    /* WiFi 三态（v2.23.197：判据全局口径；三态=灰块关/暗青+红「!」开未连/绿块已连。
     * v2.23.198 四版：自绘掩膜图标（图标色=块上 bg 色规则1a；衬底=块色）。
     * 缓存签名 state*8+level（互审 P1-2：在线强度可刷））*/
    {
        uint8_t ws = uiWifiStateGlobal();
        uint8_t wl = uiWifiLevelGlobal();
        uint8_t sig = (uint8_t)(ws * 8 + wl);
        if (sig != s_wifiState)
        {
            s_wifiState = sig;
            switch (ws)
            {
            case WIFI_ST_CONNECTED:
                lv_obj_set_style_bg_color(wifiBlk, lv_color_hex(UI_OK), 0);
                uiWifiIconDraw(wifiCv,
                               (wl >= 3) ? UIWIFI_SHAPE_T3 : (wl == 2) ? UIWIFI_SHAPE_T2 : UIWIFI_SHAPE_T1,
                               uiHexBg(), UI_OK);
                lv_obj_add_flag(wifiNumLbl, LV_OBJ_FLAG_HIDDEN);
                break;
            case WIFI_ST_DISCONNECTED:
                lv_obj_set_style_bg_color(wifiBlk, lv_color_hex(uiHexDataDim()), 0);
                uiWifiIconDraw(wifiCv, UIWIFI_SHAPE_FAN, uiHexBg(), uiHexDataDim());
                lv_label_set_text(wifiNumLbl, "!");
                lv_obj_set_style_text_color(wifiNumLbl, lv_color_hex(0xFFFFFF), 0);
                lv_obj_set_style_bg_color(wifiNumLbl, lv_color_hex(UI_RED), 0);
                lv_obj_clear_flag(wifiNumLbl, LV_OBJ_FLAG_HIDDEN);
                break;
            default: /* WIFI_ST_OFF：熄灭槽灰块（WIFI_ST_AP 分支保留为不可达死代码——
                        全局口径永不返回 AP，配网是独立整页；互审 P2-2）*/
                lv_obj_set_style_bg_color(wifiBlk, lv_color_hex(LED_OFF_COL), 0);
                uiWifiIconDraw(wifiCv, UIWIFI_SHAPE_OFF, uiHexBg(), LED_OFF_COL);
                lv_obj_add_flag(wifiNumLbl, LV_OBJ_FLAG_HIDDEN);
                break;
            }
        }
    }
}

/* ===== 20ms 节拍（BOOT 键轮询已下线 2026-10-23；仅保留轮盘停稳/回弹快检） ===== */
static void keyTimerCb(lv_timer_t *)
{
    uiWheelSettleTick(); /* §17.18 跟手改①：轮盘停稳快检（20ms 粒度；内部全守卫任意态安全） */
    uiSpringHoldTick();  /* §34.8：界外保持停拨 450ms 回弹快检（20ms 粒度，内部空转守卫） */
}

/* ===== 拨轮事件状态机（交互方案 v2 §2/§3.2 全表） ===== */
static void radioOnEvent(DialEvent ev, int8_t steps)
{
    RadioStatus st;
    radio_get_status(&st);
    int n = steps > 0 ? steps : (steps < 0 ? -steps : 1); /* 格数（快速旋转放大） */

    switch (ev)
    {
    case DIAL_UP:
    case DIAL_DOWN:
    case DIAL_HOLD_UP:
    case DIAL_HOLD_DOWN:
    {
        int dir = radioDirSign(ev, steps); /* 唯一方向翻译（方案 §0） */
        bool hold = (ev == DIAL_HOLD_UP || ev == DIAL_HOLD_DOWN);
        if (st.seeking && uiUst == UST_NORMAL)
        {
            radio_cmd_seek_cancel(); /* 扫描中：任意旋转=取消 */
            break;
        }
        switch (uiUst)
        {
        case UST_NORMAL:
            /* 弹窗模态（用户反馈 2026-10-11）：NORMAL 态音量弹窗显示中（按住旋转呼出，
             * s_adjOn）时，普通旋转（松开后拨动）此前穿透到 uiNormalRotate 调频——
             * 现 hold 与否一律归弹窗：弹窗活着只有弹窗响应，3s 超时/短按确认后恢复调频 */
            if (hold || s_adjOn)
            {
                uiAdjShow(ADJ_VOL); /* 重入安全：重置 3s 计时+刷新显示 */
                uiAdjValue(dir);
            }
            else
            {
                uiNormalRotate(dir, n);
            }
            break;
        case UST_MENU:
        case UST_SUB:
            uiMenuNavigate(dir * n);
            break;
        case UST_ADJUST:
            uiAdjValue(dir * n);
            break;
        case UST_BANDWHEEL:
            uiWheelMove(dir * n);
            break;
        case UST_BANDLIST: /* §17.22：点选提交制——旋转仅移焦点不落地 */
            uiBandListMove(dir * n);
            break;
        case UST_SIGNAL:
            if (!hold) uiSigRotate(dir, n); /* 瀑布=选频（进入/移动）/曲线=窗长；hold 忽略（F.3/E P2-5） */
            break;
        case UST_ETM:
            if (!hold) uiEtmRotate(dir, n); /* 结果页=移动选择（回绕）；进度层=无操作；hold 忽略 */
            break;
        }
        break;
    }
    case DIAL_CLICK:
        if (st.seeking && uiUst == UST_NORMAL)
        {
            radio_cmd_seek_cancel();
            break;
        }
        if (uiUst == UST_NORMAL && s_adjOn)
        {
            uiAdjConfirm(); /* 弹窗模态：短按=确认关闭（不切搜索模式） */
            break;
        }
        switch (uiUst)
        {
        case UST_NORMAL: uiCycleSearchMode(); break;
        case UST_MENU:
        case UST_SUB: uiMenuConfirm(); break;
        case UST_ADJUST: uiAdjConfirm(); break;
        case UST_BANDWHEEL: uiWheelClose(true); break;
        case UST_BANDLIST: uiBandListClose(true); break; /* §17.22：短按=落地焦点+关闭 */
        case UST_SIGNAL: uiSigClick(); break; /* 单击：瀑布=切档 W0-W3 / 曲线=切回瀑布（附录 F.3） */
        case UST_ETM: uiEtmClick(); break; /* 单击：进度=取消（等转场）/结果=直达或操作项（恢复方案 §4.2） */
        }
        break;
    case DIAL_DOUBLE_CLICK:
        if (st.seeking && uiUst == UST_NORMAL)
        {
            radio_cmd_seek_cancel(); /* 扫描中双击=取消 */
            break;
        }
        if (uiUst == UST_NORMAL && s_adjOn)
            break; /* 弹窗模态：双击忽略（防误开波段轮盘） */
        if (uiUst == UST_NORMAL)
            uiWheelOpen();
        else if (uiUst == UST_BANDWHEEL)
            uiWheelClose(false); /* 轮盘内双击=取消 */
        else if (uiUst == UST_BANDLIST)
            uiBandListClose(false); /* §17.22：列表内双击=取消 */
        else if (uiUst == UST_ETM)
            uiEtmRescanAct(); /* 键4双击=清空后重扫（2026-10-28 用户定案：新扫描清旧表；
                               * 仅结果态生效，进度态内部忽略） */
        /* 菜单/信号内双击=无操作（附录 G.1） */
        break;
    case DIAL_LONG_PRESS:
        if (st.seeking && uiUst == UST_NORMAL)
        {
            radio_cmd_seek_cancel(); /* 扫描中长按=取消+开菜单 */
            uiMenuOpen();
            break;
        }
        if (uiUst == UST_NORMAL && s_adjOn)
        {
            uiAdjConfirm(); /* 弹窗模态：长按=确认关闭（快速出口；再长按=开菜单） */
            break;
        }
        if (uiUst == UST_NORMAL)
            uiMenuOpen();
        else if (uiUst == UST_SIGNAL)
            uiSigClose(); /* 曲线页长按=返回（同按压） */
        else if (uiUst == UST_ETM)
            uiEtmLongPress(); /* 进度=取消+退层 / 结果=返回（恢复互审 P1-9） */
        else if (uiUst == UST_SUB && uiMenuLongPress())
            break; /* §25.6：电台列表长按=删除确认（已消费，不整层关闭） */
        else
            uiMenuCloseAll(); /* 任意层级长按=整层关闭（含轮盘/调整态） */
        break;
    case DIAL_PRESS_DOWN:
        s_tuneAccel.reset(); /* §33 P1-2：按压沿清连击——堵死"快拨→HOLD 音量→松开→续拨" <150ms 残留路径（按压=手离开调谐） */
        break;
    default:
        break;
    }
}

static void radioPageOnEvent(DialEvent ev, int8_t steps)
{
    radioOnEvent(ev, steps);
}

/* ===== 物理按键动作钩子（docs/物理按键与全场景绑定方案.md §9）
 * 返回 true=本页已处理；false=本页无此语义 → AppUI 走兜底/提示。
 * 模态总规则：菜单/二级态仅 KA_MENU=关菜单；调整弹窗/轮盘/信号工具/ETM 扫频态全忽略
 * （弹窗 3s 自动关/短按确认，轮盘双击拨轮即出，ETM 层只认拨轮——恢复互审 P2-13）。
 * seeking 中任何动作第一优先级=取消（对齐拨轮 RadioUI.cpp 语义），取消后本键不连做第二件事。 */
bool radioUiKeyAction(uint8_t act)
{
    RadioStatus st;
    radio_get_status(&st);

    switch (act)
    {
    case KA_FAV_ADD:
        if (uiUst != UST_NORMAL || st.seeking) return true;
        {
            FavAddResult r = favUiAddRadio(st.band, st.freqKhz);
            if (r == FAVA_OK) uiToast("已收藏当前频率");
            else if (r == FAVA_DUP) uiToast("已收藏过");
            else if (r == FAVA_FULL) uiToast("收藏已满");
        }
        return true;
    case KA_FAV_TOGGLE: /* 收藏/取消收藏当前（键1 长按出厂默认） */
        if (uiUst != UST_NORMAL || st.seeking) return true;
        if (favStoreHasRadio(st.band, st.freqKhz))
        {
            if (favStoreDelRadio(st.band, st.freqKhz)) uiToast("已取消收藏");
        }
        else
        {
            FavAddResult r = favUiAddRadio(st.band, st.freqKhz);
            if (r == FAVA_OK) uiToast("已收藏当前频率");
            else if (r == FAVA_DUP) uiToast("已收藏过");
            else if (r == FAVA_FULL) uiToast("收藏已满");
        }
        return true;
    case KA_PREV:
    case KA_NEXT:
        if (st.seeking && uiUst == UST_NORMAL) { radio_cmd_seek_cancel(); return true; }
        if (uiUst != UST_NORMAL || s_adjOn) return true;
        {
            int dir = (act == KA_NEXT) ? 1 : -1;
            if (st.searchMode == SM_PRESET)
                uiPresetMove(dir, 1); /* 存台模式=上/下一存台 */
            else
            {
                /* 手动/自动模式=频率单步（SM_AUTO 下旋转触发 seek，按键分工不同不冲突）；
                 * 固定单步+网格对齐，不带 TuneAccel（拨轮专属性） */
                uint32_t f = st.freqKhz;
                f = radioAlignDown(st.band, st.stepKhz,
                                   f + (dir > 0 ? (uint32_t)st.stepKhz : 0u - (uint32_t)st.stepKhz));
                radio_cmd_tune(st.band, f);
                uiHoldBump(st, dir, 1); /* §34.8 越界跟手保持语义与拨轮一致 */
            }
        }
        return true;
    case KA_SEEK_UP:
    case KA_SEEK_DN:
        if (st.seeking && uiUst == UST_NORMAL) { radio_cmd_seek_cancel(); return true; }
        if (uiUst != UST_NORMAL || s_adjOn) return true;
        /* 长按=自动搜台：忽略当前模式，先切 AUTO 再起扫（UI 状态与实际行为一致） */
        if (st.searchMode != SM_AUTO) radio_cmd_search_mode(SM_AUTO);
        radio_cmd_seek(act == KA_SEEK_UP);
        return true;
    case KA_SEARCH_MODE: /* 切换搜索模式（手动↔存台↔自动） */
        if (st.seeking && uiUst == UST_NORMAL) { radio_cmd_seek_cancel(); return true; }
        if (uiUst != UST_NORMAL || s_adjOn) return true;
        uiCycleSearchMode();
        return true;
    case KA_MENU:
        if (st.seeking && uiUst == UST_NORMAL)
        {
            radio_cmd_seek_cancel(); /* 扫描中=取消+开菜单（照拨轮长按先例） */
            uiMenuOpen();
            return true;
        }
        if (uiUst == UST_MENU || uiUst == UST_SUB) { uiMenuCloseAll(); return true; } /* 再按关菜单 */
        if (uiUst == UST_NORMAL && !s_adjOn) uiMenuOpen();
        return true;
    case KA_PAGE_SWAP:
        if (uiUst != UST_NORMAL || s_adjOn || st.seeking) return true;
        uiSimpleToggle(); /* 简约↔完整（NVS disp/simple，与菜单「界面」完全同路） */
        return true;
    default:
        return false; /* 其余动作本页无语义（回 AppUI 兜底） */
    }
}

/* ===== 页面创建 ===== */
static void radioDeleteCb(lv_event_t *e); /* 前置：create 内注册 LV_EVENT_DELETE */
static void radioCreate(lv_obj_t *scr)
{
#ifdef ARDUINO
    LOG_PRINTF("[RADIO] create scr=%p\n", scr);
#else
    (void)scr;
    DBG("[dbg] radioCreate enter");
#endif
    lv_obj_t *s = scr;
    lv_obj_set_style_bg_color(s, lv_color_hex(uiHexBg()), 0);
    lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_event_cb(s, radioDeleteCb, LV_EVENT_DELETE, NULL); /* 删页清定时器（重进页面防泄漏） */

    s_pageGen = radio_cmd_page_enter();
    /* §7.25：先 cast_arb_take 再停网收——让 DLNA 在 ext 还在时走 STOP（GENA 通知
     * 手机端），并把 AirPlay RTSP client 主动 drop（手机显示断开）；顺序反了会因
     * ext 已结束/AP client 旗已清而跳过拆会话。 */
    cast_arb_take(CAST_OWNER_RADIO); /* owner 登记+踢推送会话（AP abort+drop / DL STOP；
                                      * §8 互斥矩阵 RADIO 行——推送在播时进收音机页=用户明确意图） */
    netradio_cmd_stop(); /* v2.16§18.2 互斥反向：进收音机页终结网收（含后台）；无损协议（stopWant 原子标志先行），丢包由网收主循环兜底收尾 */
    /* 2026-11-05：hook 清行删除（hook 链随 NET 项退役） */

    /* 音量真源读同步（方案 §3.7.1 演进，分源方案 §3.2）：独立模式取收音机槽（互不对齐），
     * 统一模式=gvol（网络收音机调过音后，回收音机页对齐全局值）。
     * 一条队列命令即完成（radio 任务内 s_volume=槽值并映射落芯片） */
    radio_cmd_volume(volmap_get_radio());

    /* --- 顶栏：一排实心圆角块（黑字），边距 2px / 间隙 2px --- */
    for (int i = 0; i < 2; i++)
    {
        bandGrp[i] = lv_obj_create(s);
        lv_obj_set_size(bandGrp[i], i == 0 ? 44 : 38, 22);
        lv_obj_set_pos(bandGrp[i], i == 0 ? 2 : 48, 2);
        lv_obj_set_style_radius(bandGrp[i], 3, 0);
        lv_obj_set_style_pad_all(bandGrp[i], 0, 0);
        lv_obj_clear_flag(bandGrp[i], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_border_width(bandGrp[i], 0, 0);
        lv_obj_set_style_bg_color(bandGrp[i], lv_color_hex(i == 0 ? UI_WARN : uiHexData()), 0);
        lv_obj_set_style_bg_opa(bandGrp[i], LV_OPA_COVER, 0);
        bandGrpLbl[i] = lv_label_create(bandGrp[i]);
        lv_obj_set_style_text_font(bandGrpLbl[i], &lv_font_montserrat_16, 0);
        /* 0 号块=UI_WARN 状态黄底：规则 1a 限定（黄不作文字底）→字恒深；其余块=data 底→bg 白字 */
        lv_obj_set_style_text_color(bandGrpLbl[i],
                                    lv_color_hex(i == 0 ? UI_ON_WARN : uiHexBg()), 0);
        lv_obj_center(bandGrpLbl[i]);
    }
    /* 首帧防御（互审 P1-2）：按当前波段置简写，防非 VHF 波段进页首帧闪 "VHF" */
    {
        RadioStatus st0;
        radio_get_status(&st0);
        static const char *MODN0[MOD_COUNT] = {"FM", "AM", "LSB", "USB"};
        lv_label_set_text(bandGrpLbl[0], RADIO_BANDS[st0.band].name);
        lv_label_set_text(bandGrpLbl[1], MODN0[st0.mod % MOD_COUNT]);
    }

    /* 模式图标（三态+旗；v2.14 扫描中常显不闪烁） */
    uiModeIconObj = lv_obj_create(s);
    lv_obj_set_size(uiModeIconObj, 30, 22);
    lv_obj_set_pos(uiModeIconObj, 88, 2);
    lv_obj_set_style_bg_color(uiModeIconObj, lv_color_hex(uiHexData()), 0);
    lv_obj_set_style_bg_opa(uiModeIconObj, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(uiModeIconObj, 3, 0);
    lv_obj_set_style_border_width(uiModeIconObj, 0, 0);
    lv_obj_set_style_pad_all(uiModeIconObj, 0, 0);
    lv_obj_remove_flag(uiModeIconObj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(uiModeIconObj, modeIconDrawCb, LV_EVENT_DRAW_MAIN, NULL);

    /* 右四件（时钟/WiFi/音量/电池）：P1-5 顶栏合并，共享构建 UiTheme/UiTopbar（几何=本页校准值） */
    UiTopbar tb;
    uiThemeTopbarRight(s, &tb);
    clockBlk = tb.clock;
    clockLbl = lv_obj_get_child(clockBlk, 0);
    wifiBlk = tb.wifi;
    wifiCv = tb.wifiIcon; /* 自绘图标 canvas（UiTopbar 创建，初始=关态） */
    wifiNumLbl = tb.wifiNum;
    volIconLbl = tb.volIcon;
    volLbl = tb.volVal;
    s_battGauge = tb.battGauge; /* 值拷贝（结构体纯 lv_obj_t* 集合） */
    s_wifiState = 0xFF;
    s_lastFaved = false; /* 心形签名复位（对象创建即隐；跨页重进签名陈旧防呆，收藏功能补全 §3.2） */

    /* --- 主区：大频率（自绘七段码） --- */
#if RADIOUI_FREQ_LABEL
    freqObj = lv_label_create(s);
    lv_obj_set_style_text_font(freqObj, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(freqObj, lv_color_hex(uiHexWinFg()), 0);
    lv_obj_set_pos(freqObj, FREQ_X, FREQ_Y);
    lv_label_set_text(freqObj, "---");
#else
    freqObj = lv_obj_create(s);
    lv_obj_set_size(freqObj, 210, SEG_H);
    lv_obj_set_pos(freqObj, FREQ_X, FREQ_Y);
    lv_obj_set_style_bg_opa(freqObj, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(freqObj, 0, 0);
    lv_obj_set_style_pad_all(freqObj, 0, 0);
    lv_obj_remove_flag(freqObj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(freqObj, freqDrawCb, LV_EVENT_DRAW_MAIN, NULL);
#endif
    /* v2.17b：数码风格频率 label（候选字体表 segFontById，菜单/场景切换）；
     * 与经典自绘段码互斥显隐，偏好 NVS "disp/freqfont" 记忆 */
    freqFontLbl = lv_label_create(s);
    lv_obj_set_style_text_color(freqFontLbl, lv_color_hex(uiHexWinFg()), 0);
    lv_obj_set_pos(freqFontLbl, 32, 45);
    lv_label_set_text(freqFontLbl, "---");
    lv_obj_add_flag(freqFontLbl, LV_OBJ_FLAG_HIDDEN);
    freqUnitLbl = lv_label_create(s);
    lv_obj_set_style_text_font(freqUnitLbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(freqUnitLbl, lv_color_hex(uiHexDataHi()), 0);
    lv_obj_set_pos(freqUnitLbl, 178, 84);
    lv_label_set_text(freqUnitLbl, "MHz");

    stereoIconObj = lv_image_create(s);
    lv_image_set_src(stereoIconObj, stereoTintedSrc());
    lv_obj_set_pos(stereoIconObj, 181, 52);
    lv_obj_add_flag(stereoIconObj, LV_OBJ_FLAG_HIDDEN);

    /* 收藏心形（收藏功能补全+三轮优化）：SNR 行左侧、与 SNR 行上下居中
     * （infoPanel x240 起，SNR 行=panel y0=屏 y37..55；用户 2026-10-18 定案。
     * 方案A（频率组旁）因 FM≥100.00 时心形右缘压信息块 8px 被否，方案文档 §3.1） */
    favHeartLbl = lv_label_create(s);
    lv_obj_set_style_text_font(favHeartLbl, &font_heart_18, 0);
    lv_obj_set_style_text_color(favHeartLbl, lv_color_hex(uiHexBrand()), 0);
    lv_obj_set_pos(favHeartLbl, 218, 37);
    lv_label_set_text(favHeartLbl, "\xEF\x80\x84");
    lv_obj_add_flag(favHeartLbl, LV_OBJ_FLAG_HIDDEN);

    /* RDS 信息条（v2.14b）：裁剪容器限制在左侧可用区 x2..238（右缘<信息块左缘 240），
     * 短文本静止居中，超宽右进左出循环滚动。大字档（字体大小方案 §4.3#3）：条高 26、
     * y=118-13=105（上余 freqUnitLbl 底 102 有 3px、下余指针三角顶 133 有 2px——
     * §34.9 三角移条带上方后刻度区视觉顶=三角 133，带顶 139 之下才是带内元素），
     * cn_24 行盒 25 在 26 高条内 label y=0；标准档几何原样（20/108/y2） */
    rdsClip = lv_obj_create(s);
    lv_obj_remove_style_all(rdsClip); /* 纯裁剪容器：无底无边无内衬 */
    if (uiFontBig())
    {
        lv_obj_set_size(rdsClip, RDS_CLIP_W, 26);
        lv_obj_set_pos(rdsClip, 2, 105);
    }
    else
    {
        lv_obj_set_size(rdsClip, RDS_CLIP_W, 20);
        lv_obj_set_pos(rdsClip, 2, 108);
    }
    lv_obj_clear_flag(rdsClip, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(rdsClip, LV_SCROLLBAR_MODE_OFF);
    rdsLbl = lv_label_create(rdsClip);
    lv_obj_set_style_text_font(rdsLbl, uiFontBody(), 0);
    lv_obj_set_style_text_color(rdsLbl, lv_color_hex(uiHexData()), 0);
    lv_obj_set_y(rdsLbl, uiFontBig() ? 0 : 1); /* 标准档 16px 行盒 19：y=1 在 20 高容器内不裁下降部（原 14px 用 2） */
    lv_label_set_text(rdsLbl, "");

    /* §30.9 徽章 label（独立于 rdsLbl，与之共存；后建= z 上层，黑底遮住穿行的
     * 跑马灯文字）。y 随档位同 rdsLbl 式（标准档 +2 垂直居中/大字档 0）；
     * 创建即隐藏（首拍按签名定夺，防首帧空黑盒） */
    rdsBadgeLbl = lv_label_create(rdsClip);
    lv_obj_set_style_text_font(rdsBadgeLbl, uiFontBody(), 0);
    lv_obj_set_style_text_color(rdsBadgeLbl, lv_color_hex(uiHexData()), 0);
    lv_obj_set_style_bg_color(rdsBadgeLbl, lv_color_hex(uiHexBg()), 0);
    lv_obj_set_style_bg_opa(rdsBadgeLbl, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(rdsBadgeLbl, 0, 0);
    lv_obj_set_style_radius(rdsBadgeLbl, 0, 0);
    lv_obj_set_y(rdsBadgeLbl, uiFontBig() ? 0 : 1);
    lv_label_set_text(rdsBadgeLbl, "");
    lv_obj_add_flag(rdsBadgeLbl, LV_OBJ_FLAG_HIDDEN);

    /* --- 右侧信息块 ×4 --- */
    static lv_obj_t *infoPanel;
    infoPanel = lv_obj_create(s);
    lv_obj_set_size(infoPanel, 72, 90); /* v2.13：+4 容纳 BW/ST 值块（LED 行右移 4 保屏位，右缘对齐） */
    lv_obj_align(infoPanel, LV_ALIGN_TOP_RIGHT, -8, 37); /* v2.17b：垂直居中——组高 90，顶栏底≈25/刻度带顶 139（§34.9 后其上 133..138 为带外三角）的中点=82，组顶 42→37 */
    lv_obj_set_style_bg_opa(infoPanel, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(infoPanel, 0, 0);
    lv_obj_set_style_pad_all(infoPanel, 0, 0);
    lv_obj_clear_flag(infoPanel, LV_OBJ_FLAG_SCROLLABLE);
    infoRow[0] = makeLedRow(infoPanel, 0, snrSeg, LED_SNR_COL);  /* SNR LED 条（黄） */
    infoRow[1] = makeLedRow(infoPanel, 24, rssiSeg, LED_RSSI_COL); /* RSSI LED 条（绿） */
    infoRow[2] = makeTagRow(infoPanel, 48, "BW"); /* v2.13：数码管样式（取代 v2.8 反馈 4 中文标签） */
    infoRow[3] = makeTagRow(infoPanel, 72, "ST");
    infoLbl[2][0] = lv_obj_get_child(infoRow[2], 0);
    infoLbl[2][1] = lv_obj_get_child(lv_obj_get_child(infoRow[2], 1), 0); /* 值块内文本（v2.13） */
    infoLbl[3][0] = lv_obj_get_child(infoRow[3], 0);
    infoLbl[3][1] = lv_obj_get_child(lv_obj_get_child(infoRow[3], 1), 0);
    lv_label_set_text(infoLbl[2][1], "AUTO");

    /* --- 刻度尺 --- */
    scaleObj = lv_obj_create(s);
    lv_obj_set_size(scaleObj, 320, 37); /* §34.9 加高 6px=指针三角移条带上方（底对齐，条带仍 31 行 @baseY-30） */
    lv_obj_align(scaleObj, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_opa(scaleObj, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(scaleObj, 0, 0);
    lv_obj_set_style_pad_all(scaleObj, 0, 0);
    lv_obj_remove_flag(scaleObj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(scaleObj, scaleDrawCb, LV_EVENT_DRAW_MAIN, NULL);

    /* --- 芯片未就绪提示（顶栏与频率数字之间的空带 y24..46，v2.13 前原 y40 会压数字顶） --- */
    notReadyLbl = lv_label_create(s);
    lv_obj_set_style_text_font(notReadyLbl, uiFontBody(), 0);
    lv_obj_set_style_text_color(notReadyLbl, lv_color_hex(uiHexBrandMute()), 0);
    lv_label_set_text(notReadyLbl, "芯片未就绪");
    lv_obj_align(notReadyLbl, LV_ALIGN_TOP_MID, 0, 27);
    if (radio_ready()) lv_obj_add_flag(notReadyLbl, LV_OBJ_FLAG_HIDDEN);

    /* --- §31 简约播放页覆盖层（建于菜单前=菜单/轮盘/调整/toast 均在其上） --- */
    simplePanel = lv_obj_create(s);
    lv_obj_set_size(simplePanel, 320, 170);
    lv_obj_set_pos(simplePanel, 0, 0);
    lv_obj_set_style_bg_color(simplePanel, lv_color_hex(uiHexWinBg()), 0); /* 简约页=整页 LCD 窗（win 槽随肤） */
    lv_obj_set_style_bg_opa(simplePanel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(simplePanel, 0, 0);
    lv_obj_set_style_radius(simplePanel, 0, 0);
    lv_obj_set_style_pad_all(simplePanel, 0, 0);
    lv_obj_clear_flag(simplePanel, LV_OBJ_FLAG_SCROLLABLE);
    simpleFreqLbl = lv_label_create(simplePanel);
    lv_obj_set_style_text_font(simpleFreqLbl, &font_seg_7seg, 0); /* 用户定稿数码风 71px（scale 放大见 SIMPLE_FREQ_ZOOM） */
    lv_obj_set_style_text_color(simpleFreqLbl, lv_color_hex(uiHexWinFg()), 0);
    lv_obj_set_style_transform_scale(simpleFreqLbl, SIMPLE_FREQ_ZOOM, 0);
    lv_label_set_text(simpleFreqLbl, "---");
    simpleStereoObj = lv_image_create(simplePanel); /* 立体声图标（主界面同款 30×20） */
    lv_image_set_src(simpleStereoObj, stereoTintedSrc());
    lv_obj_add_flag(simpleStereoObj, LV_OBJ_FLAG_HIDDEN);
    simpleUnitLbl = lv_label_create(simplePanel);
    lv_obj_set_style_text_font(simpleUnitLbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(simpleUnitLbl, lv_color_hex(uiHexDataHi()), 0);
    lv_label_set_text(simpleUnitLbl, "MHz");
    simpleNameLbl = lv_label_create(simplePanel);
    lv_obj_set_style_text_font(simpleNameLbl, uiFontBody(), 0); /* 用户反馈：cn_24 喧宾夺主→小字让位频率主视觉（标准档 16） */
    lv_obj_set_style_text_color(simpleNameLbl, lv_color_hex(uiHexData()), 0);
    lv_obj_align(simpleNameLbl, LV_ALIGN_TOP_MID, 0, 130);
    simpleFavLbl = lv_label_create(simplePanel); /* 收藏心形：右上角（收藏功能补全 §3.1） */
    lv_obj_set_style_text_font(simpleFavLbl, &font_heart_18, 0);
    lv_obj_set_style_text_color(simpleFavLbl, lv_color_hex(uiHexBrand()), 0);
    lv_obj_set_pos(simpleFavLbl, 292, 8);
    lv_label_set_text(simpleFavLbl, "\xEF\x80\x84");
    lv_obj_add_flag(simpleFavLbl, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(simpleNameLbl, "");
    lv_obj_add_flag(simplePanel, LV_OBJ_FLAG_HIDDEN);
    uiSimpleApply(); /* §31：按 NVS 偏好决定初始态（开机恢复） */

    /* --- 菜单 / 轮盘 / 调整弹窗 / 提示浮层（toast 最后建保证在最顶层） --- */
    uiMenuPanelCreate(s);
    /* 轮盘层改为呼出时动态创建（uiWheelOpenAt），不再预建 */

    /* 调整弹窗：白底黑字居中（用户指定样式；音量/亮度/拍频共用） */
    uiAdjPanel = lv_obj_create(s);
    lv_obj_add_event_cb(uiAdjPanel, adjPanelDeleteCb, LV_EVENT_DELETE, NULL); /* 屏删同步清指针（悬空卫生，见回调处注释） */
    lv_obj_set_size(uiAdjPanel, 140, 76);
    lv_obj_align(uiAdjPanel, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(uiAdjPanel, lv_color_hex(uiHexPanel()), 0); /* P1：暗底（方案 §4.2 弹窗统一） */
    lv_obj_set_style_bg_opa(uiAdjPanel, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(uiAdjPanel, UI_RADIUS_PANEL, 0);
    lv_obj_set_style_border_color(uiAdjPanel, lv_color_hex(uiHexBrandDim()), 0); /* P1：暗金 1px 边 */
    lv_obj_set_style_border_width(uiAdjPanel, 1, 0);
    lv_obj_set_style_pad_all(uiAdjPanel, 6, 0);
    lv_obj_clear_flag(uiAdjPanel, LV_OBJ_FLAG_SCROLLABLE);
    adjTag = lv_label_create(uiAdjPanel);
    lv_obj_set_style_text_font(adjTag, uiFontSmall(), 0); /* tag 恒小号：值是 m48 大数字，层级分明（用户定四轮） */
    lv_obj_set_style_text_color(adjTag, lv_color_hex(uiHexFg2()), 0);
    lv_obj_align(adjTag, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_label_set_text(adjTag, "音量");
    adjBig = lv_label_create(uiAdjPanel);
    lv_obj_set_style_text_font(adjBig, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(adjBig, lv_color_hex(uiHexBrand()), 0); /* P1：数值品牌金（方案 §4.2） */
    lv_obj_align(adjBig, LV_ALIGN_TOP_MID, 22, 0); /* v2.7：数字居中于标签右侧空间（原贴右缘太偏） */
    lv_label_set_text(adjBig, "0");
    adjBarBg = lv_obj_create(uiAdjPanel);
    lv_obj_set_size(adjBarBg, 128, 8);
    lv_obj_align(adjBarBg, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(adjBarBg, lv_color_hex(uiHexPanelHi()), 0);
    lv_obj_set_style_bg_opa(adjBarBg, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(adjBarBg, 4, 0);
    lv_obj_set_style_border_width(adjBarBg, 0, 0);
    lv_obj_set_style_pad_all(adjBarBg, 0, 0);
    lv_obj_clear_flag(adjBarBg, LV_OBJ_FLAG_SCROLLABLE);
    adjBar = lv_obj_create(adjBarBg);
    lv_obj_set_size(adjBar, 0, 8);
    lv_obj_set_pos(adjBar, 0, 0);
    lv_obj_set_style_bg_color(adjBar, lv_color_hex(uiHexBrand()), 0); /* P1：进度填充=品牌金 */
    lv_obj_set_style_bg_opa(adjBar, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(adjBar, 4, 0);
    lv_obj_set_style_border_width(adjBar, 0, 0);
    lv_obj_set_style_pad_all(adjBar, 0, 0);
    lv_obj_clear_flag(adjBar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(uiAdjPanel, LV_OBJ_FLAG_HIDDEN);

    /* 提示浮层（最顶层）。大字档：字体 cn_24 且面板加宽 300（150 装不下"搜台完成 发现 12 台"
     * cn_24=228px；字体大小方案 §4.3#3），条高 26→32 容纳 25 行盒。标准档 16px：150→200、
     * 26→28（最长「未发现新台 已切列表」168px，方案 §3.3 定案） */
    toastPanel = lv_obj_create(s);
    lv_obj_add_event_cb(toastPanel, toastPanelDeleteCb, LV_EVENT_DELETE, NULL); /* 屏删同步清指针（悬空卫生） */
    if (uiFontBig())
        lv_obj_set_size(toastPanel, 300, 32);
    else
        lv_obj_set_size(toastPanel, 200, 28);
    lv_obj_align(toastPanel, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(toastPanel, lv_color_hex(uiHexPanelHi()), 0);
    lv_obj_set_style_bg_opa(toastPanel, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(toastPanel, 6, 0);
    lv_obj_set_style_border_width(toastPanel, 0, 0);
    lv_obj_set_style_pad_all(toastPanel, 0, 0);
    lv_obj_clear_flag(toastPanel, LV_OBJ_FLAG_SCROLLABLE);
    toastLbl = lv_label_create(toastPanel);
    lv_obj_set_style_text_font(toastLbl, uiFontBody(), 0);
    lv_obj_set_style_text_color(toastLbl, lv_color_hex(uiHexFg()), 0);
    lv_obj_center(toastLbl);
    lv_label_set_text(toastLbl, "");
    lv_obj_add_flag(toastPanel, LV_OBJ_FLAG_HIDDEN);

    /* --- 定时器与按键 --- */
    s_radioPageAlive = true;
    s_refreshTimer = lv_timer_create(refreshTimerCb, 200, NULL);
    s_keyTimer = lv_timer_create(keyTimerCb, 20, NULL);

    /* 首刷缓存复位 */
    s_lastFreq = 0;
    s_lastBand = 0xFF;
    s_lastMod = 0xFF;
    s_lastRds[0] = '\0';
    s_lastClock[0] = '\0';
    s_lastRssi = -1;
    s_lastSnr = -1;
    s_ledSnrCnt = 0; /* v2.15b：LED 点亮计数随新控件归零（static 跨页幽灵存活——
                      * 重进页面后增量更新建立在冻结基线上，出现高位亮低位不亮） */
    s_ledRssiCnt = 0;
    s_lastVol = 0xFF;
    s_lastStep = 0xFF;
    s_lastBwSig = 0xFF;
    s_lastMute = false;
    s_lastStereo = false;
    s_modeIcon = 0xFF;
    s_badgeSigValid = false; /* §30.9：徽章签名哨兵复位（防跨页幽灵——重进页后永不再刷） */
    if (uiBandListIsOpen())
        uiBandListClose(false); /* §17.22：列表不跨页（go_watch 应已收盘）——防御性兜收防死态 */
    if (!uiWheelIsOpen())
        uiUst = UST_NORMAL; /* §17.9：带盘跳入（§17.2-B）保持 UST_BANDWHEEL——盘活着事件必须路由轮盘；常规进页才重置 */
    s_toastAt = 0;
    s_toastOn = false;
    s_adjAt = 0;
    s_adjOn = false;
    {
        RadioStatus st0;
        radio_get_status(&st0);
        s_scaleDispKhz = st0.freqKhz; /* 首刷防滚动（进页直接落位） */
        s_scaleWinKhz = st0.freqKhz;
        s_animFx = uiAnimFx(); /* 效果设置恢复（v2.12） */
        simpleRefresh(st0); /* §31 首帧布局（互审 P1-3：否则 "---"/MHz 叠左上角最长 200ms） */
    }
    strcpy(s_freqStr, "---");
    uiFreqFontApply(); /* v2.17b：按 NVS 偏好应用频率大字风格 */
    DBG("[dbg] create end");
}

/* ===== 页面删除 ===== */
static void radioDeleteCb(lv_event_t *e)
{
    (void)e;
    s_radioPageAlive = false; /* 页面销毁：模式图标等控件随之失效 */

    if (s_refreshTimer) { lv_timer_del(s_refreshTimer); s_refreshTimer = NULL; }
    if (s_keyTimer) { lv_timer_del(s_keyTimer); s_keyTimer = NULL; }
    lv_anim_del(&s_scaleAnimSentinel, scaleAnimCb); /* 刻度尺动画清理（v2.9） */
    uiToolsOnPageDelete(); /* 信号工具层随屏删除，指针/状态兜底清（防悬空 double-del） */
    volmap_flush(); /* 音量真源离页落盘（方案 §3.7.1，互审 P2-8） */
    radio_cmd_page_leave(s_pageGen);
}

/* ===== 串口自测（端到端状态机验证，main.cpp 'S' 触发；v2 用例） ===== */
static int ST_PASS = 0, ST_FAIL = 0;
#ifdef ARDUINO
#define ST_CHECK(desc, cond) do { \
    if (cond) { ST_PASS++; LOG_PRINTF("[SELFTEST] PASS %s\n", desc); } \
    else       { ST_FAIL++; LOG_PRINTF("[SELFTEST] FAIL %s\n", desc); } \
} while (0)
#else
#define ST_CHECK(desc, cond) do { \
    if (cond) { ST_PASS++; LOG_CPRINTF("[SELFTEST] PASS %s\n", desc); } \
    else       { ST_FAIL++; LOG_CPRINTF("[SELFTEST] FAIL %s\n", desc); } \
} while (0)
#endif

void radioui_run_selftest(void);
void radioui_run_selftest(void)
{
#ifdef ARDUINO
    LOG_PRINTLN("[SELFTEST] === start ===");
#else
    LOG_CPRINTF("[SELFTEST] === start ===\n");
#endif
    RadioStatus st;

    /* 0. 初始态 */
    ST_CHECK("初始 NORMAL 态", uiUst == UST_NORMAL);

    /* 1. HOLD_UP（按住向下拨）= 音量增加（方向唯一口径） */
    radio_get_status(&st);
    uint8_t v0 = st.volume;
    radioOnEvent(DIAL_HOLD_UP, 1);
    radio_get_status(&st);
    ST_CHECK("HOLD_UP 音量+1", st.volume == (uint8_t)(v0 + 1));
    radioOnEvent(DIAL_HOLD_DOWN, 1);
    radio_get_status(&st);
    ST_CHECK("HOLD_DOWN 音量-1", st.volume == v0);

    /* 2. 短按循环搜索模式 + 图标联动 */
    radio_get_status(&st);
    uint8_t sm0 = st.searchMode;
    radioOnEvent(DIAL_CLICK, 0);
    radio_get_status(&st);
    ST_CHECK("短按切模式", st.searchMode == (uint8_t)((sm0 + 1) % SM_COUNT));
    ST_CHECK("图标联动非旗态", s_modeIcon == iconOfMode(st.searchMode)); /* v2.1 实现：AUTO→1/MANUAL→0 */
    radioOnEvent(DIAL_CLICK, 0);
    radioOnEvent(DIAL_CLICK, 0);
    radio_get_status(&st);
    ST_CHECK("短按三循环回原", st.searchMode == sm0);

    /* 3. 双击开轮盘 → 旋转 → 短按关闭 */
    radioOnEvent(DIAL_DOUBLE_CLICK, 0);
    ST_CHECK("双击开轮盘", uiUst == UST_BANDWHEEL);
    radioOnEvent(DIAL_UP, 1);
    radioOnEvent(DIAL_CLICK, 0);
    ST_CHECK("轮盘短按关闭回 NORMAL", uiUst == UST_NORMAL);

    /* 4. 长按菜单 → 确认音量进调整态 → 旋转 → 退出
     * （菜单 21 项（ETM 恢复）后两次 DOWN 0→末项→0 回到音量仍是回绕式，格数无关；信号工具方案 G.1） */
    radioOnEvent(DIAL_LONG_PRESS, 0);
    ST_CHECK("长按开菜单", uiUst == UST_MENU);
    radioOnEvent(DIAL_DOWN, 1); /* 0 → 末项（回绕） */
    radioOnEvent(DIAL_DOWN, 1); /* 末项 → 0（音量） */
    radioOnEvent(DIAL_CLICK, 0);
    ST_CHECK("确认音量进调整态", uiUst == UST_ADJUST);
    radioOnEvent(DIAL_UP, 1);
    radioOnEvent(DIAL_CLICK, 0);
    ST_CHECK("调整态短按回菜单", uiUst == UST_MENU);
    radioOnEvent(DIAL_LONG_PRESS, 0);
    ST_CHECK("长按整层关菜单", uiUst == UST_NORMAL);

    /* 5. 轮盘取消路径 */
    radioOnEvent(DIAL_DOUBLE_CLICK, 0);
    radioOnEvent(DIAL_DOUBLE_CLICK, 0);
    ST_CHECK("轮盘双击取消", uiUst == UST_NORMAL);

    ST_CHECK("结束回 NORMAL", uiUst == UST_NORMAL);
#ifdef ARDUINO
    LOG_PRINTF("[SELFTEST] === done: %d PASS / %d FAIL ===\n", ST_PASS, ST_FAIL);
#else
    LOG_CPRINTF("[SELFTEST] === done: %d PASS / %d FAIL ===\n", ST_PASS, ST_FAIL);
#endif
}

/* 按键上下文（页+模式）：轮盘/列表 overlay 优先 → 收音机三模式 */
static uint8_t radioUiCtxMode(void)
{
    if (uiWheelIsOpen() || uiBandListIsOpen()) return CTX_WHEEL;
    RadioStatus st;
    radio_get_status(&st);
    if (st.searchMode == SM_PRESET) return CTX_RADIO_PRESET;
    if (st.searchMode == SM_AUTO) return CTX_RADIO_AUTO;
    return CTX_RADIO_MANUAL;
}

/* 原始键直通（AppPage.keyRaw；矩阵解析之前）：ETM 层键2=清空/键3=重扫固定语义
 * （2026-10-28 用户定案；键4=拨轮走 DialEvent 链不进此钩子） */
static bool radioUiKeyRaw(uint8_t key, uint8_t gesture)
{
    return uiEtmKeyTake(key, gesture);
}

const AppPage radioPage = {radioCreate, radioPageOnEvent, radioUiKeyAction, CTX_RADIO_MANUAL, radioUiCtxMode, 0, radioUiKeyRaw};

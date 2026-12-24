/**
 * @file MainMenu.cpp
 * @brief 菜单首页：横向轮盘菜单（参考 lx_knob《菜单导航规范》实现）
 *
 * 规范要点（320×170 横屏适配）：
 *   - 横向排列：中央聚焦项（大图标+标题）+ 两侧翼 + 两侧外半露，5 项全环可见；
 *   - 同轴补间：单 lv_anim 每帧同时驱动全部按钮 x/宽插值——新聚焦项从侧翼槽
 *     滑入中心逐步放大、旧聚焦逐步缩小滑出（图标 48px 固定 + transform 连续缩放）；
 *   - 节奏：静止起步 300ms ease_in_out；连转（上一场启动 <300ms）ease_out 跟手；
 *   - 动画值全部自持（s_cur_*），不读布局引擎。
 * 交互：顺时针=下一个（从右滑入）、逆时针=上一个、按住旋转=快速移动、短按=进入。
 */
#include "MainMenu.h"
#include "HwKeys.h"   /* 按键上下文（CTX_*，docs/物理按键与全场景绑定方案.md） */
#include "UiTheme.h"
#include "UiBattGauge.h" /* 五段电池组件（标题栏方案 §C.2） */
#include "Battery.h"
#include "RadioUI.h"
#include "RadioUiHw.h"
#include "NetRadioUI.h"
#include "ClockUI.h" /* v1.4 时钟独立入口 */
#include "WeatherUI.h"
#include "SettingsUI.h" /* 设置页（v2：Wi-Fi 配置入口，docs/WiFi配网方案.md §8.3） */
#include "FavUI.h"      /* 收藏列表页（v1.5 主菜单「收藏」入口，物理按键与收藏方案 D3） */
#include "CastUI.h"     /* 音频推送统一播放页（两旧入口合并；音频推送终极形态方案.md §5） */
#include "WebDavUI.h"   /* v2-28 定阅播放（WebDAV NAS 浏览+队列连播） */
#include "NetRadio.h"  /* netradio_bg_active（RadioUiHw sim 分支不带此头，直引） */
#include "CastService.h" /* cast_*_session_active（主菜单后台标识，标题栏方案 §C.2） */
#include "AirPlay.h"
#include "Dlna.h"
#include "UiFont.h"     /* 字体档位（卡名随档，docs/字体大小切换方案.md §4.3#1） */
#include "menu_icons_f3d.h" /* 彩色图标套件（定版 A：Fluent Emoji 3D，MIT） */
/* 时间源用 lv_tick_get（设备=millis 同源，PC 模拟器可编译；同 SettingsUI，不引 Arduino.h） */

LV_FONT_DECLARE(font_cn_16);
LV_FONT_DECLARE(font_strip_clock); /* 主菜单顶栏时钟：Logisoso 21px 定宽数字（2026-11-03） */
LV_FONT_DECLARE(font_heart_48); /* 收藏心形图标字体（FontAwesome U+F004 单字形 48px；
                                 * LVGL 内置符号同源字体——风格/尺寸与 montserrat 符号一致；
                                 * LVGL 内置符号表无 heart/star，勾形 OK 只是权宜） */
LV_FONT_DECLARE(font_book_48);  /* 定阅播放书本字形（Material menu_book U+E865 单字形 48px；
                                 * v2-29 用户定案：原目录/齿轮图标不合适） */

/* ===== 几何与配色 ===== */
#define BTN_H 112
#define BTN_Y 30
#define W_FOCUS 110
#define W_SIDE 44
#define SIDE_LIFT 4                                 /* 非焦点卡下边缘相对焦点卡的上浮量 */
#define ICON_Y_FOCUS 24                             /* 聚焦卡图标顶部偏移（TOP_MID） */
#define ICON_Y_SIDE 44                              /* 非焦点卡图标顶部偏移（TOP_MID） */
#define ICON_SCALE_FOCUS 256 /* 聚焦图标缩放（256=100%） */
#define ICON_SCALE_SIDE 128  /* 非聚焦图标缩放（128=50%，48px 视觉≈24px） */
#define GAP 10
/* 槽位中心 x：6 项沿用 v1.4 表（r3=屏外右停放，缝=r4↔r3）；7 项（收藏入口，v1.5）
 * 双屏外停位 380/440（缝=r5↔r4）；8 项（AirPlay 入口，v1.7）三屏外停位 380/440/500
 * （缝=r6↔r5）。9 项档随「音频推送」合并退役（9→8，音频推送终极形态方案.md §5.1），
 * 可见槽不变= 左外19/左翼73/中心160/右翼247/右外301 */
static const int SLOT_CX6[6] = {160, 247, 301, 380, 19, 73};
static const int SLOT_CX7[7] = {160, 247, 301, 380, 440, 19, 73};
static const int SLOT_CX8[8] = {160, 247, 301, 380, 440, 500, 19, 73};
static const int SLOT_CX9[9] = {160, 247, 301, 380, 440, 500, 560, 19, 73}; /* v2-28：9 项档（定阅播放入列；屏外停位 380/440/500/560，缝=r7↔r6） */

#define ITEM_N 9 /* 卡片对象数组上限（运行期 s_itemN=8/7/6：网收开关关=剔数据行 4；
                  * 推送协议关=剔数据行 5（UI 八项优化方案 2026-10-27 需求1）；收藏恒在） */

/* ===== 菜单项定义（数据表 8 行：AirPlay/DLNA 两卡合并「音频推送」（数据行 5，设置前）；
 * s_map 把逻辑位映射到数据行，网收开关关=跳过数据行 4、推送关=跳过数据行 5） ===== */
static const char *ITEM_TITLES[ITEM_N] = {"收藏", "日历天气", "时钟", "收音机", "网络收音机", "音频推送", "定阅播放", "设置", "关于本机"}; /* v2-29 用户定案：定阅播放在音频推送后/设置前 */
static const char *ITEM_ICONS[ITEM_N] = {
    "\xEF\x80\x84",  /* 收藏=heart（U+F004 = UTF-8 EF 80 84，配 font_heart_48；初版 0x81 错码=方框） */
    LV_SYMBOL_TINT,
    LV_SYMBOL_BELL,  /* 时钟（LVGL 无 clock 符号；彩色套件为主用，此为字体档 fallback） */
    LV_SYMBOL_AUDIO,
    LV_SYMBOL_WIFI,
    LV_SYMBOL_PLAY,  /* 音频推送（三角=投放语义；彩色套件沿用 AirPlay 件，D5 默认案） */
    "\xEE\xA1\xA5",  /* 定阅播放=书本（Material menu_book U+E865 配 font_book_48；v2-29 用户定案：原文件夹/齿轮不合适） */
    LV_SYMBOL_SETTINGS,
    LV_SYMBOL_LIST,
};

/* ===== 运行态 ===== */
static lv_obj_t *btn[ITEM_N];
static lv_obj_t *lbl_icon[ITEM_N];
static lv_obj_t *lbl_name[ITEM_N];
/* ===== 顶带（标题栏方案 v1.4；§7.24 三声源收敛为三槽）=====
 * [FM][NET][推送] 固定槽 chip 高16 + WiFi 裸符号（三态）+ 五段电池 34×16；
 * 推送槽按当前唯一启用协议显示 "AIR"/"DLNA"，关闭时整枚隐藏（不显灰）；
 * 资源栏退役改全局浮层（UiMemOverlay 左下角，跨页面常显）；500ms 统一刷新 */
#define STRIP_CHIP_N 3
static const char *STRIP_CHIP_TXT[STRIP_CHIP_N] = {"FM", "NET", ""}; /* [2] 动态 */
static const int STRIP_CHIP_X[STRIP_CHIP_N] = {4, 28, 58};
static const int STRIP_CHIP_W[STRIP_CHIP_N] = {22, 28, 38};
static lv_obj_t *s_chip[STRIP_CHIP_N];
static lv_obj_t *s_chipLbl[STRIP_CHIP_N];
static uint8_t s_chipSig[STRIP_CHIP_N];       /* 0=灰 1=侦听暗亮 2=播放亮绿；0xFF=未刷 */
static lv_obj_t *s_wifiCv;                    /* WiFi 自绘图标 canvas（四态，v2.23.198 四版） */
static lv_obj_t *s_clockLbl;                  /* 顶栏时钟（定宽，屏幕中心；2026-11-03） */
static lv_obj_t *s_wifiNum;                   /* 强度角标（DATA 底芯片） */
static uint8_t s_wifiSig = 0xFF;
static lv_obj_t *s_battBox;                   /* 五段电池位锚（透明容器 34×16 右缘-8） */
static UiBattGauge s_batt;
static lv_obj_t *s_ipLbl = NULL;              /* 右下角设备 IP（WiFi 已连才显示；2026-11-15 用户需求） */
static char s_ipSig[16] = {0};                /* IP 脏检查签名（空串=隐藏态） */
static lv_timer_t *s_status_timer = NULL;
static int s_focus = 0;
static bool s_animating = false;
static uint32_t s_last_start_ms = 0;
static bool s_anim_ease_out = false; /* 本场动画位置缓动是否用 ease_out（连转跟手） */
/* 运行期剔卡：s_itemN=实际卡数；s_map[逻辑位]=数据行。menu_create 期取
 * uiNetRadioEnabled()（数据行 4）与 cast_push_proto_get()（数据行 5，推送协议=关剔卡，
 * UI 八项优化方案 2026-10-27 需求1；create 期取态——会话中改协议需退页重进刷新） */
static int s_itemN = ITEM_N;
static uint8_t s_map[ITEM_N] = {0, 1, 2, 3, 4, 5, 6, 7};

/* 彩色位图图标：make_card 时按 uiMenuIcons() 风格值取套件
 * （设置页「图标风格」行切换，回菜单重建自动生效）。
 * s_icons 为 sim 审核注入口（ic 系场景切 Twemoji/OpenMoji 等备用套件），
 * 非空时优先于风格值；真机恒 NULL。 */
static const lv_image_dsc_t *const *s_icons = NULL;

void menu_set_icons(const lv_image_dsc_t *const set[9]) { s_icons = set; }

/* 生效套件：审核注入 > 风格值（1=定版 F3D 彩色 / 0=字体符号 NULL）。
 * LCD 单色肤（2026-10-26）强制字体符号模式——彩色 F3D 位图破坏全场景统一色调
 * （统调样图即 mmfont 形态，docs/老式液晶主题方案.md） */
static const lv_image_dsc_t *const *active_icons(void)
{
    if (s_icons) return s_icons;
    return (uiMenuIcons() && !uiSkinIsLcd()) ? mmi_set_f3d : NULL;
}
/* 当前视觉值（动画帧维护；同轴补间的插值锚点，存中心坐标 cx） */
static float s_cur_cx[ITEM_N];
static float s_cur_w[ITEM_N];
/* 本场动画的起止值（cx=中心坐标） */
static float s_cx0[ITEM_N], s_w0[ITEM_N], s_cx1[ITEM_N], s_w1[ITEM_N];
/* 跨缝标记：0=正常 / 1=顺时针跨缝（左外→右外） / 2=逆时针跨缝（右外→左外） */
static uint8_t s_wrap[ITEM_N];

/* ===== 几何：槽位 → (中心x, 宽) =====
 * slot: 0=中心(聚焦) / 1=右翼 / 2=右外半露 / 3=左外半露 / 4=左翼
 * 环序：focus-1 在左翼(4)、focus-2 在左外(3)，保证转动时全部卡片同向流动
 * 焦点卡宽大字档 110→124：装 cn_24 五字名「网络收音机」120px（字体大小方案 §4.3#1）；
 * SLOT_CX 槽位表不动，效果=中心-侧翼静止间隙 10→3px（保 10px 须改槽位表，不值得） */
static int wFocus(void) { return uiFontBig() ? 124 : 110; }

static int slot_w(int slot) { return slot == 0 ? wFocus() : W_SIDE; }

static int slot_cx(int slot)
{
    /* 上限 8=ITEM_N，加项须同步新表（互审 P0-4 成规：显式分支防表越界读） */
    return (s_itemN >= 9 ? SLOT_CX9 : s_itemN >= 8 ? SLOT_CX8 : s_itemN == 7 ? SLOT_CX7 : SLOT_CX6)[slot];
}

/* 标题透明度随宽度淡入：w∈[64,110] 线性渐显 */
static lv_opa_t clamp_opa(float w)
{
    float v = (w - 64) * 255 / 46;
    if (v < 0) v = 0;
    if (v > 255) v = 255;
    return (lv_opa_t)v;
}

/* ===== 每帧布局（同轴补间的执行端：应用 s_cur_* 当前视觉值）=====
 * 宽度驱动聚焦程度：卡片 x/y/宽、图标缩放/颜色、标题透明度全联动 */
static void apply_frame(void)
{
    for (int i = 0; i < s_itemN; i++)
    {
        float w = s_cur_w[i];
        float cx = s_cur_cx[i];
        /* 中心坐标 cx → 左上角 x；y 随聚焦程度插值：
         * 非焦点卡下边缘 = 焦点卡下边缘 - SIDE_LIFT（高度不变，整体上浮） */
        float focusRatio = (w - W_SIDE) / (float)(wFocus() - W_SIDE);
        if (focusRatio < 0) focusRatio = 0;
        if (focusRatio > 1) focusRatio = 1;
        lv_coord_t y = (lv_coord_t)(BTN_Y - SIDE_LIFT * (1.0f - focusRatio) + 0.5f);
        lv_obj_set_pos(btn[i], (lv_coord_t)(cx - w / 2 + 0.5f), y);
        lv_obj_set_size(btn[i], (lv_coord_t)(w + 0.5f), BTN_H);
        /* 图标：固定 48px 源 + 缩放（绕自身中心）——位图走 lv_image 专用 API，
         * 字体符号走 style transform；移入中心逐步放大、移出逐步缩小 */
        int32_t scale = (int32_t)(ICON_SCALE_SIDE + (ICON_SCALE_FOCUS - ICON_SCALE_SIDE) * focusRatio + 0.5f);
        int32_t iconW = lv_obj_get_self_width(lbl_icon[i]);
        int32_t iconH = lv_obj_get_self_height(lbl_icon[i]);
        if (active_icons())
        {
            lv_image_set_pivot(lbl_icon[i], iconW / 2, iconH / 2);
            lv_image_set_scale(lbl_icon[i], scale);
        }
        else
        {
            lv_obj_set_style_transform_pivot_x(lbl_icon[i], iconW / 2, 0);
            lv_obj_set_style_transform_pivot_y(lbl_icon[i], iconH / 2, 0);
            lv_obj_set_style_transform_scale_x(lbl_icon[i], scale, 0);
            lv_obj_set_style_transform_scale_y(lbl_icon[i], scale, 0);
        }
        /* 位置按视觉中心插值：稳态与 TOP_MID + ICON_Y_* 布局等效（缩放内容居中于 label） */
        float cyFocus = ICON_Y_FOCUS + iconH * 0.5f;
        float cySide = ICON_Y_SIDE + iconH * (ICON_SCALE_SIDE / 256.0f) * 0.5f;
        float cyTarget = cyFocus * focusRatio + cySide * (1.0f - focusRatio);
        lv_obj_align(lbl_icon[i], LV_ALIGN_TOP_MID, 0, (lv_coord_t)(cyTarget - iconH * 0.5f + 0.5f));
        if (!active_icons()) /* 位图图标无文字色概念 */
            lv_obj_set_style_text_color(lbl_icon[i],
                                        lv_color_mix(lv_color_hex(uiHexBrand()), lv_color_hex(uiHexBrandDim()),
                                                     (lv_opa_t)(focusRatio * 255 + 0.5f)),
                                        0);
        lv_obj_set_style_opa(lbl_name[i], clamp_opa(w), 0);
        /* 卡名字体随聚焦档切换（字体大小方案 §4.3#1）：中心卡（focusRatio 高）随
         * uiFontBody（大字=cn_24），侧翼恒 cn_14——侧翼 w=44 时 opa 已为 0 不可见，
         * 字体切换只影响中心卡观感；仅在目标字体变化时重设，避免每帧标脏 */
        const lv_font_t *nameFont = (focusRatio > 0.5f) ? uiFontBody() : uiFontSmall();
        if (lv_obj_get_style_text_font(lbl_name[i], LV_PART_MAIN) != nameFont)
            lv_obj_set_style_text_font(lbl_name[i], nameFont, 0);
    }
}

/* ===== 顶带刷新（500ms 自刷；全部判据值不变不碰对象）===== */
static void update_topstrip(void)
{
    /* 三后台 chip（用户定案 D2b 灰显常驻 + D5b 两档色；§7.24 推送槽单协议）：
     * 0=灰（启用未起）/ 1=侦听暗亮 / 2=播放亮绿 / 3=整枚隐藏（推送协议关闭） */
    const uint8_t fmSt = radio_bg_running() ? 2 : 0;
    const uint8_t netSt = netradio_bg_active() ? 2 : 0;
    CastPushProto pp = cast_push_proto_get();
    const char *pushTxt = "";
    uint8_t pushSt = 3;
    if (pp == CAST_PUSH_AIRPLAY)
    {
        pushTxt = "AIR";
        pushSt = cast_airplay_session_active()
                     ? 2
                     : (AirPlay::state() != AirPlayState::IDLE ? 1 : 0);
    }
    else if (pp == CAST_PUSH_DLNA)
    {
        pushTxt = "DLNA";
        pushSt = cast_dlna_session_active() ? 2 : (Dlna::started() ? 1 : 0);
    }
    const uint8_t st[STRIP_CHIP_N] = {fmSt, netSt, pushSt};
    for (int i = 0; i < STRIP_CHIP_N; i++)
    {
        if (i == 2)
        {
            /* 推送槽：关闭=隐藏（需求③「关掉就都不显示」）；启用=只显示启用名 */
            if (pushSt == 3)
                lv_obj_add_flag(s_chip[i], LV_OBJ_FLAG_HIDDEN);
            else
            {
                lv_obj_remove_flag(s_chip[i], LV_OBJ_FLAG_HIDDEN);
                if (strcmp(lv_label_get_text(s_chipLbl[i]), pushTxt) != 0)
                {
                    lv_label_set_text(s_chipLbl[i], pushTxt);
                    lv_obj_set_width(s_chip[i], pp == CAST_PUSH_AIRPLAY ? 28 : 36);
                    lv_obj_center(s_chipLbl[i]);
                }
            }
        }
        if (st[i] == s_chipSig[i])
            continue;
        s_chipSig[i] = st[i];
        if (st[i] == 3)
            continue; /* 隐藏态不写样式（下次可见时 sig 变化必重刷） */
        uint32_t edge, txt;
        lv_opa_t opa;
        if (st[i] == 2) { edge = txt = UI_OK; opa = LV_OPA_COVER; }
        else if (st[i] == 1) { edge = uiHexDim(); txt = uiHexFg2(); opa = LV_OPA_COVER; }
        else { edge = txt = uiHexDim(); opa = LV_OPA_40; }
        lv_obj_set_style_border_color(s_chip[i], lv_color_hex(edge), 0);
        lv_obj_set_style_border_opa(s_chip[i], opa, 0);
        lv_obj_set_style_text_color(s_chipLbl[i], lv_color_hex(txt), 0);
        lv_obj_set_style_text_opa(s_chipLbl[i], opa, 0);
    }

    /* WiFi 三态（v2.23.197 定案：灰=关 / 暗青+红底「!」角标=开未连 / 绿=已连；
     * v2.23.198 四版：自绘掩膜图标——已连=点+1/2/3 弧，未连=满格+红!角标，关=斜杠） */
    {
        uint8_t ws = uiWifiStateGlobal();
        uint8_t wl = uiWifiLevelGlobal();
        uint8_t sig = (uint8_t)(ws * 8 + wl);
        if (sig != s_wifiSig)
        {
            s_wifiSig = sig;
            if (ws == WIFI_ST_CONNECTED)
            {
                uint8_t sh = (wl >= 3) ? UIWIFI_SHAPE_T3 : (wl == 2) ? UIWIFI_SHAPE_T2 : UIWIFI_SHAPE_T1;
                uiWifiIconDraw(s_wifiCv, sh, UI_OK, uiHexBg());
                lv_obj_add_flag(s_wifiNum, LV_OBJ_FLAG_HIDDEN);
            }
            else if (ws == WIFI_ST_DISCONNECTED)
            {
                uiWifiIconDraw(s_wifiCv, UIWIFI_SHAPE_FAN, uiHexDataDim(), uiHexBg());
                lv_label_set_text(s_wifiNum, "!");
                lv_obj_set_style_text_color(s_wifiNum, lv_color_hex(uiMonoMap(0xFFFFFF)), 0);
                lv_obj_set_style_bg_color(s_wifiNum, lv_color_hex(UI_RED), 0);
                lv_obj_remove_flag(s_wifiNum, LV_OBJ_FLAG_HIDDEN);
            }
            else
            {
                uiWifiIconDraw(s_wifiCv, UIWIFI_SHAPE_OFF, uiHexDim(), uiHexBg());
                lv_obj_add_flag(s_wifiNum, LV_OBJ_FLAG_HIDDEN);
            }
        }
    }

    /* 五段电池（电压/百分比文本退役；USB 悬浮并入充电形态；未采样=全空槽） */
    uiBattGaugeUpdate(&s_batt, (int)battery_pct(),
                      battery_charging() || battery_on_usb(), battery_mv() != 0);

    /* 主菜单顶栏时钟（2026-11-03）：屏幕中心、定宽数字；未对时 --:--:--。
     * 500ms 拍内秒值不变不碰对象（脏检查，避免每拍重标脏 67×15 区域）。 */
    {
        char ck[12];
        const char *txt;
        if (uiNetClockValid())
        {
            uiNetClockStr(ck, sizeof(ck));
            txt = ck;
        }
        else
            txt = "--:--:--";
        if (strcmp(lv_label_get_text(s_clockLbl), txt) != 0)
            lv_label_set_text(s_clockLbl, txt);
    }

    /* 右下角设备 IP（2026-11-15）：连接态变化/IP 变化才碰对象（同时钟脏检查纪律）。
     * IP 由 RadioUiHw 统一口径取（真机=WiFi.localIP；sim=stub 注入），页面零平台依赖 */
    {
        char ip[16];
        uiWifiIpGlobal(ip, sizeof(ip));
        if (strcmp(ip, s_ipSig) != 0)
        {
            strcpy(s_ipSig, ip); /* cap 16 固定，IPv4 文本 ≤15 字节+NUL 恒安全 */
            if (ip[0])
            {
                lv_label_set_text(s_ipLbl, ip);
                lv_obj_remove_flag(s_ipLbl, LV_OBJ_FLAG_HIDDEN);
            }
            else
                lv_obj_add_flag(s_ipLbl, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void status_timer_cb(lv_timer_t *t)
{
    (void)t;
    update_topstrip();
}

/* screen 删除（auto_del）时清定时器，防野指针 */
static void menu_delete_cb(lv_event_t *e)
{
    (void)e;
    if (s_status_timer)
    {
        lv_timer_del(s_status_timer);
        s_status_timer = NULL;
    }
}

/* ===== 卡片构建 ===== */
static void make_card(lv_obj_t *scr, int i)
{
    btn[i] = lv_obj_create(scr);
    lv_obj_set_size(btn[i], W_SIDE, BTN_H);
    lv_obj_set_style_bg_opa(btn[i], LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(btn[i], UI_RADIUS_CARD, 0);
    lv_obj_set_style_border_width(btn[i], 0, 0);
    lv_obj_set_style_pad_all(btn[i], 0, 0);
    lv_obj_clear_flag(btn[i], LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(btn[i], LV_SCROLLBAR_MODE_OFF);

    int d = s_map[i]; /* 逻辑位 → 数据行（关态剔卡后错位映射） */
    if (active_icons())
    {
        /* 彩色位图图标（风格=彩色，或 sim 审核注入套件） */
        lbl_icon[i] = lv_image_create(btn[i]);
        lv_image_set_src(lbl_icon[i], active_icons()[d]);
        lv_image_set_scale(lbl_icon[i], ICON_SCALE_SIDE);
    }
    else
    {
        /* 默认：montserrat 字体符号（单色琥珀）；收藏卡=heart / 定阅播放=book 专用字形
         * （同风格同尺寸单字形字体；项目规范.md §10） */
        lbl_icon[i] = lv_label_create(btn[i]);
        lv_obj_set_style_text_font(lbl_icon[i],
                                   d == 0 ? &font_heart_48 : (d == 6 ? &font_book_48 : &lv_font_montserrat_48), 0);
        lv_obj_set_style_text_color(lbl_icon[i], lv_color_hex(uiHexBrandDim()), 0);
        lv_label_set_text(lbl_icon[i], ITEM_ICONS[d]);
        /* 初始侧翼态：50% 缩放（稳态由 apply_steady_all 统一摆位） */
        lv_obj_set_style_transform_scale_x(lbl_icon[i], ICON_SCALE_SIDE, 0);
        lv_obj_set_style_transform_scale_y(lbl_icon[i], ICON_SCALE_SIDE, 0);
    }

    lbl_name[i] = lv_label_create(btn[i]);
    lv_obj_set_style_text_font(lbl_name[i], uiFontSmall(), 0); /* 侧翼恒 14：宽 44 装不下 16px×3 字 */
    lv_obj_set_style_text_color(lbl_name[i], lv_color_hex(uiHexFg()), 0);
    lv_label_set_text(lbl_name[i], ITEM_TITLES[d]);

    lv_obj_align(lbl_icon[i], LV_ALIGN_TOP_MID, 0, ICON_Y_SIDE);
    /* BOTTOM_MID 的 y 偏移向下为正：负值才收在卡内（正值会推出卡底被裁剪，标签显示不全的根因） */
    lv_obj_align(lbl_name[i], LV_ALIGN_BOTTOM_MID, 0, -4);
}

/* ===== 同轴补间动画 ===== */
/* 逻辑项 i 的终态槽位：r=(i-focus+N)%N → 0=中心 1=右翼 2=右外 3=左外 4=左翼。
 * 4 项（乙布局）：r=1=右翼(247)、r=2=左外(19，≡对侧)、r=3=左翼(73)——顺时针流转
 * 19→73→160→247 连续，跨缝=r 2↔1（左外出左缘→右翼进右缘） */
static int slot_of(int i, int focus)
{
    int r = (i - focus + s_itemN) % s_itemN;
    if (r == 0) return 0;
    if (s_itemN == 4) return (r == 2) ? 3 : (r == 3 ? 4 : 1); /* SLOT_CX：3=左外19 4=左翼73 */
    return r; /* 5/6 项：1..N-1 即槽位（SLOT_CX[6] 含屏外停放） */
}

/* 把全部项摆到稳态（menu_create 用） */
static void apply_steady_all(void)
{
    for (int i = 0; i < s_itemN; i++)
    {
        int slot = slot_of(i, s_focus);
        s_cur_cx[i] = (float)slot_cx(slot);
        s_cur_w[i] = (float)slot_w(slot);
    }
    apply_frame();
}

/* 一帧回调：v 0→1000 线性时间，位置/宽度分层缓动后统一应用。
 * 位置用缓动（常规 ease_in_out / 连转 ease_out 跟手），宽度沿线性时间生长——
 * 图标随宽度连续缩放，形成"移入中心逐步放大、移出逐步缩小"的形变节奏 */
static void wheel_anim_cb(void *var, int32_t v)
{
    (void)var;
    float t = (float)v / 1000.0f;
    float tp = s_anim_ease_out ? (1.0f - (1.0f - t) * (1.0f - t))
                               : (t * t * (3.0f - 2.0f * t));
    for (int i = 0; i < s_itemN; i++)
    {
        float cx;
        if (s_wrap[i] == 1)       /* 顺时针跨缝：走出左缘 → 从右屏外滑入右侧槽（5项=右外301/4项=右翼247，取终态锚） */
        {
            if (tp < 0.5f)  cx = s_cx0[i] + (-170 - s_cx0[i]) * (tp * 2);
            else            cx = 490 + (s_cx1[i] - 490) * ((tp - 0.5f) * 2);
        }
        else if (s_wrap[i] == 2)  /* 逆时针跨缝：走出右缘 → 从左屏外滑入左外槽 */
        {
            if (tp < 0.5f)  cx = s_cx0[i] + (490 - s_cx0[i]) * (tp * 2);
            else            cx = -170 + (s_cx1[i] - (-170)) * ((tp - 0.5f) * 2);
        }
        else                      /* 正常：cx 按缓动插值 */
        {
            cx = s_cx0[i] + (s_cx1[i] - s_cx0[i]) * tp;
        }
        s_cur_cx[i] = cx;
        s_cur_w[i] = s_w0[i] + (s_w1[i] - s_w0[i]) * t;
    }
    apply_frame();
}

/* 聚焦项移动（steps 带符号，连转以最后一场为准） */
static void move_sel(int steps)
{
    int nf = ((s_focus + steps) % s_itemN + s_itemN) % s_itemN;
    if (nf == s_focus) return;

    /* 跨缝判定：必须在 s_focus 更新前，按旧聚焦算各项目槽位变化 */
    int old_focus = s_focus;
    for (int i = 0; i < s_itemN; i++)
    {
        int r_old = (i - old_focus + s_itemN) % s_itemN; /* 原始 r 判缝（槽位已重映射不可用） */
        int r_new = (i - nf + s_itemN) % s_itemN;
        /* 跨缝判定参数化：5 项缝=3↔2（左外↔右外）；4 项缝=2↔1（左外↔右翼）——通式 N-2↔N-3 */
        if (r_old == s_itemN - 2 && r_new == s_itemN - 3)      s_wrap[i] = 1; /* 顺时针跨缝 */
        else if (r_old == s_itemN - 3 && r_new == s_itemN - 2) s_wrap[i] = 2; /* 逆时针跨缝 */
        else                                                    s_wrap[i] = 0;
    }

    /* 起值=当前视觉值，终值=新聚焦稳态（同轴补间，存中心坐标） */
    s_focus = nf;
    for (int i = 0; i < s_itemN; i++)
    {
        s_cx0[i] = s_cur_cx[i];
        s_w0[i] = s_cur_w[i];
        int slot = slot_of(i, nf);
        s_cx1[i] = (float)slot_cx(slot);
        s_w1[i] = (float)slot_w(slot);
    }

    bool chained = (lv_tick_get() - s_last_start_ms < 300) && s_animating;
    s_anim_ease_out = chained;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_focus); /* 哨兵 var */
    lv_anim_set_exec_cb(&a, wheel_anim_cb);
    lv_anim_set_values(&a, 0, 1000);
    lv_anim_set_time(&a, 300);
    lv_anim_set_path_cb(&a, lv_anim_path_linear); /* 缓动在回调内分层处理 */
    lv_anim_start(&a);
    s_animating = true;
    s_last_start_ms = lv_tick_get();
}

/* ===== 页面构建 ===== */
static void menu_create(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, lv_color_hex(uiHexBg()), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(scr, LV_SCROLLBAR_MODE_OFF);

    /* 顶带（标题栏方案 §C.2）：四后台 chip 固定槽 + 资源栏 + WiFi + 五段电池 */
    for (int i = 0; i < STRIP_CHIP_N; i++)
    {
        s_chip[i] = lv_obj_create(scr);
        lv_obj_set_size(s_chip[i], STRIP_CHIP_W[i], 16); /* 与电池同高（用户 2026-10-20 视觉等高拍板） */
        lv_obj_set_pos(s_chip[i], STRIP_CHIP_X[i], 3);
        lv_obj_set_style_bg_opa(s_chip[i], LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(s_chip[i], 1, 0);
        lv_obj_set_style_radius(s_chip[i], 4, 0);
        lv_obj_set_style_pad_all(s_chip[i], 0, 0);
        lv_obj_clear_flag(s_chip[i], LV_OBJ_FLAG_SCROLLABLE);
        s_chipLbl[i] = lv_label_create(s_chip[i]);
        lv_obj_set_style_text_font(s_chipLbl[i], &lv_font_montserrat_10, 0);
        lv_label_set_text(s_chipLbl[i], STRIP_CHIP_TXT[i]);
        lv_obj_center(s_chipLbl[i]);
        s_chipSig[i] = 0xFF; /* 首刷强制 */
    }
    s_wifiCv = uiWifiIconCreate(scr, 253, 3); /* 自绘 16x16，初始=关态（create 内已设初始色） */
    /* 顶栏时钟（2026-11-03）：屏幕中心 x=160、16px 顶带 y=3..18；21px Logisoso
     * line_height=15、数字墨迹 14 → y=4 时墨迹 4..17，上下各 1px。未对时 --:--:--：
     * 默认配置（推送关+主菜单）对时约 22s，显 00:00:00 像坏钟；短横线在字体 range 0x2D。 */
    s_clockLbl = lv_label_create(scr);
    lv_obj_set_style_text_font(s_clockLbl, &font_strip_clock, 0);
    lv_obj_set_style_text_color(s_clockLbl, lv_color_hex(uiHexDataHi()), 0);
    lv_label_set_text(s_clockLbl, "--:--:--");
    lv_obj_align(s_clockLbl, LV_ALIGN_TOP_MID, 0, 4);
    s_wifiNum = lv_label_create(scr);
    lv_obj_set_style_text_font(s_wifiNum, &lv_font_montserrat_10, 0);
    /* data 块上字（规则 1a）：LCD 正显肤块=墨→字走 bg 反白；经典肤保持现值深字 */
    lv_obj_set_style_text_color(s_wifiNum, lv_color_hex(uiSkinIsLcdLight() ? uiHexBg() : 0x101018), 0);
    lv_obj_set_style_bg_color(s_wifiNum, lv_color_hex(uiHexData()), 0);
    lv_obj_set_style_bg_opa(s_wifiNum, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_wifiNum, 2, 0);
    lv_obj_set_style_pad_hor(s_wifiNum, 1, 0);
    lv_obj_set_pos(s_wifiNum, 268, 2);
    lv_label_set_text(s_wifiNum, "");
    lv_obj_add_flag(s_wifiNum, LV_OBJ_FLAG_HIDDEN);
    s_wifiSig = 0xFF; /* 首刷强制（v2.23.194 §4.2：与 s_chipSig 同待遇——不随页重建复位
                         =重进页态未变时脏检查跳过=幽灵灰图标直接根因）*/
    s_battBox = lv_obj_create(scr);
    lv_obj_set_size(s_battBox, 34, 16);
    lv_obj_set_pos(s_battBox, 279, 3); /* 下移 1px+右距屏 7px（用户 2026-10-20 拍板） */
    lv_obj_set_style_bg_opa(s_battBox, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_battBox, 0, 0);
    lv_obj_set_style_pad_all(s_battBox, 0, 0);
    lv_obj_clear_flag(s_battBox, LV_OBJ_FLAG_SCROLLABLE);
    uiBattGaugeInit(&s_batt, s_battBox, 34, 16);

    /* 右下角设备 IP（2026-11-15 用户需求，样式 A 纯文本款用户定案）：WiFi 连接
     * 成功后显示 STA 地址（手机访问远程控制页 http://<ip>/ 的入口提示）。
     * montserrat_10 弱化色常显于底部空带（焦点卡下缘 y=142，屏高 170 →
     * y=152..168 空闲）；未连/无效 IP 隐藏。文本刷新走 update_topstrip
     * 500ms 拍脏检查 */
    s_ipLbl = lv_label_create(scr);
    lv_obj_set_style_text_font(s_ipLbl, &lv_font_montserrat_10, 0);
    lv_obj_set_style_text_color(s_ipLbl, lv_color_hex(uiHexFg2()), 0);
    lv_label_set_text(s_ipLbl, "");
    lv_obj_add_flag(s_ipLbl, LV_OBJ_FLAG_HIDDEN);
    lv_obj_align(s_ipLbl, LV_ALIGN_BOTTOM_RIGHT, -8, -3);
    s_ipSig[0] = 0;

    /* 剔卡泛化（UI 八项优化方案 2026-10-27 需求1；六项优化方案 §B 先例）：按数据行遍历，
     * 网收关跳数据行 4、推送协议关（cast_push_proto_get()==OFF）跳数据行 5 → 8/7/6 卡三态。
     * 出厂语义=双协议默认开迁移保留 AirPlay（AirPlay.cpp:225/Dlna.cpp:183）→ 卡在；
     * 用户显式选「关闭」后卡消失。焦点重锚（互审 P2-3）：重建前先经旧 s_map 反查焦点数据行，
     * 重建后定位新逻辑位——8 卡聚焦「推送」→ 关协议后仍聚焦「设置」而非漂移到别行 */
    bool netOn = uiNetRadioEnabled();
    bool pushOn = ((int)cast_push_proto_get() != CAST_PUSH_OFF);
    uint8_t prevRow = (s_focus >= 0 && s_focus < s_itemN) ? s_map[s_focus] : 0;
    s_itemN = 0;
    for (int d = 0; d < ITEM_N; d++)
    {
        if (d == 4 && !netOn) continue;  /* 数据行 4=网络收音机 */
        if (d == 5 && !pushOn) continue; /* 数据行 5=音频推送 */
        s_map[s_itemN++] = (uint8_t)d;
    }
    s_focus = s_itemN; /* 越界哨兵：找不到旧行则钳 0（既有 P2-4 口径） */
    for (int i = 0; i < s_itemN; i++)
        if (s_map[i] == prevRow)
        {
            s_focus = i;
            break;
        }
    if (s_focus >= s_itemN)
        s_focus = 0;
    /* N 张卡片（绝对定位，动画帧驱动 x/宽） */
    for (int i = 0; i < s_itemN; i++)
        make_card(scr, i);
    apply_steady_all();

    /* 状态栏定时器 + screen 删除清理 */
    lv_obj_add_event_cb(scr, menu_delete_cb, LV_EVENT_DELETE, NULL);
    s_status_timer = lv_timer_create(status_timer_cb, 500, NULL);
    update_topstrip(); /* main.cpp 已在 setup 采过样，首帧即有数据 */
}

/* ===== 拨轮事件 ===== */
static void menu_on_event(DialEvent ev, int8_t steps)
{
    switch (ev)
    {
    case DIAL_UP: /* 顺时针一格 = 下一个（从右滑入） */
    case DIAL_HOLD_UP:
        move_sel(steps);
        break;
    case DIAL_DOWN:
    case DIAL_HOLD_DOWN:
        move_sel(steps);
        break;
    case DIAL_CLICK:
    {
        int d = s_map[s_focus]; /* 逻辑位 → 数据行（关态 6 项自动跳过网收；v1.6 收藏第一位） */
        if (d == 0) /* 收藏：跨域收藏列表（物理按键与收藏方案 D3；v1.6 用户定案第一位） */
            app_ui_go(&favPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (d == 1) /* 日历天气：进真实页面（docs/日历天气方案.md） */
            app_ui_go(&weatherPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (d == 2) /* 时钟：独立一级入口（段码/粗体/翻页三样式，旋转切换） */
            app_ui_go(&clockPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (d == 3) /* 收音机：进真实页面 */
            app_ui_go(&radioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (d == 4) /* 网络收音机：进真实页面（docs/网络收音机方案.md） */
            app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (d == 5) /* 音频推送：AirPlay/DLNA 统一播放页（待连接态=双协议侦听状态） */
            app_ui_go(&castPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (d == 6) /* 定阅播放：WebDAV NAS 浏览+队列连播（v2-29 用户定案前移；
                          * 原 d==7；防静默错路由 else-if 链） */
            app_ui_go(&webdavPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (d == 7) /* 设置：真实设置页（v2-29 顺移；原 d==6） */
            app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else /* d == 8，关于本机：真实页（SettingsUI v3 已实现） */
            app_ui_go(&aboutPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        break;
    }
    default:
        break;
    }
}

const AppPage menuPage = {menu_create, menu_on_event, NULL, CTX_HOME};

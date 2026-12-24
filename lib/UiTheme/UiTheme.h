/**
 * @file UiTheme.h
 * @brief UI 全仓唯一样式真源：皮肤表 + 恒定层色板 + 分辨率常量
 *        （docs/UI风格统一方案.md v1.3 §4；P0a 同值迁移——值=各模块现值多数派快照）
 *
 * 铁律（互审定案）：
 *  1. 全仓 UI 代码禁止裸色值字面量——只准引用本头（tools/check_ui_tokens.py 机检）；
 *  2. 访问器仅做「表内取槽」，当前皮肤 id 缓存静态（uiSkinSet 更新），严禁在
 *     访问器/绘制路径读 NVS（disp_* 先例每调 getUChar，高频路径不可照抄）；
 *  3. 换肤生效模型=切页销毁重建（同字体档先例），对象 create 期经访问器取色。
 *
 * 访问器返回 uint32_t（0xRRGGBB）：与 lv_color_hex(A ? B : C) 三目形态兼容，
 * 使用点保持 lv_color_hex(uiHexXxx()) 包装（P0a 迁移 100% 机械 token 替换的关键）。
 *
 * 分区说明：
 *  - 皮肤层：kSkins[9]（玄金/沧青/鎏金/iPod银 + LCD 单色五肤 id4..8）。
 *    P0a 仅 kSkins[0] 被使用且=现值快照；月银亮肤判死（2026-10-10 用户验收）；
 *    id4..8=「老式单色液晶」肤（2026-10-26 定稿五肤：墨玉/缥青/宣纸/琥珀夜/荧翠夜；
 *    柠黄砍除，琥珀夜/VFD 由样图期 id8/id9 重编号为 id7/id8），设置页颜色主题
 *    循环 0..8、NVS 钳 0..8；宣纸附像素格栅覆层（uiLcdGridApply）；
 *  - 恒定层：状态灯/图窗/科学色标——经 uiMonoMap/uiConst* 肤感知单色化：
 *    经典四肤原值返回（视觉零变化），LCD 肤按统调滤镜同款映射（全场景统一色调）；
 */
#pragma once
#include <lvgl.h>

/* ===== 分辨率常量（src/main.cpp DISP_W/H 与 sim 同源；方案 §4.4） ===== */
#define UI_RES_W 320
#define UI_RES_H 170

/* ===== 几何令牌（方案 §4.4；P1 圆角归一：8 种取值→三档） ===== */
#define UI_RADIUS_ROW 3   /* 列表行/小块（1/2/3/4/8 行类归一） */
#define UI_RADIUS_PANEL 6 /* 弹窗/菜单面板（6/8 归一） */
#define UI_RADIUS_CARD 10 /* 大卡片（MainMenu 12→10） */

/* RGB565 静态初始化用（与 lvgl 运行时换算位级一致） */
#define UIT_RGB565(r, g, b) ((uint16_t)((((uint8_t)(r)&0xF8) << 8) | (((uint8_t)(g)&0xFC) << 3) | ((uint8_t)(b) >> 3)))

/* ===== 皮肤表（方案 §4.1 UiSkin / §4.1.2 四肤矩阵；P2 接 NVS disp/skin） ===== */
typedef struct
{
    uint32_t bg, panel, panelHi;          /* 底色 / 面板行底 / 弹窗浮层底 */
    uint32_t fg, fg2, dim;                /* 主文字 / 次文字 / 弱文字 */
    uint32_t brand, brandDim, brandMute;  /* 品牌强调 / 选中底·边框·轨 / 哑色文字 */
    uint32_t data, dataHi, dataDim;       /* 数据主色 / 高亮刻度 / 网格次级 */
    uint32_t winBg, winFg, winEdge;       /* LCD 图窗三件套：窗底 / 发光字（段码·数码）/ 窗边
                                             （暗肤=黑底白字仪器窗；浅肤=浅 LCD 底深字，iPod LCD 屏语义） */
    uint8_t winFrame;                     /* 频率窗边框开关（1=画细边框界定暗窗；0=无边框——iPod 浅蓝灰底靠色差自界定） */
    uint16_t ridge[6];                    /* 山脊渐变（RGB565×6，随皮肤） */
} UiSkin;

extern const UiSkin kSkins[9];
#define UI_SKIN_GOLD 0   /* 玄金（默认） */
#define UI_SKIN_CYAN 1   /* 沧青 */
#define UI_SKIN_AMBER 2  /* 鎏金 */
#define UI_SKIN_IPOD 3   /* iPod 银（浅色，2026-10-16 上线：设置页「颜色主题」第 4 档） */
/* ===== LCD 单色肤（2026-10-26 定稿五肤，用户点选；柠黄砍除，琥珀夜/荧翠夜自 id8/id9 重编号）=====
 * 正显三肤（浅底深字，reflective LCD 语义）+ 负显两肤（深底亮字，背光段码语义）。
 * 色值出处：用户参考图实测（tools/_lcd_ref_sample.py）+ 全网调研
 * （SchemeColor Old LCD Panel / Casio F-91W 实测 / RetroComputing SE 琥珀终端 /
 *   Wikipedia VFD），见 docs/老式液晶主题方案.md。 */
#define UI_SKIN_INK 4    /* 墨玉（灰绿经典 reflective，参考图同款：底 #C5C2B5 字 #3A4142） */
#define UI_SKIN_BLU 5    /* 缥青（冷光蓝灰正显，早期手机蓝背光 LCD） */
#define UI_SKIN_PAPER 6  /* 宣纸（纸白墨字，e-paper 语义；附像素格栅覆层） */
#define UI_SKIN_AMBERNGT 7 /* 琥珀夜（琥珀段码负显：底 #16130D 字 #FFBF00，车机/仪表） */
#define UI_SKIN_VFD 8    /* 荧翠夜（VFD 青绿荧光负显：底 #0A1210 字 #7DFDFE） */
#define UI_SKIN_LCD_BASE 4
uint8_t uiSkinGet(void); /* 前置声明（下方 inline 用；实现见 UiTheme.cpp） */
static inline uint8_t uiSkinIsLcd(void) { return uiSkinGet() >= UI_SKIN_LCD_BASE; }
static inline uint8_t uiSkinIsLcdLight(void) { return uiSkinIsLcd() && uiSkinGet() <= UI_SKIN_PAPER; }
/* 月银亮肤判死（2026-10-10 用户验收「完全不可用」）；iPod 银为其迭代重设计（2026-10-16 用户发起，
 * 与月银差异：全部彩色槽反向加深+iPod blue 参照+频率 canvas 自绘图窗深底补齐） */

void uiSkinSet(uint8_t id); /* 换肤点调用（P0a 恒 0；P2 设置页接 NVS disp/skin） */
uint8_t uiSkinGet(void);

/* ===== WiFi 自绘图标（v2.23.198 四版定稿）=====
 * 字体路线三次迭代全否（Material 实心/双字体混用/Remix 链接异常），定稿=
 * 16x16 A8 掩膜 C 数组自绘（DSEG7 自绘七段码先例），零字体依赖。
 * 形状：OFF=满格+斜杠（关）/ FAN=满格（开未连底形，配红!角标）/ T1..T3=点+1/2/3 弧。
 * 掩膜与预览图同出 tools/_wifi_mask_gen.py，所见即所得。 */
#define UIWIFI_SHAPE_OFF 0
#define UIWIFI_SHAPE_FAN 1
#define UIWIFI_SHAPE_T1  2
#define UIWIFI_SHAPE_T2  3
#define UIWIFI_SHAPE_T3  4
lv_obj_t *uiWifiIconCreate(lv_obj_t *parent, int32_t x, int32_t y); /* 16x16 canvas（双槽缓冲轮替） */
void uiWifiIconDraw(lv_obj_t *cv, uint8_t shape, uint32_t fg, uint32_t bg); /* fg=图标色 bg=衬底色 */

/* ===== 皮肤槽访问器（inline 表取槽，返回 0xRRGGBB；P0a 玄金值=现值快照） ===== */
static inline uint32_t uiHexBg(void) { return kSkins[uiSkinGet()].bg; }
static inline uint32_t uiHexPanel(void) { return kSkins[uiSkinGet()].panel; }
static inline uint32_t uiHexPanelHi(void) { return kSkins[uiSkinGet()].panelHi; }
static inline uint32_t uiHexFg(void) { return kSkins[uiSkinGet()].fg; }
static inline uint32_t uiHexFg2(void) { return kSkins[uiSkinGet()].fg2; }
static inline uint32_t uiHexDim(void) { return kSkins[uiSkinGet()].dim; }
static inline uint32_t uiHexBrand(void) { return kSkins[uiSkinGet()].brand; }
static inline uint32_t uiHexBrandDim(void) { return kSkins[uiSkinGet()].brandDim; }
static inline uint32_t uiHexBrandMute(void) { return kSkins[uiSkinGet()].brandMute; }
static inline uint32_t uiHexData(void) { return kSkins[uiSkinGet()].data; }
static inline uint32_t uiHexDataHi(void) { return kSkins[uiSkinGet()].dataHi; }
static inline uint32_t uiHexDataDim(void) { return kSkins[uiSkinGet()].dataDim; }
static inline uint32_t uiHexWinBg(void) { return kSkins[uiSkinGet()].winBg; }
static inline uint32_t uiHexWinFg(void) { return kSkins[uiSkinGet()].winFg; }
static inline uint32_t uiHexWinEdge(void) { return kSkins[uiSkinGet()].winEdge; }
static inline uint8_t uiWinFrame(void) { return kSkins[uiSkinGet()].winFrame; }
static inline const uint16_t *uiSkinRidge(void) { return kSkins[uiSkinGet()].ridge; }

/* ===== 恒定层（任何皮肤不变；方案 §4.1.1-B）=====
 * LCD 单色肤例外（2026-10-26 统调落地）：恒定层取色经 uiMonoMap/uiConst* 肤感知——
 * 经典四肤原值返回（视觉零变化）；LCD 肤按统调滤镜同款映射，全场景统一色调。
 *  - uiMonoMap(hex)：亮度→(bg,fg) 斜坡。深窗内一切（LED 槽/段码白/网格/瀑布八段/
 *    日历红青/台标哈希/胶囊渐变）走它，保留明暗层次、去除色相；
 *  - uiConst*（状态灯/黄系块/刻度黄点）：正显 LCD 肤→fg（高亮黄在纸底不可读，
 *    滤镜 CONST_REMAP 同款特判；ON_WARN 块上字→bg 反白）；负显 LCD 肤→uiMonoMap
 *    （亮阶落品牌色域）；经典肤原值。 */

uint32_t uiMonoMap(uint32_t hex);
uint32_t uiConstWarn(void);
uint32_t uiConstRed(void);
uint32_t uiConstOk(void);
uint32_t uiConstGray(void);
uint32_t uiConstOrange(void);
uint32_t uiConstDot(void);
uint32_t uiConstOnWarn(void);
uint32_t uiConstFlipCard(void); /* 翻页卡：正显 LCD 肤=纯白（比纸底亮半档，配卡边区分页） */
uint32_t uiSelRowBg(void); /* 列表/菜单选中行底：LCD 肤=brand 反显墨块（收藏页形态，
                            * 2026-10-26 用户定稿全列表统一）；经典肤=brandDim */
uint32_t uiSelRowFg(void); /* 选中行文字：LCD 肤=bg 反白；经典肤=fg */

#define UI_RED uiConstRed()           /* 错误/静音/低电<20% */
#define UI_WARN uiConstWarn()         /* 警告/中电平/缓冲中 */
#define UI_OK uiConstOk()             /* 成功/播放中/充电 */
#define UI_GRAY uiConstGray()         /* 暂停态灯 */
#define UI_ORANGE uiConstOrange()     /* 指针/重连（刻度资产） */
#define UI_ON_WARN uiConstOnWarn()    /* 状态黄块上深字（LCD 正显=bg 反白） */
#define UI_SCALE_DOT uiConstDot()     /* 预置台黄点/瀑布黄标段 */

/* 深色图窗（频率数码窗/瀑布/场强/山脊/电平条/信息行任何皮肤恒定深底，方案 §3.4 规则三）
 * 窗内内容色经 uiMonoMap 单色化（经典肤原值） */
#define WIN_BG 0x0A0C0E      /* 图窗底（=LED 行底现值） */
#define WIN_EDGE 0x2A2F34    /* 图窗边（=LED 边框/COL_INFO_BG 现值） */
#define UI_SEG uiMonoMap(0xFFFFFF)      /* 数码管白字（COL_SEG） */
#define UI_INFO_TAG uiMonoMap(0x14171B) /* BW/ST 标签·值块黑底（COL_INFO_TAG） */
#define LED_OFF_COL uiMonoMap(0x3A3F45) /* LED 电平条熄灭槽（兼台标缺省底） */
#define LED_SNR_COL uiMonoMap(0xE8C820) /* LED SNR 槽（黄） */
#define LED_RSSI_COL uiMonoMap(0x40C860) /* LED RSSI 槽（绿） */
#define UI_SIG_GRID uiMonoMap(0x223038) /* 信号页曲线/瀑布网格（TCOL_GRID） */
#define UI_WHEEL_DISC_LIGHT 0xF7F9FB /* 轮盘浅盘色（浅肤盘体重着色的替换色，比页底亮半档=iPod 白转盘） */
#define UI_PILL_GRAD_TOP uiMonoMap(0x6D9BD1) /* 浅肤时钟底行胶囊渐变上缘（LCD 肤落同族中阶） */
#define UI_PILL_GRAD_BOT uiMonoMap(0x2A5A9E) /* 浅肤时钟底行胶囊渐变下缘 */
#define UI_PILL_FG uiMonoMap(0xFAFCFF)       /* 时钟底行胶囊文字（白，全肤） */
/* 暗肤时钟底行胶囊轻度渐变（用户定稿 2026-10-16「三套都用轻度」——哑光品牌色，不抢翻页数字） */
#define UI_PILL_GOLD_TOP 0x8A6A20  /* 玄金：哑光暗金 */
#define UI_PILL_GOLD_BOT 0x4A3A10
#define UI_PILL_CYAN_TOP 0x1E6E86  /* 沧青：仪器暗青 */
#define UI_PILL_CYAN_BOT 0x0A4050
#define UI_PILL_AMBER_TOP 0x9A7A30 /* 鎏金：哑光暖金 */
#define UI_PILL_AMBER_BOT 0x5A4810
#define UI_SEG_GHOST uiMonoMap(0x14181C) /* DSEG 时钟底影残像（WeatherUI 图窗资产） */

/* 翻页时钟卡片（§13 日历天气方案 v1.4；参考工程默认白卡深字，任何皮肤不变；
 * LCD 肤经 uiMonoMap 落底/墨阶——白卡→纸底、深字→墨；正显肤卡=纯白+卡边区分页） */
#define UI_FLIP_CARD  uiConstFlipCard()
#define UI_FLIP_DIG   uiMonoMap(0x12161E) /* 卡片数字/冒号（深） */
#define UI_FLIP_CREASE uiMonoMap(0x46505F) /* 翻页折痕线 */
#define UI_FLIP_SHADE 0x000000 /* 翻页黑罩基色（§15 v1.4.2；只动 bg_opa 做明暗渐变） */
#define UI_FLIP_EDGE  uiMonoMap(0xD0D6DC) /* 正显 LCD 肤卡边（浅灰发丝线，区分页与底） */

/* 刻度尺资产组（v2.17b 像素校准，恒定；RadioUI.cpp canvas 直绘） */

/* 日历信息编码资产（WeatherUI 节日/周末/节气，恒定；LCD 肤 uiMonoMap 落墨阶） */
#define UI_CAL_RED uiMonoMap(0xE05050)     /* 节日红 */
#define UI_CAL_WEEKEND uiMonoMap(0xB06868) /* 周末暗红 */
#define UI_CAL_TERM uiMonoMap(0x70B8A0)    /* 节气青 */
#define UI_LIGHT_CARD uiMonoMap(0xFFFFFF)       /* 浅肤日历白卡底（C3 卡片分区） */
#define UI_LIGHT_CARD_EDGE uiMonoMap(0xD0D6DC)  /* 浅肤日历白卡边 */
#define UI_CAL_WEEKEND_LIGHT uiMonoMap(0xC04040) /* 浅肤周末红加深（0xB06868 浅底不可读；C1 苹果风） */

/* 宣纸像素格栅覆层（2026-10-26：A8 320×170 全屏 3px 格点，仅 UI_SKIN_PAPER 挂顶层） */
extern const lv_image_dsc_t uiLcdGridImg;
void uiLcdGridApply(void); /* uiSkinSet 内自动调；启动链/设置页换肤无需另行调用 */

/* 扫码 QR 黑白（可读性语义，永不皮肤化——互审 P2-4） */
#define UI_QR_DARK 0x000000
#define UI_QR_LIGHT 0xFFFFFF
/* （UI_ON_WARN 已上移恒定层段=uiConstOnWarn() 肤感知；此处旧字面量定义曾因宏重定义
 *  覆盖访问器致浅肤 VHF 块墨底墨字，2026-10-26 清除——改宏时先 grep 全头防重复定义） */

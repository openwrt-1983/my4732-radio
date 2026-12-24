/**
 * @file RadioUiWheel.cpp
 * @brief 波段半圆轮盘 v3（docs/半圆波段轮盘方案.md：右缘半圆悬浮形态，双击/菜单「波段」）
 *
 * 形态（方案 §3/§4，丝滑化后为不透明黑底）：21 逻辑项仍走 5 物理卡
 * 环形窗口（v2.5/v2.6 机制逐字保留：s_focus 逻辑真值 + moveOne 全量重分配 + 出屏卡立即
 * 换绑），卡中心沿 R=88 半圆排布（圆心=屏右缘中点 320,85），|θ| 三关键帧分段线性
 * 驱动全部视觉量（波段名缩放/卡宽/名色/名 opa/汉字标签渐显——互审 P0-2：实现即表，
 * 禁另造公式）。菜单底=**半圆黑盘**（圆心=屏右缘中点、R=156、只透 15%——2026-10-09 用户
 * 口径「弧形的黑盘」，取代原焦点矩形底板）+ 2px 暗琥珀轨道弧。
 * 标签锚=槽位中心相对偏移（§3.4：上下端「半墨没入屏缘」对称；互审 P0-6：沿旧卡顶
 * 固定偏移会导致上端文字全出屏、下端全可见的不对称）。
 * 动效（方案 §5）：角度 θ 补间 300ms（连转 ease_out、跨步 smoothstep，节奏同现行）；
 * 跨缝卡插值起点=目标角+方向·22°（弧外绕入，不横穿弧顶——互审 P0-1）；打开=半径展开
 * 0.5→1（独立 sentinel var+独立 cb 不与滚动互杀——互审 P0-4）+200ms 整层淡入；
 * 关闭瞬切。z 序按槽位强制（互审 P0-7）。层挂 LV_EVENT_DELETE 兜底（互审 P2-4）。
 * 丝滑化（§14，2026-10-10 用户拍板 C 案）：层不透明纯黑底（覆盖短路恢复、底层绘制
 * 全跳过、打开期间底层不可见）+盘装饰预渲染位图（wheel_disc 取代 4 矢量对象）。
 * 交互（§16 跟随制+§17.2-B 跨页留存）：旋转/HOLD=移动；焦点停稳自动落地
 * （波段→底层实时跟切；NET→带盘跳网收页；网收页波段→hook 挂起后带盘跳回收音机页；
 * 盘挂 layer_top 跨页全程存活，层删除仅发生在用户关闭/无关切页观察者收盘）；
 * 短按=立即落地+关闭（§16 退役 uiToast 弹窗）；长按/双击=仅关闭（D3：跟随制无物可撤，
 * 已跟切状态保留；收音机页长按经 uiMenuCloseAll 补关轮盘）。
 * 3s 自动关闭（D5：到点先兑现挂起停稳再关——§16.1.1 取代 §15-D2「B 仅隐藏」）。
 */
#include "UiFont.h" /* uiFontSmall：密排豁免页恒 14 */
#include "RadioUiPriv.h"
#include "RadioUI.h" /* §17.22：uiBandListOpenAt 兜底接管+BandApplyFn typedef */
#include "UiTheme.h"
#include "AppUI.h" /* app_ui_go（NET 确认跳转网络收音机页，v2.13） */
#include "wheel_disc.h"
#include "CrashLog.h" /* §17.10 呼起水位快照/内存门 */
#include "wheel_gear.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string.h>
#ifdef ARDUINO
#include "sdkconfig.h" /* §17.21 创建窗外置优先：出厂 malloc 阈值编译期缺省（AirPlay src 同款先例） */
#include "esp_heap_caps.h"
#include "esp_memory_utils.h" /* esp_ptr_external_ram（§17.21 阈值协作探针；main.cpp §17.16 先例） */
#ifndef CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL
#define CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL 4096 /* 兜底：sdkconfig.h 缺宏时取 core3.3.12 实测值 */
#endif
/* §17.21 门限具名（码审 P2-5：与方案文档/串口/crashlog 校准同源）；置顶=wheelTintEnsure
 * 条件 tint（§17.21.7.1 P1-3）先于窗函数用到 */
#define WHEEL_GATE_FREE_KB 8        /* 内部地板：轮盘自身内部≈0；系统活性地板；
                                     * 低水位组合场景验收不过则回调 10K（码审 P1-1） */
#define WHEEL_GATE_LARGEST_KB 1     /* 单笔内部需求：2→1（v4 主修：15K 误拦归因于此） */
#define WHEEL_GATE_PS_FREE_KB 64    /* PSRAM 真耗尽防线：384→64（v4） */
#define WHEEL_GATE_PS_LARGEST_KB 8  /* PSRAM 连续块地板：176K→8K（v4.1：LVGL 无判空
                                     * 路径防线，覆盖 2560B 条带+~4.8K 变换层） */
#endif

/* 【2026-11-05 用户定案：轮盘去 NET 项】原第 21 逻辑项 NET（跨应用直达网收页）
 * 整链退役——轮盘职责收敛为收音机页内频段选择器；网收↔收音机切换回归主菜单。
 * keep-open 带盘跳页/s_bandApplyHook 跨页落地链随 NET 项一并退役（互审 P2-8）。
 * N 恒定 BAND_COUNT（=既有 uiNetRadioEnabled()==0 生产态几何，零适配风险） */
static int s_wheelN = BAND_COUNT; /* 层存续期内恒定（2026-11-05 起不再动态定格） */
static int wheelN(void) { return s_wheelN; }

/* ===== 弧形几何（方案 §3.1 基准参数） ===== */
#define ARC_R 88.0f            /* 半径：焦点中心 (232,85)，弧顶距焦点卡左缘 177px 留底层 */
#define ARC_CX 320.0f          /* 圆心=屏右缘垂直中点 */
#define ARC_CY 85.0f
#define ARC_TH_EDGE 74.0f      /* ±2 外槽角度（视觉量表末端；>90° 即出屏） */
#define ARC_WRAP_SWEEP 22.0f   /* 跨缝绕行角：起点=|θ_slot|+22°>90° 刚出屏（互审 P1-8） */
/* 盘装饰=预渲染位图（§14.2 丝滑化，2026-10-10 用户拍板 C 案）：
 * 盘（左半 R142 黑 0x101018 只透 5%）+盘缘金环（R142 骑缝 2px 琥珀）合成为
 * wheel_disc（320×170 RGB565A8，tools/gen_wheel_disc.py 生成）——层内 1 个 lv_image
 * 取代原 4 个矢量对象（带/帽/金边/轨道弧），粗弧矢量光栅化从每帧变生成期一次。
 * 轨道弧按互审实证「被盘盖住本就不可见」未画入（维持现状观感） */
#define ARC_DIR_SIGN (+1.0f)   /* 正转方向符号（方案 D4：sim 两方向出图后可翻转，仅改此处） */
#define WHEEL_BTN_H 112        /* 卡高统一（透明容器不缩，方案 §3.5） */
/* 槽位角：0=焦点、1=+1 翼（下）、2=+2 外（下屏角）、3=−2 外（上屏角）、4=−1 翼（上）。
 * ±2 槽中心落屏角 (295.7, 0.4/169.6)，配合 §3.4 锚点成「半墨没入屏缘」对称 */
static const float ARC_TH[5] = {0.0f, 40.0f, 74.0f, -74.0f, -40.0f};

/* ===== 视觉量三关键帧表（方案 §3.2：|θ| 0°/40°/74° 分段线性） ===== */
#define ARC_W_KEY 110.0f, 60.0f, 40.0f       /* 卡宽 */
#define ARC_SCALE_KEY 256.0f, 195.0f, 118.0f /* 波段名 transform_scale */
#define ARC_NAME_DY_KEY (-3.0f), 8.0f, 0.0f /* 名 ink 中心相对槽位中心偏移（§3.4；焦点 −3：
                                              * 上下隙配平——焦点组下移 8.3px，上隙 18.8/下隙 19.4 对称（用户 beta 反馈：原 10.8 vs 27.4） */
#define ARC_MIX_KEY 255.0f, 128.0f, 0.0f     /* 名色 mix（AMBER↔DIM）权重 */
#define ARC_NAME_OPA_KEY 255.0f, 230.0f, 190.0f /* 名 opa（互审 P0-2 显式表） */

/* 5s 自动关闭（§17.10 用户拍板 3s→5s；D5 语义不变：到点先兑现挂起停稳再关） */
#define WHEEL_AUTOCLOSE_MS 5000

/* ===== 实时跟切状态（§16，2026-10-11 用户批准：焦点即现状） =====
 * 焦点变更只刷新 UI 并重启停稳计时；停稳后若焦点≠已生效项，执行一次落地。
 * §17.3 常数：LOCAL=波段项（2026-11-05 起唯一路径——NET/hook 跨页路径退役，
 * CROSS 无使用者） */
#define WHEEL_SETTLE_LOCAL 150 /* §17.18 立（250→150）；§17.19 起纯波段路径改「转动中直达」不再吃停稳，本值仅余兜底/回退开关 */
#define WHEEL_TWEEN_MS 250     /* §17.20：180→250（用户真机对比后拍板，动画更舒展）；历程=300 立→180（17.18）→100（17.19 瞬跳撤销）→180（66）→250；连转 ease-out 判定窗/isBusy 同步取它 */
static int s_appliedItem = -1;       /* 功能当前所在逻辑项（打开=呼出项；落地后=焦点） */
static bool s_pendSettle = false;    /* 停稳计时进行中（每次旋转重启） */
static uint32_t s_wheelSettleAt = 0; /* 停稳计时基准（命名避开 NetRadioUI 既有 s_settleAt——互审 P2-9） */
static bool wheelApplyFocus(int sel); /* 前置：uiWheelTick 停稳块调用（定义在落地小节） */
static void wheelGoWatch(const AppPage *next); /* 前置：OpenAt 注册（定义在落地小节） */


/* ===== 运行态 ===== */
static lv_obj_t *wheelLayer = NULL;
static lv_obj_t *s_disc = NULL;   /* 盘装饰位图（盘+金环；盘色 5% 透=终裁形态） */
static lv_obj_t *s_gear = NULL;  /* 盘心齿轮（lv_image，位图 wheel_gear；拨轮转动时旋转） */

/* ===== 盘装饰跟肤（P2.5 用户需求：金环/齿轮随主题色） =====
 * wheel_disc/wheel_gear 是 flash 常量位图（§14 短路优化），金色域像素运行期重映射为
 * 当前皮肤 brand 色——懒分配 PSRAM 缓存（>16K 自动落 PSRAM），呼出时按肤重做，
 * 换肤后 s_tintSkin 不匹配自动重建；分配失败回退原位图（恒定金，不阻断功能）。
 * 等比映射以 GOLD(255,179,0) 为基准：out=brand×(orig/金)，保抗锯齿渐变；
 * brand=0xFFB300（玄金/鎏金）时数学恒等（零视觉变化），沧青下金环变青。 */
static uint8_t *s_discTint = NULL; /* 重着色 RGB565A8 全量缓存（RGB 平面被改/A8 平面原样） */
static uint8_t *s_gearTint = NULL;
static int s_tintSkin = -1;        /* 已重着色皮肤 id；-1=未做 */
static lv_image_dsc_t s_discDsc;   /* 运行期 dsc 副本（data 指缓存） */
static lv_image_dsc_t s_gearDsc;

/* 金色域判定：R 高位且 B 低位（主体 0xFFB300，G 168~252 覆盖抗锯齿；排除盘心暗底/青/白） */
static inline bool wheelIsGold(uint32_t r8, uint32_t g8, uint32_t b8)
{
    (void)g8;
    return r8 >= 0xB0 && b8 <= 0x3F;
}

/* 盘体重着色（disc 专用，gear 不含盘体域）：金域→brand（luma 映射）+
 * 盘体域（DISC_COLOR 0x101018@5%透，565=0x2083）→浅盘色——浅肤（页底 luma>128）自动启用
 * iPod 白转盘语义；暗肤替换色=原值即像素级恒等 */
#define RGB565_FROM(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
#define WHEEL_DISC_565 0x2083 /* DISC_COLOR 16,16,24 的 565（pieslice 精确填充同色，机检豁免符号） */
static void wheelDiscRemap(uint8_t *rgbPlane, size_t nPx, uint32_t brand, uint32_t pageBg)
{
    const uint32_t br = (brand >> 16) & 0xFF, bg = (brand >> 8) & 0xFF, bb = brand & 0xFF;
    uint32_t pl = (((pageBg >> 16) & 0xFF) * 77 + ((pageBg >> 8) & 0xFF) * 150 + ((pageBg)&0xFF) * 29) >> 8;
    bool light = pl > 128;
    uint16_t discSub = light ? RGB565_FROM((UI_WHEEL_DISC_LIGHT >> 16) & 0xFF, (UI_WHEEL_DISC_LIGHT >> 8) & 0xFF, UI_WHEEL_DISC_LIGHT & 0xFF) : WHEEL_DISC_565; /* 浅盘色=UI_WHEEL_DISC_LIGHT（UiTheme） */
    for (size_t i = 0; i < nPx; i++)
    {
        uint16_t p = (uint16_t)(rgbPlane[i * 2] | (rgbPlane[i * 2 + 1] << 8));
        uint32_t r8 = p >> 8, g8 = (p >> 3) & 0xFC, b8 = (p << 3) & 0xF8; /* 565→888 高位对齐 */
        uint32_t luma = (r8 * 77 + g8 * 150 + b8 * 29) >> 8;
        if (wheelIsGold(r8, g8, b8))
        {
            uint32_t nr = br * luma / 180, ng = bg * luma / 180, nb = bb * luma / 180;
            if (nr > 255) nr = 255;
            if (ng > 255) ng = 255;
            if (nb > 255) nb = 255;
            uint16_t q = (uint16_t)(((nr >> 3) << 11) | ((ng >> 2) << 5) | (nb >> 3));
            rgbPlane[i * 2] = (uint8_t)(q & 0xFF);
            rgbPlane[i * 2 + 1] = (uint8_t)(q >> 8);
        }
        else if (light && luma < 60)
        {
            /* 盘体域=暗色（DISC 5% 透预乘/抗锯齿致精确值漂移，用 luma 阈值放宽）；
             * 孔（A=0）RGB 改写无视觉影响；暗肤直接跳过=恒等 */
            rgbPlane[i * 2] = (uint8_t)(discSub & 0xFF);
            rgbPlane[i * 2 + 1] = (uint8_t)(discSub >> 8);
        }
    }
}

static void wheelTintRemap(uint8_t *rgbPlane, size_t nPx, uint32_t brand)
{
    const uint32_t br = (brand >> 16) & 0xFF, bg = (brand >> 8) & 0xFF, bb = brand & 0xFF;
    for (size_t i = 0; i < nPx; i++)
    {
        uint16_t p = (uint16_t)(rgbPlane[i * 2] | (rgbPlane[i * 2 + 1] << 8));
        uint32_t r8 = p >> 8, g8 = (p >> 3) & 0xFC, b8 = (p << 3) & 0xF8; /* 565→888 高位对齐 */
        if (!wheelIsGold(r8, g8, b8))
            continue;
        /* 亮度系数映射：t=像素亮度/金亮度（整数 luma 77/150/29），out=brand×t——
         * 保通道齐全（首版等比分量映射把 brand 蓝通道乘金 B=0 → 沧青变绿的根因），
         * 抗锯齿混合黑→t 低→暗 brand 渐变保留；高光 t>1 由 clip 自然限幅 */
        uint32_t luma = (r8 * 77 + g8 * 150 + b8 * 29) >> 8;
        uint32_t nr = br * luma / 180, ng = bg * luma / 180, nb = bb * luma / 180; /* 金 luma≈180 */
        if (nr > 255) nr = 255;
        if (ng > 255) ng = 255;
        if (nb > 255) nb = 255;
        uint16_t q = (uint16_t)(((nr >> 3) << 11) | ((ng >> 2) << 5) | (nb >> 3));
        rgbPlane[i * 2] = (uint8_t)(q & 0xFF);
        rgbPlane[i * 2 + 1] = (uint8_t)(q >> 8);
    }
}

/* LCD 肤残金清扫：金域 AA 混色（wheelIsGold 阈外暖色，#886408 族）→ brand×luma 同金公式。
 * 2026-10-26 验收机检抓出（浅肤轮盘弧缘金点划）；中性灰阶 chroma≤28 不触碰 */
static void wheelWarmSweep(uint8_t *rgbPlane, size_t nPx, uint32_t brand)
{
    const uint32_t br = (brand >> 16) & 0xFF, bg = (brand >> 8) & 0xFF, bb = brand & 0xFF;
    for (size_t i = 0; i < nPx; i++)
    {
        uint16_t p = (uint16_t)(rgbPlane[i * 2] | (rgbPlane[i * 2 + 1] << 8));
        uint32_t r8 = p >> 8, g8 = (p >> 3) & 0xFC, b8 = (p << 3) & 0xF8; /* 565→888 高位对齐 */
        uint32_t mx = r8 > g8 ? (r8 > b8 ? r8 : b8) : (g8 > b8 ? g8 : b8);
        uint32_t mn = r8 < g8 ? (r8 < b8 ? r8 : b8) : (g8 < b8 ? g8 : b8);
        if (mx - mn <= 28)
            continue;
        uint32_t luma = (r8 * 77 + g8 * 150 + b8 * 29) >> 8;
        uint32_t nr = br * luma / 180, ng = bg * luma / 180, nb = bb * luma / 180;
        if (nr > 255) nr = 255;
        if (ng > 255) ng = 255;
        if (nb > 255) nb = 255;
        uint16_t q = (uint16_t)(((nr >> 3) << 11) | ((ng >> 2) << 5) | (nb >> 3));
        rgbPlane[i * 2] = (uint8_t)(q & 0xFF);
        rgbPlane[i * 2 + 1] = (uint8_t)(q >> 8);
    }
}

static const void *wheelTintedSrc(const lv_image_dsc_t *src, uint8_t **cache, size_t *outSize)
{
    if (!*cache)
    {
#ifdef ARDUINO
        /* §17.11 复查 P2-2：显式 PSRAM（gear 10.8KB<16K 默认落内部堆——沧青肤下会吃
         * 内存门预算；与「装饰位图 PSRAM 口径」一致）；失败回退默认堆再回退原位图 */
        *cache = (uint8_t *)heap_caps_malloc(src->data_size, MALLOC_CAP_SPIRAM);
        if (!*cache)
            *cache = (uint8_t *)malloc(src->data_size);
#else
        *cache = (uint8_t *)malloc(src->data_size);
#endif
        if (!*cache)
            return src->data;
    }
    memcpy(*cache, src->data, src->data_size);
    /* §17.1 顺修（互审 P2-3）：像素数=data_size/3（RGB565A8=2B RGB+1B A8/像素）；
     * 原 /2 把 A8 平面当 565 像素重写（沧青肤 ~40 像素 alpha 被改）。
     * LCD 肤追加残金清扫（金域 AA 漏网→brand） */
    wheelTintRemap(*cache, src->data_size / 3, uiHexBrand());
    if (uiSkinIsLcd())
        wheelWarmSweep(*cache, src->data_size / 3, uiHexBrand());
    *outSize = src->data_size;
    return *cache;
}

/* 呼出时调用：按当前皮肤重着色并装配运行期 dsc（换肤自动重做；玄金/鎏金=数学恒等零开销视觉） */
static void wheelTintEnsure(void)
{
    int skin = (int)uiSkinGet();
    if (s_tintSkin == skin && s_discTint)
        return;
    s_discDsc = wheel_disc;
    s_gearDsc = wheel_gear;
    if (uiHexBrand() == 0xFFB300)
    {
        /* 玄金/鎏金 brand=金：原位图像素级恒等，直挂常量零拷贝 */
        s_discDsc.data = wheel_disc.data;
        s_gearDsc.data = wheel_gear.data;
    }
    else
    {
        /* disc=盘体域浅化+金域→brand；gear 仅金域→brand */
        size_t ds = 0, gs = 0;
        if (!s_discTint)
        {
#ifdef ARDUINO
            /* §17.21.7 v4.1 条件 tint（互审 P1-3 自我饿死带）：装饰缓存不得把 PSRAM
             * 运行余量吃到门地板（64K）以下——不足则整组 flash 回退（盘体浅化/金环
             * 跟肤/齿轮跟肤全部不做，原金色呈现；视觉降级用户明示可接受）；重开时
             * 重查自适应（PSRAM 回涨自动恢复跟肤）。caps 读数不受窗口阈值影响 */
            if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) <
                (uint32_t)(wheel_disc.data_size + WHEEL_GATE_PS_FREE_KB * 1024))
            {
                s_discDsc.data = wheel_disc.data;
                s_gearDsc.data = wheel_gear.data;
                return;
            }
#endif
            s_discTint = (uint8_t *)malloc(wheel_disc.data_size);
            if (!s_discTint)
            {
                s_discDsc.data = wheel_disc.data;
                s_gearDsc.data = wheel_gear.data;
                return;
            }
        }
        memcpy(s_discTint, wheel_disc.data, wheel_disc.data_size);
        /* 像素数=data_size/3（RGB565A8=2B RGB+1B A8/px，§17.1 同款）。
         * 域逻辑=wheelDiscRemap（浅页：盘体暗域→UI_WHEEL_DISC_LIGHT 浅霜、金域→brand——
         * LCD 浅肤即「浅色底」；LCD 肤追加残金清扫）。
         * 2026-10-26 用户反馈浅肤轮盘「黑底黑字」不可接受，弃整盘 uiMonoMap 盲映射
         * （暗烟盘体保亮度=仍暗），改用经典浅盘域逻辑+清扫 */
        wheelDiscRemap(s_discTint, wheel_disc.data_size / 3, uiHexBrand(), uiHexBg());
        if (uiSkinIsLcd())
            wheelWarmSweep(s_discTint, wheel_disc.data_size / 3, uiHexBrand());
        s_discDsc.data = s_discTint;
        s_gearDsc.data = (const uint8_t *)wheelTintedSrc(&wheel_gear, &s_gearTint, &gs);
    }
    s_tintSkin = skin;
}
static float s_gearCur = 0;      /* 齿轮当前角（0.1° 单位；插值状态量，重开保留相位） */
static float s_gearTarget = 0;   /* 齿轮目标角（0.1°；每有效格 +360，即一齿节距） */
struct WheelCard
{
    lv_obj_t *card;
    lv_obj_t *lblName;   /* 波段名（ASCII，montserrat_24，全卡显示+缩放） */
    lv_obj_t *lblRange;  /* 频率范围（montserrat_14，仅焦点渐显）——与名紧凑成组（2026-10-09 布局优化） */
    int item;            /* 绑定的逻辑波段 idx */
};
static WheelCard s_card[5];
static int s_focus = 0;
/* 2026-11-05 NET 项退役：跨页停稳档（WHEEL_SETTLE_CROSS）无剩余使用者，恒本页波段档
 * ——wheelSettleMs 收敛为常量（原判据 s_focus==WHEEL_NET_ITEM||hook 均已删） */
static uint32_t wheelSettleMs(void)
{
    return WHEEL_SETTLE_LOCAL;
}

static int s_slotOfCard[5];             /* 卡→槽位反向映射（倒计时卡定位+z 序） */
static bool s_animating = false;
static uint32_t s_wheelOpenAt = 0;      /* 3s 自动隐藏计时基准 */
static bool s_wheelTiming = false;      /* 计时进行中（0 值可能是合法时间戳，哨兵须用 bool） */
static uint32_t s_lastStartMs = 0;
static bool s_easeOut = false;
static int s_animSentinel = 0;          /* 滚动补间哨兵 var */
static int32_t s_expandSentinel = 0;    /* 半径展开哨兵 var（独立 var+cb 不与滚动互杀，P0-4） */
static float s_radiusK = 1.0f;          /* 展开半径系数 0.5→1（打开动画，§5.2） */
/* 补间锚点=角度（不归一化：连转接力 θ0=当前视觉角连续累计，仅稳态取表值——互审 P0-1/
 * P1 交界：±74° 归一化会让中间态锚点跳变） */
static float s_curTh[5], s_th0[5], s_th1[5];

/* ===== 波段范围文本（§17.17 副标题单位治理，用户定案）：VHF（=全表唯一 baseMod==MOD_FM
 * 行，显示名可被改名不作判据）MHz 一位小数、整数端去尾 .0、缀「M」；其余全波段 kHz
 * 整数纯数字（§15.1.3 去单位延续；MW3 1700-3500 旧版误显 1.7-3.5 顺手修复）。
 * 不变式：VHF 端点落 100k 网格（地区表），%100 截断无精度损失。NET 卡早退不进本函数 */
static void bandRangeText(uint8_t band, char *buf, size_t sz)
{
    const RadioBandInfo &b = RADIO_BANDS[band];
    if (b.baseMod == MOD_FM)
    {
        uint32_t e[2] = {b.loKhz, b.hiKhz};
        char side[2][8]; /* 最长 "87.5"=5B，8 富余 */
        for (int i = 0; i < 2; i++)
        {
            if (e[i] % 1000 / 100 == 0) /* 整数 MHz：去尾 .0（87.0→87） */
                snprintf(side[i], sizeof(side[i]), "%lu", (unsigned long)(e[i] / 1000));
            else /* 一位小数（87.5→87.5；65.9→65.9） */
                snprintf(side[i], sizeof(side[i]), "%lu.%lu", (unsigned long)(e[i] / 1000),
                         (unsigned long)(e[i] % 1000 / 100));
        }
        snprintf(buf, sz, "%s-%sM", side[0], side[1]);
    }
    else /* 非 VHF 一律 kHz 数字（无单位；与 VHF 的 M 形成口径区分） */
        snprintf(buf, sz, "%lu-%lu", (unsigned long)b.loKhz, (unsigned long)b.hiKhz);
}

/* 逻辑项 → 槽位（0..4）；不在窗口返回 -1 */
static int slotOfItem(int item, int focus)
{
    const int N = wheelN();
    int r = (item - focus + N) % N;
    if (r == 0) return 0;
    if (r == 1) return 1;
    if (r == 2) return 2;
    if (r == N - 1) return 4; /* 左翼 f-1 */
    if (r == N - 2) return 3; /* 左外 f-2 */
    return -1;
}

/* 卡内容换绑（三个 label）——2026-11-05 起 NET 卡退役（轮盘纯频段选择器） */
static void cardBind(int c, int item)
{
    s_card[c].item = item;
    char buf[24];
    lv_obj_set_style_text_font(s_card[c].lblRange, &lv_font_montserrat_14, 0);
    lv_label_set_text(s_card[c].lblName, RADIO_BANDS[item].name);
    bandRangeText(item, buf, sizeof(buf));
    lv_label_set_text(s_card[c].lblRange, buf);
}

/* 槽位 → 卡（全量重分配保证槽位双射，恒命中） */
static int cardAtSlot(int slot)
{
    for (int c = 0; c < 5; c++)
        if (s_slotOfCard[c] == slot) return c;
    return 0;
}

/* z 序按槽位强制（互审 P0-7）：±2 外最底、翼次之、焦点最顶。
 * 卡索引随旋转循环移位，不强制则焦点↔翼名 ≤4px 邻接带谁压谁每 5 格翻转 */
static void wheelZAdjust(void)
{
    /* 从底到顶依次 move_foreground（轨道弧/底板是更早 child，保持在卡之下） */
    static const int zOrder[5] = {3, 2, 1, 4, 0};
    for (int z = 0; z < 5; z++)
        lv_obj_move_foreground(s_card[cardAtSlot(zOrder[z])].card);
}

/* 三关键帧分段线性查表（互审 P0-2：|θ| 0/40/74 → 端值；区间外钳位端值） */
static float keyframe3(float thAbs, float v0, float v40, float v74)
{
    if (thAbs <= 0.0f) return v0;
    if (thAbs < 40.0f) return v0 + (v40 - v0) * (thAbs / 40.0f);
    if (thAbs < ARC_TH_EDGE) return v40 + (v74 - v40) * ((thAbs - 40.0f) / (ARC_TH_EDGE - 40.0f));
    return v74;
}

/* ===== 每帧布局（角度 → 几何/缩放/色/opa；跨缝已在锚点处理，此处纯查表） ===== */
static void applyFrame(void)
{
    /* 盘心齿轮旋转（互审 P0-2：放 applyFrame 开头——wheelAnimCb/expandAnimCb/uiWheelTick
     * 三条驱动路径都会调到，覆盖打开首帧同步；死区 0.5° 贴齐消 float 残差） */
    {
        float diff = s_gearTarget - s_gearCur;
        if (fabsf(diff) < 5.0f)
            s_gearCur = s_gearTarget;
        else
            s_gearCur += diff * 0.25f;
        if (s_gear)
        {
            int32_t a = ((int32_t)s_gearCur / 10) % 3600;
            if (a < 0) a += 3600;
            lv_image_set_rotation(s_gear, a);
        }
#ifndef ARDUINO
        fprintf(stderr, "[wheelgear] cur=%.1f target=%.1f\n",
                (double)s_gearCur, (double)s_gearTarget);
#endif
    }

    for (int c = 0; c < 5; c++)
    {
        float th = s_curTh[c];
        float thAbs = fabsf(th);
        float rad = th * 3.14159265f / 180.0f;
        float cx = ARC_CX - ARC_R * s_radiusK * cosf(rad);
        float cy = ARC_CY + ARC_R * s_radiusK * sinf(rad);
        float w = keyframe3(thAbs, ARC_W_KEY);
        float focusMix = 1.0f - thAbs / 40.0f; /* 1=焦点 0=翼（展开期名 opa 加权用） */
        if (focusMix < 0.0f) focusMix = 0.0f;

        /* 卡容器（透明）：槽位坐标=卡中心（互审 P1-7），pos=(x−w/2, y−56) */
        lv_obj_set_pos(s_card[c].card, (lv_coord_t)(cx - w / 2 + 0.5f), (lv_coord_t)(cy - 56 + 0.5f));
        lv_obj_set_size(s_card[c].card, (lv_coord_t)(w + 0.5f), WHEEL_BTN_H);

        /* 波段名：pivot=自身中心，未变换框中心对准「槽位中心+Δy」（§3.4 锚点，
         * 缩放后视觉中心=pivot 不漂移；互审 P0-6） */
        lv_obj_t *nm = s_card[c].lblName;
        int32_t selfW = lv_obj_get_self_width(nm);
        int32_t selfH = lv_obj_get_self_height(nm);
        float nameDy = keyframe3(thAbs, ARC_NAME_DY_KEY);
        if (selfW > 0 && selfH > 0)
        {
            lv_obj_set_style_transform_pivot_x(nm, selfW / 2, 0);
            lv_obj_set_style_transform_pivot_y(nm, selfH / 2, 0);
            int32_t scale = (int32_t)(keyframe3(thAbs, ARC_SCALE_KEY) + 0.5f);
            lv_obj_set_style_transform_scale_x(nm, scale, 0);
            lv_obj_set_style_transform_scale_y(nm, scale, 0);
            /* 名锚定（相对卡，卡中心=卡顶+56）：框顶=56+Δy−selfH/2（§3.4/P0-6）；
             * x 回弧顶居中（单弧体系：焦点组在弧上，菜单移动路线=弧本身） */
            lv_obj_align(nm, LV_ALIGN_TOP_MID, 0,
                         (lv_coord_t)(WHEEL_BTN_H * 0.5f + nameDy - selfH * 0.5f + 0.5f));
        }
        lv_obj_set_style_text_color(nm,
                                    lv_color_mix(lv_color_hex(uiHexBrand()), lv_color_hex(uiHexBrandDim()),
                                                 (lv_opa_t)(keyframe3(thAbs, ARC_MIX_KEY) + 0.5f)), 0);
        /* 名 opa（显式表）；展开期侧翼再乘 k（焦点立即满显，互审 P1-6） */
        float nameOpa = keyframe3(thAbs, ARC_NAME_OPA_KEY) * (1.0f - focusMix * (1.0f - s_radiusK));
        lv_obj_set_style_text_opa(nm, (lv_opa_t)(nameOpa + 0.5f), 0);

        /* 范围：仅焦点邻域渐显（方案 §3.2 表：翼起恒 0；废除旧卡宽输入的
         * wheel_clamp_opa——互审 P0-2）。
         * ink 中心=槽位中心+19（y104=组居中盘心，§13.4）；x 与名同组回弧顶居中 */
        lv_opa_t rangeOpa = (lv_opa_t)(keyframe3(thAbs, 255.0f, 0.0f, 0.0f) + 0.5f);
        lv_obj_set_style_opa(s_card[c].lblRange, rangeOpa, 0);
        lv_obj_align(s_card[c].lblRange, LV_ALIGN_TOP_MID, 0, 72); /* §15.2 主副拉近：间隙 11.5→5.5px，中心 y108.5 */

        /* 3s 倒计时 → 焦点槽卡范围标签文字亮度衰减（亮→暗灰，弱提示；§16.1.1：
         * 3s 到点先兑现停稳再关——焦点项在停稳 400ms 时已生效）。
         * 顺修旧 c==0 硬编码：转格后焦点槽卡已非卡 0（c4255d2^ 快照口径） */
        if (s_slotOfCard[c] == 0 && s_wheelTiming)
        {
            uint32_t elapsed = uiMillis() - s_wheelOpenAt;
            int32_t remain = (int32_t)WHEEL_AUTOCLOSE_MS - (int32_t)elapsed;
            if (remain < 0) remain = 0;
            lv_opa_t ratio = (lv_opa_t)((int32_t)remain * 255 / WHEEL_AUTOCLOSE_MS);
            lv_obj_set_style_bg_opa(s_card[c].lblRange, LV_OPA_TRANSP, 0);
            /* 基色 uiHexFg2()（令牌化；行内符号豁免零裸色值机检），终点 0x5A6470 暗灰 */
            lv_obj_set_style_text_color(s_card[c].lblRange,
                                        lv_color_mix(lv_color_hex(uiHexFg2()), lv_color_hex(0x5A6470), ratio), 0);
        }
#ifndef ARDUINO
        /* sim 断言钩子（方案 §9）：逐卡逻辑几何+名/范围 label 实坐标 */
        lv_area_t nco, rco;
        lv_obj_get_coords(s_card[c].lblName, &nco);
        lv_obj_get_coords(s_card[c].lblRange, &rco);
        fprintf(stderr, "[wheelbbox] c=%d slot=%d th=%.1f w=%.0f nopa=%.0f nm=(%d,%d,%d,%d) rn=(%d,%d,%d,%d) sc=%d item=%d rc=%06X t=%u t0=%u\n",
                c, s_slotOfCard[c], (double)th, (double)w, (double)nameOpa,
                (int)nco.x1, (int)nco.y1, (int)nco.x2, (int)nco.y2,
                (int)rco.x1, (int)rco.y1, (int)rco.x2, (int)rco.y2,
                (int)lv_obj_get_style_transform_scale_x(s_card[c].lblName, LV_PART_MAIN), s_card[c].item,
                (unsigned)lv_color_to_u32(lv_obj_get_style_text_color(s_card[c].lblRange, LV_PART_MAIN)) & 0xFFFFFFu,
                (unsigned)uiMillis(), (unsigned)s_wheelOpenAt);
#endif
    }

    /* 半圆黑盘为静态对象（UI 线程外不布局，位置/opa 创建时固定，不随卡动画）；
     * 盘下 5 卡几何完全由上面的薄循环驱动 */
#ifndef ARDUINO
    /* 焦点卡中心坐标（bbox 断言用；与卡 pos 推导同源） */
    {
        float frad2 = s_curTh[cardAtSlot(0)] * 3.14159265f / 180.0f;
        fprintf(stderr, "[wheelfocus] cx=%.1f cy=%.1f k=%.2f\n",
                (double)(ARC_CX - ARC_R * s_radiusK * cosf(frad2)),
                (double)(ARC_CY + ARC_R * s_radiusK * sinf(frad2)),
                (double)s_radiusK);
    }
#endif
}

/* 滚动补间一帧（v 0→1000 线性时间；跨缝卡 θ0 已含绕行起点，统一插值） */
static void wheelAnimCb(void *var, int32_t v)
{
    (void)var;
    float t = (float)v / 1000.0f;
    float tp = s_easeOut ? (1.0f - (1.0f - t) * (1.0f - t))
                         : (t * t * (3.0f - 2.0f * t));
    for (int c = 0; c < 5; c++)
        s_curTh[c] = s_th0[c] + (s_th1[c] - s_th0[c]) * tp;
    applyFrame();
}

/* 打开半径展开一帧（方案 §5.2：0.5→1 ease-out；独立 sentinel/cb——互审 P0-4/P0-5） */
static void expandAnimCb(void *var, int32_t v)
{
    (void)var;
    float t = (float)v / 1000.0f;
    float tp = 1.0f - (1.0f - t) * (1.0f - t);
    s_radiusK = 0.5f + 0.5f * tp;
    applyFrame();
}

/* 单格移动（旋转/HOLD 逐格调；连转 WHEEL_TWEEN_MS 内 ease_out 跟手） */
static void moveOne(int d)
{
    const int N = wheelN();
    int nf = ((s_focus + d) % N + N) % N;
    if (nf == s_focus) return;
    s_focus = nf;
    s_gearTarget += d * 1080; /* 盘心齿轮：每有效格 ±108°（约 2.4 齿节距，0.1° 单位；
                               * 用户 beta 反馈原 36° 视觉变化太轻微「动得太慢」——×3）——
                               * 挂早退之后严格跟焦点（互审：uiWheelMove 层加会与 moveOne 早退脱同步） */
    /* v2.6：按目标窗口全量重分配（逐字保留——5 槽应有 item：中心 f、右翼 f+1、
     * 右外 f+2、左外 f-2、左翼 f-1） */
    const int rel[5] = {0, 1, 2, N - 2, N - 1};
    int newSlot[5];
    bool used[5] = {false, false, false, false, false};
    for (int c = 0; c < 5; c++)
    {
        newSlot[c] = slotOfItem(s_card[c].item, nf); /* -1=已出屏 */
        if (newSlot[c] >= 0) used[newSlot[c]] = true;
    }
    int freeSlots[5], freeN = 0;
    for (int slot = 0; slot < 5; slot++)
        if (!used[slot]) freeSlots[freeN++] = slot;
    int fi = 0;
    bool rebound[5];
    for (int c = 0; c < 5; c++)
    {
        rebound[c] = false;
        if (newSlot[c] < 0)
        {
            int slot = freeSlots[fi++];
            cardBind(c, (nf + rel[slot] + N) % N); /* 立即换绑文本（v2.6 纪律） */
            newSlot[c] = slot;
            rebound[c] = true;
        }
        s_slotOfCard[c] = newSlot[c];
    }
    for (int c = 0; c < 5; c++)
    {
        s_th1[c] = ARC_TH[newSlot[c]];
        /* 跨缝卡起点=目标角+d·22°（d=+1 从下角外、d=−1 从上角外绕入——符号与流动
         * 方向同向，互审 P0-1；非跨缝卡从当前视觉角接力=连转平滑） */
        s_th0[c] = rebound[c] ? s_th1[c] + (float)d * ARC_DIR_SIGN * ARC_WRAP_SWEEP
                              : s_curTh[c];
    }
    wheelZAdjust();
    s_easeOut = (uiMillis() - s_lastStartMs < WHEEL_TWEEN_MS) && s_animating;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_animSentinel);
    lv_anim_set_exec_cb(&a, wheelAnimCb);
    lv_anim_set_values(&a, 0, 1000);
    lv_anim_set_time(&a, WHEEL_TWEEN_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_linear);
    lv_anim_start(&a);
    s_animating = true;
    s_lastStartMs = uiMillis();
}

void uiWheelMove(int d)
{
    if (!wheelLayer || lv_obj_has_flag(wheelLayer, LV_OBJ_FLAG_HIDDEN)) return;
    fprintf(stderr, "[wheeldbg] Move d=%d focus_before=%d\n", d, s_focus);
    s_wheelOpenAt = uiMillis(); /* 3s 计时重置（旋转/HOLD 唯一漏斗） */
    s_wheelTiming = true;
    /* §16：重启停稳计时（LOCAL 纯波段路径在下方直达后撤销） */
    s_pendSettle = true;
    s_wheelSettleAt = uiMillis();
    int step = d >= 0 ? 1 : -1;
    int n = d >= 0 ? d : -d;
    if (n < 1) n = 1;
    for (int i = 0; i < n; i++) moveOne(step);
    /* §17.19 B：纯波段路径=转动中直达落地（latest-wins 槽，停稳归零）——
     * 手停→出声 = 最后切换剩余时间（目标 <100ms）。2026-11-05 起 NET/hook
     * 跨页路径退役，恒直达（原判据分支删除） */
    s_pendSettle = false;     /* 直达已落，撤停稳（3s 关闭路径上 wheelApplyFocus 将变 no-op） */
    wheelApplyFocus(s_focus); /* 同波段守卫：s_appliedItem + radio 槽双层（重复落地幂等） */
}

/* §16 停稳尝试（uiWheelTick 200ms 兜底 + uiWheelSettleTick 20ms 快检共用）：
 * 到场=清挂起并落地；返回 true=层已关/跳页发起（调用方立即退出） */
static bool wheelSettleTry(void)
{
    if (!s_pendSettle || uiMillis() - s_wheelSettleAt < wheelSettleMs()) return false;
    s_pendSettle = false;
    return wheelApplyFocus(s_focus);
}

/* 200ms 刷新（§16 停稳落地 + 3s 自动关闭 + 齿轮插值兜底） */
void uiWheelTick(void)
{
    if (uiUst != UST_BANDWHEEL || !wheelLayer) return;
    if (lv_obj_has_flag(wheelLayer, LV_OBJ_FLAG_HIDDEN)) return;
    /* §16 停稳落地（在 3s 块之前——互审 P1-2 定序：同 tick 双条件先兑现停稳）。
     * §17.18：主检已提前到 20ms 快检，此处保留作 200ms 兜底（两处共用 wheelSettleTry） */
    if (wheelSettleTry())
        return; /* NET/hook 路径：层已关+页已切（或挂起），立即退出；波段路径返回 false 继续渲染 */
    if (s_wheelTiming && uiMillis() - s_wheelOpenAt >= WHEEL_AUTOCLOSE_MS)
    {
        /* §16.1.1（D5 立即落地）：3s 到点先兑现挂起停稳再关闭——轮盘消失时焦点=现状 */
        if (wheelApplyFocus(s_focus))
            return;
        uiWheelClose(false); /* 波段路径已落地（或焦点==现状 no-op）：仅剩关闭 */
        return;
    }
    applyFrame(); /* 倒计时文字衰减随流逝变化（200ms 一刷） */
}

/* §17.18 跟手改①：停稳快检（20ms 粒度；此前唯一检查源=200ms refreshTimer，落地被
 * 拖成 250~450ms）。仅停稳块——倒计时/重绘维持 200ms 口径防渲染加负。
 * 收音机页 keyTimerCb 每 20ms 调；内部全守卫，任意态安全（层未开/已隐即返） */
void uiWheelSettleTick(void)
{
    if (uiUst != UST_BANDWHEEL || !wheelLayer) return;
    if (lv_obj_has_flag(wheelLayer, LV_OBJ_FLAG_HIDDEN)) return;
    wheelSettleTry(); /* 返回值=层已关/跳页发起：本路径无后续动作，忽略 */
}

bool uiWheelBusyAnim(void) { return s_animating && (uiMillis() - s_lastStartMs < WHEEL_TWEEN_MS); }

/* ===== 稳态摆放（打开时；槽位=卡索引） ===== */
static void steadyAll(void)
{
    /* 槽位 → 逻辑项：中心 f、右翼 f+1、右外 f+2、左外 f-2、左翼 f-1
     * （v2.6 修复：原 {0,1,2,f-1,f-2} 把左翼/左外内容对调——复现图实锤） */
    const int N = wheelN();
    const int rel[5] = {0, 1, 2, N - 2, N - 1};
    for (int slot = 0; slot < 5; slot++)
    {
        int item = (s_focus + rel[slot] + N) % N;
        cardBind(slot, item); /* 稳态下卡索引=槽位索引 */
        s_curTh[slot] = ARC_TH[slot];
        s_th0[slot] = s_th1[slot] = ARC_TH[slot];
        s_slotOfCard[slot] = slot;
    }
    s_radiusK = 0.5f; /* 展开动画起点（§5.2），expandAnimCb 首帧接管 */
    s_animating = false;
    wheelZAdjust();
    applyFrame();
}

/* 整层淡入 exec（lv_obj_set_style_opa 签名不匹配 lv_anim_exec_xcb_t，包一层） */
static void fadeAnimCb(void *var, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

/* 层析构兜底（互审 P2-4）：清两路动画+悬空静态指针（屏幕被外部销毁时防回调打已删对象） */
static void wheelLayerDeleteCb(lv_event_t *e)
{
    (void)e;
    lv_anim_del(&s_animSentinel, wheelAnimCb);
    lv_anim_del(&s_expandSentinel, expandAnimCb);
    wheelLayer = NULL;
    s_gear = NULL; /* 层析构连带齿轮对象（互审：静态指针防悬空） */
    s_pendSettle = false; /* 页面切换等外部销毁：挂起停稳一并清零（§16 鲁棒性） */
}

bool uiWheelOpenAt(int item); /* 前置：uiWheelOpen 包装用（§17.10 bool 门拦契约） */

/* ===== §17.21 创建期外置优先窗口（视觉/交互零变化的低内存化） =====
 * 事实链：LVGL 池=CLIB malloc（对象/样式/draw_buf 同源）≤出厂阈值(4096B) 的分配
 * 先落内部堆——轮盘 18 对象 ~5-8KB 即水位门保护的账（盘/齿轮跟肤缓存>4K 本就在
 * PSRAM，窗内实际只搬这些小额对象）。窗内把阈值临时降到 1B（>1B 外置优先、双向
 * 回退），对象树全落 PSRAM，轮盘内部堆增量≈0；创建完成立即恢复窗前阈值。
 * 恢复值协作（§17.21.4/§7.11 并行会话碰撞）：网收 Audio 会话窗同用本阈值（512，
 * 持有整个播放会话）——API 无 getter（码审 P2-3），开窗前 2KB 探针读当前形态：
 * 2KB 落 PSRAM=阈值<2K（Audio 窗在场）→ 关窗按 512 归还而非出厂 4096。探针须在
 * enable(1) 之前（窗内一切分配恒外置，探针失义）。已知一阶残余：Audio 窗恰在本
 * 毫秒级窗内被并发打开时关窗会踩掉 512——自愈于其下一轮卸载/装载， documented。
 * 边界（码审 P2-2/3）：窗=进程级全局开关——期间任意核 plain malloc 均外置优先，
 * 新增「plain malloc 后直喂 DMA」路径须重审本窗；阈值写者=esp_psram init、§7.11
 * Audio 窗与本窗（三方任一改值须在此登记对账）。
 * 窗=uiWheelOpenAt 内「旧层删除/go_watch 注册之后 → steadyAll 完」的直线段，
 * 段内禁 lv_obj_del/app_ui_go/早退 return——破窗即阈值滞留 1；FreeRTOS 栈
 * （pvPortMalloc 内部专用）不受阈值支配，属已知边界不承诺。 */
#ifdef ARDUINO
/* §17.21 门限具名（码审 P2-5：与方案文档/串口/crashlog 校准同源）
 * §17.21.7 v4 校准（用户真机 15K 仍被拦，2026-10-21）+ v4.1 互审吸收：
 * - 归因：15K 读数=内存浮层 I: 口径（内部堆），PSRAM 当时 MB 级——实际拦人者=
 *   largest<2K（≤175/176 两版皆然，碎片化常态 2-3K）；largest 2→1 是主修；
 * - psLargest 176K→8K 地板（删净会暴露 LVGL 无判空崩溃路径：齿轮旋转条带 2560B
 *   +卡名 ARGB 变换层 ~4.8K——lv_draw_sw_img.c:526/lv_refr.c:585 lv_malloc 后直接
 *   解引用）；8K 地板在 PSRAM MB 级余量下不会误拦；
 * - psFree 384K→64K 真耗尽防线（窗内分配 PSRAM 失败双向回退内部；金肤零拷贝
 *   不分配 tint，384K 冷账对它纯属误伤）；非金肤 tint 由「条件 tint」自保（见
 *   wheelTintEnsure）——装饰缓存不得把 PSRAM 余量吃到门地板以下；
 * - 注意：运转期条带 2560B（MAX_BUF_SIZE=4*320*2）且关窗后 ≤4096 内部优先——
 *   largest 地板+分配回退是它们的活路；系统性安全来自 PSRAM 余量而非 8K 内部
 *   地板（对象树 5-8K 全量回退时地板兜不住——全量回退仅在 PSRAM 失守时发生） */
#define WHEEL_PROBE_BYTES 2048      /* 阈值形态探针尺寸：>512（Audio 窗值）且 <4096（出厂值），
                                     * 恰好分辨两态 */
static uint32_t s_heapWinRestore = CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL; /* 窗前阈值快照 */
void uiHeapWinOpen(void)
{
    void *p = malloc(WHEEL_PROBE_BYTES); /* 见上：enable(1) 之前探针才有效 */
    if (p)
    {
        /* 码审 P2-6：两态都回写——只写 512 分支会让「Audio 窗退场后」的下次开窗
         * 沿用陈旧 512（全局阈值粘连偏外置直到下轮 Audio 开关自愈） */
        s_heapWinRestore = esp_ptr_external_ram(p) ? 512 : CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL;
        free(p);
    }
    heap_caps_malloc_extmem_enable(1);
    fprintf(stderr, "[heapwin] on (stock=%d restore=%u)\n",
            (int)CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL, (unsigned)s_heapWinRestore);
    fflush(stderr);
}
void uiHeapWinClose(void)
{
    heap_caps_malloc_extmem_enable(s_heapWinRestore);
    fprintf(stderr, "[heapwin] off (restore=%u)\n", (unsigned)s_heapWinRestore);
    fflush(stderr);
}
#endif

void uiWheelOpen(void)
{
    /* 2026-11-05：跨页钩子链已退役（原清 hook 行删除——钩子泄漏防护随钩子机制消亡） */
    RadioStatus st;
    radio_get_status(&st);
    /* §17.23：本函数=波段菜单分发入口（名留历史——收音机页双击/菜单「波段」两处调用；
     * 固定轮盘档失败即阻断+toast，不再无条件兜底——兜底编排已上移 uiBandMenuOpenAt） */
    uiBandMenuOpenAt(st.band);
}

/* §17.10 P1-3：门拦提示——挂 lv_layer_top 的轻量 label（跨页生命周期；uiToast 挂收音机页
 * 屏在网收页不可见且离页即悬空——互审否决跨页复用），2s 自删 */
void uiGateToast(void)
{ /* §17.22 P1-6：toast 移到「轮盘+列表双失败」分支（本函数只提供能力，RadioUiPriv.h 导出） */
    /* §17.22 P1-6：toast 移到「轮盘+列表双失败」分支（本函数只提供能力）——
     * 轮盘门拦后兜底列表大概率开得成，先弹「内存不足」会与随后的列表语义冲突 */
    static lv_obj_t *s_gateToast = NULL; /* §17.11 复查 P2-3：防连拦叠对象（复用/重置） */
    if (s_gateToast && lv_obj_is_valid(s_gateToast))
    {
        lv_label_set_text(s_gateToast, "资源不足"); /* §17.23：按用户原话（字库已验全在库） */
        return;
    }
    lv_obj_t *t = lv_label_create(lv_layer_top());
    lv_obj_set_style_text_font(t, uiFontSmall(), 0);
    lv_obj_set_style_text_color(t, lv_color_hex(uiHexFg()), 0);
    lv_label_set_text(t, "资源不足");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 20);
    lv_obj_add_flag(t, LV_OBJ_FLAG_IGNORE_LAYOUT);
    s_gateToast = t;
    lv_timer_t *tm = lv_timer_create([](lv_timer_t *tmr)
                                     { s_gateToast = NULL; /* 删除时同步置空（悬空指针卫生） */
                                       lv_obj_del((lv_obj_t *)lv_timer_get_user_data(tmr)); lv_timer_del(tmr); },
                                     2000, t);
    if (!tm)
    {
        lv_obj_del(t); /* OOM 防护：无计时器不留孤儿 label（复查 P2-3） */
        s_gateToast = NULL;
    }
}

#ifndef ARDUINO
static int s_simWheelBlocked = 0; /* §17.22 sim 注入：模拟内存门拦（兜底列表全链演练；真机门在上方 ARDUINO 块） */
void uiSimSetWheelBlocked(int on)
{
    s_simWheelBlocked = on;
    fprintf(stderr, "[sim] wheel blocked -> %d\n", on);
    fflush(stderr);
}
#endif

bool uiWheelOpenAt(int item) /* 跨页可呼出（§17.10 P1-4：bool 返回=门拦契约，调用方据此决定状态迁移） */
{
#ifndef ARDUINO
    if (s_simWheelBlocked)
        return false; /* sim 注入门拦：uiWheelOpen 兜底列表接管演练 */
#endif
#ifdef ARDUINO
    /* §17.10 P0-2/P1-4：呼起内存门——heap_caps 内部堆口径（lv_mem_monitor 在 CLIB 下恒零，
     * 互审实证）；门在第一行（旧层删除前），拦=盘/状态机零副作用
     * §17.21 门限重校：内部 12K→8K（轮盘自身内部分配≈0——创建窗外置优先；残余=运转期
     * <4K transform 条带瞬态 ~3.5K+动画结构 ~0.3K，8K=2× 余量）+ PSRAM 双条件
     * （盘缓存 174K 冷账+对象 ~10K+中间层峰值 ~60K+并发余量；暖缓存场景=偏保守不误放） */
    {
        /* caps 掩码对齐 NetLogo/NetRadio 先例（INTERNAL|8BIT——复查 P2-4 家法统一） */
        uint32_t freeKb = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024;
        uint32_t largestKb = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024;
        uint32_t psFreeKb = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024;
        uint32_t psLargestKb = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024;
        /* v4.2（2026-11-02 P1-3）：PSRAM 堆 multi_heap 统计曾被写坏——实测 free=8.2MB 但
         * largest=0/fblocks=0，同时 ps_malloc 8K/64K/256K/1M 全部成功（真分配可用）。
         * 只信计数=轮盘永久被拦（v2.23.190 起真机从未打开）。改为**实际分配探针**：
         * 分配 WHEEL_GATE_PS_LARGEST_KB 并立刻释放，成功即视连续块可用；计数仅作日志。
         * 根因已于 2026-11-02 根修（Radio.cpp 预置表 sizeof(**p) 越界 4.7KB 写坏堆元数据），
         * 探针保留为双保险（统计再被踩坏也不误拦），非掩盖。 */
        bool psProbeOk = false;
        {
            void *p = heap_caps_malloc((size_t)WHEEL_GATE_PS_LARGEST_KB * 1024, MALLOC_CAP_SPIRAM);
            psProbeOk = (p != nullptr);
            if (p) heap_caps_free(p);
        }
        crashlog_note_wheel_open(freeKb, largestKb); /* §17.10 P2-8：呼起快照入 RTC（重启记录页可读/一崩验证）；PSRAM 读数走串口（RTC 结构不动保 magic 连续性） */
        fprintf(stderr, "[wheel] open gate free=%uK largest=%uK ps=%uK psL=%uK probe=%d\n",
                (unsigned)freeKb, (unsigned)largestKb, (unsigned)psFreeKb, (unsigned)psLargestKb,
                (int)psProbeOk);
        fflush(stderr);
        /* §17.11 双条件沿革 + §17.21.7 v4/v4.1：内部总量 8K/单笔 1K；PSRAM 总量 64K
         * 真耗尽防线+连续块 8K（v4.2 起改用分配探针，不受坏计数影响） */
        if (freeKb < WHEEL_GATE_FREE_KB || largestKb < WHEEL_GATE_LARGEST_KB ||
            psFreeKb < WHEEL_GATE_PS_FREE_KB || !psProbeOk)
        {
            /* v4.1：命中维度带 * 号（互审 P2-3，归因零比对）；v4.2：psLargest 维改 probe */
            fprintf(stderr, "[wheel] gate blocked: free %u/%u%s largest %u/%u%s psFree %u/%u%s probe=%d%s\n",
                    (unsigned)freeKb, (unsigned)WHEEL_GATE_FREE_KB, freeKb < WHEEL_GATE_FREE_KB ? "*" : "",
                    (unsigned)largestKb, (unsigned)WHEEL_GATE_LARGEST_KB, largestKb < WHEEL_GATE_LARGEST_KB ? "*" : "",
                    (unsigned)psFreeKb, (unsigned)WHEEL_GATE_PS_FREE_KB, psFreeKb < WHEEL_GATE_PS_FREE_KB ? "*" : "",
                    (int)psProbeOk, psProbeOk ? "" : "*");
            fflush(stderr);
            return false; /* §17.22：不在此弹 toast——兜底列表接管，双失败才提示 */
        }
    }
#endif
    if (wheelLayer) { lv_obj_del(wheelLayer); wheelLayer = NULL; } /* 旧层（可能属于已删除的屏）直接废弃 */
    if (uiAdjPanel) lv_obj_add_flag(uiAdjPanel, LV_OBJ_FLAG_HIDDEN); /* 弹窗会置顶在轮盘上（互审 P1-3） */
    /* 2026-11-05：N 恒定 BAND_COUNT（NET 项退役）。越界实参哨兵（互审 P1-6）：
     * 残留的 BAND_COUNT 实参（旧 NET 直达调用点）会被 %N 静默回绕到 VHF——
     * 打日志让漏改可见（不拦截，取模语义保持） */
    if (item < 0 || item >= s_wheelN)
        fprintf(stderr, "[wheel] item out of range %d (N=%d)\n", item, s_wheelN);
    const int N = s_wheelN;
    s_focus = ((item % N) + N) % N;
    s_appliedItem = s_focus; /* §16：已生效项=呼出项（首拍不触发落地） */
    app_ui_set_go_watch(wheelGoWatch); /* 切页观察（幂等重复注册；2026-11-05 起恒收盘——keep-open 退役） */
    fprintf(stderr, "[wheeldbg] OpenAt item=%d -> focus=%d\n", item, s_focus);
#ifdef ARDUINO
    uiHeapWinOpen(); /* §17.21 创建窗：旧层已删/go_watch 已注，直线段开窗（段内无 del/go/早退） */
#endif
    uiWheelLayerCreate(lv_screen_active());
    if (!wheelLayer)
    {
#ifdef ARDUINO
        uiHeapWinClose(); /* 创建失败也必须关窗（阈值滞留 1=全系统外置优先） */
#endif
        return false; /* §17.22 P1-1：创建失败（真耗尽）=false，兜底列表接管 */
    }
    steadyAll();
#ifdef ARDUINO
    uiHeapWinClose(); /* §17.21 创建窗关闭：恢复出厂 malloc 阈值（编译期常量） */
#endif
#ifndef ARDUINO
    { /* 一致性防御：5 卡 item 应恰覆盖焦点窗口，异常即日志（steadyAll 全量重绑，理论不可达） */
        bool seen[BAND_COUNT + 1] = {false}; /* 编译期上限（关态 20 项也放得下） */
        for (int c = 0; c < 5; c++)
        {
            int it = s_card[c].item;
            if (it < 0 || it >= wheelN() || seen[it])
            {
                fprintf(stderr, "[wheel] INVARIANT broken c=%d item=%d\n", c, it);
                fflush(stderr);
            }
            seen[it] = true;
        }
    }
#endif
    lv_obj_clear_flag(wheelLayer, LV_OBJ_FLAG_HIDDEN);
    /* 整层淡入 200ms（真机内存峰值见方案 §11.5：超限时取消淡入直接显隐） */
    lv_obj_set_style_opa(wheelLayer, LV_OPA_0, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, wheelLayer);
    lv_anim_set_exec_cb(&a, fadeAnimCb);
    lv_anim_set_values(&a, LV_OPA_0, LV_OPA_COVER);
    lv_anim_set_time(&a, 200);
    lv_anim_set_path_cb(&a, lv_anim_path_linear);
    lv_anim_start(&a);
    /* 半径展开 300ms（方案 §5.2/D2；独立 sentinel 不占滚动动画槽——互审 P0-4） */
    s_radiusK = 0.5f;
    lv_anim_t ea;
    lv_anim_init(&ea);
    lv_anim_set_var(&ea, &s_expandSentinel);
    lv_anim_set_exec_cb(&ea, expandAnimCb);
    lv_anim_set_values(&ea, 0, 1000);
    lv_anim_set_time(&ea, 300);
    lv_anim_set_path_cb(&ea, lv_anim_path_linear);
    lv_anim_start(&ea);
    s_wheelOpenAt = uiMillis(); /* 5s 自动隐藏计时（打开即计时） */
    s_wheelTiming = true;
    uiUst = UST_BANDWHEEL;
    uiUpdateModeIcon();
    return true;
}

/* 2026-11-05：NET 项与 hook 落地链退役——uiWheelSetBandApply/uiWheelBandApplyGet
 * 及 s_bandApplyHook 槽删除（唯一注册者=网收页，其轮盘入口已禁用） */
bool uiWheelIsOpen(void) { return wheelLayer != NULL; }

/* ===== §16 实时跟切 ===== */
/* 层拆除公共序（关闭路径；含 s_gearCur 归位——原确认制 NET 分支
 * 提前 return 漏了这行，统一并入，互审 P2-8b） */
static void wheelLayerTeardown(void)
{
    lv_anim_del(&s_animSentinel, wheelAnimCb);
    lv_anim_del(&s_expandSentinel, expandAnimCb); /* 半圆 v3：展开动画同清（互审 P0-5） */
    lv_anim_del(wheelLayer, fadeAnimCb);
    s_animating = false;
    s_wheelOpenAt = 0;
    s_wheelTiming = false;
    s_pendSettle = false; /* 挂起停稳随层拆除清零（防陈旧落地） */
    s_gearCur = s_gearTarget; /* 齿轮完成度归位（互审 P1：防重开后 tick 慢自转被肉眼看到） */
    if (wheelLayer) { lv_obj_del(wheelLayer); wheelLayer = NULL; } /* 层随呼出动态创建，关闭即销毁 */
    /* §17.1 D-防2：跟肤缓存成组释放（~174KB PSRAM 驻留摘除）——
     * 必须在删层之后；置 NULL 防悬空重用（不置则 wheelTintedSrc 判空失效→
     * memcpy 已释放地址=堆破坏），dsc 复位 flash 源、皮肤标记复位 */
    if (s_discTint) { free(s_discTint); s_discTint = NULL; }
    if (s_gearTint) { free(s_gearTint); s_gearTint = NULL; }
    s_discDsc = wheel_disc;
    s_gearDsc = wheel_gear;
    s_tintSkin = -1;
}

/* 切页观察者（go_internal create 前回调）——2026-11-05 keep-open 退役后收敛：
 * 任何切页一律收盘（原 keep 分支随 NET 跳页/hook 跳页删除；闹钟/串口钩子/go_home
 * 等全经 go_internal，无漏网） */
static void wheelGoWatch(const AppPage *next)
{
    (void)next;
    if (!wheelLayer) return;
    uiWheelClose(false); /* 任何切页：收盘防滞留 */
}

/* 焦点落地（§16.2；返回 true 恒 false——跨页路径退役后仅剩波段落地）：
 * 波段项+收音机页：radio_cmd_band，轮盘保持打开——底层透明层直视下
 * 收音机页实时换到新波段（波段标签/频率/刻度尺随快照刷新）；无 toast（§16 需求 2）。 */
static bool wheelApplyFocus(int sel)
{
    if (sel == s_appliedItem) return false; /* 焦点==已生效项：no-op（含呼出未动） */
    s_appliedItem = sel;
    fprintf(stderr, "[wheel] liveapply sel=%d\n", sel);
    fflush(stderr);
    radio_cmd_wheel_band((uint8_t)sel); /* §17.19 B：latest-wins 槽（快转只落最终值，不排队积压）；
                                         * 页面反馈随快照刷新（RadioUiWheel 旧 uiToast 退役） */
    return false;
}

void uiWheelClose(bool apply)
{
    fprintf(stderr, "[dbg] uiWheelClose apply=%d focus=%d\n", (int)apply, s_focus);
    fflush(stderr);
    if (apply)
    {
        /* §16 跟随制：短按=立即落地焦点（不等停稳）+关闭，无 toast（需求 2026-10-11）；
         * 焦点==已生效项时 applyFocus no-op，落到底部仅关闭（原「同波段仅关闭」守卫
         * 等价收敛进 s_appliedItem） */
        wheelApplyFocus(s_focus);
    }
    /* apply=false = 双击/长按取消（D3：仅关闭，已跟切状态保留）与各兜底路径 */
    wheelLayerTeardown();
    uiUst = UST_NORMAL;
    uiUpdateModeIcon();
}

/* ===== 控件构建（页面创建时调用） ===== */
void uiWheelLayerCreate(lv_obj_t *parent)
{
    (void)parent; /* §17.2-B：层恒挂 lv_layer_top（跨页存活）——参数保留兼容签名 */
    wheelLayer = lv_obj_create(lv_layer_top());
    if (!wheelLayer)
        return; /* §17.22 P1-1：分配失败即刻返回（后续 set_pos 解引用 NULL=崩）；
                 * uiWheelOpenAt 据此 return false→兜底列表接管（false 契约扩展） */
    lv_obj_set_size(wheelLayer, 320, 170);
    lv_obj_set_pos(wheelLayer, 0, 0);
    /* 层透明（2026-10-10 用户终裁：还原 5% 透明状态——底层 APP 实时可见；快照底/纯黑均被否）。
     * 丝滑化支撑改为：盘装饰位图化（粗弧光栅化已消）+轮盘存活期底层动效冻结
     * （FFT 停采，NetRadioPlayUI 判 uiWheelIsOpen——用户授权「降低底部功能刷新率」） */
    lv_obj_set_style_bg_opa(wheelLayer, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(wheelLayer, 0, 0);
    lv_obj_set_style_border_width(wheelLayer, 0, 0);
    lv_obj_set_style_pad_all(wheelLayer, 0, 0);
    lv_obj_remove_flag(wheelLayer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(wheelLayer, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_event_cb(wheelLayer, wheelLayerDeleteCb, LV_EVENT_DELETE, NULL);

    /* 盘装饰位图（§14.2：盘+金环，取代原 4 矢量对象；盘色 5% 透=终裁形态） */
    s_disc = lv_image_create(wheelLayer);
    wheelTintEnsure(); /* P2.5 跟肤：金环按当前皮肤 brand 重着色（缓存+换肤自动重做） */
    lv_image_set_src(s_disc, &s_discDsc);
    lv_obj_set_pos(s_disc, 0, 0);
    lv_obj_clear_flag(s_disc, LV_OBJ_FLAG_CLICKABLE);

    /* 盘心齿轮（2026-10-09 beta 需求：圆点换齿轮、拨轮转动齿轮跟转——§13.6）：
     * lv_image 位图 wheel_gear（60×60 RGB565A8、8 齿+定位短齿 #4 正左屏内可见）。
     * pivot=图心、圆心 (320,85) 在屏缘 → 屏内所见=齿轮左半（旋转后进深 24~34px 呼吸）。
     * 显式 set_size（互审：bbox/ext 按 obj 尺寸算，勿依赖 content 推导）；禁 inner_align
     * （align≥AUTO_TRANSFORM 会静默清零 rotation）。旋转驱动=applyFrame 开头 */
    s_gear = lv_image_create(wheelLayer);
    lv_image_set_src(s_gear, &s_gearDsc);
    lv_obj_set_size(s_gear, 60, 60);
    lv_obj_set_pos(s_gear, 320 - 30, 85 - 30);
    lv_image_set_pivot(s_gear, 30, 30);
    lv_image_set_rotation(s_gear, ((int32_t)s_gearCur / 10) % 3600);
    lv_obj_clear_flag(s_gear, LV_OBJ_FLAG_CLICKABLE);

    for (int c = 0; c < 5; c++)
    {
        s_card[c].card = lv_obj_create(wheelLayer);
        lv_obj_set_size(s_card[c].card, 40, WHEEL_BTN_H);
        lv_obj_set_style_bg_opa(s_card[c].card, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(s_card[c].card, 0, 0);
        lv_obj_set_style_pad_all(s_card[c].card, 0, 0);
        lv_obj_remove_flag(s_card[c].card, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(s_card[c].card, LV_SCROLLBAR_MODE_OFF);

        /* 波段名（ASCII 大字，全卡显示+缩放；montserrat 贴主菜单口径）
         * y 由 applyFrame 每帧按槽位中心锚定（§3.4），此处初始值仅占位 */
        s_card[c].lblName = lv_label_create(s_card[c].card);
        lv_obj_set_style_text_font(s_card[c].lblName, &lv_font_montserrat_24, 0);
        lv_obj_set_style_text_color(s_card[c].lblName, lv_color_hex(uiHexBrandDim()), 0);
        lv_obj_align(s_card[c].lblName, LV_ALIGN_TOP_MID, 0, 14);

        /* 频率范围（montserrat_14，仅焦点渐显）——与名紧凑成组（卡内 y53 = ink 中心
         * 槽位中心+5：名 ink 底 70.5 → 范围 ink 顶 82，隙 ~11px，2026-10-09 布局优化） */
        s_card[c].lblRange = lv_label_create(s_card[c].card);
        lv_obj_set_style_text_font(s_card[c].lblRange, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(s_card[c].lblRange, lv_color_hex(uiHexFg2()), 0);
        lv_obj_set_style_pad_hor(s_card[c].lblRange, 2, 0); /* VHF 范围 109.6px 贴满 110 卡宽，加衬距（互审） */
        lv_obj_align(s_card[c].lblRange, LV_ALIGN_TOP_MID, 0, 72); /* §15.2（创建初值，applyFrame 每帧覆写） */
        lv_obj_set_style_opa(s_card[c].lblRange, LV_OPA_TRANSP, 0);

        s_card[c].item = 0;
        s_slotOfCard[c] = c;
    }

    lv_obj_add_flag(wheelLayer, LV_OBJ_FLAG_HIDDEN);
}

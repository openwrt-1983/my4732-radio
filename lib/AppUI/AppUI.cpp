/**
 * @file AppUI.cpp
 * @brief 页面路由实现：screen 切换/节流/swallow/占位页
 */
#include "AppUI.h"
#include "UiFont.h" /* uiFontSmall/uiFontBody（toast/占位页；2026-11-03 补显式 include） */
#include "UiTheme.h"
#include "Brightness.h" /* 唤醒打点迁入事件入口（docs/亮度变暗方案.md §10） */
#include "WakeGuard.h"
#include "HwKeys.h"     /* 动作池/上下文/查表（docs/物理按键与全场景绑定方案.md） */
#include "SubSync.h"    /* 2.26.2 订阅强制刷新：弹窗期输入中央门（docs/播放中刷新订阅方案.md） */
#include <cstdio> /* PC 模拟检查点打印 */
#include <lvgl.h>

LV_FONT_DECLARE(font_cn_16);
LV_FONT_DECLARE(font_cn_22);

/* ---- 路由状态 ---- */
static const AppPage *s_home = NULL;   /* go_home 目的地 */
static const AppPage *s_page = NULL;   /* 当前页 */
static bool s_switching = false;       /* 切换动画进行中（节流窗口） */

/* ---- 按压会话（swallow 机制）----
 * 切页发生在按压会话中（如启动动画 PRESS_DOWN 跳过）时，本次会话剩余事件
 * （PRESS_UP/CLICK 等）全部吞掉，防止松手沿/双击窗口尾巴误触发新页动作。 */
static bool s_pressed = false;  /* 当前按压中（PRESS_DOWN~PRESS_UP 之间） */
static bool s_swallow = false;  /* 吞掉事件直到 PRESS_UP */

/* ---- 切换节流解锁 timer（一次性） ---- */
static void switch_done_cb(lv_timer_t *t)
{
    (void)t;
    s_switching = false;
}

static void (*s_goWatch)(const AppPage *next) = NULL; /* §17.2-B：跨页组件观察者（轮盘 layer_top 去留） */
void app_ui_set_go_watch(void (*fn)(const AppPage *next)) { s_goWatch = fn; }

static void go_internal(const AppPage *page, lv_screen_load_anim_t anim, uint32_t ms)
{
    if (!page || !page->create || s_switching) return;
    if (s_goWatch) s_goWatch(page); /* §17.2-B：create 前——先定组件去留再收编（反序=NU_WHEEL 无盘死态） */
    if (s_pressed) s_swallow = true; /* 按压中切页：吞掉本会话剩余事件 */

    lv_obj_t *scr = lv_obj_create(NULL);
    page->create(scr);
    lv_screen_load_anim(scr, anim, (uint32_t)ms, 0, true); /* 旧屏动画完自动删 */

    s_page = page;
    s_switching = true;
    app_ui_publish_ctx(); /* 切页即刷新上下文快照（采样侧下拍即生效） */
    lv_timer_t *guard = lv_timer_create(switch_done_cb, ms + 100, NULL);
    lv_timer_set_repeat_count(guard, 1); /* 一次性：触发后自删 */
}

void app_ui_set_home(const AppPage *page) { s_home = page; }

static void ctxPublishCb(lv_timer_t *t); /* 上下文快照发布节拍（定义见分发段） */

void app_ui_init(const AppPage *first)
{
    /* 第一屏直接 load（无动画）：上电尚无旧屏可切 */
#ifndef ARDUINO
    {   fprintf(stderr, "[dbg] appui: create screen\n"); fflush(stderr); }
#endif
    lv_obj_t *scr = lv_obj_create(NULL);
#ifndef ARDUINO
    {   fprintf(stderr, "[dbg] appui: call page create\n"); fflush(stderr); }
#endif
    first->create(scr);
    lv_screen_load(scr);
    s_page = first;
    /* 按键上下文快照：采样侧只读快照（不回回调页面取锁，互审 P1-8）；
     * UI 侧每 200ms 重算发布，页内模式变化下一拍生效 */
    hwKeysSetCtxFn(app_ui_ctx_snapshot);
    app_ui_publish_ctx();
    lv_timer_create(ctxPublishCb, 200, NULL);
}

/* ---- 黑屏唤醒吞拍（docs/亮度变暗方案.md §10）----
 * 熄屏中第一拍只唤醒不派发；守卫状态机（静默窗+按压 latch）见 WakeGuard.h。
 * 打点职责自 main.cpp dial_event_cb 迁入此处：ping 必须在守卫判定前（否则先唤醒
 * 后查询恒"已醒"，吞拍永不生效），且对每个事件恰好一次（维持原打点语义） */
static WakeGuard s_wakeGuard;

/* 最近本地输入时刻（远程控制「本地优先」判据；拨轮/按键统一入口打点，AppUI.h） */
static uint32_t s_lastInputMs = 0;
uint32_t app_ui_last_input_ms(void) { return s_lastInputMs; }

/* 前置声明（按键分发与拨轮分发共用一套投递路径，避免嵌套进守卫） */
static void deliverToPage(DialEvent ev, int8_t steps);
static bool execKeyAction(uint8_t act, bool isUser);
/* 事件投递到当前页（已过守卫/吞拍判定；供拨轮与按键两条入口共用） */
static void deliverToPage(DialEvent ev, int8_t steps)
{
    if (s_page && s_page->onEvent)
        s_page->onEvent(ev, steps);
}

void app_ui_handle_event(DialEvent ev, int8_t steps)
{
    /* 2.26.2 订阅强制刷新窗口：弹窗全屏遮挡 + 输入中央门（本项目无 LVGL indev，
     * 遮罩不吞事件；拨轮/透传键全在此入口）。swallow 状态也要喂，避免事件序列
     * 在窗口结束后错位（保持 pressed 状态机一致）。 */
    if (subSyncInputBlocked())
    {
        if (ev == DIAL_PRESS_DOWN) s_pressed = true;
        else if (ev == DIAL_PRESS_UP) s_pressed = false;
        return;
    }
    s_lastInputMs = lv_tick_get(); /* 本地输入打点（远程控制执行器延后判据） */
    bool woke = brightness_activity_ping(); /* 返回 true=本次从熄屏唤醒 */
    bool wakeSwallow = s_wakeGuard.feed(ev, lv_tick_get(), woke); /* 每事件必观测 */

    if (ev == DIAL_PRESS_DOWN) s_pressed = true;
    else if (ev == DIAL_PRESS_UP) s_pressed = false;

    if (s_swallow)
    {
        if (ev == DIAL_PRESS_UP) s_swallow = false; /* 会话结束，恢复放行 */
        return;
    }
    if (wakeSwallow) return; /* 唤醒守卫吞拍（§10.2） */

    /* 键4 重映射（docs/物理按键与全场景绑定方案.md §6.2）：键4=拨轮中键，其三个槽位
     * 出厂为透传类（KA_D_*）→ 派发同款 DialEvent（与今天逐字节一致）。
     * 用户改绑后**按动作派发**（不再回落到原事件）：透传类之间改绑也生效
     * （如把单击绑成 KA_D_LONG → 按下即派发长按语义，互审 P0-3）；
     * 绑成 KA_NONE → 吞掉原事件（该手势被夺走）。 */
    uint8_t g4 = 0xFF;
    if (ev == DIAL_CLICK) g4 = KG_CLICK;
    else if (ev == DIAL_DOUBLE_CLICK) g4 = KG_DOUBLE;
    else if (ev == DIAL_LONG_PRESS) g4 = KG_LONG;
    if (g4 != 0xFF)
    {
        if (s_page && s_page->keyLock)
        {
            /* 配置页输入锁：键4 走原生拨轮语义（不查绑定）→ 配置操作永远可达 */
            deliverToPage(ev, steps);
            return;
        }
        uint8_t act = hwKeysResolveAct(app_ui_ctx_snapshot(), 4, g4, NULL);
        if (act == KA_NONE) return; /* 绑定为无操作 → 吞掉原事件 */
        execKeyAction(act, true);   /* 按动作派发（含透传类） */
        return;
    }

    deliverToPage(ev, steps);
}

void app_ui_go(const AppPage *page, lv_screen_load_anim_t anim, uint32_t ms)
{
    if (page == s_page) return; /* 同页守卫：同页重入会错配页内 static 单例 timer 的归属
                                   （MainMenu 状态栏 timer 实测 LoadProhibited，切页回归踩出） */
    go_internal(page, anim, ms);
}

void app_ui_go_home(lv_screen_load_anim_t anim, uint32_t ms)
{
    if (s_home == s_page) return; /* 同页守卫（已在主页） */
    if (s_home) go_internal(s_home, anim, ms);
}

/* ================= 物理按键命令分发（docs/物理按键与全场景绑定方案.md §8） =================
 * 上下文矩阵查表（用户覆盖 → 出厂上下文默认）→ 动作分三类派发：
 *   ① 透传类（KA_D_ 与 KA_ROT_ 系列）→ 投递对应 DialEvent（复用页内全部既有语义）
 *   ② 全局语义类（设置/收藏列表/主页）→ AppUI 直接执行（带三特殊页输入锁）
 *   ③ 页相关语义类 → 当前页 keyAction 钩子；钩子返回 false=本页无此语义 → 兜底
 *      （PREV/NEXT → 列表上/下一项；其余 → 无操作，用户自定义时给一次轻提示）
 * 三特殊页（otaProgress 升级输入锁 / wifiProv 配网会话保护 / boot 开机动画）一切按键忽略。 */

/* extern 前置声明（不 include 头防 LDF 环：SettingsUI library.json 已依赖 AppUI，
 * 反向 include 成环——RadioUiWheel.cpp:39 跨模块引页先例） */
extern const AppPage settingsPage;
extern const AppPage otaProgressPage;
extern const AppPage favPage;     /* lib/FavUI */
extern const AppPage bootPage;    /* lib/BootAnim */
extern const AppPage wifiProvPage; /* lib/WifiProvUI */

const AppPage *app_ui_current_page(void) { return s_page; }

/* 当前上下文：overlay 优先（页的 ctxMode 自报轮盘态）→ 页 ctxMode → 页 ctx → GLOBAL
 * **仅 UI 上下文调用**（会进页面状态读取链，可能取业务互斥锁） */
uint8_t app_ui_current_ctx(void)
{
    if (!s_page) return CTX_GLOBAL;
    if (s_page->ctxMode)
    {
        uint8_t c = s_page->ctxMode();
        if (c < CTX_COUNT) return c;
    }
    return (s_page->ctx < CTX_COUNT) ? s_page->ctx : CTX_GLOBAL;
}

/* 已发布快照（采样侧只读；避免 2ms 采样任务回调页面取锁——互审 P1-8） */
static volatile uint8_t s_ctxSnap = CTX_GLOBAL;

uint8_t app_ui_ctx_snapshot(void) { return s_ctxSnap; }

void app_ui_publish_ctx(void)
{
    uint8_t c = app_ui_current_ctx();
    s_ctxSnap = c; /* u8 单字节写，原子 */
}

/* 快照发布节拍（200ms）：页内模式变化（收音机搜索模式/网收视图）在下一拍生效 */
static void ctxPublishCb(lv_timer_t *t)
{
    (void)t;
    app_ui_publish_ctx();
}

static bool pageBlocksKeys(const AppPage *p)
{
    return p == &otaProgressPage || p == &wifiProvPage || p == &bootPage;
}

/* 透传类动作 → DialEvent（steps：旋转类 ±1，其余 0；键4 改绑到别的透传类也走这里） */
static bool keyPassEvent(uint8_t act, DialEvent *ev, int8_t *steps)
{
    switch (act)
    {
    case KA_D_CLICK:  *ev = DIAL_CLICK;        *steps = 0;  return true;
    case KA_D_DOUBLE: *ev = DIAL_DOUBLE_CLICK; *steps = 0;  return true;
    case KA_D_LONG:   *ev = DIAL_LONG_PRESS;   *steps = 0;  return true;
    case KA_ROT_UP:   *ev = DIAL_UP;           *steps = 1;  return true;
    case KA_ROT_DOWN: *ev = DIAL_DOWN;         *steps = -1; return true;
    default: return false;
    }
}

/* 执行一个动作。返回 true=已产生效果；false=当前页无此语义（供上层决定是否提示）。 */
static bool execKeyAction(uint8_t act, bool isUser)
{
    if (act == KA_NONE || act >= KA_COUNT) return true;
    if (pageBlocksKeys(s_page)) return true; /* 页级例外：三特殊页全忽略 */

    /* ① 透传类 → 投递 DialEvent（走页内既有语义；跳过守卫——按键路径已 ping 过） */
    DialEvent ev;
    int8_t steps = 0;
    if (keyPassEvent(act, &ev, &steps))
    {
        deliverToPage(ev, steps);
        return true;
    }

    /* ② 全局语义类 */
    switch (act)
    {
    case KA_SETTINGS:
        app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        return true;
    case KA_FAV_LIST:
        app_ui_go(&favPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        return true;
    case KA_HOME:
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
        return true;
    default:
        break;
    }

    /* ③ 页相关语义类 → 页钩子（true=已处理） */
    if (s_page && s_page->keyAction && s_page->keyAction(act)) return true;

    /* 兜底：上一个/下一个 → 列表上/下一项（无钩子页复用旋转焦点语义） */
    if (act == KA_PREV)
    {
        deliverToPage(DIAL_DOWN, -1);
        return true;
    }
    if (act == KA_NEXT)
    {
        deliverToPage(DIAL_UP, 1);
        return true;
    }

    /* 彻底无实现：用户自定义动作给一次轻提示（出厂默认静默，避免噪音） */
    if (isUser) app_ui_toast("本页无此操作");
    return false;
}

void app_ui_handle_key(uint8_t key, uint8_t gesture)
{
    if (subSyncInputBlocked())
        return; /* 2.26.2 订阅强制刷新窗口：物理键全吞（含键4 动作派发/keyRaw/页 keyAction） */
    s_lastInputMs = lv_tick_get(); /* 本地输入打点（远程控制执行器延后判据） */
    brightness_activity_ping(); /* 常态打点（熄屏首拍已在采样层按下沿打过，幂等无害） */
    if (key < 1 || key > 4) return;
    if (gesture >= HWK_GESTURE_N) return;
    /* 配置页输入锁：独立键1..3 的动作全吞（防配置途中跳页/误触发旧绑定）；
     * 键4 由拨轮事件链处理（app_ui_handle_event 内按原生语义派发）。 */
    if (key != 4 && s_page && s_page->keyLock) return;
    /* 页级原始键直通（ETM 层键2=清空/键3=重扫等固定覆盖语义；矩阵解析之前，
     * true=已消费。keyLock 页不走此钩子——配置期一律全吞，上一行已 return）。 */
    if (key != 4 && s_page && s_page->keyRaw && s_page->keyRaw(key, gesture)) return;
    bool isUser = false;
    uint8_t act = hwKeysResolveAct(app_ui_ctx_snapshot(), key, (KeyGesture)gesture, &isUser);
    if (act == KA_NONE) return;
    execKeyAction(act, isUser);
}

/* ================= 轻提示（layer_top 浮层，1.8s 自动消失） ================= */
static lv_obj_t *s_toastLbl = NULL;
static uint32_t s_toastAt = 0;

static void toastTickCb(lv_timer_t *t)
{
    (void)t;
    if (!s_toastLbl) return;
    if (lv_tick_get() - s_toastAt >= 1800)
    {
        lv_obj_delete(s_toastLbl);
        s_toastLbl = NULL;
    }
}

void app_ui_toast(const char *msg)
{
    if (!msg || !msg[0]) return;
    if (s_toastLbl)
    {
        lv_obj_delete(s_toastLbl);
        s_toastLbl = NULL;
    }
    lv_obj_t *l = lv_label_create(lv_layer_top());
    lv_obj_set_style_text_font(l, uiFontSmall(), 0); /* toast 留 14：动态文案长度不受控 */
    lv_obj_set_style_text_color(l, lv_color_hex(uiHexFg()), 0);
    lv_obj_set_style_bg_color(l, lv_color_hex(uiHexPanel()), 0);
    lv_obj_set_style_bg_opa(l, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(l, 6, 0);
    lv_obj_set_style_border_width(l, 1, 0);
    lv_obj_set_style_border_color(l, lv_color_hex(uiHexBrandDim()), 0);
    lv_obj_set_style_pad_all(l, 6, 0);
    lv_label_set_text(l, msg);
    lv_obj_align(l, LV_ALIGN_BOTTOM_MID, 0, -24);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_SCROLLABLE);
    s_toastLbl = l;
    s_toastAt = lv_tick_get();
    static lv_timer_t *s_toastTimer = NULL;
    if (!s_toastTimer) s_toastTimer = lv_timer_create(toastTickCb, 200, NULL);
}

/* ================= 通用"开发中"占位页 ================= */

static const char *s_ph_title = "";

static void ph_create(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, lv_color_hex(uiHexBg()), 0);

    /* 页标题（调用方传入的功能名） */
    lv_obj_t *title = lv_label_create(scr);
    lv_obj_set_style_text_font(title, &font_cn_22, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(uiHexFg()), 0);
    lv_label_set_text(title, s_ph_title);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 40);

    /* 状态：开发中 */
    lv_obj_t *st = lv_label_create(scr);
    lv_obj_set_style_text_font(st, &font_cn_22, 0);
    lv_obj_set_style_text_color(st, lv_color_hex(uiHexBrand()), 0);
    lv_label_set_text(st, "开发中");
    lv_obj_align(st, LV_ALIGN_CENTER, 0, -10);

    /* 操作提示 */
    lv_obj_t *hint = lv_label_create(scr);
    lv_obj_set_style_text_font(hint, uiFontBody(), 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(uiHexDim()), 0);
    lv_label_set_text(hint, "短按或旋转返回");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -16);
}

/* 占位页事件：短按/旋转 → 回首页 */
static void ph_on_event(DialEvent ev, int8_t steps)
{
    (void)steps;
    if (ev == DIAL_CLICK || ev == DIAL_UP || ev == DIAL_DOWN)
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
}

static const AppPage s_placeholderPage = {ph_create, ph_on_event};

void app_ui_open_placeholder(const char *title)
{
    s_ph_title = title;
    go_internal(&s_placeholderPage, LV_SCR_LOAD_ANIM_FADE_IN, 200);
}

/**
 * @file HwKeys.h
 * @brief 四物理按键：手势状态机 + 上下文分层绑定矩阵（docs/物理按键与全场景绑定方案.md）
 *
 * 架构（对齐 DialEncoder 先例）：esp_timer 2ms 采样（hwKeysSample，读 GPIO+状态机推进）
 * → SPSC 16 槽环 → LVGL 5ms 出环（hwKeysPoll，enc_timer_cb 内与拨轮同处）
 * → app_ui_handle_key（AppUI 命令分发，见该模块）。
 *
 * 绑定模型（v2 矩阵）：
 *   槽位 slot = (key-1)*3 + gesture          —— 4 键 × 3 手势 = 12 槽
 *   列   ctx  = 上下文（页+模式，CTX_*）     —— 13 列
 *   出厂默认表 g_default[slot][ctx]（编译期常量）
 *   作用范围掩码 g_scopeActions[ctx]（编译期常量，每上下文可绑动作集）
 *   用户覆盖表 s_ovr[slot][ctx]（RAM 镜像 + NVS 落盘，0xFF=未覆盖）
 *   求值：用户覆盖(当前ctx) → 用户覆盖(GLOBAL) → 出厂(当前ctx) → 出厂(GLOBAL) → 无操作
 *
 * 键4 特例：键4 = 拨轮中键（IO21 共用），**HwKeys 不采该脚**（双路派发禁令），
 * 其三个槽位由 DialEncoder 产出的 DIAL_CLICK/DOUBLE/LONG 驱动，AppUI 入口做重映射。
 *
 * 引脚：PIN_KEY_1/2/3 = TX(43)/RX(44)/GPIO0（2026-10-29 用户终审定案，见 Pins.h 修正史）；PIN_KEY_4 不定义。
 * 全部 -1 时驱动整体不注册（旧板零影响，不配 GPIO 不碰 NVS）。
 *
 * 纯逻辑无 Arduino/LVGL 依赖，native 可测（hwKeysFeedRaw 注入电平+虚拟时钟）。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

/* 深睡唤醒源钉死：GPIO0（BOOT 键）既是 ext1 唤醒脚又必须是物理键3——若 Pins.h
 * 登记漂移导致二者分家，休眠中"按键 3 唤醒"静默失效（编译期拦截） */
#if defined(ARDUINO) && defined(__cplusplus)
#include "Pins.h"
static_assert(PIN_BTN_1 == PIN_KEY_3, "deep-wake PIN_BTN_1 must be same pin as KEY_3");
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ---- 手势（与 DialEncoder 阈值同源的独立定义，避免跨模块耦合） ---- */
#define HWK_DEBOUNCE_MS 20
#define HWK_LONG_PRESS_MS 600
#define HWK_DOUBLE_CLICK_MS 250
#define HWK_BOOT_QUIET_MS 200 /* 上电 GPIO 稳定窗：此窗口内事件全丢弃 */

typedef enum { KG_CLICK = 0, KG_DOUBLE, KG_LONG } KeyGesture;

/* ---- 槽位几何 ---- */
#define HWK_KEY_N 4       /* 绑定槽覆盖 4 键（键4=拨轮中键，非独立采样） */
#define HWK_GESTURE_N 3   /* 单击/双击/长按 */
#define HWK_SLOT_N (HWK_KEY_N * HWK_GESTURE_N) /* 12 槽 */
#define HWK_SAMPLE_KEY_N 3 /* 独立采样的物理键数（键1..3；键4 归拨轮） */

/* ---- 上下文（页 + 模式） ---- */
typedef enum
{
    CTX_GLOBAL = 0,   /* 全局：出厂兜底列 + 用户「全局覆盖」落点 */
    CTX_HOME,         /* 主菜单 */
    CTX_SETTING,      /* 设置各层 */
    CTX_FAV,          /* 收藏列表 */
    CTX_RADIO_MANUAL, /* 收音机·手动 */
    CTX_RADIO_PRESET, /* 收音机·存台 */
    CTX_RADIO_AUTO,   /* 收音机·自动 */
    CTX_NET_LIST,     /* 网收·台列表 */
    CTX_NET_PLAY,     /* 网收·播放页 */
    CTX_WHEEL,        /* 波段轮盘/波段列表（overlay，优先于页） */
    CTX_PUSH,         /* 推送会话页（AirPlay/DLNA） */
    CTX_WEATHER,      /* 日历天气 */
    CTX_COUNT         /* =12（覆盖表 blob = 12 槽 × 12 上下文 = 144B） */
} KeyCtx;

/* ---- 动作池 ---- */
typedef enum
{
    KA_NONE = 0,
    /* 透传类：映射到现有 DialEvent，复用页内全部既有语义（零页改动） */
    KA_D_CLICK,   /* → DIAL_CLICK        选择/确认 */
    KA_D_DOUBLE,  /* → DIAL_DOUBLE_CLICK 切换波段轮盘 */
    KA_D_LONG,    /* → DIAL_LONG_PRESS   菜单/返回上级 */
    KA_ROT_UP,    /* → DIAL_UP   +1 格    旋钮向上（列表=下一项） */
    KA_ROT_DOWN,  /* → DIAL_DOWN -1 格    旋钮向下（列表=上一项） */
    /* 语义类：表达意图，由页或全局解释 */
    KA_MENU,       /* 打开菜单 */
    KA_BACK,       /* 返回上一级 */
    KA_HOME,       /* 回主页 */
    KA_SETTINGS,   /* 设置菜单 */
    KA_FAV_ADD,    /* 收藏当前 */
    KA_FAV_TOGGLE, /* 收藏/取消收藏当前 */
    KA_FAV_LIST,   /* 打开收藏列表 */
    KA_PREV,       /* 上一个（收音机=频率/存台，网收=上一台） */
    KA_NEXT,       /* 下一个 */
    KA_CAT_PREV,   /* 上一个类别（网收） */
    KA_CAT_NEXT,   /* 下一个类别（网收） */
    KA_SEEK_UP,    /* 向上自动搜台 */
    KA_SEEK_DN,    /* 向下自动搜台 */
    KA_PAGE_SWAP,  /* 切换页面形态（收音机=简约↔完整，网收=列表↔播放页） */
    KA_PLAYPAUSE,  /* 播放/暂停（网收） */
    KA_SEARCH_MODE,/* 切换搜索模式（收音机） */
    KA_COUNT       /* =22（作用范围掩码用 u32 足够） */
} KeyAction;

/* ---- 动作名表（设置页候选列表用；与 KeyAction 严格同序——static_assert 护住） ---- */
static const char *const KEY_ACT_NAMES[] = {
    "无操作", "选择/确认", "切换波段轮盘", "菜单/返回上级", "旋钮向上", "旋钮向下",
    "打开菜单", "返回上一级", "回主页", "设置菜单", "收藏当前", "收藏/取消收藏",
    "收藏列表", "上一个", "下一个", "上一个类别", "下一个类别",
    "向上搜台", "向下搜台", "切换页面", "播放/暂停", "切换搜索模式"};
static_assert(sizeof(KEY_ACT_NAMES) / sizeof(KEY_ACT_NAMES[0]) == KA_COUNT,
              "KEY_ACT_NAMES 与 KeyAction 项数失配（设置页显示错位）");

/* ---- 上下文名表（范围选择窗用；与 KeyCtx 严格同序） ---- */
static const char *const KEY_CTX_NAMES[] = {
    "全局", "主菜单", "设置", "收藏", "收音机·手动", "收音机·存台", "收音机·自动",
    "网收·列表", "网收·播放", "波段轮盘", "推送", "天气"};
static_assert(sizeof(KEY_CTX_NAMES) / sizeof(KEY_CTX_NAMES[0]) == CTX_COUNT,
              "KEY_CTX_NAMES 与 KeyCtx 项数失配（范围窗显示错位）");

#define HWK_NO_OVERRIDE 0xFF /* 覆盖表「未覆盖」标记（KA_NONE 是合法的显式「无操作」） */

/* ---- v1（旧格式）迁移换算（暴露给 native 单测；v1 编号 ≠ 新编号） ---- */
#define HWKV1_ACTION_COUNT 12
uint8_t hwKeysV1ToNewAct(uint8_t v1);             /* v1 编号 → 新动作 ID（越界=KA_NONE） */
bool hwKeysV1IsDefault(uint8_t slot, uint8_t v1);  /* 该槽位在 v1 出厂默认下=此值？（=用户没改过） */

#ifdef __cplusplus
}
#endif

/* ================= 对外接口 ================= */

/* ---- 生命周期 ---- */
void hwKeysBegin(void);          /* main.cpp setup 调；引脚全 -1=空操作（不配 GPIO 不碰 NVS） */
bool hwKeysPresent(void);        /* 引脚已配置（设置页值列提示「未接」用） */

/* ---- 采样（esp_timer 2ms 任务上下文；真机读 GPIO，测试经 hwKeysFeedRaw） ---- */
void hwKeysSample(uint32_t nowMs);
void hwKeysFeedRaw(uint32_t nowMs, uint16_t pressedMask); /* bit0..2 = 键1..3 按下 */

/* ---- 当前上下文注入（AppUI 注册；保持本模块零外部依赖）----
 * 手势判定需要「当前上下文」才能知道双击位是否为空、长按位是否有动作。
 * AppUI 注册一个返回**已发布快照**的函数——**不得**在采样任务里回调页面：
 * 页面状态读取会取业务互斥锁（radio_get_status 持锁），会把 2ms 采样链
 * （拨轮+按键同链）一起拖住（互审 P1-8）。快照由 UI 侧定时发布（≤200ms 延迟）。 */
typedef uint8_t (*HwKeysCtxFn)(void);
void hwKeysSetCtxFn(HwKeysCtxFn fn); /* 传 NULL = 退回 CTX_GLOBAL */
uint8_t hwKeysCurCtx(void);

/* ---- 出环（LVGL 定时器上下文；与 s_dial.poll() 同处调用） ---- */
bool hwKeysPoll(void);               /* 出环一条 */
uint8_t hwKeysEventKey(void);        /* 最近出环事件：键号 1..3 */
KeyGesture hwKeysEventGesture(void); /* 最近出环事件：手势 */

/* ---- 绑定查询（纯 RAM，零 I/O） ---- */
uint8_t hwKeysResolveAct(uint8_t ctx, uint8_t key, uint8_t gesture, bool *isUser);
uint8_t hwKeysDefaultAct(uint8_t ctx, uint8_t key, uint8_t gesture); /* 出厂默认（无覆盖时） */
uint8_t hwKeysGlobalAct(uint8_t key, uint8_t gesture);                /* 三级页值列：全局值 */
uint32_t hwKeysScopeMask(uint8_t ctx);                                /* 该上下文可绑动作位掩码 */
bool hwKeysActInScope(uint8_t ctx, uint8_t act);                      /* 动作是否在该范围允许 */
const char *hwKeysCtxName(uint8_t ctx);

/* ---- 改绑（RAM 镜像即时生效 + 落 NVS） ---- */
void hwKeysSetBinding(uint8_t key, uint8_t gesture, uint8_t ctx, uint8_t act);
void hwKeysClearAll(void);                                              /* 清空全部用户覆盖 */
bool hwKeysHasOverride(uint8_t key, uint8_t gesture, uint8_t ctx);
bool hwKeysSlotHasAnyOverride(uint8_t key, uint8_t gesture); /* 该槽位任一上下文被改过（三级页 ※ 标记） */

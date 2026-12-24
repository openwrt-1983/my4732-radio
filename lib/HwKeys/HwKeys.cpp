/**
 * @file HwKeys.cpp
 * @brief 四物理按键：手势状态机 + 上下文分层绑定矩阵（docs/物理按键与全场景绑定方案.md）
 *
 * 分层（互审 P1-9）：手势/环/绑定表纯逻辑无条件编译（native 可测）；GPIO 与 NVS 段
 * 仅 ARDUINO 编译；sim（SIM_BUILD）与 native 走 RAM 镜像（不落盘、不读脚）。
 *
 * 状态机边界（方案 §2.2 四条，与拨轮 DialEncoder 固化语义对齐）：
 *  1) 第二击按住 ≥600ms = 长按，第一击被吞不补 CLICK；
 *  2) 长按触发后松开不产生补偿事件；
 *  3) 长按位=KA_NONE 且按住 ≥600ms 后松开不补单击（consumed 吞）；
 *  4) 双击位是否=KA_NONE 取按下沿快照（改绑瞬间窗口语义不漂移）。
 *
 * 键4（拨轮中键）不在本模块采样：槽位由 DialEncoder 事件驱动，AppUI 入口做重映射。
 */
#include "HwKeys.h"
#include <string.h>

#if defined(ARDUINO)
#include <Arduino.h>
#include <Preferences.h>
#include "Pins.h"
#include "Brightness.h" /* brightness_activity_ping：熄屏唤醒打点（任务级上下文可调） */
#endif

/* ================= 出厂默认表（12 槽 × 13 上下文） =================
 * 槽序 = (key-1)*3+gesture：0 键1单击 1 键1双击 2 键1长按 3 键2单击 … 11 键4长按
 * 列序 = CTX_*：GLOBAL HOME SETTING FAV R_MANUAL R_PRESET R_AUTO
 *                N_LIST N_PLAY WHEEL PUSH WEATHER
 * 不变量：每格动作必须 ∈ 该列的 g_scopeActions（native 单测守护）。 */
static const uint8_t g_default[HWK_SLOT_N][CTX_COUNT] = {
    /* 0 键1·单击 = 打开菜单 */
    {KA_MENU, KA_MENU, KA_MENU, KA_MENU, KA_MENU, KA_MENU, KA_MENU,
     KA_MENU, KA_MENU, KA_MENU, KA_MENU, KA_MENU},
    /* 1 键1·双击 = 打开收藏列表 */
    {KA_FAV_LIST, KA_FAV_LIST, KA_FAV_LIST, KA_FAV_LIST, KA_FAV_LIST, KA_FAV_LIST,
     KA_FAV_LIST, KA_FAV_LIST, KA_FAV_LIST, KA_FAV_LIST, KA_FAV_LIST, KA_FAV_LIST},
    /* 2 键1·长按 = 收藏/取消收藏（全局绑定；无收藏对象的页由页钩子忽略） */
    {KA_FAV_TOGGLE, KA_FAV_TOGGLE, KA_FAV_TOGGLE, KA_FAV_TOGGLE, KA_FAV_TOGGLE, KA_FAV_TOGGLE,
     KA_FAV_TOGGLE, KA_FAV_TOGGLE, KA_FAV_TOGGLE, KA_FAV_TOGGLE, KA_FAV_TOGGLE, KA_FAV_TOGGLE},
    /* 3 键2·单击 = 旋钮向下（透传 DIAL_DOWN=上一个/向左/降频/焦点上移）
     * 口径（2026-10-29 用户终审定案「键2=向左/上/上一个、键3=向右/下/下一个」，与
     * 10-28 ETM 手势表同向）：10-23 曾配 KA_ROT_UP（DIAL_UP=+1=下一个），引脚
     * 终审回正（Pins.h 键2=RX44）后方向裸露为反——本行与 6/8 行整体对调纠正。
     * 透传设计保留（每页既有上下逻辑自动复用，模态态不哑火）；ETM keyRaw 覆盖层
     * 键2=上一台 与本方向天然自洽。 */
    {KA_ROT_DOWN, KA_ROT_DOWN, KA_ROT_DOWN, KA_ROT_DOWN, KA_ROT_DOWN, KA_ROT_DOWN,
     KA_ROT_DOWN, KA_ROT_DOWN, KA_ROT_DOWN, KA_ROT_DOWN, KA_ROT_DOWN, KA_ROT_DOWN},
    /* 4 键2·双击 = 无操作（留空 → 该键单击零延迟派发） */
    {KA_NONE, KA_NONE, KA_NONE, KA_NONE, KA_NONE, KA_NONE, KA_NONE,
     KA_NONE, KA_NONE, KA_NONE, KA_NONE, KA_NONE},
    /* 5 键2·长按 = 向下（收音机=向下搜台/往低频搜，与单击同向；网收=上一个类别） */
    {KA_NONE, KA_NONE, KA_NONE, KA_NONE, KA_SEEK_DN, KA_SEEK_DN, KA_SEEK_DN,
     KA_CAT_PREV, KA_CAT_PREV, KA_NONE, KA_NONE, KA_NONE},
    /* 6 键3·单击 = 旋钮向上（透传 DIAL_UP=下一个/向右/升频；键2 镜像） */
    {KA_ROT_UP, KA_ROT_UP, KA_ROT_UP, KA_ROT_UP, KA_ROT_UP, KA_ROT_UP, KA_ROT_UP,
     KA_ROT_UP, KA_ROT_UP, KA_ROT_UP, KA_ROT_UP, KA_ROT_UP},
    /* 7 键3·双击 = 无操作 */
    {KA_NONE, KA_NONE, KA_NONE, KA_NONE, KA_NONE, KA_NONE, KA_NONE,
     KA_NONE, KA_NONE, KA_NONE, KA_NONE, KA_NONE},
    /* 8 键3·长按 = 向上（收音机=向上搜台/往高频搜，与单击同向；网收=下一个类别） */
    {KA_NONE, KA_NONE, KA_NONE, KA_NONE, KA_SEEK_UP, KA_SEEK_UP, KA_SEEK_UP,
     KA_CAT_NEXT, KA_CAT_NEXT, KA_NONE, KA_NONE, KA_NONE},
    /* 9 键4·单击 = 选择/确认（透传 DIAL_CLICK） */
    {KA_D_CLICK, KA_D_CLICK, KA_D_CLICK, KA_D_CLICK, KA_D_CLICK, KA_D_CLICK, KA_D_CLICK,
     KA_D_CLICK, KA_D_CLICK, KA_D_CLICK, KA_D_CLICK, KA_D_CLICK},
    /* 10 键4·双击 = 切换波段轮盘（透传 DIAL_DOUBLE_CLICK；全上下文透传=与今天一致） */
    {KA_D_DOUBLE, KA_D_DOUBLE, KA_D_DOUBLE, KA_D_DOUBLE, KA_D_DOUBLE, KA_D_DOUBLE,
     KA_D_DOUBLE, KA_D_DOUBLE, KA_D_DOUBLE, KA_D_DOUBLE, KA_D_DOUBLE, KA_D_DOUBLE},
    /* 11 键4·长按 = 菜单/返回上级（透传 DIAL_LONG_PRESS；全上下文透传=与今天一致：
     * 天气页长按=回主页、推送页长按=返回来源页、设置页长按=关层级，都靠这条透传保住） */
    {KA_D_LONG, KA_D_LONG, KA_D_LONG, KA_D_LONG, KA_D_LONG, KA_D_LONG,
     KA_D_LONG, KA_D_LONG, KA_D_LONG, KA_D_LONG, KA_D_LONG, KA_D_LONG},
};

#define ACT_BIT(a) (1u << (unsigned)(a))

/* 处处说得通的动作集（全局范围候选）
 * 含三个透传类（选择/确认、切换波段轮盘、菜单/返回上级）：它们是「照搬拨轮语义」的
 * 入口，键4 三槽的出厂默认正是它们——全局范围必须能选到，否则改不回透传。 */
#define SCOPE_GLOBAL_ACTIONS                                                        \
    (ACT_BIT(KA_MENU) | ACT_BIT(KA_BACK) | ACT_BIT(KA_HOME) | ACT_BIT(KA_SETTINGS) | \
     ACT_BIT(KA_FAV_ADD) | ACT_BIT(KA_FAV_TOGGLE) | ACT_BIT(KA_FAV_LIST) |          \
     ACT_BIT(KA_PREV) | ACT_BIT(KA_NEXT) | ACT_BIT(KA_D_CLICK) |                     \
     ACT_BIT(KA_D_DOUBLE) | ACT_BIT(KA_D_LONG) |                                     \
     ACT_BIT(KA_ROT_UP) | ACT_BIT(KA_ROT_DOWN))

#define SCOPE_RADIO_ACTIONS \
    (SCOPE_GLOBAL_ACTIONS | ACT_BIT(KA_D_DOUBLE) | ACT_BIT(KA_D_LONG) | \
     ACT_BIT(KA_SEEK_UP) | ACT_BIT(KA_SEEK_DN) | ACT_BIT(KA_SEARCH_MODE))

#define SCOPE_NET_ACTIONS                                            \
    (SCOPE_GLOBAL_ACTIONS | ACT_BIT(KA_D_DOUBLE) | ACT_BIT(KA_D_LONG) | \
     ACT_BIT(KA_CAT_PREV) | ACT_BIT(KA_CAT_NEXT) | ACT_BIT(KA_PLAYPAUSE) | \
     ACT_BIT(KA_PAGE_SWAP))

/* ================= 作用范围掩码表（每上下文的可绑动作集） ================= */
static const uint32_t g_scopeActions[CTX_COUNT] = {
    /* CTX_GLOBAL   */ SCOPE_GLOBAL_ACTIONS,
    /* CTX_HOME     */ SCOPE_GLOBAL_ACTIONS & ~ACT_BIT(KA_BACK),
    /* CTX_SETTING  */ SCOPE_GLOBAL_ACTIONS,
    /* CTX_FAV      */ SCOPE_GLOBAL_ACTIONS,
    /* CTX_RADIO_*  */ SCOPE_RADIO_ACTIONS,
    /* CTX_RADIO_*  */ SCOPE_RADIO_ACTIONS,
    /* CTX_RADIO_*  */ SCOPE_RADIO_ACTIONS,
    /* CTX_NET_LIST */ SCOPE_NET_ACTIONS,
    /* CTX_NET_PLAY */ SCOPE_NET_ACTIONS,
    /* CTX_WHEEL    */ SCOPE_GLOBAL_ACTIONS | ACT_BIT(KA_D_DOUBLE) | ACT_BIT(KA_D_LONG),
    /* CTX_PUSH     */ SCOPE_GLOBAL_ACTIONS,
    /* CTX_WEATHER  */ SCOPE_GLOBAL_ACTIONS,
};

/* ---- v1（旧格式）编号表：v1 的 KA_* 编号与新版不同，必须用**旧编号**比对 ----
 * v1 枚举：0=NONE 1=FAV_ADD 2=FAV_LIST 3=PREV 4=NEXT 5=SEEK_UP 6=SEEK_DN
 *          7=MENU 8=SETTINGS 9=PAGE_SWAP 10=PLAYPAUSE 11=HOME（KA_COUNT=12）
 * g_v1Default：v1 出厂默认（12B）——「值 == 出厂默认」= 用户没改过 → 不作覆盖，
 *               平滑拿到新出厂上下文默认；不等 → 用户改过 → 经 g_v1ToNew 转成新编号。 */
#define V1_ACTION_COUNT 12
static const uint8_t g_v1Default[HWK_KEY_N * 3] = {
    1, 0, 2, /* 键1：收藏当前 / 无 / 收藏列表 */
    3, 0, 5, /* 键2：上一个 / 无 / 向上搜台 */
    4, 0, 6, /* 键3：下一个 / 无 / 向下搜台 */
    7, 0, 9, /* 键4：菜单 / 无 / 切换页面 */
};
static const uint8_t g_v1ToNew[V1_ACTION_COUNT] = {
    KA_NONE, KA_FAV_ADD, KA_FAV_LIST, KA_PREV, KA_NEXT, KA_SEEK_UP,
    KA_SEEK_DN, KA_MENU, KA_SETTINGS, KA_PAGE_SWAP, KA_PLAYPAUSE, KA_HOME};

/* ---- v1 换算对外接口（native 可测；互审 P0-1：编号必须显式转换） ---- */
uint8_t hwKeysV1ToNewAct(uint8_t v1)
{
    if (v1 >= V1_ACTION_COUNT) return KA_NONE;
    return g_v1ToNew[v1];
}

bool hwKeysV1IsDefault(uint8_t slot, uint8_t v1)
{
    if (slot >= HWK_KEY_N * 3) return false;
    return g_v1Default[slot] == v1;
}

/* ---- 用户覆盖表（RAM 镜像；0xFF=未覆盖） ---- */
static uint8_t s_ovr[HWK_SLOT_N][CTX_COUNT];
static bool s_present = false; /* 引脚已配置（新板）；旧板/sim/native=false（采样空操作） */

/* ---- 当前上下文提供者（AppUI 注册；未注册=CTX_GLOBAL） ---- */
static HwKeysCtxFn s_ctxFn = NULL;

void hwKeysSetCtxFn(HwKeysCtxFn fn) { s_ctxFn = fn; }

uint8_t hwKeysCurCtx(void)
{
    if (!s_ctxFn) return CTX_GLOBAL;
    uint8_t c = s_ctxFn();
    return (c < CTX_COUNT) ? c : CTX_GLOBAL;
}

static int slotIdx(uint8_t key, uint8_t gesture)
{
    if (key < 1 || key > HWK_KEY_N) return -1;
    if (gesture >= HWK_GESTURE_N) return -1;
    return (key - 1) * HWK_GESTURE_N + gesture;
}

/* ================= 绑定查询（纯 RAM，零 I/O） ================= */
uint8_t hwKeysDefaultAct(uint8_t ctx, uint8_t key, uint8_t gesture)
{
    int s = slotIdx(key, gesture);
    if (s < 0) return KA_NONE;
    if (ctx >= CTX_COUNT) ctx = CTX_GLOBAL;
    return g_default[s][ctx];
}

uint8_t hwKeysResolveAct(uint8_t ctx, uint8_t key, uint8_t gesture, bool *isUser)
{
    if (isUser) *isUser = false;
    int s = slotIdx(key, gesture);
    if (s < 0) return KA_NONE;
    if (ctx >= CTX_COUNT) ctx = CTX_GLOBAL;
    uint8_t v = s_ovr[s][ctx];
    if (v != HWK_NO_OVERRIDE)
    {
        if (isUser) *isUser = true;
        return v;
    }
    v = s_ovr[s][CTX_GLOBAL];
    if (v != HWK_NO_OVERRIDE)
    {
        if (isUser) *isUser = true;
        return v;
    }
    v = g_default[s][ctx];
    if (v != KA_NONE) return v;
    return g_default[s][CTX_GLOBAL];
}

uint8_t hwKeysGlobalAct(uint8_t key, uint8_t gesture)
{
    int s = slotIdx(key, gesture);
    if (s < 0) return KA_NONE;
    if (s_ovr[s][CTX_GLOBAL] != HWK_NO_OVERRIDE) return s_ovr[s][CTX_GLOBAL];
    return g_default[s][CTX_GLOBAL];
}

uint32_t hwKeysScopeMask(uint8_t ctx)
{
    if (ctx >= CTX_COUNT) ctx = CTX_GLOBAL;
    return g_scopeActions[ctx];
}

bool hwKeysActInScope(uint8_t ctx, uint8_t act)
{
    if (act >= KA_COUNT) return false;
    if (act == KA_NONE) return true; /* 「无操作」在任何范围都可选 */
    if (ctx >= CTX_COUNT) ctx = CTX_GLOBAL;
    return (g_scopeActions[ctx] & ACT_BIT(act)) != 0;
}

const char *hwKeysCtxName(uint8_t ctx)
{
    if (ctx >= CTX_COUNT) ctx = CTX_GLOBAL;
    return KEY_CTX_NAMES[ctx];
}

bool hwKeysHasOverride(uint8_t key, uint8_t gesture, uint8_t ctx)
{
    int s = slotIdx(key, gesture);
    if (s < 0) return false;
    if (ctx >= CTX_COUNT) ctx = CTX_GLOBAL;
    return s_ovr[s][ctx] != HWK_NO_OVERRIDE;
}

bool hwKeysSlotHasAnyOverride(uint8_t key, uint8_t gesture)
{
    int s = slotIdx(key, gesture);
    if (s < 0) return false;
    for (int c = 0; c < CTX_COUNT; c++)
        if (s_ovr[s][c] != HWK_NO_OVERRIDE) return true;
    return false;
}

/* ================= NVS（namespace hkey） =================
 * v2 布局：**map2** blob = 12 槽 × CTX_COUNT（144B，0xFF=未覆盖）+ **ver** u8=2。
 * 迁移原子性（互审 P0-2）：v2 数据写在**新键 map2**，旧键 map（12B）永不覆盖；
 * 写入顺序 = 先 map2 再 ver → 中断时 ver 仍是 1 → 下次启动走 v1 迁移（源数据完好）。
 * 加载顺序：有效 v2 → 有效 v1（迁移）→ 出厂默认。 */
#if defined(ARDUINO)
#define HWK_NVS_VER 2
#define HWK_NVS_KEY_MAP2 "map2" /* v2 blob（与旧 map 分键，避免迁移中断毁源） */

static void nvsSaveMap(void)
{
    Preferences p;
    p.begin("hkey", false);
    p.putBytes(HWK_NVS_KEY_MAP2, &s_ovr[0][0], sizeof(s_ovr)); /* 先写数据 */
    p.putUChar("ver", HWK_NVS_VER);                             /* 后写版本（迁移门） */
    p.end();
}

/* v1(12B 全局值) → v2(覆盖表)：
 *   值 == v1 出厂默认 → 用户没改过 → 不作覆盖（平滑拿到新出厂上下文默认）
 *   值 != v1 出厂默认 → 用户改过 → 经 g_v1ToNew 转新编号，落 CTX_GLOBAL 列 */
static void nvsMigrateV1(const uint8_t *oldMap)
{
    for (int s = 0; s < HWK_SLOT_N; s++)
    {
        uint8_t v = oldMap[s];
        if (v >= V1_ACTION_COUNT) continue;  /* v1 脏值 → 不覆盖（门限用 v1 计数，不引用新 KA_COUNT） */
        if (v == g_v1Default[s]) continue;   /* 未改过 → 用新默认 */
        s_ovr[s][CTX_GLOBAL] = g_v1ToNew[v]; /* 改过 → 保留（编号已转换） */
    }
    nvsSaveMap(); /* 原地升级（map2 + ver=2） */
}

static void nvsLoadMap(void)
{
    Preferences p;
    if (!p.begin("hkey", true)) /* 只读打开：不存在=未建盘，用出厂默认 */
        return;
    uint8_t ver = p.getUChar("ver", 0);
    if (ver == HWK_NVS_VER)
    {
        uint8_t tmp[HWK_SLOT_N * CTX_COUNT];
        size_t got = p.getBytes(HWK_NVS_KEY_MAP2, tmp, sizeof(tmp));
        if (got == sizeof(tmp))
        {
            bool ok = true;
            for (int i = 0; i < (int)sizeof(tmp); i++)
                if (tmp[i] != HWK_NO_OVERRIDE && tmp[i] >= KA_COUNT) ok = false;
            if (ok)
            {
                memcpy(&s_ovr[0][0], tmp, sizeof(tmp));
                p.end();
                return;
            }
        }
        /* v2 数据缺失/长度异常 → 回落 v1 迁移（map2 写了一半而 ver 已升的场景） */
    }
    uint8_t oldMap[HWK_KEY_N * 3];
    size_t gotOld = p.getBytes("map", oldMap, sizeof(oldMap));
    p.end();
    if (ver == 1 || gotOld == sizeof(oldMap))
    {
        if (gotOld == sizeof(oldMap)) nvsMigrateV1(oldMap);
    }
}
#endif

void hwKeysSetBinding(uint8_t key, uint8_t gesture, uint8_t ctx, uint8_t act)
{
    int s = slotIdx(key, gesture);
    if (s < 0) return;
    if (ctx >= CTX_COUNT) ctx = CTX_GLOBAL;
    if (act != HWK_NO_OVERRIDE && act >= KA_COUNT) return;
    s_ovr[s][ctx] = act;
#if defined(ARDUINO)
    /* 写盘不按 present 门控（互审 P1-14）：键4=拨轮中键，只有拨轮的设备也能改绑并持久化；
     * 无独立键的旧板仍是「首次零写入」——只在用户真的改了绑定时才落盘。 */
    nvsSaveMap();
#endif
}

void hwKeysClearAll(void)
{
    for (int s = 0; s < HWK_SLOT_N; s++)
        for (int c = 0; c < CTX_COUNT; c++)
            s_ovr[s][c] = HWK_NO_OVERRIDE;
#if defined(ARDUINO)
    nvsSaveMap();
#endif
}

bool hwKeysPresent(void) { return s_present; }

/* ================= 手势状态机（键1..3；时间外部注入，无符号减法回绕安全） ================= */
enum HwkSt : uint8_t
{
    K_IDLE = 0, /* 空闲 */
    K_DOWN,     /* 按下确认后（长按计时中） */
    K_WAIT2     /* 第一击松开，双击窗内等待第二击 */
};

typedef struct
{
    uint8_t state;
    uint8_t raw;        /* 消抖观察电平 */
    uint32_t edgeMs;    /* 消抖观察沿时刻 */
    uint32_t pressMs;   /* K_DOWN=按下时刻（长按计时起点）/ K_WAIT2=松开时刻（双击窗起点） */
    bool consumed;      /* 本轮按下已被长按占用 → 松开不产 CLICK/DOUBLE */
    bool secondOfPair;  /* 本轮按下是双击对的第二击（松开=双击确认） */
    bool dblNoneSnap;   /* 按下沿快照：双击位=KA_NONE（单击立即派发依据） */
    bool woke;          /* 本按压会话从熄屏唤醒 → 事件全吞（等价 WakeGuard 输出侧） */
} HwkKey;

static HwkKey s_k[HWK_SAMPLE_KEY_N];
static uint32_t s_bootMs = 0;

/* ---- SPSC 16 槽环（照 DialEncoder 模式：生产=采样上下文，消费=LVGL 出环） ---- */
#define HWK_RING_N 16
static uint8_t s_ring[HWK_RING_N]; /* 编码：bit0..1 键号-1 | bit2..3 手势 */
static volatile uint32_t s_rHead = 0, s_rTail = 0;
static uint8_t s_evKey = 0;          /* 最近出环事件（消费侧读） */
static KeyGesture s_evGesture = KG_CLICK;

static void ringPush(uint8_t key, uint8_t g)
{
    uint32_t head = s_rHead;
    uint32_t next = (head + 1) % HWK_RING_N;
    if (next == s_rTail) return; /* 满环丢弃（人手速度不可达，防御） */
    s_ring[head] = (uint8_t)((uint8_t)(key - 1) | ((uint8_t)g << 2));
    __atomic_store_n(&s_rHead, next, __ATOMIC_RELEASE);
}

bool hwKeysPoll(void)
{
    uint32_t tail = s_rTail;
    if (tail == s_rHead) return false;
    uint8_t v = s_ring[tail];
    __atomic_store_n(&s_rTail, (tail + 1) % HWK_RING_N, __ATOMIC_RELEASE);
    s_evKey = (uint8_t)(v & 0x03) + 1;                 /* 低 2 位=键号-1 */
    s_evGesture = (KeyGesture)((v >> 2) & 0x03);       /* bit2..3=手势 */
    return true;
}

uint8_t hwKeysEventKey(void) { return s_evKey; }
KeyGesture hwKeysEventGesture(void) { return s_evGesture; }

/* 事件发射：唤醒会话在发射口拦截（只亮屏不派发） */
static void emit(uint8_t key, KeyGesture g)
{
    if (s_k[key - 1].woke) return;
    ringPush(key, g);
}

/* 消抖电平（true=稳定按下；观察沿重置后须持续 HWK_DEBOUNCE_MS） */
static bool debounceLevel(HwkKey *k, bool pressed, uint32_t nowMs)
{
    if (pressed != (k->raw != 0))
    {
        k->raw = pressed ? 1 : 0;
        k->edgeMs = nowMs;
    }
    return k->raw != 0 && (uint32_t)(nowMs - k->edgeMs) >= HWK_DEBOUNCE_MS;
}

/* 双击位是否为空：取当前上下文下「双击手势」解析出的动作——
 * 动作=KA_NONE 即双击位空 → 该键单击松开即派发（零延迟）。
 * 上下文由 AppUI 注册的函数提供（hwKeysSetCtxFn）；未注册时退回 CTX_GLOBAL。 */
static bool dblSlotEmpty(uint8_t key)
{
    uint8_t ctx = hwKeysCurCtx();
    uint8_t act = hwKeysResolveAct(ctx, key, KG_DOUBLE, NULL);
    return (act == KA_NONE);
}

static void keyTick(uint8_t key, bool pressed, uint32_t nowMs)
{
    HwkKey *k = &s_k[key - 1];
    bool level = debounceLevel(k, pressed, nowMs);

    switch ((HwkSt)k->state)
    {
    case K_IDLE:
        if (level)
        {
            k->state = K_DOWN;
            k->pressMs = nowMs;
            k->consumed = false;
            k->secondOfPair = false;
            k->dblNoneSnap = dblSlotEmpty(key); /* 边界 4：按下沿快照 */
#if defined(ARDUINO)
            /* 熄屏唤醒：手势固有延迟（长按 600ms），打点必须落按下沿 */
            k->woke = brightness_activity_ping();
#else
            k->woke = false;
#endif
        }
        break;

    case K_DOWN:
        if (!level)
        {
            if (k->consumed)
            {
                /* 长按已发（或长按位 NONE 按住后松开）：无补偿事件（边界 2/3） */
            }
            else if (k->secondOfPair)
            {
                emit(key, KG_DOUBLE); /* 第二击松开=双击确认 */
            }
            else if (k->dblNoneSnap)
            {
                emit(key, KG_CLICK); /* 双击位空：松开即单击（绑定感知零延迟） */
            }
            else
            {
                k->pressMs = nowMs; /* 复用作双击窗计时起点 */
                k->state = K_WAIT2;
                return; /* 会话未了结（窗超时发 CLICK 时带 woke） */
            }
            k->state = K_IDLE;
            k->woke = false; /* 会话事件已了结 */
        }
        else if ((uint32_t)(nowMs - k->pressMs) >= HWK_LONG_PRESS_MS && !k->consumed)
        {
            k->consumed = true; /* 边界 1 同路：第二击按住达阈值也走此（第一击已在 WAIT2 被吞） */
            uint8_t ctx = hwKeysCurCtx();
            if (hwKeysResolveAct(ctx, key, KG_LONG, NULL) != KA_NONE)
                emit(key, KG_LONG); /* 长按位=NONE：按住不触发任何事（边界 3） */
        }
        break;

    case K_WAIT2:
        if (level)
        {
            /* 第二击按下：回 K_DOWN 重开长按计时（边界 1） */
            k->state = K_DOWN;
            k->pressMs = nowMs;
            k->consumed = false;
            k->secondOfPair = true;
        }
        else if ((uint32_t)(nowMs - k->pressMs) >= HWK_DOUBLE_CLICK_MS)
        {
            emit(key, KG_CLICK); /* 窗超时：第一击确认为单击（固有 250ms 延迟） */
            k->state = K_IDLE;
            k->woke = false;
        }
        break;
    }
}

void hwKeysFeedRaw(uint32_t nowMs, uint16_t pressedMask)
{
    /* 注入接口不查 s_present（present 只拦真机 GPIO 采样；native 测试直驱状态机） */
    if ((uint32_t)(nowMs - s_bootMs) < HWK_BOOT_QUIET_MS) return; /* 上电稳定窗 */
    for (uint8_t i = 0; i < HWK_SAMPLE_KEY_N; i++)
        keyTick((uint8_t)(i + 1), (pressedMask >> i) & 1, nowMs);
}

#if defined(ARDUINO)
void hwKeysSample(uint32_t nowMs)
{
    /* 不变量：键号 = 数组下标+1；改接线只改 Pins.h 的宏值，禁止为"修方向"调换本数组顺序
     * （方向异常按 Pins.h 修正史四层排查，最后才怀疑引脚） */
    static const int PINS[HWK_SAMPLE_KEY_N] = {PIN_KEY_1, PIN_KEY_2, PIN_KEY_3};
    if (!s_present) return;
    uint16_t m = 0;
    for (uint8_t i = 0; i < HWK_SAMPLE_KEY_N; i++)
        if (PINS[i] >= 0 && digitalRead(PINS[i]) == LOW) m |= (uint16_t)(1u << i); /* 按下接地 */
    hwKeysFeedRaw(nowMs, m);
}
#else
void hwKeysSample(uint32_t nowMs)
{
    (void)nowMs; /* sim/native：无 GPIO 不采样；native 测试经 hwKeysFeedRaw 注入 */
}
#endif

void hwKeysBegin(void)
{
    for (int s = 0; s < HWK_SLOT_N; s++)
        for (int c = 0; c < CTX_COUNT; c++)
            s_ovr[s][c] = HWK_NO_OVERRIDE;
    memset(s_k, 0, sizeof(s_k));
    s_rHead = s_rTail = 0;
    s_evKey = 0;
    s_evGesture = KG_CLICK;

#if defined(ARDUINO)
    static const int PINS[HWK_SAMPLE_KEY_N] = {PIN_KEY_1, PIN_KEY_2, PIN_KEY_3};
    int n = 0;
    for (int i = 0; i < HWK_SAMPLE_KEY_N; i++)
        if (PINS[i] >= 0) n++;
    s_bootMs = millis();
    nvsLoadMap(); /* 读绑定配置（无盘=出厂默认；只读不建盘→首次零写入） */
    if (n == 0)
    {
        s_present = false; /* 引脚全 -1：只采样关闭（键4=拨轮中键仍可改绑并持久化） */
        return;
    }
    for (int i = 0; i < HWK_SAMPLE_KEY_N; i++)
        if (PINS[i] >= 0) pinMode(PINS[i], INPUT_PULLUP);
    s_present = true;
#else
    /* sim/native：引脚未定（present=false，feedRaw 空操作）；绑定表照常 RAM 读写 */
    s_present = false;
    s_bootMs = 0;
#endif
}

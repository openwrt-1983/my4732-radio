/**
 * @file BatteryLogic.h
 * @brief 电池电量纯逻辑（放电曲线查表 + 满充锚点自学习 + 充电软判定 + 显示平滑）
 *        无 Arduino/NVS 依赖，native 单测共用（test/test_battery_gauge 直接 include）
 *
 * 方案：docs/电池电量自校准方案.md v1.2（互审 2 轮，opt-review-ds4pro）。
 * 结构：Battery.cpp 是适配层（ADC 采样/分压还原/Preferences），本头承载全部可测逻辑。
 *
 * 数据流（每 500ms tick 一次，batlg_tick 推进）：
 *   mvRaw → 环形历史 → fast(6s 均值；未满窗用瞬时) → 查表(比例校正) → pctCur
 *        → 单调锁+死区 → pctDisp（battery_pct() 返回值）
 *   同时：EMA 慢基准 slow(τ=5min) → 学习状态机（会话/武装位/平台计数/净升）→ 学习事件
 *
 * 学习判据要点（为什么是"长基线不升"而非"6s 平坦"）：
 *   恒流段尾段爬升仅 0.67~1.3mV/6s，任何 6s 短基线阈值都无法区分恒流/恒压段
 *   （互审 P0-1）；EMA 对斜坡的稳态滞后 ≈ r×τ，0.2~0.5C 时 17~42mV ≫ 8mV，
 *   恒压段（TP4056 钳 4.2V±1%）衰减 3.5~8.3min 后入阈——进 CV 后 6~10min 触发学习。
 *   武装位（先见 err≥+8mV）堵"会话开启即在平台"类误学：开机即满电（充电判定误亮
 *   且 EMA 刚初始化）、关机中插电即平台、极慢充；净升约束（fast≥会话起点+12mV）
 *   堵放电中负载台阶把充电状态伪锁存后的误学。两者代价都是假阴性（本轮不标定，
 *   下次正常满充覆盖），不学习永远安全。
 */
#pragma once
#include <stdint.h>

/* ===== 参数区（方案 §4，标定依据见文档） ===== */
#define BATLG_HIST_N       24   /* 环形历史槽数（=趋势窗 12×2，与原 Battery.cpp 布局一致） */
#define BATLG_WIN_N        12   /* fast 窗口（6s 均值）；histLen 未满时用瞬时值 */
#define BATLG_EMA_TAU      600  /* 慢基准时间常数（tick，600×500ms=5min），Q10 定标 */
#define BATLG_EMA_ONE      1024 /* EMA 定标 1.0（Q10）：须保证最小斜坡场景 (mv 增量)×1024/600 ≥1，
                                 * 否则整数除法死区冻结 slow（曾用 ×64 致 err 恒 ≥9.4mV 永不学习，
                                 * 单测 test_b/h 抓出）；1024 下可跟随低至 0.6mV/min 的斜坡 */
#define BATLG_CHG_ENTER    4180 /* 充电阈值判入（TP4056 恒压 4.2V±1%） */
#define BATLG_CHG_EXIT     4100 /* 充电阈值判出（滞回防闪烁） */
#define BATLG_TREND_MV     5    /* 趋势判定：两窗均值差 |Δ|≥5mV */
#define BATLG_TREND_CONFIRM 3   /* 趋势连续确认轮数（≈1.5s） */
#define BATLG_USB_MV       4250 /* 悬浮判定（未接电池 ≈4293mV） */
#define BATLG_PLAT_MV      8    /* 平台阈值 |fast−slow|<8mV；武装条件 fast−slow≥+8mV */
#define BATLG_PLAT_TICKS   240  /* 平台保持（2min） */
#define BATLG_PLAT_TOL     3    /* 容错：连续 3 次越界才清平台计数 */
#define BATLG_RISE_MV      12   /* 净升约束：fast ≥ 会话起点+12mV */
#define BATLG_WRITE_MV     15   /* 写盘阈值（适配层对比 NVS 现值用） */
#define BATLG_LOCK_TICKS   360  /* 锁方向门槛：charging 持续 3min 才算真充电 */
#define BATLG_DISP_STEP    2    /* 显示死区（%） */
/* 上调重同步逃生门（方案 §9 真机冻结修复）：充电判定 <4100mV 恒 false（插拔指示
 * 阈值语义）→ 恒流段 lockChg 永不开 → 显示曾冻结在插电前低位（真机 3900mV 显 7%）。
 * 真值领先显示 ≥12% 且 ≥40mV（双门，mV 门挡曲线陡段小负载差）持续 5min（无容错，
 * 条件不成立下一 tick 清零）→ 强制跟随真值（阶梯式） */
#define BATLG_RESYNC_STEP  12   /* % 门（显示空间量纲） */
#define BATLG_RESYNC_MIN_MV 40  /* mV 门（显示值对应输入电压的净升幅） */
#define BATLG_RESYNC_TICKS 600  /* 持续确认（5min） */

/* 锚点有效域（学习值/读回钳位共用；出域弃学）。下界=充电判入阈值 4180：
 * 学习只发生在充电判定确认为真充电的电压区——趋势判入可早于台阶入窗（delta≥5
 * 即判入，fast 尚未跟上），净升基线会被拉低，放电伪锁存读数（4100~4180）靠域
 * 下界拦住（单测 test_g 锁定）。副作用：分压偏差致满充读数 <4180 的板永不学习
 * （方案 §6 降级行：退化为模板曲线，手工校系数）。 */
#define BATLG_FULL_MIN 4180
#define BATLG_FULL_MAX 4240
#define BATLG_FULL_DEF 4200

/* ===== 21 点标准 LiPo 放电曲线（25°C ≤0.5C 口径，方案 §3.1；表底 3250 为工程截止点） ===== */
#define BATLG_NPTS 21
static const uint16_t BATLG_PCT_TAB[BATLG_NPTS] = {
    100, 95, 90, 85, 80, 75, 70, 65, 60, 55, 50,
    45, 40, 35, 30, 25, 20, 15, 10, 5, 0};
static const uint16_t BATLG_MV_TAB[BATLG_NPTS] = {
    4200, 4150, 4110, 4080, 4020, 3980, 3950, 3910, 3870, 3850, 3840,
    3820, 3800, 3785, 3770, 3750, 3730, 3710, 3690, 3610, 3250};

/**
 * 曲线查表（比例校正后分段线性插值）。
 * 比例校正 mv = mvRaw×4200/learnedFull：锚点学习的生效形式——满充读数被归一到
 * 表顶，等效全表随分压系数伸缩（互审 P2-1：比全表平移少 22mV 底部误差且与表底解耦；
 * mvRaw≤4300 时中间积 ≤18.06M < 2^31，uint32 安全）。learnedFull 越界回默认值
 * （读回异常值防御，除零随此消失）。插值公式：hi_pct − (hi_mv−mv)×pspan/span（下取整）。
 */
static inline int32_t batlg_curve_pct(uint32_t mvRaw, uint16_t learnedFull)
{
    if (learnedFull < BATLG_FULL_MIN || learnedFull > BATLG_FULL_MAX)
        learnedFull = BATLG_FULL_DEF;
    uint32_t mv = mvRaw * 4200u / learnedFull;
    if (mv >= BATLG_MV_TAB[0]) return 100;
    if (mv <= BATLG_MV_TAB[BATLG_NPTS - 1]) return 0;
    for (int i = 0; i + 1 < BATLG_NPTS; i++)
    {
        if (mv >= BATLG_MV_TAB[i + 1]) /* 命中段：MV[i] > mv ≥ MV[i+1] */
        {
            uint32_t span = BATLG_MV_TAB[i] - BATLG_MV_TAB[i + 1];
            uint32_t into = BATLG_MV_TAB[i] - mv;
            uint32_t pspan = BATLG_PCT_TAB[i] - BATLG_PCT_TAB[i + 1];
            return (int32_t)(BATLG_PCT_TAB[i] - into * pspan / span);
        }
    }
    return 0;
}

/* ===== 状态机（公开字段供测试断言；Battery.cpp 持有一实例） ===== */
typedef struct
{
    /* 环形历史（fast 均值与充电趋势共用） */
    uint16_t histMv[BATLG_HIST_N];
    uint8_t histLen, histIdx;
    /* EMA 慢基准（Q10 定标；跨会话持续运行不复位——武装位/净升依赖连续性） */
    int32_t slowQ;
    bool slowInit;
    /* 充电软判定（等价重构原 Battery.cpp 阈值滞回+趋势，充电图标依赖） */
    bool charging;
    uint8_t trendUp, trendDown;
    /* 学习会话 */
    bool session;     /* charging 上升沿开、下降沿关 */
    bool learnedThis; /* 本会话已学习（出域触发不消耗，见 tick 内） */
    bool armed;       /* 武装位：会话内出现过 fast−slow≥+8mV */
    uint16_t fastAtStart;
    uint16_t platCnt;  /* 平台保持计数 */
    uint8_t platViol;  /* 连续越界计数 */
    /* 锁方向与显示 */
    bool lockChg; /* true=充电方向（允许上调） */
    uint16_t chgCnt;
    int32_t pctDisp;    /* battery_pct() 返回的显示值 */
    int32_t pctDispMv;  /* pctDisp 对应的输入 mV（每次 pctDisp 赋值时记录，resync mV 门基准） */
    uint16_t resyncCnt; /* 上调重同步持续计数（无容错） */
    /* 生效比例因子（NVS 镜像；学习只写盘，下次上电生效——防充电中显示跳变） */
    uint16_t learnedFull;
} Batlg;

/* 环形历史中最近样本往前 skipNewest 个起、共 n 个的均值（除数恒为 n，欠样本不得调用） */
static inline uint16_t batlg_histAvg(const Batlg *s, uint8_t skipNewest, uint8_t n)
{
    uint32_t sum = 0;
    for (uint8_t k = 0; k < n; k++)
    {
        uint8_t i = (uint8_t)((s->histIdx + BATLG_HIST_N - 1 - skipNewest - k) % BATLG_HIST_N);
        sum += s->histMv[i];
    }
    return (uint16_t)(sum / n);
}

/* 上电初始化（learnedFullNvs 已由适配层读回钳位） */
static inline void batlg_reset(Batlg *s, uint16_t learnedFullNvs)
{
    for (int i = 0; i < BATLG_HIST_N; i++) s->histMv[i] = 0;
    s->histLen = 0;
    s->histIdx = 0;
    s->slowQ = 0;
    s->slowInit = false;
    s->charging = false;
    s->trendUp = s->trendDown = 0;
    s->session = false;
    s->learnedThis = false;
    s->armed = false;
    s->fastAtStart = 0;
    s->platCnt = 0;
    s->platViol = 0;
    s->lockChg = false;
    s->chgCnt = 0;
    s->pctDisp = 0;
    s->pctDispMv = 0;
    s->resyncCnt = 0;
    s->learnedFull = learnedFullNvs;
}

/* 充电软判定（等价重构原 Battery.cpp:48-68：阈值即时判定优先并复位趋势计数，
 * 历史未满 12s 趋势待命；行为不变由 test_battery_gauge 用例 7 锁定。
 * 只更新 charging/trend，不动会话——会话边沿由 tick 主体凭旧值统一检测） */
static inline void batlg_charging_update(Batlg *s, uint16_t mv)
{
    if (mv >= BATLG_CHG_ENTER)
    {
        s->charging = true;
        s->trendUp = s->trendDown = 0;
    }
    else if (mv <= BATLG_CHG_EXIT)
    {
        s->charging = false;
        s->trendUp = s->trendDown = 0;
    }
    else if (s->histLen >= BATLG_HIST_N)
    {
        int32_t delta = (int32_t)batlg_histAvg(s, 0, BATLG_WIN_N) -
                        (int32_t)batlg_histAvg(s, BATLG_WIN_N, BATLG_WIN_N);
        if (delta >= BATLG_TREND_MV)      { s->trendUp++;   s->trendDown = 0; }
        else if (delta <= -BATLG_TREND_MV){ s->trendDown++; s->trendUp = 0; }
        else                              { s->trendUp = 0; s->trendDown = 0; }
        if (s->trendUp >= BATLG_TREND_CONFIRM)   { s->charging = true;  s->trendUp = 0; }
        if (s->trendDown >= BATLG_TREND_CONFIRM) { s->charging = false; s->trendDown = 0; }
    }
}

/**
 * 推进一个 500ms tick。mvRaw=分压还原后的瞬时 mV。
 * 返回非 0 = 本 tick 学习到新满充锚点（mV），适配层负责对比 NVS 现值（≥15mV 才写盘）。
 */
static inline uint16_t batlg_tick(Batlg *s, uint32_t mvRaw)
{
    if (mvRaw > 65535u) mvRaw = 65535u;
    uint16_t mv = (uint16_t)mvRaw;
    bool onUsb = mv > BATLG_USB_MV;

    /* 1) 历史入环 */
    s->histMv[s->histIdx] = mv;
    s->histIdx = (uint8_t)((s->histIdx + 1) % BATLG_HIST_N);
    if (s->histLen < BATLG_HIST_N) s->histLen++;

    /* 2) fast：6s 均值；预热期（<12 样本）用瞬时值——histAvg 除数恒为窗口长，
     *    欠样本调用会系统性偏低，满窗门控是硬约束（互审 P0-2：违反则 pct 冻结 0%） */
    uint16_t fast = (s->histLen < BATLG_WIN_N) ? mv
                                               : batlg_histAvg(s, 0, BATLG_WIN_N);

    /* 3) EMA 慢基准（输入=瞬时 mV，Q10 定标） */
    if (!s->slowInit)
    {
        s->slowQ = (int32_t)mv * BATLG_EMA_ONE;
        s->slowInit = true;
    }
    else
    {
        s->slowQ += ((int32_t)mv * BATLG_EMA_ONE - s->slowQ) / BATLG_EMA_TAU;
    }
    int32_t slow = s->slowQ >> 10;

    /* 4) 充电软判定 + 学习会话边沿（凭旧值检测；假边沿由武装位+净升拦截，仅计数器开销） */
    bool wasCharging = s->charging;
    batlg_charging_update(s, mv);
    if (s->charging && !wasCharging)
    {
        s->session = true;
        s->learnedThis = false;
        s->armed = false;
        s->platCnt = 0;
        s->platViol = 0;
        s->fastAtStart = fast; /* 上升沿当 tick 的 fast 即会话基线 */
    }
    else if (!s->charging && wasCharging)
    {
        s->session = false;
        s->armed = false;
        s->platCnt = 0;
        s->platViol = 0;
    }

    /* 5) 学习状态机（落点在充电判定之后；计数器独立，不受阈值分支早退影响） */
    uint16_t learned = 0;
    if (s->session && s->charging && !onUsb) /* 规则 4 门槛：非悬浮 */
    {
        int32_t err = (int32_t)fast - slow;
        if (!s->armed && err >= BATLG_PLAT_MV)
            s->armed = true; /* 规则 5 武装位：先见显著正向爬升 */
        if (s->armed)
        {
            int32_t aerr = err >= 0 ? err : -err;
            if (aerr < BATLG_PLAT_MV) { s->platCnt++; s->platViol = 0; }
            else if (++s->platViol >= BATLG_PLAT_TOL) { s->platCnt = 0; s->platViol = 0; }
            if (s->platCnt >= BATLG_PLAT_TICKS)
            {
                s->platCnt = 0;
                s->platViol = 0;
                if (fast >= (uint32_t)s->fastAtStart + BATLG_RISE_MV) /* 规则 7 净升 */
                {
                    if (fast >= BATLG_FULL_MIN && fast <= BATLG_FULL_MAX)
                    {
                        if (!s->learnedThis)
                        {
                            s->learnedThis = true;
                            learned = fast; /* 规则 8：出域不置位=不消耗配额，计数已归零重计 */
                        }
                    }
                }
            }
        }
    }

    /* 6) 显示：预热瞬时跟随（不锁不死区）→ 均值查表 → 单调锁+死区 */
    uint32_t mvIn = (s->histLen < BATLG_WIN_N) ? mv : fast;
    int32_t pctCur = batlg_curve_pct(mvIn, s->learnedFull);
    if (onUsb)
    {
        s->pctDisp = 100; /* 悬浮防御（UI 对 USB 分支不显示百分比） */
        s->pctDispMv = (int32_t)mvIn;
        s->resyncCnt = 0; /* 悬浮期不累计陈旧计数 */
    }
    else if (s->histLen < BATLG_WIN_N)
    {
        s->pctDisp = pctCur; /* 预热：瞬时跟随，不锁 */
        s->pctDispMv = (int32_t)mvIn;
        s->resyncCnt = 0;
    }
    else
    {
        if (s->charging) { if (s->chgCnt < 65535u) s->chgCnt++; }
        else s->chgCnt = 0;
        s->lockChg = (s->chgCnt >= BATLG_LOCK_TICKS);
        if (pctCur > s->pctDisp + (BATLG_DISP_STEP - 1))
        {
            if (s->lockChg)
            {
                s->pctDisp = pctCur; /* 上调仅真充电方向放行 */
                s->pctDispMv = (int32_t)mvIn;
            }
            /* 重同步逃生门：真充电（≥4100 段）走上面 lockChg 平滑跟随；<4100 段
             * charging 恒 false，靠双门+5min 持续判据强制阶梯跟随（治冻结） */
            else if (pctCur >= s->pctDisp + BATLG_RESYNC_STEP &&
                     mvIn >= s->pctDispMv + BATLG_RESYNC_MIN_MV)
            {
                if (s->resyncCnt < 65535u) s->resyncCnt++;
                if (s->resyncCnt >= BATLG_RESYNC_TICKS)
                {
                    s->pctDisp = pctCur;
                    s->pctDispMv = (int32_t)mvIn;
                    s->resyncCnt = 0;
                }
            }
            else s->resyncCnt = 0; /* 无容错：双门任一不成立的下一 tick 即清零 */
        }
        else if (s->pctDisp > pctCur + (BATLG_DISP_STEP - 1))
        {
            s->pctDisp = pctCur; /* 下调恒放行（放电单调） */
            s->pctDispMv = (int32_t)mvIn;
            s->resyncCnt = 0;
        }
        else
        {
            s->resyncCnt = 0; /* 死区内：gap 不足，计数清零 */
        }
    }
    return learned;
}

/* 当前显示百分比（500ms 缓存，调用廉价） */
static inline int32_t batlg_pct(const Batlg *s) { return s->pctDisp; }

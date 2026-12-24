/**
 * @file VolumeMapLogic.h
 * @brief 全局音量映射纯逻辑（无 Arduino/FreeRTOS/NVS 依赖，native 单测共用）
 *
 * 全局音量 0-31 是两台收音机（传统 SI4732 / 网络 AudioI2S）唯一音量语义，
 * 芯片量程映射在各自模块内部单向换算（31→63/21 永不回转，无双向舍入不对称）。
 * 公式：四舍五入整数 round(max*g/31) = (max*g + 15) / 31（b/2 整除截断）。
 * 迁移反算：round(31*v63/63) = (31*v63 + 31) / 63。
 * 映射表（方案 §3.7）：g=0→0/0，5→3/10，10→7/20，15→10/30，20→14/41，25→17/51，31→21/63。
 *
 * 分源独立控制（docs/音量分源独立控制方案.md §3.4）：本头新增模式/播种/弹窗档位纯函数，
 * 模式语义（0=统一 1=独立）与首拆折算播种契约见该方案。
 */
#pragma once
#include <stdint.h>

#define VOLMAP_MAX 31       /* 全局音量上限 */
#define VOLMAP_RADIO_MAX 63 /* SI4732 setVolume 量程 */
#define VOLMAP_NET_MAX 21   /* AudioI2S setVolumeSteps(21) 量程 */

/* 输入钳位（所有映射函数入口先钳，越界输入不产生越界输出） */
static inline uint8_t volmap_clamp(int v)
{
    if (v < 0) return 0;
    if (v > VOLMAP_MAX) return VOLMAP_MAX;
    return (uint8_t)v;
}

/* 全局 0-31 → SI4732 setVolume 0-63 */
static inline uint8_t volmap_to_radio(uint8_t g)
{
    if (g > VOLMAP_MAX) g = VOLMAP_MAX;
    return (uint8_t)((VOLMAP_RADIO_MAX * (uint32_t)g + 15u) / 31u);
}

/* 全局 0-31 → AudioI2S setVolume 0-21 */
static inline uint8_t volmap_to_net(uint8_t g)
{
    if (g > VOLMAP_MAX) g = VOLMAP_MAX;
    return (uint8_t)((VOLMAP_NET_MAX * (uint32_t)g + 15u) / 31u);
}

/* 旧版传统收音机 0-63 档 → 全局 0-31（仅 NVS 迁移用；网收旧 0-21 档弃用不迁） */
static inline uint8_t volmap_from_radio63(uint8_t v63)
{
    if (v63 > VOLMAP_RADIO_MAX) v63 = VOLMAP_RADIO_MAX;
    return (uint8_t)((31u * (uint32_t)v63 + 31u) / 63u);
}

/* ===== 网收路径响度对齐（docs/网收响度对齐方案.md §4.1）=====
 * SI4732 模拟链与 PCM5102+软件 dB 曲线两链路增益结构不同，同档听感网收显著偏响；
 * 按 AVR Input Trim 惯例对网收解码路径整体下修固定 dB（往下修响源、保留余量）。
 * 本值为 NVS 缺省/出厂值，用户可在设置页「响度设置」弹窗手动调整（[-30,0]，±1dB）。
 * 范围 v2 扩展：真机校准实测两源差距 >15dB（用户 2026-10-02），下限 −15→−30。 */
#define VOLMAP_NET_TRIM_DB (-9)   /* int8 dB，出厂缺省；NVS volmap/nettrim 可覆盖 */
#define VOLMAP_NET_TRIM_MIN (-30) /* 弹窗/装载共用下限 */

/* 网收音量曲线（dB）v3 B3 线性支线（docs/网收音量失灵修复计划.md §B，互审拍板）：
 * db(t) = −60 + (60+trim)·t —— 线性 dB、零死区、满档 db=trim（响度对齐保留）。
 * 原平移式（base 三次曲线+trim，库钳 [−60,0]）在 trim=−30 时 g≤15 全程钳底零梯度
 * （用户报"音量调不了"的叠加因），弃用；放弃与库三次曲线同形（native 断言改 B3 口径）。
 * t=档位比例 0..1（库侧已钳，函数内防御性再钳）。 */
static inline float volmap_net_curve_db(float t, float trim_db)
{
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    float db = -60.0f + (60.0f + trim_db) * t;
    if (db > 0.0f) db = 0.0f;  /* trim>0 越界防御（契约 trim≤0） */
    if (db < -60.0f) db = -60.0f;
    return db;
}

/* 音量弹窗步进纯函数（音量失灵修复 P0-1）：方向因子按 DialEncoder 契约（steps>0 升/
 * steps≤0 降）直接累加——原 UI 内联 `(steps>0?steps:-steps)` 把负 steps 翻正=只升不降
 * 卡死 31（真凶）。g 0..31 钳位。 */
static inline int voladj_apply(int gLocal, int steps)
{
    int v = gLocal + steps;
    if (v < 0) v = 0;
    if (v > VOLMAP_MAX) v = VOLMAP_MAX;
    return v;
}

/* trim 钳位（设置页弹窗与 NVS 装载共用；纯函数供 native 覆盖，沿 volmap_clamp 先例） */
static inline int8_t volmap_clamp_trim_db(int8_t db)
{
    if (db > 0) db = 0;
    if (db < VOLMAP_NET_TRIM_MIN) db = VOLMAP_NET_TRIM_MIN;
    return db;
}

/* ===== 分源独立控制（docs/音量分源独立控制方案.md §3.3/§3.4）===== */

/* 音量模式（vmode NVS 持久；0=统一真源 1=独立双槽） */
#define VOLMAP_MODE_UNIFIED 0
#define VOLMAP_MODE_SPLIT 1

/* 响度弹窗「独立」档哨兵（dB 档域 [-30,0] 末端再降一格即独立档）。
 * static_assert 防值域放宽后哨兵与合法 dB 档相撞（互审 P3-3；trim 下限历史上
 * 已发生过 −15→−30 一次放宽） */
#define VOLMAP_LOUD_SEL_IND (int8_t)(VOLMAP_NET_TRIM_MIN - 1)
static_assert(VOLMAP_LOUD_SEL_IND == VOLMAP_NET_TRIM_MIN - 1,
              "哨兵与 dB 值域相撞（trim 下限再放宽时必须同步挪哨兵）");

/* 模式感知有效 trim（方案 §3.2 音频路径口径）：统一=透传现值；其余（独立/非法值）=0
 * （trim 旁路，曲线满档恢复 0dB、VU 补偿同步归一）——"非统一即旁路"的保守方向：
 * 模式缓存被踩成垃圾值时宁可更安静不可暴音（set_mode 入口已钳位，此为读侧防御）。
 * 音频任务每 tick 无锁调用，调用方传 volatile 直读值 */
static inline float volmap_eff_trim_db(uint8_t mode, float trim_db)
{
    return (mode == VOLMAP_MODE_UNIFIED) ? trim_db : 0.0f;
}

/* 等效响度折算播种（方案 §3.3，互审 P0-1 防暴音）：首拆时网收槽起跳点取统一档的
 * 等效响度档——B3 线性 dB 曲线域解 −60+60·t_new = −60+(60+trim)·t_old 得
 * t_new = t_old·(60+trim)/60；槽域线性（t=g/31）即 voln = round(gvol·(60+trim)/60)。
 * 折算恒向下（trim≤0）只会更安静；trim=0 恒等值（自洽退化）。
 * 切换走在整数档域内被库内 gain_ramp 平滑（曲线域变化不经理库 ramp=暴音根因）。 */
static inline uint8_t volmap_split_seed_net(uint8_t gvol, int8_t trim_db)
{
    int v = ((int)gvol * (60 + (int)trim_db) + 30) / 60; /* 四舍五入整数域 */
    if (v < 0) v = 0;
    if (v > VOLMAP_MAX) v = VOLMAP_MAX;
    return (uint8_t)v;
}

/* 半写一致性修复（方案 §3.1，互审 P1-2）：init 装载后调用。vmode=1 而 vsplit=0
 * （播种键丢失/半写）→ 就地补播种（收音机槽=gvol、网收槽=折算）+置 split 标志，
 * 返回 true 供调用方置脏自愈；其余组合原样返回 false（含 mode=0 恒 false）。 */
static inline bool volmap_reconcile(uint8_t *mode, uint8_t *vsplit, uint8_t gvol,
                                    int8_t trim_db, uint8_t *volr, uint8_t *voln)
{
    if (*mode != VOLMAP_MODE_SPLIT || *vsplit != 0)
        return false;
    *volr = gvol;
    *voln = volmap_split_seed_net(gvol, trim_db);
    *vsplit = 1;
    return true;
}

/* 响度弹窗档位步进（方案 §3.5）：sel ∈ [VOLMAP_LOUD_SEL_IND, 0]，独立档=哨兵；
 * steps 只看符号（HOLD 与单步同口径，沿 voladj_apply 先例），双向钳位。 */
static inline int8_t volmap_loud_sel_step(int8_t sel, int steps)
{
    int v = (int)sel + (steps > 0 ? 1 : -1);
    if (v > 0) v = 0;
    if (v < VOLMAP_LOUD_SEL_IND) v = VOLMAP_LOUD_SEL_IND;
    return (int8_t)v;
}

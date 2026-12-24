/**
 * @file RadioBands.h
 * @brief 波段表唯一真源 + 广播地区（§28；独立纯逻辑库，固件/native/sim 三环境共用）
 *
 * §28 互审 P0-1（2 轮）：波段表必须单一定义——原 RadioLogic.h static const 表
 * 每个编译单元一份副本，地区应用后运行态分裂。本头文件整体收编 struct/枚举
 * （RadioLogic.h 只 include，对 38 处下标引用透明），.cpp 持唯一可写表。
 *
 * 并发约定（§28.3 终审）：写者唯一（radioTask；init 在任务启动前），
 * radioRegionApply 内部单次整表 memcpy（微秒级窗口），读侧直接下标不持锁，
 * 容忍窗口内弱一致（最长误一帧 UI），regionVer 驱动重绘收敛。
 * 本库不含任何锁/FreeRTOS/Arduino 依赖（native 可编）。
 */
#pragma once
#include <stdint.h>

/* ===== 调制模式（自 RadioLogic.h 收编；消费者经 include 链继续可见） ===== */
enum RadioMod : uint8_t
{
    MOD_FM = 0,
    MOD_AM = 1,
    MOD_LSB = 2,
    MOD_USB = 3,
    MOD_COUNT = 4
};

/* 波段表索引（20 段；2026-10-12 跟通用叫法：原 MW1 宽扫段(150-1720)拆为
 * LW(153-513 纯长波)+MW(531-1701 纯中波广播段)，索引序/总数不变→NVS 零迁移） */
enum RadioBandId : uint8_t
{
    BAND_VHF = 0, BAND_LW, BAND_MW, BAND_MW3, BAND_80M,
    BAND_SW1, BAND_SW2, BAND_40M, BAND_SW3, BAND_SW4,
    BAND_SW5, BAND_SW6, BAND_20M, BAND_SW7, BAND_SW8,
    BAND_15M, BAND_SW9, BAND_CB, BAND_10M, BAND_ALL,
    BAND_COUNT = 20
};

struct RadioBandInfo
{
    const char *name;   /* 波段名（轮盘/顶栏显示，ASCII） */
    const char *family; /* 波段族（顶栏第 1 块：VHF/MW/SW/ALL） */
    uint8_t baseMod;    /* 基础调制：MOD_FM / MOD_AM（SSB 由用户切模式产生） */
    uint32_t loKhz;     /* 波段下限（网格基准） */
    uint32_t hiKhz;     /* 波段上限 */
    uint16_t stepKhz;   /* 默认步进（默认频率须落在其网格上） */
    uint16_t steps[4];  /* 可选步进表（0 结尾） */
    uint32_t defaultKhz;
    const char *cn;     /* 汉字标签（轮盘焦点项显示，v2.2；置于末位防聚合初始化漏列错位） */
};

/* 唯一可写波段表（RadioBands.cpp 定义；运行态=DEFAULT 或地区覆盖后） */
extern RadioBandInfo RADIO_BANDS[BAND_COUNT];

/* ===== 广播地区（§28.2；存储值=枚举值，数组下标=枚举-1） =====
 * RG_DEF=0xFF=出厂默认宽表（恒等复位，不查表）；id==0 与 >=RG_ID_MAX 拒绝。 */
enum RadioRegionId : uint8_t
{
    RG_DEF = 0xFF, /* 出厂默认（=现行为，升级零变化；兼测试隔离与回退入口） */
    RG_CN = 1, RG_EU, RG_JP, RG_US, RG_RU,
    RG_ID_MAX = 6 /* 合法 id 上界（不含）；0xFF 单列 */
};
#define RG_N 5 /* 地区表条目数（CN..RU） */

struct RadioRegionInfo
{
    const char *cn;       /* 地区名（UI；GB2312 一级字内） */
    uint32_t vhfLoKhz;    /* VHF(FM) 下限 */
    uint32_t vhfHiKhz;    /* VHF(FM) 上限 */
    uint32_t vhfDefKhz;   /* VHF 默认频率（须落 100k 网格） */
    uint16_t mwStepKhz;   /* MW/MW3 默认步进（9=ITU R1/R3，10=R2 美洲）；LW 固定 9k 不随地区 */
    uint32_t mwDefKhz[2]; /* MW/MW3 默认频率（须落 mwStepKhz 网格） */
};

/* 地区表（下标=枚举-1；美国 MW 默认 640/781/2500 落 531+10n 网格，互审 2 轮 P1-1） */
extern const RadioRegionInfo RADIO_REGIONS[RG_N];

/* 应用地区（§28.3；纯逻辑）：栈上从出厂快照构造新表→按地区覆盖→单次整表
 * memcpy 提交。regionId==RG_DEF 等价 radioRegionReset()；id==0 或 >=RG_ID_MAX
 * 拒绝返回 0（NVS 非法值由调用方回落 RG_DEF，本函数不写 NVS）。
 * 返回掩码：bit b 置位=波段 b 的 loKhz/hiKhz 变化（§28.3 定死：default/仅
 * 步进变化不置位——清台判定只看频率越界，越界只可能因 lo/hi 变化）。 */
uint32_t radioRegionApply(uint8_t regionId);

/* 恢复出厂默认宽表（恒等映射；兼「默认」地区项与测试隔离入口）。返回掩码同上。 */
uint32_t radioRegionReset(void);

/* 频率越界直比（§28.4 P2-1 统一口径）：原始值直比 lo/hi。
 * 禁止经 radioAlignDown 判越界——它对越界值吸附到边界（97.1/98.7/100.0 在
 * 日本区会全吸成 95.0「静默变台」），清台判定必须直比。 */
inline bool radioBandFreqIn(uint8_t bandId, uint32_t f)
{
    return f >= RADIO_BANDS[bandId].loKhz && f <= RADIO_BANDS[bandId].hiKhz;
}

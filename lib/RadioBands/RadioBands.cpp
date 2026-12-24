/**
 * @file RadioBands.cpp
 * @brief 波段表唯一可写定义 + 广播地区应用（§28.3；无锁单写者协议见头文件）
 */
#include "RadioBands.h"
#include <string.h>

/* 出厂默认快照（原 RadioLogic.h 波段表 v2 原样搬；默认频率均为默认步进网格内值）
 * 频率范围参考 my_radio_SI4732 抽象 20 段表（其 10kHz 单位 ×10 折算 kHz） */
static const RadioBandInfo RADIO_BANDS_DEFAULT[BAND_COUNT] = {
    {"VHF", "VHF", MOD_FM, 64000, 108000, 100, {50, 100, 200, 0}, 94500, "调频"},
    {"LW", "LW", MOD_AM, 153, 513, 9, {9, 0, 0, 0}, 198, "长波"}, /* 2026-10-12 跟通用叫法：原 MW1 宽扫段(150-1720)拆为 LW+MW（pu2clr 流派）；索引序/总数不变→NVS 零迁移。ITU LW 9k 通道 153 起步，198=经典 LW 台频率落网格；§24 的 9k 网格口径由 MW 段承接 */
    {"MW", "MW", MOD_AM, 531, 1701, 9, {9, 10, 0, 0}, 783, "中波"},
    {"MW3", "MW", MOD_AM, 1700, 3500, 10, {5, 9, 10, 0}, 2500, "中波3"},
    {"80M", "SW", MOD_AM, 3500, 4000, 10, {5, 9, 10, 0}, 3700, "80米"},
    {"SW1", "SW", MOD_AM, 4000, 5500, 10, {5, 9, 10, 0}, 4880, "短波1"},
    {"SW2", "SW", MOD_AM, 5500, 6500, 10, {5, 9, 10, 0}, 6000, "短波2"},
    {"40M", "SW", MOD_AM, 6500, 7300, 10, {5, 9, 10, 0}, 7100, "40米"},
    {"SW3", "SW", MOD_AM, 7200, 8000, 10, {5, 9, 10, 0}, 7200, "短波3"},
    {"SW4", "SW", MOD_AM, 9000, 11000, 10, {5, 9, 10, 0}, 9500, "短波4"},
    {"SW5", "SW", MOD_AM, 11100, 13000, 10, {5, 9, 10, 0}, 11900, "短波5"},
    {"SW6", "SW", MOD_AM, 13000, 14000, 10, {5, 9, 10, 0}, 13500, "短波6"},
    {"20M", "SW", MOD_AM, 14000, 15000, 10, {5, 9, 10, 0}, 14200, "20米"},
    {"SW7", "SW", MOD_AM, 15000, 17000, 10, {5, 9, 10, 0}, 15300, "短波7"},
    {"SW8", "SW", MOD_AM, 17000, 18000, 10, {5, 9, 10, 0}, 17500, "短波8"},
    {"15M", "SW", MOD_AM, 20000, 21400, 10, {5, 9, 10, 0}, 21100, "15米"},
    {"SW9", "SW", MOD_AM, 21400, 22800, 10, {5, 9, 10, 0}, 21500, "短波9"},
    {"CB", "SW", MOD_AM, 26000, 28000, 10, {5, 9, 10, 0}, 27500, "民用"},
    {"10M", "SW", MOD_AM, 28000, 30000, 10, {5, 9, 10, 0}, 28400, "10米"},
    {"ALL", "ALL", MOD_AM, 150, 30000, 10, {5, 9, 10, 0}, 15000, "全频"},
};

/* 唯一可写表（全库 38 处下标引用经 extern 指向此实例） */
RadioBandInfo RADIO_BANDS[BAND_COUNT] = {
    {"VHF", "VHF", MOD_FM, 64000, 108000, 100, {50, 100, 200, 0}, 94500, "调频"},
    {"LW", "LW", MOD_AM, 153, 513, 9, {9, 0, 0, 0}, 198, "长波"},
    {"MW", "MW", MOD_AM, 531, 1701, 9, {9, 10, 0, 0}, 783, "中波"},
    {"MW3", "MW", MOD_AM, 1700, 3500, 10, {5, 9, 10, 0}, 2500, "中波3"},
    {"80M", "SW", MOD_AM, 3500, 4000, 10, {5, 9, 10, 0}, 3700, "80米"},
    {"SW1", "SW", MOD_AM, 4000, 5500, 10, {5, 9, 10, 0}, 4880, "短波1"},
    {"SW2", "SW", MOD_AM, 5500, 6500, 10, {5, 9, 10, 0}, 6000, "短波2"},
    {"40M", "SW", MOD_AM, 6500, 7300, 10, {5, 9, 10, 0}, 7100, "40米"},
    {"SW3", "SW", MOD_AM, 7200, 8000, 10, {5, 9, 10, 0}, 7200, "短波3"},
    {"SW4", "SW", MOD_AM, 9000, 11000, 10, {5, 9, 10, 0}, 9500, "短波4"},
    {"SW5", "SW", MOD_AM, 11100, 13000, 10, {5, 9, 10, 0}, 11900, "短波5"},
    {"SW6", "SW", MOD_AM, 13000, 14000, 10, {5, 9, 10, 0}, 13500, "短波6"},
    {"20M", "SW", MOD_AM, 14000, 15000, 10, {5, 9, 10, 0}, 14200, "20米"},
    {"SW7", "SW", MOD_AM, 15000, 17000, 10, {5, 9, 10, 0}, 15300, "短波7"},
    {"SW8", "SW", MOD_AM, 17000, 18000, 10, {5, 9, 10, 0}, 17500, "短波8"},
    {"15M", "SW", MOD_AM, 20000, 21400, 10, {5, 9, 10, 0}, 21100, "15米"},
    {"SW9", "SW", MOD_AM, 21400, 22800, 10, {5, 9, 10, 0}, 21500, "短波9"},
    {"CB", "SW", MOD_AM, 26000, 28000, 10, {5, 9, 10, 0}, 27500, "民用"},
    {"10M", "SW", MOD_AM, 28000, 30000, 10, {5, 9, 10, 0}, 28400, "10米"},
    {"ALL", "ALL", MOD_AM, 150, 30000, 10, {5, 9, 10, 0}, 15000, "全频"},
};

/* 地区表（下标=枚举-1；§28.2 定稿数值，VHF 默认均落 100k 网格、MW 默认落 mwStep 网格） */
const RadioRegionInfo RADIO_REGIONS[RG_N] = {
    /* RG_CN */ {"中国", 87000, 108000, 94500, 9, {783, 2500}},  /* GB/T 4311 */
    /* RG_EU */ {"欧洲", 87500, 108000, 100000, 9, {783, 2500}}, /* CCIR */
    /* RG_JP */ {"日本", 76000, 95000, 80000, 9, {783, 2500}},   /* 76–95（2025-08 扩 99M 留注记） */
    /* RG_US */ {"美国", 88000, 108000, 100100, 10, {781, 2500}}, /* FCC；MW 默认落 10k 网格 */
    /* RG_RU */ {"俄国", 65900, 108000, 100000, 9, {783, 2500}},  /* OIRT+CCIR 宽覆盖 */
    /* mwDefKhz[2]={MW,MW3}（2026-10-12 LW 拆分：LW 固定 9k/198 不随地区） */
};

/* 提交前 diff：返回 lo/hi 变化波段位掩码（§28.3 掩码语义定死） */
static uint32_t regionMaskOf(const RadioBandInfo next[BAND_COUNT])
{
    uint32_t mask = 0;
    for (int b = 0; b < BAND_COUNT; b++)
        if (next[b].loKhz != RADIO_BANDS[b].loKhz || next[b].hiKhz != RADIO_BANDS[b].hiKhz)
            mask |= (1u << b);
    return mask;
}

static void regionCommit(const RadioBandInfo next[BAND_COUNT])
{
    memcpy(RADIO_BANDS, next, sizeof(RADIO_BANDS)); /* 单次整表（微秒级窗口） */
}

uint32_t radioRegionApply(uint8_t regionId)
{
    if (regionId == RG_DEF)
        return radioRegionReset();
    if (regionId < RG_CN || regionId >= RG_ID_MAX)
        return 0; /* id==0 与 >=RG_ID_MAX 拒绝（NVS 非法值由调用方回落 RG_DEF） */
    const RadioRegionInfo &ri = RADIO_REGIONS[regionId - RG_CN];

    RadioBandInfo next[BAND_COUNT];
    memcpy(next, RADIO_BANDS_DEFAULT, sizeof(next));
    next[BAND_VHF].loKhz = ri.vhfLoKhz;
    next[BAND_VHF].hiKhz = ri.vhfHiKhz;
    next[BAND_VHF].defaultKhz = ri.vhfDefKhz;
    for (int i = 0; i < 2; i++) /* MW/MW3：默认步进+默认频率（§28.2；LW 固定不随地区） */
    {
        next[BAND_MW + i].stepKhz = ri.mwStepKhz;
        next[BAND_MW + i].defaultKhz = ri.mwDefKhz[i];
    }
    /* SW/SSB/ALL 段一律不动（全球统一米波段；ALL=折腾兜底） */
    uint32_t mask = regionMaskOf(next);
    regionCommit(next);
    return mask;
}

uint32_t radioRegionReset(void)
{
    uint32_t mask = regionMaskOf(RADIO_BANDS_DEFAULT);
    regionCommit(RADIO_BANDS_DEFAULT);
    return mask;
}

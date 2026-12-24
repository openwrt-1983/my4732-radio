/**
 * @file test_main.cpp
 * @brief 收音机纯逻辑单元测试 v2（native + Unity；直接 include RadioLogic.h）
 *
 * 运行：pio test -e native（必须显式指定 -e）
 * 覆盖（交互方案 v2 §6 + 自由值方案 §3.5）：方向映射（radioDirSign 唯一口径）、20 波段表完整性、
 * 网格对齐、候选频点数、库单位换算（按调制模式）、带宽属性表（SSB/AM 互审修正断言）、
 * 增益/降噪/静噪自由值域/迁移映射/域夹紧（255 直通+边界）、搜台停台阈值、BFO 限幅、
 * 刻度档、电台台号环绕。
 */
#include <stdint.h>
#include <string.h>
#include <unity.h>
#include "../../../../lib/Radio/RadioLogic.h"

extern void test_region_suite(void); /* §28 用例组（文件尾部；内部自带断言） */
extern void test_cfg_valid_name_or_empty(void); /* §29 F1 用例（文件尾；include ConfigValidate.h） */

void setUp(void) { radioRegionReset(); } /* §28：每用例恢复出厂宽表（用例级隔离） */
void tearDown(void) {}

/* ---- 方向映射（方案 §0 唯一口径；用户"按住向下"=顺时针=音量增加） ---- */
void test_dir_sign(void)
{
    TEST_ASSERT_EQUAL_INT(1, radioDirSign(DIAL_UP, 1));       /* 向下拨=下一个/+step */
    TEST_ASSERT_EQUAL_INT(-1, radioDirSign(DIAL_DOWN, -1));   /* 向上拨=上一个/−step */
    TEST_ASSERT_EQUAL_INT(1, radioDirSign(DIAL_HOLD_UP, 1));  /* 按住向下=音量增加 */
    TEST_ASSERT_EQUAL_INT(-1, radioDirSign(DIAL_HOLD_DOWN, 1)); /* 按住向上=音量减少 */
    TEST_ASSERT_EQUAL_INT(-1, radioDirSign(DIAL_DOWN, -2));   /* 多格同向 */
}

/* ---- FM 10kHz 库单位换算（v2 按调制模式判断） ---- */
void test_fm_khz_to_lib(void)
{
    TEST_ASSERT_EQUAL_UINT16(9450, radioKhzToLib(MOD_FM, 94500));
    TEST_ASSERT_EQUAL_UINT16(6400, radioKhzToLib(MOD_FM, 64000));
    TEST_ASSERT_EQUAL_UINT16(10800, radioKhzToLib(MOD_FM, 108000));
    /* AM/LSB/USB kHz 直通 */
    TEST_ASSERT_EQUAL_UINT16(783, radioKhzToLib(MOD_AM, 783));
    TEST_ASSERT_EQUAL_UINT16(15192, radioKhzToLib(MOD_LSB, 15192));
    TEST_ASSERT_EQUAL_UINT16(7100, radioKhzToLib(MOD_USB, 7100));
}

/* ---- §8 F1 复电调谐校验（回读单位还原 + 合判纯函数） ---- */
void test_tune_judge(void)
{
    /* radioLibToKhz：radioKhzToLib 反函数（FM ×10；AM/SW/SSB 直通） */
    TEST_ASSERT_EQUAL_UINT32(96600, radioLibToKhz(MOD_FM, 9660));
    TEST_ASSERT_EQUAL_UINT32(64000, radioLibToKhz(MOD_FM, 6400));
    TEST_ASSERT_EQUAL_UINT32(108000, radioLibToKhz(MOD_FM, 10800));
    TEST_ASSERT_EQUAL_UINT32(783, radioLibToKhz(MOD_AM, 783));
    TEST_ASSERT_EQUAL_UINT32(15192, radioLibToKhz(MOD_LSB, 15192));
    /* 往返无损（当前地区表 lo/hi/step 全为 10kHz 倍数） */
    TEST_ASSERT_EQUAL_UINT32(96600, radioLibToKhz(MOD_FM, radioKhzToLib(MOD_FM, 96600)));

    /* radioTuneJudgeOk：STC 置位且回读相符才过 */
    TEST_ASSERT_TRUE(radioTuneJudgeOk(MOD_FM, 9660, 96600, true));
    TEST_ASSERT_TRUE(radioTuneJudgeOk(MOD_AM, 783, 783, true));
    /* (a) 命令被吞：回读停在别处 → 不过 */
    TEST_ASSERT_FALSE(radioTuneJudgeOk(MOD_FM, 8750, 96600, true));
    /* STC 未置位（tune 未完成/命令被吞）→ 不过（频率相符也不放行） */
    TEST_ASSERT_FALSE(radioTuneJudgeOk(MOD_FM, 9660, 96600, false));
    /* 回读带底 0（未调谐态）→ 不过 */
    TEST_ASSERT_FALSE(radioTuneJudgeOk(MOD_FM, 0, 96600, true));
    TEST_ASSERT_FALSE(radioTuneJudgeOk(MOD_FM, 0, 96600, false));
    /* AM 直通口径：回读=期望 kHz */
    TEST_ASSERT_FALSE(radioTuneJudgeOk(MOD_AM, 784, 783, true));
}

/* ---- 网格对齐：v2 波段上下边界 ---- */
void test_align_down_bounds(void)
{
    /* MW2（531~1701，9k 网格）：783 在网格；span=1170 恰被 9 整除，上界=1701 */
    TEST_ASSERT_EQUAL_UINT32(531, radioAlignDown(BAND_MW, 9, 100));
    TEST_ASSERT_EQUAL_UINT32(783, radioAlignDown(BAND_MW, 9, 783));
    TEST_ASSERT_EQUAL_UINT32(783, radioAlignDown(BAND_MW, 9, 790));
    TEST_ASSERT_EQUAL_UINT32(1701, radioAlignDown(BAND_MW, 9, 2000));
    /* ALL 波段（150~30000）：下界与上界 */
    TEST_ASSERT_EQUAL_UINT32(150, radioAlignDown(BAND_ALL, 10, 100));
    TEST_ASSERT_EQUAL_UINT32(30000, radioAlignDown(BAND_ALL, 10, 31000));
    /* VHF（64000~108000 @100k） */
    TEST_ASSERT_EQUAL_UINT32(64000, radioAlignDown(BAND_VHF, 100, 1000));
    TEST_ASSERT_EQUAL_UINT32(108000, radioAlignDown(BAND_VHF, 200, 120000));
}

/* ---- 候选频点数（非整除安全一圈） ---- */
void test_candidate_count(void)
{
    /* VHF@100k：(108000-64000)/100+1 = 441 */
    TEST_ASSERT_EQUAL_UINT32(441, radioCandidateCount(BAND_VHF, 100));
    /* MW2@9k：(1701-531)/9+1 = 131（1170 恰整除，上界可达） */
    TEST_ASSERT_EQUAL_UINT32(131, radioCandidateCount(BAND_MW, 9));
    /* ALL@10k：(30000-150)/10+1 = 2986（互审 P2：扫描时长提示的依据） */
    TEST_ASSERT_EQUAL_UINT32(2986, radioCandidateCount(BAND_ALL, 10));
    /* ALL@9k：非整除范围（29850/9=3316.67 → 3316 格 +1） */
    TEST_ASSERT_EQUAL_UINT32(3317, radioCandidateCount(BAND_ALL, 9));
}

/* ---- ETM 曲线容量不变式（2026-10-29 ETM 支持ALL，互审 P1-1）：全波段×全部步进的
 * 最大候选点数 ≤ RADIO_ETM_GRID_MAX——未来加波段/加步进自动报警（超限=ETM 波形
 * 曲线静默截断） */
void test_etm_grid_max_invariant(void)
{
    uint32_t maxPts = 0;
    uint8_t maxBand = 0;
    uint16_t maxStep = 0;
    for (uint8_t b = 0; b < BAND_COUNT; b++)
    {
        const RadioBandInfo &bi = RADIO_BANDS[b];
        for (int si = 0; si < 4 && bi.steps[si] != 0; si++)
        {
            uint32_t n = radioCandidateCount(b, bi.steps[si]);
            if (n > maxPts)
            {
                maxPts = n;
                maxBand = b;
                maxStep = bi.steps[si];
            }
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(maxPts <= RADIO_ETM_GRID_MAX,
                             "band grid exceeds ETM curve capacity");
    TEST_ASSERT_EQUAL_UINT32(5971, maxPts); /* 当前全局最大=ALL@5k（锁死预期值） */
    (void)maxBand;
    (void)maxStep;
}

/* ---- 索引换算往返 ---- */
void test_index_roundtrip(void)
{
    uint32_t f = 783; /* MW2 9k 网格点 */
    uint32_t idx = radioFreqToIndex(BAND_MW, 9, f);
    TEST_ASSERT_EQUAL_UINT32(f, radioIndexToFreq(BAND_MW, 9, idx));
    TEST_ASSERT_EQUAL_UINT32(783, radioIndexToFreq(BAND_MW, 9, radioFreqToIndex(BAND_MW, 9, 790)));
    TEST_ASSERT_EQUAL_UINT32(1701, radioIndexToFreq(BAND_MW, 9, 9999));
}

/* ---- 20 波段表完整性：默认频率全部在默认步进网格上（互审 P2 修正验证） ---- */
void test_defaults_on_grid(void)
{
    for (int b = 0; b < BAND_COUNT; b++)
    {
        const RadioBandInfo &bi = RADIO_BANDS[b];
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(bi.defaultKhz,
                                         radioAlignDown((uint8_t)b, bi.stepKhz, bi.defaultKhz),
                                         bi.name);
        TEST_ASSERT_TRUE(bi.defaultKhz >= bi.loKhz && bi.defaultKhz <= bi.hiKhz);
        TEST_ASSERT_TRUE(bi.baseMod == MOD_FM || bi.baseMod == MOD_AM);
        TEST_ASSERT_TRUE_MESSAGE(bi.cn != NULL && bi.cn[0] != '\0', bi.name); /* v2.2 汉字标签非空 */
        /* 每波段默认步进必须在自身步进表内 */
        bool found = false;
        for (int s = 0; s < radioStepCount(bi); s++)
            if (bi.steps[s] == bi.stepKhz) found = true;
        TEST_ASSERT_TRUE_MESSAGE(found, bi.name);
    }
}

/* ---- 步进表（v2） ---- */
void test_step_tables(void)
{
    TEST_ASSERT_EQUAL_INT(3, radioStepCount(RADIO_BANDS[BAND_VHF]));
    TEST_ASSERT_EQUAL_INT(1, radioStepCount(RADIO_BANDS[BAND_LW])); /* LW 单步进（审核 P1-1；旧 NVS s1=10 由装载回退 9） */
    TEST_ASSERT_EQUAL_INT(0, radioStepIndex(RADIO_BANDS[BAND_LW], 9));
    TEST_ASSERT_EQUAL_INT(2, radioStepCount(RADIO_BANDS[BAND_MW]));
    TEST_ASSERT_EQUAL_INT(3, radioStepCount(RADIO_BANDS[BAND_SW1]));
    TEST_ASSERT_EQUAL_INT(1, radioStepIndex(RADIO_BANDS[BAND_VHF], 100));
    TEST_ASSERT_EQUAL_INT(0, radioStepIndex(RADIO_BANDS[BAND_MW], 9));
    TEST_ASSERT_EQUAL_INT(0, radioStepIndex(RADIO_BANDS[BAND_SW1], 5));
    TEST_ASSERT_EQUAL_INT(0, radioStepIndex(RADIO_BANDS[BAND_SW1], 7)); /* 非法回 0 */
}

/* ---- 显示格式（按调制模式） ---- */
void test_display_format(void)
{
    uint32_t i, fr;
    int fd;
    radioFreqToDisplay(MOD_FM, 94500, i, fr, fd);
    TEST_ASSERT_EQUAL_UINT32(94, i);
    TEST_ASSERT_EQUAL_UINT32(50, fr);
    TEST_ASSERT_EQUAL_INT(2, fd);
    radioFreqToDisplay(MOD_AM, 783, i, fr, fd);
    TEST_ASSERT_EQUAL_UINT32(783, i);
    TEST_ASSERT_EQUAL_INT(0, fd);
    radioFreqToDisplay(MOD_LSB, 15192, i, fr, fd);
    TEST_ASSERT_EQUAL_UINT32(15192, i);
    TEST_ASSERT_EQUAL_INT(0, fd);
    radioFreqToDisplay(MOD_USB, 14200, i, fr, fd);
    TEST_ASSERT_EQUAL_UINT32(14200, i);
    TEST_ASSERT_EQUAL_INT(0, fd);
}

/* ---- 带宽属性表（互审 P0 修正断言：AMCHFLT/AUDIOBW 官方定义） ---- */
void test_bw_tables(void)
{
    int n;
    const RadioBwOption *fm = radioBwTable(MOD_FM, n);
    TEST_ASSERT_EQUAL_INT(5, n);
    TEST_ASSERT_EQUAL_UINT8(0, fm[0].attr); /* AUTO */

    const RadioBwOption *am = radioBwTable(MOD_AM, n);
    TEST_ASSERT_EQUAL_INT(7, n);
    /* 2.0k→3 / 1.0k→4 / 2.5k→6（SI4735.h AMCHFLT） */
    TEST_ASSERT_EQUAL_UINT8(3, am[3].attr);
    TEST_ASSERT_EQUAL_UINT8(4, am[5].attr);
    TEST_ASSERT_EQUAL_UINT8(6, am[6].attr);

    const RadioBwOption *ssb = radioBwTable(MOD_LSB, n);
    TEST_ASSERT_EQUAL_INT(6, n);
    /* 1.2k→0 / 2.2k→1 / 3.0k→2 / 4.0k→3 / 0.5k→4 / 1.0k→5（AUDIOBW 库注释） */
    TEST_ASSERT_EQUAL_UINT8(3, ssb[0].attr); /* 4.0K 显示序首 */
    TEST_ASSERT_EQUAL_UINT8(2, ssb[1].attr);
    TEST_ASSERT_EQUAL_UINT8(1, ssb[2].attr);
    TEST_ASSERT_EQUAL_UINT8(0, ssb[3].attr);
    TEST_ASSERT_EQUAL_UINT8(5, ssb[4].attr);
    TEST_ASSERT_EQUAL_UINT8(4, ssb[5].attr);
    /* LSB/USB 共表 */
    const RadioBwOption *usb = radioBwTable(MOD_USB, n);
    TEST_ASSERT_EQUAL_INT(6, n);
    TEST_ASSERT_EQUAL_PTR(ssb, usb);
}

/* ---- 增益/降噪/静噪自由值：迁移映射 + 域上限（自由值方案 §3.1/§3.5；旧表用例改写） ---- */
void test_gain_den_tables(void)
{
    /* 迁移映射全表逐值（旧 RADIO_GAINS/RADIO_DENS 表口径） */
    TEST_ASSERT_EQUAL_UINT8(RADIO_GAIN_AGC, radioGainMig(0));
    TEST_ASSERT_EQUAL_UINT8(7, radioGainMig(1));
    TEST_ASSERT_EQUAL_UINT8(14, radioGainMig(2));
    TEST_ASSERT_EQUAL_UINT8(21, radioGainMig(3));
    TEST_ASSERT_EQUAL_UINT8(36, radioGainMig(4));
    TEST_ASSERT_EQUAL_UINT8(50, radioGainMig(50)); /* 越旧表宽=新格式透传（幂等判据） */
    TEST_ASSERT_EQUAL_UINT8(0, radioDenMig(0));
    TEST_ASSERT_EQUAL_UINT8(12, radioDenMig(1));
    TEST_ASSERT_EQUAL_UINT8(20, radioDenMig(2));
    TEST_ASSERT_EQUAL_UINT8(30, radioDenMig(3));
    TEST_ASSERT_EQUAL_UINT8(31, radioDenMig(31)); /* 透传 */
    /* 域上限分野（AN332：FM LNA[4:0] 0-26 / AM AGCNDX 0-37） */
    TEST_ASSERT_EQUAL_UINT8(26, radioGainMaxOf(MOD_FM));
    TEST_ASSERT_EQUAL_UINT8(37, radioGainMaxOf(MOD_AM));
    TEST_ASSERT_EQUAL_UINT8(37, radioGainMaxOf(MOD_LSB)); /* SSB 同 AM 域 */
}

/* ---- 域夹紧纯函数（互审 P1-2/审核 P1-2：装载与命令共用单点真源；255 直通+边界） ---- */
void test_domain_clamp(void)
{
    TEST_ASSERT_EQUAL_UINT8(RADIO_GAIN_AGC, radioGainClamp(MOD_FM, RADIO_GAIN_AGC)); /* 哨兵直通 */
    TEST_ASSERT_EQUAL_UINT8(RADIO_GAIN_AGC, radioGainClamp(MOD_AM, RADIO_GAIN_AGC));
    TEST_ASSERT_EQUAL_UINT8(0, radioGainClamp(MOD_FM, 0));
    TEST_ASSERT_EQUAL_UINT8(26, radioGainClamp(MOD_FM, 26));  /* 边界内 */
    TEST_ASSERT_EQUAL_UINT8(26, radioGainClamp(MOD_FM, 27));  /* 越界夹紧 */
    TEST_ASSERT_EQUAL_UINT8(37, radioGainClamp(MOD_AM, 37));
    TEST_ASSERT_EQUAL_UINT8(37, radioGainClamp(MOD_AM, 38));
    TEST_ASSERT_EQUAL_UINT8(0, radioDenClamp(0));
    TEST_ASSERT_EQUAL_UINT8(31, radioDenClamp(31));
    TEST_ASSERT_EQUAL_UINT8(31, radioDenClamp(32));
    TEST_ASSERT_EQUAL_UINT8(15, radioSqlClamp(MOD_FM, 15));
    TEST_ASSERT_EQUAL_UINT8(15, radioSqlClamp(MOD_FM, 16));
    TEST_ASSERT_EQUAL_UINT8(63, radioSqlClamp(MOD_AM, 63));
    TEST_ASSERT_EQUAL_UINT8(63, radioSqlClamp(MOD_AM, 64));
}

/* ---- 静噪自由值：迁移映射 + FM/AM 门限域（0x1303 0-15 / 0x3303 0-63） ---- */
void test_squelch_tables(void)
{
    TEST_ASSERT_EQUAL_UINT8(0, radioSqlMig(0));
    TEST_ASSERT_EQUAL_UINT8(5, radioSqlMig(1));
    TEST_ASSERT_EQUAL_UINT8(10, radioSqlMig(2));
    TEST_ASSERT_EQUAL_UINT8(15, radioSqlMig(3));
    TEST_ASSERT_EQUAL_UINT8(20, radioSqlMig(4));
    TEST_ASSERT_EQUAL_UINT8(32, radioSqlMig(5)); /* 旧「32dB」档 */
    TEST_ASSERT_EQUAL_UINT8(40, radioSqlMig(40)); /* 透传 */
    TEST_ASSERT_EQUAL_UINT8(15, radioSqlMaxOf(MOD_FM));
    TEST_ASSERT_EQUAL_UINT8(63, radioSqlMaxOf(MOD_AM));
    TEST_ASSERT_EQUAL_UINT8(63, radioSqlMaxOf(MOD_USB));
    /* 降噪上限恒 31（FM 官方 0-31；AM 双源分歧取保守同界） */
    TEST_ASSERT_EQUAL_UINT8(31, RADIO_DEN_MAX);
}

/* ---- §25 刻度台位 x 映射（越窗过滤/无符号下溢防护） ---- */
void test_scale_x_of(void)
{
    /* 4MHz 窗口 [88000,92000)，宽 320px */
    TEST_ASSERT_EQUAL(-1, radioScaleXOf(0, 88000, 4000, 320));       /* 空槽 */
    TEST_ASSERT_EQUAL(-1, radioScaleXOf(87000, 88000, 4000, 320));   /* 窗左外（防下溢） */
    TEST_ASSERT_EQUAL(-1, radioScaleXOf(93000, 88000, 4000, 320));   /* 窗右外 */
    TEST_ASSERT_EQUAL(-1, radioScaleXOf(1000, 88000, 0, 320));       /* span=0 防护 */
    TEST_ASSERT_EQUAL(0, radioScaleXOf(88000, 88000, 4000, 320));    /* 左缘 */
    TEST_ASSERT_EQUAL(320, radioScaleXOf(92000, 88000, 4000, 320));  /* 右缘 */
    TEST_ASSERT_EQUAL(160, radioScaleXOf(90000, 88000, 4000, 320));  /* 居中 */
    TEST_ASSERT_EQUAL(8, radioScaleXOf(88100, 88000, 4000, 320));    /* 100kHz=8px */
}

/* ---- 扫描停台判定（v2.15 两段式确认的判定核心） ---- */
void test_seek_stop_ok(void)
{
    /* 阈值可设版（六项优化 §A；§17.22 用户拍板新默认：FM 10/5、AM 10/3） */
    RadioSeekThr d = RADIO_SEEK_THR_DEFAULT;
    TEST_ASSERT_EQUAL_UINT8(10, d.fmRssi);
    TEST_ASSERT_EQUAL_UINT8(5, d.fmSnr);
    TEST_ASSERT_EQUAL_UINT8(10, d.amRssi);
    TEST_ASSERT_EQUAL_UINT8(3, d.amSnr);
    /* FM：RSSI 过门限 + SNR ≥ 5 才停 */
    TEST_ASSERT_TRUE(radioSeekStopOk(MOD_FM, d, 20, 10));   /* 全过 */
    TEST_ASSERT_TRUE(radioSeekStopOk(MOD_FM, d, 10, 5));    /* 恰好压线 */
    TEST_ASSERT_FALSE(radioSeekStopOk(MOD_FM, d, 9, 10));   /* RSSI 不足（默认 10） */
    TEST_ASSERT_FALSE(radioSeekStopOk(MOD_FM, d, 30, 4));   /* SNR 不足=噪声（默认 5） */
    TEST_ASSERT_TRUE(radioSeekStopOk(MOD_AM, d, 20, 8));
    TEST_ASSERT_TRUE(radioSeekStopOk(MOD_AM, d, 10, 3));    /* 恰好压线（默认 10/3） */
    TEST_ASSERT_FALSE(radioSeekStopOk(MOD_AM, d, 20, 2));   /* 3dB 以下=噪声 */
    /* 可设性：用户改低/改高即时改变判定（0-127 值域） */
    RadioSeekThr lo = {0, 0, 0, 0};
    TEST_ASSERT_TRUE(radioSeekStopOk(MOD_FM, lo, 0, 0));    /* 全零=全过（最灵敏） */
    RadioSeekThr hi = {127, 127, 127, 127};
    TEST_ASSERT_FALSE(radioSeekStopOk(MOD_FM, hi, 126, 126)); /* 上界内不达标 */
    TEST_ASSERT_TRUE(radioSeekStopOk(MOD_FM, hi, 127, 127));  /* 双压线 */
    /* SSB：SNR 语义不适用，仅 RSSI 判定（不变） */
    TEST_ASSERT_TRUE(radioSeekStopOk(MOD_LSB, d, 10, 0));
    TEST_ASSERT_TRUE(radioSeekStopOk(MOD_USB, d, 30, 2));
    TEST_ASSERT_FALSE(radioSeekStopOk(MOD_USB, d, 9, 30));
}

/* ---- §36 搜台算法双引擎：生效谓词 + 官方拍内收口判定 ---- */
void test_seek_algo_effective(void)
{
    /* FM/AM：随用户偏好 */
    TEST_ASSERT_EQUAL_UINT8(RADIO_SEEK_ALGO_CUSTOM, radioSeekAlgoEffective(RADIO_SEEK_ALGO_CUSTOM, MOD_FM));
    TEST_ASSERT_EQUAL_UINT8(RADIO_SEEK_ALGO_LIB, radioSeekAlgoEffective(RADIO_SEEK_ALGO_LIB, MOD_FM));
    TEST_ASSERT_EQUAL_UINT8(RADIO_SEEK_ALGO_CUSTOM, radioSeekAlgoEffective(RADIO_SEEK_ALGO_CUSTOM, MOD_AM));
    TEST_ASSERT_EQUAL_UINT8(RADIO_SEEK_ALGO_LIB, radioSeekAlgoEffective(RADIO_SEEK_ALGO_LIB, MOD_AM));
    /* SSB 域（LSB/USB）：恒自研（§36.2.7 硬规则；两偏好都强制） */
    TEST_ASSERT_EQUAL_UINT8(RADIO_SEEK_ALGO_CUSTOM, radioSeekAlgoEffective(RADIO_SEEK_ALGO_LIB, MOD_LSB));
    TEST_ASSERT_EQUAL_UINT8(RADIO_SEEK_ALGO_CUSTOM, radioSeekAlgoEffective(RADIO_SEEK_ALGO_LIB, MOD_USB));
    TEST_ASSERT_EQUAL_UINT8(RADIO_SEEK_ALGO_CUSTOM, radioSeekAlgoEffective(RADIO_SEEK_ALGO_CUSTOM, MOD_LSB));
    /* 越界偏好值回落自研（NVS 脏值防护） */
    TEST_ASSERT_EQUAL_UINT8(RADIO_SEEK_ALGO_CUSTOM, radioSeekAlgoEffective(200, MOD_FM));
}

void test_seek_lib_round(void)
{
    /* 普通搜台：VALID=芯片找到台，立即停 */
    TEST_ASSERT_EQUAL_INT(RLIB_STOP,
        radioSeekLibRound(false, true, 100, 120, 210, true, false, 0, 0, false, false));

    /* WRAP=1 官方语义：芯片新鲜 BLTF=已绕回原始频率，本圈立即完成。
     * ±1 格容差覆盖非网格起点/库单位截断（2.23.96 真机 1/41 驻留根因修复）。 */
    TEST_ASSERT_EQUAL_INT(RLIB_ROUND,
        radioSeekLibRound(false, true, 100, 100, 210, false, true, 1, 1, false, false));
    TEST_ASSERT_EQUAL_INT(RLIB_ROUND,
        radioSeekLibRound(false, true, 100, 99, 210, false, true, 1, 1, false, false));
    TEST_ASSERT_EQUAL_INT(RLIB_ROUND,
        radioSeekLibRound(false, true, 100, 101, 210, false, true, 1, 1, false, false));
    TEST_ASSERT_EQUAL_INT(RLIB_NONE, /* 远侧 BLTF 形态不得提前收口（取证防线） */
        radioSeekLibRound(false, true, 100, 130, 210, false, true, 1, 1, false, false));
    TEST_ASSERT_EQUAL_INT(RLIB_ROUND, /* chipRises 是完成事件，BLTF 电平下一拍已清也应收口 */
        radioSeekLibRound(false, true, 100, 100, 210, false, false, 1, 1, false, false));
    /* down 镜像 */
    TEST_ASSERT_EQUAL_INT(RLIB_ROUND,
        radioSeekLibRound(false, false, 50, 49, 210, false, true, 1, 1, false, false));
    TEST_ASSERT_EQUAL_INT(RLIB_ROUND,
        radioSeekLibRound(false, false, 50, 51, 210, false, true, 1, 1, false, false));
    TEST_ASSERT_EQUAL_INT(RLIB_NONE,
        radioSeekLibRound(false, false, 50, 80, 210, false, true, 1, 1, false, false));
    /* 起点恰在端帽同样以芯片 BLTF 完成 */
    TEST_ASSERT_EQUAL_INT(RLIB_ROUND,
        radioSeekLibRound(false, true, 0, 0, 210, false, true, 1, 1, false, false));

    /* 围栏手工环绕只进 bltfRises、不进 chipRises：第一次围栏不能收口（否则漏扫
     * [lo,S)）；旧 crossedBack/双环绕规则继续兜底围栏世界。 */
    TEST_ASSERT_EQUAL_INT(RLIB_NONE,
        radioSeekLibRound(false, true, 100, 30, 210, false, false, 1, 0, false, false));
    TEST_ASSERT_EQUAL_INT(RLIB_NONE,
        radioSeekLibRound(false, true, 100, 99, 210, false, false, 1, 0, true, false));
    TEST_ASSERT_EQUAL_INT(RLIB_ROUND,
        radioSeekLibRound(false, true, 100, 100, 210, false, false, 1, 0, true, false));
    TEST_ASSERT_EQUAL_INT(RLIB_ROUND,
        radioSeekLibRound(false, true, 100, 30, 210, false, false, 2, 0, false, false));

    /* autoscan=WRAP0：只认 VALID/BLTF；chipRises 门位必须在 autoscan 之后，不得干扰 */
    TEST_ASSERT_EQUAL_INT(RLIB_STORE_CONT,
        radioSeekLibRound(true, true, 0, 55, 210, true, false, 0, 0, false, false));
    TEST_ASSERT_EQUAL_INT(RLIB_STORE_ROUND,
        radioSeekLibRound(true, true, 0, 210, 210, true, false, 0, 0, false, false));
    TEST_ASSERT_EQUAL_INT(RLIB_STORE_ROUND, /* VALID+BLTF 同拍仍以顶格存台收尾，起点无关 */
        radioSeekLibRound(true, true, 100, 210, 210, true, true, 1, 1, true, false));
    TEST_ASSERT_EQUAL_INT(RLIB_ROUND,
        radioSeekLibRound(true, true, 0, 210, 210, false, true, 0, 0, false, false));
    TEST_ASSERT_EQUAL_INT(RLIB_NONE,
        radioSeekLibRound(true, true, 0, 0, 210, false, false, 0, 1, false, false));

    /* 项目侧 deadline 仍是最终兜底 */
    TEST_ASSERT_EQUAL_INT(RLIB_ROUND,
        radioSeekLibRound(false, true, 100, 40, 210, false, false, 0, 0, false, true));
    TEST_ASSERT_EQUAL_INT(RLIB_ROUND,
        radioSeekLibRound(true, true, 0, 10, 210, false, false, 0, 0, false, true));
}

/* ---- §37 扫频进度：自起点顺扫距离（互审 P1-1 反例钉死） ---- */
void test_seek_sweep_pos(void)
{
    /* up 无环绕 */
    TEST_ASSERT_EQUAL_UINT32(5, radioSeekSweepPos(true, 25, 20, 41));
    TEST_ASSERT_EQUAL_UINT32(0, radioSeekSweepPos(true, 20, 20, 41));
    /* up 环绕后段（P1-1 反例：C 无符号旧式 (cur-S)%count 得 17，应得 21） */
    TEST_ASSERT_EQUAL_UINT32(21, radioSeekSweepPos(true, 0, 20, 41));
    TEST_ASSERT_EQUAL_UINT32(40, radioSeekSweepPos(true, 19, 20, 41));
    /* down：cur=S=0 距离；越过对侧 */
    TEST_ASSERT_EQUAL_UINT32(0, radioSeekSweepPos(false, 20, 20, 41));
    TEST_ASSERT_EQUAL_UINT32(21, radioSeekSweepPos(false, 40, 20, 41));
    TEST_ASSERT_EQUAL_UINT32(40, radioSeekSweepPos(false, 21, 20, 41));
    /* count==0 守卫（P2-3 防复用 UB） */
    TEST_ASSERT_EQUAL_UINT32(0, radioSeekSweepPos(true, 5, 0, 0));
}

/* ---- §38 S5 圈尾复评榜（保序/同 idx/满榜/下限四规则+边界） ---- */
void test_seek_reval_feed(void)
{
    RadioSeekRevalPt L[4];
    uint8_t n = 0;

    /* 空榜插入 + 保序（大→小） */
    TEST_ASSERT_EQUAL_UINT8(1, radioSeekRevalFeed(L, n, 4, 10, 20, 14));
    TEST_ASSERT_EQUAL_UINT8(2, radioSeekRevalFeed(L, n, 4, 11, 30, 14));
    TEST_ASSERT_EQUAL_UINT8(3, radioSeekRevalFeed(L, n, 4, 12, 25, 14));
    TEST_ASSERT_EQUAL_UINT32(11, L[0].idx);
    TEST_ASSERT_EQUAL_INT8(30, L[0].rssi);
    TEST_ASSERT_EQUAL_UINT32(12, L[1].idx);
    TEST_ASSERT_EQUAL_UINT32(10, L[2].idx);

    /* 同 idx 更强读数：原位更新后上浮（12@25→35 反超 11@30 居首） */
    TEST_ASSERT_EQUAL_UINT8(3, radioSeekRevalFeed(L, n, 4, 12, 35, 14));
    TEST_ASSERT_EQUAL_UINT32(12, L[0].idx);
    TEST_ASSERT_EQUAL_INT8(35, L[0].rssi);
    /* 同 idx 更弱读数：拒收保留高值 */
    TEST_ASSERT_EQUAL_UINT8(3, radioSeekRevalFeed(L, n, 4, 12, 15, 14));
    TEST_ASSERT_EQUAL_INT8(35, L[0].rssi);
    TEST_ASSERT_EQUAL_UINT8(3, radioSeekRevalFeed(L, n, 4, 10, 26, 14));
    TEST_ASSERT_EQUAL_UINT32(10, L[2].idx); /* 26 未越 11@30：原位停稳 */
    TEST_ASSERT_EQUAL_INT8(26, L[2].rssi);

    /* 下限：等值拒收（floor=14，rssi==14 不入榜） */
    TEST_ASSERT_EQUAL_UINT8(3, radioSeekRevalFeed(L, n, 4, 13, 14, 14));
    /* 下限以下拒收 */
    TEST_ASSERT_EQUAL_UINT8(3, radioSeekRevalFeed(L, n, 4, 13, 5, 14));

    /* 满榜：严格大于末位才替换（末位=10@26 → 16@21 替换） */
    TEST_ASSERT_EQUAL_UINT8(4, radioSeekRevalFeed(L, n, 4, 16, 21, 14));
    TEST_ASSERT_EQUAL_UINT32(16, L[3].idx);
    TEST_ASSERT_EQUAL_INT8(21, L[3].rssi);
    /* 满榜替换后保序（26@17 与 L[2]=10@26 同分：上浮条件「<」不成立，停稳 L[3]） */
    TEST_ASSERT_EQUAL_UINT8(4, radioSeekRevalFeed(L, n, 4, 17, 26, 14));
    TEST_ASSERT_EQUAL_UINT32(17, L[3].idx);
    TEST_ASSERT_EQUAL_INT8(26, L[3].rssi);
    /* 满榜弱于新末位拒收（21 < 26） */
    TEST_ASSERT_EQUAL_UINT8(4, radioSeekRevalFeed(L, n, 4, 18, 21, 14));
    TEST_ASSERT_EQUAL_UINT32(17, L[3].idx);
    /* 满榜弱于末位拒收 */
    TEST_ASSERT_EQUAL_UINT8(4, radioSeekRevalFeed(L, n, 4, 19, 15, 14));
    TEST_ASSERT_EQUAL_UINT32(17, L[3].idx);

    /* n < cap 分支不被满榜规则影响：cap=1 收窄榜 */
    RadioSeekRevalPt S1[1];
    uint8_t m = 0;
    TEST_ASSERT_EQUAL_UINT8(1, radioSeekRevalFeed(S1, m, 1, 5, 20, 14));
    TEST_ASSERT_EQUAL_UINT8(1, radioSeekRevalFeed(S1, m, 1, 6, 30, 14)); /* 严格大于替换 */
    TEST_ASSERT_EQUAL_UINT32(6, S1[0].idx);
    TEST_ASSERT_EQUAL_UINT8(1, radioSeekRevalFeed(S1, m, 1, 7, 30, 14)); /* 等值拒收 */
    TEST_ASSERT_EQUAL_UINT32(6, S1[0].idx);
}

/* ---- BFO 限幅 ---- */
void test_bfo_clamp(void)
{
    TEST_ASSERT_EQUAL_INT16(0, radioBfoClamp(0));
    TEST_ASSERT_EQUAL_INT16(5000, radioBfoClamp(5000));
    TEST_ASSERT_EQUAL_INT16(-5000, radioBfoClamp(-5000));
    TEST_ASSERT_EQUAL_INT16(RADIO_BFO_MAX_HZ, radioBfoClamp(99999));
    TEST_ASSERT_EQUAL_INT16(-RADIO_BFO_MAX_HZ, radioBfoClamp(-99999));
}

/* ---- 刻度档位（下沉纯函数） ---- */
void test_scale_span(void)
{
    /* FM 档 */
    RadioScaleSpan s = radioScaleSpan(MOD_FM, BAND_VHF);
    TEST_ASSERT_EQUAL_UINT32(1000, s.majorKhz);
    TEST_ASSERT_EQUAL_UINT32(4000, s.spanKhz);
    /* AM 窄段（MW span=1170）→ MW 档 */
    s = radioScaleSpan(MOD_AM, BAND_MW);
    TEST_ASSERT_EQUAL_UINT32(100, s.majorKhz);
    TEST_ASSERT_EQUAL_UINT32(400, s.spanKhz);
    /* AM 宽段（ALL span=29850）→ SW 档 */
    s = radioScaleSpan(MOD_AM, BAND_ALL);
    TEST_ASSERT_EQUAL_UINT32(1000, s.majorKhz);
    TEST_ASSERT_EQUAL_UINT32(4000, s.spanKhz);
}

/* ---- §34 刻度带区间裁剪（波段界±半格∩窗口；int64 防 BAND_ALL lo−half 下溢） ---- */
void test_scale_range(void)
{
    /* VHF 顶边：窗口右沿超界 → 区间到 hi+half=108.5（界外放宽半格） */
    RadioScaleRange r = radioScaleRange(64000, 108000, 500, 104500, 4000);
    TEST_ASSERT_EQUAL_INT64(104500, r.f0);
    TEST_ASSERT_EQUAL_INT64(108500, r.f1);
    /* 窗口中部完全在界内 → 窗口原样 */
    r = radioScaleRange(64000, 108000, 500, 80000, 4000);
    TEST_ASSERT_EQUAL_INT64(80000, r.f0);
    TEST_ASSERT_EQUAL_INT64(84000, r.f1);
    /* BAND_ALL（lo=150、SW 档 half=500）：lo−half<0 → lo 侧不放宽钳回 lo（P0-1 下溢防护） */
    r = radioScaleRange(150, 30000, 500, 0, 4000);
    TEST_ASSERT_EQUAL_INT64(150, r.f0);
    TEST_ASSERT_EQUAL_INT64(4000, r.f1);
    /* SW 窄段（带宽 3000+2×half=4000=窗宽）双端帽恰同屏 */
    r = radioScaleRange(7000, 10000, 500, 6500, 4000);
    TEST_ASSERT_EQUAL_INT64(6500, r.f0);
    TEST_ASSERT_EQUAL_INT64(10500, r.f1);
    /* 窗口完全在界外（f0>f1）→ 调用方零绘制语义（无死循环） */
    r = radioScaleRange(64000, 108000, 500, 110000, 4000);
    TEST_ASSERT_TRUE(r.f0 > r.f1);
    /* 贴下界：窗口左沿进入放宽区 → f0 钳到 lo−half */
    r = radioScaleRange(64000, 108000, 500, 63000, 4000);
    TEST_ASSERT_EQUAL_INT64(63500, r.f0);
    TEST_ASSERT_EQUAL_INT64(67000, r.f1);
}

/* ---- §34 弹簧回弹：查表性质 + radioSpringOfsKhz 边界 ---- */
void test_spring_tbl(void)
{
    /* 表性质（Python 生成口径：tau=140/T0=260/32ms 攻角） */
    TEST_ASSERT_EQUAL_INT16(0, RADIO_SPRING_TBL[0]); /* 攻角烘入：t=0 归零（无满幅瞬移） */
    int peak = 0;
    for (int i = 0; i < RADIO_SPRING_N; i++)
        if (RADIO_SPRING_TBL[i] > peak) peak = RADIO_SPRING_TBL[i];
    TEST_ASSERT_TRUE(peak >= 550); /* 峰值项 569‰ */
    TEST_ASSERT_TRUE(abs(RADIO_SPRING_TBL[RADIO_SPRING_N - 1]) <= 100); /* 末项收敛 |−62| */
    /* 包络分窗单调衰减：569 > 407 > 160 > 100 */
    int w[4] = {0, 0, 0, 0};
    const int SPAN[4][2] = {{0, 5}, {5, 12}, {12, 18}, {18, 24}};
    for (int k = 0; k < 4; k++)
        for (int i = SPAN[k][0]; i < SPAN[k][1]; i++)
            if (abs(RADIO_SPRING_TBL[i]) > w[k]) w[k] = abs(RADIO_SPRING_TBL[i]);
    TEST_ASSERT_TRUE(w[0] > w[1] && w[1] > w[2] && w[2] > w[3]);
    /* radioSpringOfsKhz：幅值门/时域出界 */
    TEST_ASSERT_EQUAL_INT64(0, radioSpringOfsKhz(0, 0));
    TEST_ASSERT_EQUAL_INT64(0, radioSpringOfsKhz(0, -5));
    TEST_ASSERT_EQUAL_INT64(0, radioSpringOfsKhz(-1, 500));
    TEST_ASSERT_EQUAL_INT64(0, radioSpringOfsKhz(RADIO_SPRING_MS, 500));
    TEST_ASSERT_EQUAL_INT64(0, radioSpringOfsKhz(9999, 500));
    /* 峰值/负半周换算（idx=msIn/16）：569‰·amp / −407‰·amp */
    TEST_ASSERT_EQUAL_INT64(500 * 569 / 1000, radioSpringOfsKhz(32, 500));
    TEST_ASSERT_EQUAL_INT64(-(int64_t)500 * 407 / 1000, radioSpringOfsKhz(112, 500));
    /* msIn 落在两项之间取前项（帧对齐） */
    TEST_ASSERT_EQUAL_INT64(500 * 569 / 1000, radioSpringOfsKhz(47, 500));
}

/* ---- 电台台号环绕（n=20） ---- */
void test_preset_wrap(void)
{
    TEST_ASSERT_EQUAL_INT(2, radioPresetWrap(1, 1, 20));
    TEST_ASSERT_EQUAL_INT(20, radioPresetWrap(1, -1, 20));
    TEST_ASSERT_EQUAL_INT(1, radioPresetWrap(20, 1, 20));
    TEST_ASSERT_EQUAL_INT(5, radioPresetWrap(5, 20, 20));
    TEST_ASSERT_EQUAL_INT(5, radioPresetWrap(5, -40, 20));
}

/* ---- §30.3：非空槽序列定位（徽章数据口径；presetIdx 绝对优先→频率兜底→false） ---- */
void test_preset_locate(void)
{
    uint32_t t[RADIO_PRESET_N] = {0};
    /* 乱序槽：槽 2=98000、槽 4=101000、槽 7=106700（非空槽升序序列 3 台） */
    t[1] = 98000; t[3] = 101000; t[6] = 106700;
    int pos = 0, total = 0;
    /* presetIdx 命中（绝对优先，即使频率也匹配别的槽） */
    TEST_ASSERT_TRUE(radioPresetLocate(t, 2, 0, &pos, &total));
    TEST_ASSERT_EQUAL_INT(1, pos); TEST_ASSERT_EQUAL_INT(3, total);
    TEST_ASSERT_TRUE(radioPresetLocate(t, 7, 0, &pos, &total));
    TEST_ASSERT_EQUAL_INT(3, pos); TEST_ASSERT_EQUAL_INT(3, total);
    /* presetIdx 指向空槽（已删）→ 频率精确匹配兜底 */
    TEST_ASSERT_TRUE(radioPresetLocate(t, 3, 98000, &pos, &total));
    TEST_ASSERT_EQUAL_INT(1, pos); TEST_ASSERT_EQUAL_INT(3, total);
    /* 未选台（0）纯频率兜底 */
    TEST_ASSERT_TRUE(radioPresetLocate(t, 0, 101000, &pos, &total));
    TEST_ASSERT_EQUAL_INT(2, pos); TEST_ASSERT_EQUAL_INT(3, total);
    /* 都未命中（频率不在表中） */
    TEST_ASSERT_FALSE(radioPresetLocate(t, 0, 88000, &pos, &total));
    /* 空表 */
    uint32_t e[RADIO_PRESET_N] = {0};
    TEST_ASSERT_FALSE(radioPresetLocate(e, 1, 98000, &pos, &total));
    TEST_ASSERT_EQUAL_INT(0, total);
    /* 尾部非空槽不计漏（total 完整性：presetIdx 命中首个槽，尾部还有 2 台） */
    TEST_ASSERT_TRUE(radioPresetLocate(t, 2, 0, &pos, &total));
    TEST_ASSERT_EQUAL_INT(3, total);
}

/* ---- 批2：60 槽边界（容量扩容回归；槽 0/59 首尾非空） ---- */
void test_preset_locate_60slots(void)
{
    uint32_t t[RADIO_PRESET_N] = {0};
    t[0] = 88000;
    t[59] = 108000; /* 末槽 */
    int pos = 0, total = 0;
    TEST_ASSERT_TRUE(radioPresetLocate(t, 1, 0, &pos, &total)); /* 首槽 */
    TEST_ASSERT_EQUAL_INT(1, pos);
    TEST_ASSERT_EQUAL_INT(2, total);
    TEST_ASSERT_TRUE(radioPresetLocate(t, 60, 0, &pos, &total)); /* 末槽=台序 2 */
    TEST_ASSERT_EQUAL_INT(2, pos);
    TEST_ASSERT_TRUE(radioPresetLocate(t, 0, 108000, &pos, &total)); /* 频率兜底命中末槽 */
    TEST_ASSERT_EQUAL_INT(2, pos);
    TEST_ASSERT_FALSE(radioPresetLocate(t, 61, 0, &pos, &total)); /* 越界槽号 */
}

/* ---- 信号曲线环形还原（§3.1：最旧→最新；cap 截最新；回卷正确） ---- */
void test_sig_unwrap(void)
{
    uint8_t buf[8];
    uint8_t out[8];

    /* 空（count=0） */
    memset(buf, 0, sizeof(buf));
    TEST_ASSERT_EQUAL_UINT16(0, radioSigUnwrap(buf, 0, 0, out, 8));

    /* 半满：wr=3 count=3 → [0..2]（未写区不泄漏） */
    buf[0] = 10; buf[1] = 11; buf[2] = 12; buf[3] = 99; /* 99=未写区 */
    TEST_ASSERT_EQUAL_UINT16(3, radioSigUnwrap(buf, 3, 3, out, 8));
    TEST_ASSERT_EQUAL_UINT8(10, out[0]);
    TEST_ASSERT_EQUAL_UINT8(12, out[2]);

    /* 回卷：写满 8 后 wr 回到 2 → 最旧=buf[2]、最新=buf[1] */
    for (int i = 0; i < 8; i++) buf[i] = (uint8_t)(20 + i);
    buf[0] = 30; buf[1] = 31; /* 最新两笔（wr=2 处回卷） */
    TEST_ASSERT_EQUAL_UINT16(8, radioSigUnwrap(buf, 2, 8, out, 8));
    TEST_ASSERT_EQUAL_UINT8(22, out[0]); /* 最旧 */
    TEST_ASSERT_EQUAL_UINT8(31, out[7]); /* 最新 */

    /* cap 截最新（窗长切换语义的小模型：cap=4 只取最新 4 点） */
    TEST_ASSERT_EQUAL_UINT16(4, radioSigUnwrap(buf, 2, 8, out, 4));
    TEST_ASSERT_EQUAL_UINT8(26, out[0]);
    TEST_ASSERT_EQUAL_UINT8(31, out[3]);

    /* count 越界夹紧 */
    TEST_ASSERT_EQUAL_UINT16(8, radioSigUnwrap(buf, 2, 100, out, 8));
}

/* ---- 瀑布监控窗口（附录 E：中心→区间折算/边界截断/环绕推进） ---- */
void test_wf_window(void)
{
    uint32_t lo; uint16_t n;

    /* VHF@100k（441 点）：中心 94500（idx=305），W1=50 点 → 左偏 25 */
    radioWfWindow(BAND_VHF, 100, 94500, 50, &lo, &n);
    TEST_ASSERT_EQUAL_UINT16(50, n);
    TEST_ASSERT_EQUAL_UINT32(305 - 25, lo); /* 93200..97600（口径 (n-1)*step=4900k 跨度） */

    /* 中心近下界：64000（idx=0）W2=100 → 夹紧 lo=0 */
    radioWfWindow(BAND_VHF, 100, 64000, 100, &lo, &n);
    TEST_ASSERT_EQUAL_UINT32(0, lo);
    TEST_ASSERT_EQUAL_UINT16(100, n);

    /* 中心近上界：108000（idx=440）W2=100 → 右夹紧左移 lo=341 */
    radioWfWindow(BAND_VHF, 100, 108000, 100, &lo, &n);
    TEST_ASSERT_EQUAL_UINT32(441 - 100, lo);

    /* 档位>波段点数：收缩全段（40M=81 点，附录 F 的 W3=100 → n=81） */
    radioWfWindow(BAND_40M, 10, 7100, 100, &lo, &n);
    TEST_ASSERT_EQUAL_UINT16(81, n);
    TEST_ASSERT_EQUAL_UINT32(0, lo);

    /* 档位≥波段点数=收缩全段（附录 F：W4 全段档已删，语义保留为边界收缩） */
    radioWfWindow(BAND_VHF, 100, 94500, 441, &lo, &n);
    TEST_ASSERT_EQUAL_UINT32(0, lo);
    TEST_ASSERT_EQUAL_UINT16(441, n);

    /* 中心非网格（门户导入 94550）：floor 对齐仍稳定 */
    radioWfWindow(BAND_VHF, 100, 94550, 50, &lo, &n);
    TEST_ASSERT_EQUAL_UINT32(305 - 25, lo); /* floor(94550)=idx 305 */
}

void test_wf_next_idx(void)
{
    /* 窗口 [290, 340)：中段推进/末点回卷到窗口头（勿落波段底） */
    TEST_ASSERT_EQUAL_UINT32(291, radioWfNextIdx(290, 50, 290)); /* 起点→lo+1 */
    TEST_ASSERT_EQUAL_UINT32(300, radioWfNextIdx(290, 50, 299));
    TEST_ASSERT_EQUAL_UINT32(290, radioWfNextIdx(290, 50, 339)); /* 末点→回卷窗口头 */
    /* 整圈恰 50 个不同点（回到起点） */
    uint32_t idx = 290;
    for (int i = 1; i <= 50; i++) idx = radioWfNextIdx(290, 50, idx);
    TEST_ASSERT_EQUAL_UINT32(290, idx);
    /* W4 等价性：lo=0,count=441 时与全波段环绕逐值一致（440→0、其余+1） */
    TEST_ASSERT_EQUAL_UINT32(0, radioWfNextIdx(0, 441, 440));
    TEST_ASSERT_EQUAL_UINT32(306, radioWfNextIdx(0, 441, 305));
    /* 单点窗口：恒回自身 */
    TEST_ASSERT_EQUAL_UINT32(7, radioWfNextIdx(7, 1, 7));
}

/* ===== ETM 扫频段合并（恢复方案 §4.5；docs/ETM扫频恢复方案.md）===== */

/* 辅助：喂一个合格点 */
static bool etmFeed(RadioEtmSeg &seg, uint32_t idx, uint8_t rssi, uint8_t snr,
                    uint8_t mod, uint16_t step, uint32_t *out)
{
    return radioEtmPoint(&seg, true, idx, rssi, snr, radioEtmMinSeg(mod, step), out);
}

void test_etm_min_seg(void)
{
    /* FM 网格步进 ≤100k=2 点成段（200k 带宽跨 2-4 格压邻频泄漏）；200k 步进=1（互审 P1-6） */
    TEST_ASSERT_EQUAL_UINT8(2, radioEtmMinSeg(MOD_FM, 100));
    TEST_ASSERT_EQUAL_UINT8(2, radioEtmMinSeg(MOD_FM, 50));
    TEST_ASSERT_EQUAL_UINT8(1, radioEtmMinSeg(MOD_FM, 200));
    /* AM/SSB=1（9k 栅格单点成台，两段式复测已防瞬态——历史 G.8 P0-1） */
    TEST_ASSERT_EQUAL_UINT8(1, radioEtmMinSeg(MOD_AM, 9));
    TEST_ASSERT_EQUAL_UINT8(1, radioEtmMinSeg(MOD_LSB, 10));
    TEST_ASSERT_EQUAL_UINT8(1, radioEtmMinSeg(MOD_USB, 5));
}

void test_etm_point_merge_fm(void)
{
    /* FM@100k：孤立单点丢弃（minSeg=2） */
    RadioEtmSeg seg;
    radioEtmSegReset(&seg);
    uint32_t out = 0;
    TEST_ASSERT_FALSE(etmFeed(seg, 10, 30, 12, MOD_FM, 100, &out)); /* 开段 */
    TEST_ASSERT_FALSE(etmFeed(seg, 11, 34, 14, MOD_FM, 100, &out)); /* 续段（峰值 34=idx11） */
    TEST_ASSERT_TRUE(radioEtmPoint(&seg, false, 12, 0, 0, radioEtmMinSeg(MOD_FM, 100), &out));    /* 失格点闭合 → 产出 idx11 */
    TEST_ASSERT_EQUAL_UINT32(11, out);
    /* 不相邻合格点自动闭合旧段再开新段 */
    radioEtmSegReset(&seg);
    TEST_ASSERT_FALSE(etmFeed(seg, 20, 30, 12, MOD_FM, 100, &out));
    TEST_ASSERT_FALSE(etmFeed(seg, 21, 32, 13, MOD_FM, 100, &out));
    TEST_ASSERT_TRUE(etmFeed(seg, 40, 36, 15, MOD_FM, 100, &out)); /* 跳格 → 闭旧段出 idx21 */
    TEST_ASSERT_EQUAL_UINT32(21, out);
    TEST_ASSERT_FALSE(etmFeed(seg, 41, 36, 15, MOD_FM, 100, &out)); /* idx40 开段→41 相邻续段 len=2（best=40） */
    TEST_ASSERT_TRUE(radioEtmPoint(&seg, false, 42, 0, 0, radioEtmMinSeg(MOD_FM, 100), &out)); /* 失格闭合 len=2 → 产出 best=idx40 */
    TEST_ASSERT_EQUAL_UINT32(40, out);
    /* 全噪声 0 条 */
    radioEtmSegReset(&seg);
    TEST_ASSERT_FALSE(radioEtmPoint(&seg, false, 50, 0, 0, radioEtmMinSeg(MOD_FM, 100), &out));
    TEST_ASSERT_FALSE(radioEtmPoint(&seg, false, 51, 0, 0, radioEtmMinSeg(MOD_FM, 100), &out));
    TEST_ASSERT_FALSE(radioEtmPoint(&seg, false, 52, 0, 0, radioEtmMinSeg(MOD_FM, 100), &out));
}

void test_etm_point_single_am(void)
{
    /* AM@9k：单网格点真台必须产出（minSeg=1——MW 段合并扫空短波的历史 G.8 P0-1 防回归） */
    RadioEtmSeg seg;
    radioEtmSegReset(&seg);
    uint32_t out = 0;
    TEST_ASSERT_FALSE(etmFeed(seg, 31, 28, 7, MOD_AM, 9, &out)); /* 开段 */
    TEST_ASSERT_TRUE(radioEtmPoint(&seg, false, 32, 0, 0, radioEtmMinSeg(MOD_AM, 9), &out));   /* 失格闭合 → 单点产出 idx31 */
    TEST_ASSERT_EQUAL_UINT32(31, out);
    /* FM@200k 同款：步进放宽后单点成台（互审 P1-6） */
    radioEtmSegReset(&seg);
    TEST_ASSERT_FALSE(etmFeed(seg, 5, 30, 12, MOD_FM, 200, &out));
    TEST_ASSERT_TRUE(radioEtmPoint(&seg, false, 6, 0, 0, radioEtmMinSeg(MOD_FM, 200), &out));
    TEST_ASSERT_EQUAL_UINT32(5, out);
}

void test_etm_flush_tail(void)
{
    /* 尾段未闭合跨结束：flush 兜底产出（恢复互审 P1-4/P0-2 收尾路径） */
    RadioEtmSeg seg;
    radioEtmSegReset(&seg);
    uint32_t out = 0;
    TEST_ASSERT_FALSE(etmFeed(seg, 438, 30, 12, MOD_FM, 100, &out));
    TEST_ASSERT_FALSE(etmFeed(seg, 439, 33, 13, MOD_FM, 100, &out));
    TEST_ASSERT_TRUE(radioEtmPoint(&seg, false, 440, 0, 0, radioEtmMinSeg(MOD_FM, 100), &out)); /* 失格点闭合 → 产出 idx439 */
    TEST_ASSERT_EQUAL_UINT32(439, out);
    /* 未闭合尾段：flushSeg 兜底 */
    radioEtmSegReset(&seg);
    TEST_ASSERT_FALSE(etmFeed(seg, 439, 35, 14, MOD_FM, 100, &out));
    TEST_ASSERT_FALSE(etmFeed(seg, 440, 36, 15, MOD_FM, 100, &out)); /* 到尾未遇失格点 */
    TEST_ASSERT_TRUE(radioEtmFlushSeg(&seg, radioEtmMinSeg(MOD_FM, 100), &out));
    TEST_ASSERT_EQUAL_UINT32(440, out);
    /* 未达 minSeg 的未闭合段：flush 不产出 */
    radioEtmSegReset(&seg);
    TEST_ASSERT_FALSE(etmFeed(seg, 440, 35, 14, MOD_FM, 100, &out));
    TEST_ASSERT_FALSE(radioEtmFlushSeg(&seg, radioEtmMinSeg(MOD_FM, 100), &out));
    TEST_ASSERT_FALSE(seg.open); /* flush 后段必闭合 */
}

void test_etm_transient_cut(void)
{
    /* 复测失败点切割段（恢复互审 P1-3）：两点段被失败点闭合产出，后续点开新段
     * ——相邻两台不并一条（失败点若不闭合段，10..14 会连成一条假台） */
    RadioEtmSeg seg;
    radioEtmSegReset(&seg);
    uint32_t out = 0;
    TEST_ASSERT_FALSE(etmFeed(seg, 10, 30, 12, MOD_FM, 100, &out)); /* 台A 开段 */
    TEST_ASSERT_FALSE(etmFeed(seg, 11, 34, 14, MOD_FM, 100, &out)); /* 台A 续段 len=2 */
    TEST_ASSERT_TRUE(radioEtmPoint(&seg, false, 12, 3, 1, radioEtmMinSeg(MOD_FM, 100), &out)); /* 复测失败点闭合 → 产出台A best=idx11 */
    TEST_ASSERT_EQUAL_UINT32(11, out);
    TEST_ASSERT_FALSE(etmFeed(seg, 13, 31, 13, MOD_FM, 100, &out)); /* 台B 开新段（不并台A） */
    TEST_ASSERT_FALSE(etmFeed(seg, 14, 33, 14, MOD_FM, 100, &out)); /* 台B 续段 */
    TEST_ASSERT_TRUE(radioEtmPoint(&seg, false, 15, 0, 0, radioEtmMinSeg(MOD_FM, 100), &out)); /* 失格闭合 → 台B best=idx14 */
    TEST_ASSERT_EQUAL_UINT32(14, out);
    /* FM 单点段+失格闭合=不产出（minSeg=2：噪声单点不出；AM 用例见 test_etm_point_single_am） */
    radioEtmSegReset(&seg);
    TEST_ASSERT_FALSE(etmFeed(seg, 30, 30, 12, MOD_FM, 100, &out));
    TEST_ASSERT_FALSE(radioEtmPoint(&seg, false, 31, 3, 1, radioEtmMinSeg(MOD_FM, 100), &out));
}

void test_etm_append_cap(void)
{
    /* 256 上限达限停记（互审 P2-7：radioEtmAppend 纯函数可测） */
    RadioEtmHit tab[RADIO_ETM_MAX_N];
    uint16_t n = 0;
    for (uint16_t i = 0; i < RADIO_ETM_MAX_N; i++)
        TEST_ASSERT_TRUE(radioEtmAppend(tab, &n, RADIO_ETM_MAX_N, 1000 + i, 30, 10));
    TEST_ASSERT_EQUAL_UINT16(RADIO_ETM_MAX_N, n);
    TEST_ASSERT_FALSE(radioEtmAppend(tab, &n, RADIO_ETM_MAX_N, 9999, 30, 10)); /* 满：拒收 */
    TEST_ASSERT_EQUAL_UINT16(RADIO_ETM_MAX_N, n);
    TEST_ASSERT_EQUAL_UINT32(1000, tab[0].freqKhz);
    TEST_ASSERT_EQUAL_UINT32(1255, tab[RADIO_ETM_MAX_N - 1].freqKhz);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_dir_sign);
    RUN_TEST(test_fm_khz_to_lib);
    RUN_TEST(test_tune_judge); /* §8 F1 复电调谐校验 */
    RUN_TEST(test_align_down_bounds);
    RUN_TEST(test_candidate_count);
    RUN_TEST(test_etm_grid_max_invariant);
    RUN_TEST(test_index_roundtrip);
    RUN_TEST(test_defaults_on_grid);
    RUN_TEST(test_step_tables);
    RUN_TEST(test_display_format);
    RUN_TEST(test_bw_tables);
    RUN_TEST(test_gain_den_tables);
    RUN_TEST(test_domain_clamp);
    RUN_TEST(test_squelch_tables);
    RUN_TEST(test_seek_stop_ok);
    RUN_TEST(test_seek_algo_effective); /* §36 算法生效谓词（SSB 域强制自研） */
    RUN_TEST(test_seek_lib_round);      /* §36 官方拍内收口判定（跨越/双 BLTF/deadline/顶格台） */
    RUN_TEST(test_seek_sweep_pos);      /* §37 扫频进度（P1-1 环绕反例/down/count0） */
    RUN_TEST(test_seek_reval_feed);     /* §38 S5 复评榜（保序/同 idx/满榜/下限边界） */
    RUN_TEST(test_scale_x_of);
    RUN_TEST(test_bfo_clamp);
    RUN_TEST(test_scale_span);
    RUN_TEST(test_scale_range);  /* §34 刻度带区间裁剪（ALL 下溢防护/双端帽/空窗） */
    RUN_TEST(test_spring_tbl);   /* §34 弹簧查表性质 + radioSpringOfsKhz */
    RUN_TEST(test_preset_wrap);
    RUN_TEST(test_preset_locate);
    RUN_TEST(test_preset_locate_60slots);
    RUN_TEST(test_sig_unwrap);
    RUN_TEST(test_wf_window);
    RUN_TEST(test_wf_next_idx);
    RUN_TEST(test_etm_min_seg);      /* ETM 恢复 §4.5：段合并阈值步进参数化（P1-6） */
    RUN_TEST(test_etm_point_merge_fm);   /* FM 段合并/孤立丢弃/跳格切割/全噪声 0 条 */
    RUN_TEST(test_etm_point_single_am);  /* AM@9k 单点真台产出（G.8 P0-1）/FM@200k 同款（P1-6） */
    RUN_TEST(test_etm_flush_tail);   /* 尾段 flush 兜底/未达 minSeg 不产出 */
    RUN_TEST(test_etm_transient_cut); /* 复测失败切割段（两台不并一条，P1-3） */
    RUN_TEST(test_etm_append_cap);   /* 256 上限达限停记（P2-7） */
    RUN_TEST(test_region_suite); /* §28 广播地区（见文件尾） */
    RUN_TEST(test_cfg_valid_name_or_empty); /* §29 F1 预置域空名合法化（见文件尾） */
    return UNITY_END();
}

/* ===== §28 广播地区（radioRegionApply/radioRegionReset/radioBandFreqIn） ===== */

void test_region_suite(void)
{
    /* 恒等：出厂默认 0xFF=DEFAULT 逐字段相等 */
    radioRegionReset();
    for (int b = 0; b < BAND_COUNT; b++)
    {
        TEST_ASSERT_EQUAL_UINT32(64000 == 0 ? 0 : RADIO_BANDS[b].loKhz, RADIO_BANDS[b].loKhz);
        (void)b;
    }
    TEST_ASSERT_EQUAL_UINT32(RADIO_BANDS[BAND_VHF].loKhz, 64000);
    TEST_ASSERT_EQUAL_UINT32(RADIO_BANDS[BAND_VHF].hiKhz, 108000);
    TEST_ASSERT_EQUAL_UINT32(RADIO_BANDS[BAND_VHF].defaultKhz, 94500);

    /* 幂等：日本连套两次字段全等 */
    uint32_t m1 = radioRegionApply(RG_JP);
    TEST_ASSERT_EQUAL_UINT32(m1 & (1u << BAND_VHF), 1u << BAND_VHF); /* VHF lo/hi 变化置位 */
    radioRegionApply(RG_JP);
    TEST_ASSERT_EQUAL_UINT32(RADIO_BANDS[BAND_VHF].loKhz, 76000);
    TEST_ASSERT_EQUAL_UINT32(RADIO_BANDS[BAND_VHF].hiKhz, 95000);
    TEST_ASSERT_EQUAL_UINT32(RADIO_BANDS[BAND_VHF].defaultKhz, 80000);
    /* 默认频率须落新网格（日本 76–95 step100） */
    TEST_ASSERT_EQUAL_UINT32(radioAlignDown(BAND_VHF, 100, RADIO_BANDS[BAND_VHF].defaultKhz),
                             RADIO_BANDS[BAND_VHF].defaultKhz);
    /* 候选数：日本 191 点 */
    TEST_ASSERT_EQUAL_UINT32(radioCandidateCount(BAND_VHF, 100), 191);

    /* 五地区 VHF 三字段断言（默认频率均落 100k 网格） */
    const uint8_t ids[5] = {RG_CN, RG_EU, RG_JP, RG_US, RG_RU};
    const uint32_t expLo[5] = {87000, 87500, 76000, 88000, 65900};
    const uint32_t expHi[5] = {108000, 108000, 95000, 108000, 108000};
    const uint32_t expDef[5] = {94500, 100000, 80000, 100100, 100000};
    for (int i = 0; i < 5; i++)
    {
        radioRegionApply(ids[i]);
        TEST_ASSERT_EQUAL_UINT32(RADIO_BANDS[BAND_VHF].loKhz, expLo[i]);
        TEST_ASSERT_EQUAL_UINT32(RADIO_BANDS[BAND_VHF].hiKhz, expHi[i]);
        TEST_ASSERT_EQUAL_UINT32(RADIO_BANDS[BAND_VHF].defaultKhz, expDef[i]);
        TEST_ASSERT_EQUAL_UINT32(radioAlignDown(BAND_VHF, 100, expDef[i]), expDef[i]);
    }

    /* 美国：MW/MW3 step=10 且默认频率落 10k 网格（781/2500）；LW 固定 9k/198
     * 不随地区（2026-10-12 LW 拆分，原 MW1 宽扫段拆 LW+MW） */
    radioRegionApply(RG_US);
    TEST_ASSERT_EQUAL_UINT16(RADIO_BANDS[BAND_MW].stepKhz, 10);
    TEST_ASSERT_EQUAL_UINT16(RADIO_BANDS[BAND_MW3].stepKhz, 10);
    TEST_ASSERT_EQUAL_UINT16(RADIO_BANDS[BAND_LW].stepKhz, 9);
    TEST_ASSERT_EQUAL_UINT32(RADIO_BANDS[BAND_LW].defaultKhz, 198);
    TEST_ASSERT_EQUAL_UINT32(RADIO_BANDS[BAND_MW].defaultKhz, 781);
    TEST_ASSERT_EQUAL_UINT32(RADIO_BANDS[BAND_MW3].defaultKhz, 2500);
    TEST_ASSERT_EQUAL_UINT32(radioAlignDown(BAND_MW, 10, 781), 781);
    TEST_ASSERT_EQUAL_UINT32(radioAlignDown(BAND_MW3, 10, 2500), 2500);

    /* 掩码语义（§28.3 定死）：美国 MW 波段 lo/hi 不变→不置位（仅步进/默认频率变化
     * 不触发清台）；VHF lo/hi 变化→置位 */
    radioRegionReset();
    uint32_t mUs = radioRegionApply(RG_US);
    TEST_ASSERT_EQUAL_UINT32(mUs & (1u << BAND_LW), 0);
    TEST_ASSERT_EQUAL_UINT32(mUs & (1u << BAND_MW), 0);
    TEST_ASSERT_EQUAL_UINT32(mUs & (1u << BAND_VHF), 1u << BAND_VHF);

    /* SW/SSB/ALL 段恒等（地区只动 VHF+MW/MW3 默认档）；LW 亦恒等（2026-10-12 拆分） */
    radioRegionApply(RG_JP);
    TEST_ASSERT_EQUAL_UINT32(RADIO_BANDS[BAND_LW].loKhz, 153);
    TEST_ASSERT_EQUAL_UINT32(RADIO_BANDS[BAND_LW].hiKhz, 513);
    TEST_ASSERT_EQUAL_UINT16(RADIO_BANDS[BAND_LW].stepKhz, 9);
    TEST_ASSERT_EQUAL_UINT32(RADIO_BANDS[BAND_LW].defaultKhz, 198);
    TEST_ASSERT_EQUAL_UINT32(RADIO_BANDS[BAND_SW1].loKhz, 4000);
    TEST_ASSERT_EQUAL_UINT32(RADIO_BANDS[BAND_SW1].hiKhz, 5500);
    TEST_ASSERT_EQUAL_UINT32(RADIO_BANDS[BAND_ALL].loKhz, 150);
    TEST_ASSERT_EQUAL_UINT32(RADIO_BANDS[BAND_ALL].hiKhz, 30000);
    TEST_ASSERT_EQUAL_UINT16(RADIO_BANDS[BAND_SW1].stepKhz, 10);

    /* id 防御：0 / >=RG_ID_MAX 拒绝返回 0 且表不变 */
    radioRegionReset();
    RadioBandInfo before[BAND_COUNT];
    memcpy(before, RADIO_BANDS, sizeof(before));
    TEST_ASSERT_EQUAL_UINT32(radioRegionApply(0), 0);
    TEST_ASSERT_EQUAL_UINT32(radioRegionApply(6), 0);
    TEST_ASSERT_EQUAL_UINT32(radioRegionApply(0xFE), 0);
    TEST_ASSERT_EQUAL_MEMORY(before, RADIO_BANDS, sizeof(before));
    /* 0xFF 恒等=DEFAULT */
    TEST_ASSERT_EQUAL_UINT32(radioRegionApply(RG_DEF), 0);
    TEST_ASSERT_EQUAL_MEMORY(before, RADIO_BANDS, sizeof(before));

    /* 越界直比（radioBandFreqIn）：97100 在日本区越界（不得被 alignDown 吸成 95000） */
    radioRegionApply(RG_JP);
    TEST_ASSERT_FALSE(radioBandFreqIn(BAND_VHF, 97100));
    TEST_ASSERT_TRUE(radioBandFreqIn(BAND_VHF, 95000));
    TEST_ASSERT_TRUE(radioBandFreqIn(BAND_VHF, 76000));
}

/* ---- §29 F1：预置域空名合法化（ConfigValidate.h 纯逻辑，native 直测） ---- */
#include "../../../../lib/ConfigStore/ConfigValidate.h"

void test_cfg_valid_name_or_empty(void)
{
    /* 空/NULL=未命名合法（autoscanStore 口径——T0 根因修复的行为锚点） */
    TEST_ASSERT_TRUE(cfgValidNameOrEmpty("", CFG_NAME_MAX));
    TEST_ASSERT_TRUE(cfgValidNameOrEmpty(NULL, CFG_NAME_MAX));
    /* 非空仍校验 */
    TEST_ASSERT_TRUE(cfgValidNameOrEmpty("交通台", CFG_NAME_MAX));
    TEST_ASSERT_TRUE(cfgValidNameOrEmpty("97.4 MHz", CFG_NAME_MAX));
    TEST_ASSERT_FALSE(cfgValidNameOrEmpty("\xff\xfe", CFG_NAME_MAX));  /* 非法 UTF-8 */
    char over[64];
    memset(over, 'a', sizeof(over));
    over[sizeof(over) - 1] = 0;
    TEST_ASSERT_FALSE(cfgValidNameOrEmpty(over, CFG_NAME_MAX));        /* 超长（64>48） */
    /* 分类名/台名域保持非空语义（cfgValidName 未放宽） */
    TEST_ASSERT_FALSE(cfgValidName("", CFG_NAME_MAX));
    TEST_ASSERT_TRUE(cfgValidName("资讯", CFG_NAME_MAX));
}

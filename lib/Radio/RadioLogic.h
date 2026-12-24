/**
 * @file RadioLogic.h
 * @brief 收音机纯逻辑层 v2（无 Arduino/LVGL/SI4735 依赖，native 单测共用）
 *
 * v2（交互方案 docs/收音机交互方案v2.md，GLM-5.3 互审修订）：
 *   - 波段表 20 段（参考 esp32-public-Library my_radio_SI4732 抽象），取代旧 3 波段
 *   - 带宽表按调制模式（FM/AM/SSB），属性号对照 PU2CLR SI4735 2.1.8 头文件核准
 *   - 搜索模式/方向映射（radioDirSign）/刻度档/BFO 限幅/静噪门限映射
 * 所有频率统一 kHz。
 */
#pragma once
#include <stdint.h>
#include "DialEncoder.h" /* DialEvent 枚举（纯逻辑，radioDirSign 方向映射用） */
#include "RadioBands.h"  /* §28：RadioMod/RadioBandId/RadioBandInfo/RADIO_BANDS（唯一可写表）
                          * 与地区表收编于 lib/RadioBands（单一定义源，跨 TU 一致）；
                          * 本头保留网格函数/带宽/增益/搜索判定等纯逻辑，38 处下标引用透明 */

/* ===== 搜索模式（方案 §1：主界面短按循环 AUTO→MANUAL→PRESET） ===== */
enum SearchMode : uint8_t
{
    SM_AUTO = 0,   /* 自动搜索：旋转=搜上/下一个电台 */
    SM_MANUAL = 1, /* 手动搜索：旋转=频率 ± 步进 */
    SM_PRESET = 2, /* 电台模式：旋转=列表上/下一个已存储电台 */
    SM_COUNT = 3
};

/* ===== 方向映射（方案 §0 唯一口径，禁止在别处凭直觉翻译） =====
 * DialEncoder 枚举名 UP/DOWN 是"数值增减"义（UP=顺时针=数值增加），
 * 用户词汇"向下拨"=顺时针=DIAL_UP。返回 +1=下一个/增加，-1=上一个/减少。 */
inline int radioDirSign(DialEvent ev, int8_t steps)
{
    /* DialEncoder 契约：DIAL_UP/HOLD_UP 恒 steps>=1，DIAL_DOWN/HOLD_DOWN 恒 steps<=-1，
     * steps 符号与事件方向天然一致，不重复叠加；步数放大由调用方取 |steps| 处理 */
    (void)steps;
    return (ev == DIAL_UP || ev == DIAL_HOLD_UP) ? 1 : -1;
}

/* ===== 步进表工具 ===== */
inline int radioStepCount(const RadioBandInfo &b)
{
    int n = 0;
    while (n < 4 && b.steps[n] != 0) n++;
    return n;
}

/* 步进表中定位（找不到返回 0=第一个） */
inline int radioStepIndex(const RadioBandInfo &b, uint16_t stepKhz)
{
    for (int i = 0; i < radioStepCount(b); i++)
        if (b.steps[i] == stepKhz) return i;
    return 0;
}

/* ===== 频点网格（一切频率落在 lo + idx*step 网格上） ===== */

/* 网格对齐：先裁剪到 [lo, hi]，再向下取最近网格点（f < lo → lo） */
inline uint32_t radioAlignDown(uint8_t bandId, uint16_t stepKhz, uint32_t f)
{
    const RadioBandInfo &b = RADIO_BANDS[bandId];
    if (f <= b.loKhz) return b.loKhz;
    if (f >= b.hiKhz)
    {
        /* 上边界：取不超 hi 的最大网格点 */
        uint32_t span = b.hiKhz - b.loKhz;
        return b.loKhz + (span / stepKhz) * stepKhz;
    }
    return b.loKhz + ((f - b.loKhz) / stepKhz) * stepKhz;
}

/* 候选频点数（分步扫描一圈判定；非整除范围安全） */
inline uint32_t radioCandidateCount(uint8_t bandId, uint16_t stepKhz)
{
    const RadioBandInfo &b = RADIO_BANDS[bandId];
    uint32_t hiAligned = radioAlignDown(bandId, stepKhz, b.hiKhz);
    return (hiAligned - b.loKhz) / stepKhz + 1;
}

/* ETM 曲线写侧/读侧缓冲统一容量（2026-10-29 ETM 支持ALL 方案，互审 P1-1）：须 ≥
 * 全局最大波段网格 radioCandidateCount——ALL@5k=5971 为 20 段×全部步进遍历最大
 * （native test_radio_logic test_etm_grid_max_invariant 遍历断言钉死）。
 * Radio.cpp 写侧 ETM_CURVE_N 与 RadioUiTools 读侧分配/cap 三处同源引用本宏，
 * 勿再各自硬编码（旧 1024 只够 VHF@50k=881，ALL@9k/5k 静默截断） */
#define RADIO_ETM_GRID_MAX 6000

/* 频率→最近网格索引（起始频率已在网格时精确还原） */
inline uint32_t radioFreqToIndex(uint8_t bandId, uint16_t stepKhz, uint32_t f)
{
    const RadioBandInfo &b = RADIO_BANDS[bandId];
    if (f <= b.loKhz) return 0;
    return (f - b.loKhz) / stepKhz;
}

/* 索引→频率（越界夹紧） */
inline uint32_t radioIndexToFreq(uint8_t bandId, uint16_t stepKhz, uint32_t idx)
{
    const RadioBandInfo &b = RADIO_BANDS[bandId];
    uint32_t maxIdx = radioCandidateCount(bandId, stepKhz) - 1;
    if (idx > maxIdx) idx = maxIdx;
    return b.loKhz + idx * stepKhz;
}

/* ===== 显示格式（v2 按调制模式判断，不再按波段） =====
 * FM：MHz 两位小数；AM/LSB/USB：整数 kHz。
 * 返回整部 outInt 与小数 outFrac（fracDigits 位），UI 拼装显示 */
inline void radioFreqToDisplay(uint8_t mod, uint32_t freqKhz, uint32_t &outInt, uint32_t &outFrac, int &fracDigits)
{
    if (mod == MOD_FM)
    {
        outInt = freqKhz / 1000;
        outFrac = (freqKhz % 1000) / 10;
        fracDigits = 2;
    }
    else
    {
        outInt = freqKhz;
        outFrac = 0;
        fracDigits = 0;
    }
}

/* ===== 库单位转换（FM=10kHz 单位，AM/SW/SSB=kHz 直通；按调制模式判断） ===== */
inline uint16_t radioKhzToLib(uint8_t mod, uint32_t freqKhz)
{
    return (mod == MOD_FM) ? (uint16_t)(freqKhz / 10) : (uint16_t)freqKhz;
}

/* radioKhzToLib 反函数（§8 F1：回读对账单位还原）。当前地区表 lo/hi 与步进全为
 * 10kHz 倍数，FM ×10 往返无损；若未来出现非 10 倍数 lo，带参 setFM 的 /10 截断
 * 会引入频偏，届时判据须改按「lo+idx*step」口径 */
inline uint32_t radioLibToKhz(uint8_t mod, uint16_t libFreq)
{
    return (mod == MOD_FM) ? ((uint32_t)libFreq * 10u) : (uint32_t)libFreq;
}

/* §8 F1 调谐结果合判（纯函数，native 可测）：过=客观一致（STC 置位且回读频率
 * 与期望相符）。VALID/AFCRL/RSSI 属台质信号不参判——死频点合法调谐 VALID=0，
 * 参判会假阳性重调。微观机制：(a)命令被吞=回读不符或 STC 不置位→判不过触发重调 */
inline bool radioTuneJudgeOk(uint8_t mod, uint16_t readbackLib, uint32_t expectKhz, bool stc)
{
    return stc && radioLibToKhz(mod, readbackLib) == expectKhz;
}

/* ===== 带宽表（方案 5.2；属性号对照 PU2CLR SI4735 2.1.8：AMCHFLT / AUDIOBW） ===== */
struct RadioBwOption
{
    uint8_t attr;       /* setBandwidth(attr) 通道号 */
    const char *label;  /* UI 显示 */
};

/* FM（AMCHFLT 不适用，库内部映射 FM 通道） */
static const RadioBwOption RADIO_BW_FM[5] = {
    {0, "AUTO"}, {1, "110K"}, {2, "84K"}, {3, "60K"}, {4, "40K"}};
/* AM（2.0k→3 / 1.0k→4 / 2.5k→6：SI4735.h AMCHFLT 官方定义，互审修正项） */
static const RadioBwOption RADIO_BW_AM[7] = {
    {0, "6.0K"}, {1, "4.0K"}, {2, "3.0K"}, {3, "2.0K"}, {5, "1.8K"}, {4, "1.0K"}, {6, "2.5K"}};
/* SSB（1.2k→0 / 2.2k→1 / 3.0k→2 / 4.0k→3 / 0.5k→4 / 1.0k→5：AUDIOBW 库注释定义，互审修正项；
 * 按带宽从大到小排列显示） */
static const RadioBwOption RADIO_BW_SSB[6] = {
    {3, "4.0K"}, {2, "3.0K"}, {1, "2.2K"}, {0, "1.2K"}, {5, "1.0K"}, {4, "0.5K"}};

/* 当前调制模式的带宽表与项数 */
inline const RadioBwOption *radioBwTable(uint8_t mod, int &count)
{
    if (mod == MOD_FM) { count = 5; return RADIO_BW_FM; }
    if (mod == MOD_AM) { count = 7; return RADIO_BW_AM; }
    count = 6;
    return RADIO_BW_SSB; /* LSB/USB 共用 */
}

/* ===== 增益/降噪/静噪值域（自由值方案 §2/§3.1；AN332 rev 2024-10-29 + PU2CLR 库注释双源） =====
 * 三项不再用离散档位表，UI 走 ADJ 弹窗自由调值；NVS 每波段存原芯片值（g2/d2/q2 新键）。
 * 域分野：FM 与 AM/SSB 用不同位宽字段，radioGainMaxOf/radioSqlMaxOf 按调制模式取上限。 */
#define RADIO_GAIN_AGC 255    /* 哨兵：AGC 自动（NVS/快照/命令三处同语义；夹紧必须直通） */
#define RADIO_GAIN_FM_MAX 26  /* 命令 0x28 LNA_GAIN_INDEX[4:0]，0=最大增益 26=最大衰减（max index subject to change） */
#define RADIO_GAIN_AM_MAX 37  /* 命令 0x48 AMAGCNDX，37+ATTN_BACKUP=最大衰减（BACKUP 由属性 0x3705 配置，默认不启用） */
#define RADIO_DEN_MAX 31      /* 软静音最大衰减 dB：FM SMATTN[4:0]（0x1302 官方 0-31）；AM 0x3302 公开资料双源分歧（0-31/0-63），保守取同界；0=禁用软静音 */
#define RADIO_SQL_FM_MAX 15   /* 软静音 SNR 门限：FM SMTHR[3:0]（0x1303 官方 0-15） */
#define RADIO_SQL_AM_MAX 63   /* AM/SSB 0x3303（库 setAMSoftMuteSnrThreshold 参数注释 0-63） */

inline uint8_t radioGainMaxOf(uint8_t mod) { return (mod == MOD_FM) ? RADIO_GAIN_FM_MAX : RADIO_GAIN_AM_MAX; }
inline uint8_t radioSqlMaxOf(uint8_t mod) { return (mod == MOD_FM) ? RADIO_SQL_FM_MAX : RADIO_SQL_AM_MAX; }

/* 域夹紧（装载 nvsLoadBandParams 与命令判据共用的单点真源，native 可测）：
 * 增益 255=AGC 哨兵直通不夹（互审 P1-2：常规 v>max 夹紧会把哨兵钳成上限丢 AGC） */
inline uint8_t radioGainClamp(uint8_t mod, uint8_t v)
{
    if (v == RADIO_GAIN_AGC) return v;
    uint8_t max = radioGainMaxOf(mod);
    return (v > max) ? max : v;
}
inline uint8_t radioDenClamp(uint8_t v)
{
    return (v > RADIO_DEN_MAX) ? RADIO_DEN_MAX : v;
}
inline uint8_t radioSqlClamp(uint8_t mod, uint8_t v)
{
    uint8_t max = radioSqlMaxOf(mod);
    return (v > max) ? max : v;
}

/* 旧档位表下标 → 新值一次性映射（懒迁移 §3.2；仅对冻结旧键 g/d/q{b} 执行，天然幂等）：
 * 旧 RADIO_GAINS：0=AGC 1=ATT7 2=ATT14 3=ATT21 4=ATT36
 * 旧 RADIO_DENS：0=OFF 1=12dB 2=20dB 3=30dB
 * 旧 RADIO_SQUELCHS：0=OFF 1=5 2=10 3=15 4=20 5=32（dB 标签口径） */
inline uint8_t radioGainMig(uint8_t v)
{
    static const uint8_t T[5] = {RADIO_GAIN_AGC, 7, 14, 21, 36};
    return (v < 5) ? T[v] : v;
}
inline uint8_t radioDenMig(uint8_t v)
{
    static const uint8_t T[4] = {0, 12, 20, 30};
    return (v < 4) ? T[v] : v;
}
inline uint8_t radioSqlMig(uint8_t v)
{
    static const uint8_t T[6] = {0, 5, 10, 15, 20, 32};
    return (v < 6) ? T[v] : v;
}

/* ===== 搜台停台阈值（FM/AM 各 RSSI+SNR，用户可设；docs/收音机与系统级六项优化方案.md §A） =====
 * 值域 0-127（AN332/PU2CLR 库实证四属性同域）。§17.22 用户拍板调默认：
 * FM RSSI 10/SNR 5、AM RSSI 10/SNR 3（原 14/6/14/4=六项优化出厂值；存量迁移
 * 见 Radio.cpp 装载块——读到旧默认视为未自定义则换新，自定义保留）。
 * [0]=FM RSSI [1]=FM SNR [2]=AM RSSI [3]=AM SNR（dB/dBμV）。 */
struct RadioSeekThr
{
    uint8_t fmRssi, fmSnr, amRssi, amSnr;
};
#define RADIO_SEEK_THR_MAX 127
/* 搜台阈值装载夹紧（第三层防护：UI 弹窗/命令队列之外，NVS 脏值 128-255 防透传） */
inline uint8_t radioSeekThrClamp(uint8_t v) { return (v > RADIO_SEEK_THR_MAX) ? RADIO_SEEK_THR_MAX : v; }
static const RadioSeekThr RADIO_SEEK_THR_DEFAULT = {10, 5, 10, 3};

/* 扫描停台判定（v2.15 纯函数下沉，native 可测；阈值可设版）：
 * RSSI 过该调制模式门限 && SNR 过该模式门限；SSB（LSB/USB）SNR 语义不适用，
 * 仅 RSSI 判定（不变）。配合 seekStep 的"达标停留一拍复测"两段式确认使用
 * （单次采样会读到上一频点残留——邻台残留 SNR 高，噪声点假停；复测即过滤瞬态）。 */
inline bool radioSeekStopOk(uint8_t mod, const RadioSeekThr &thr, int rssi, int snr)
{
    int gate = (mod == MOD_AM) ? thr.amRssi : thr.fmRssi;
    if (rssi < gate) return false;
    if (mod == MOD_LSB || mod == MOD_USB) return true;
    int snrGate = (mod == MOD_AM) ? thr.amSnr : thr.fmSnr;
    return (snr >= snrGate);
}

/* ===== §37 扫频进度：自起点顺扫距离（格；native 可测） =====
 * dirUp: (cur+count-S)%count；down: (S+count-cur)%count。互审 P1-1：两分支都必须
 * 先 +count 再取模——up 分支环绕后段 curIdx<S 时 (cur-S) 无符号下溢，%count 仅当
 * count 整除 2^32 才正确（LW 反例 count=41/S=20/cur=0：错式得 17 应得 21）。
 * count==0 返回 0（互审 P2-3：公开纯函数防复用 UB）。 */
inline uint32_t radioSeekSweepPos(bool dirUp, uint32_t curIdx, uint32_t startIdx, uint32_t count)
{
    if (count == 0) return 0;
    if (dirUp) return (curIdx + count - startIdx) % count;
    return (startIdx + count - curIdx) % count;
}

/* ===== §38 S5 圈尾复评榜（AM 衰落谷漏台对策；纯函数，native 可测） =====
 * 键=网格索引 idx（与 peakBestIdx 同域）。规则（互审定稿）：保序大→小；同 idx
 * 拒收保留高值（更强读数原位更新后上浮）；满榜严格「>」末位才替换（等值拒收防
 * 同分抖动刷榜）；下限 floor 等值及以下拒收。返回更新后榜内点数。 */
struct RadioSeekRevalPt
{
    uint32_t idx;
    int8_t rssi;
};

inline uint8_t radioSeekRevalFeed(RadioSeekRevalPt *list, uint8_t &n, uint8_t cap,
                                  uint32_t idx, int rssi, int floorRssi)
{
    if (rssi <= floorRssi) return n;
    for (uint8_t i = 0; i < n; i++)
    {
        if (list[i].idx == idx)
        {
            if (rssi > list[i].rssi) /* 同点更强读数：原位更新后向大端上浮 */
            {
                list[i].rssi = (int8_t)rssi;
                while (i > 0 && list[i - 1].rssi < list[i].rssi)
                {
                    RadioSeekRevalPt t = list[i];
                    list[i] = list[i - 1];
                    list[i - 1] = t;
                    i--;
                }
            }
            return n;
        }
    }
    if (n < cap) /* 追加到末尾后上浮到保序位 */
    {
        uint8_t i = n++;
        list[i].idx = idx;
        list[i].rssi = (int8_t)rssi;
        while (i > 0 && list[i - 1].rssi < list[i].rssi)
        {
            RadioSeekRevalPt t = list[i];
            list[i] = list[i - 1];
            list[i - 1] = t;
            i--;
        }
        return n;
    }
    if (rssi > list[n - 1].rssi) /* 满榜：仅严格大于末位才替换 */
    {
        list[n - 1].idx = idx;
        list[n - 1].rssi = (int8_t)rssi;
        uint8_t i = n - 1;
        while (i > 0 && list[i - 1].rssi < list[i].rssi)
        {
            RadioSeekRevalPt t = list[i];
            list[i] = list[i - 1];
            list[i - 1] = t;
            i--;
        }
    }
    return n;
}

/* ===== 搜台算法双引擎（§36，docs/收音机交互方案v2.md；纯函数，native 可测） ===== */
#define RADIO_SEEK_ALGO_CUSTOM 0 /* 自研分步扫描（§42 起非默认：出厂默认=LIB，D3 已推翻；SSB 域恒用自研） */
#define RADIO_SEEK_ALGO_LIB 1    /* 官方芯片 SEEK */

/* 算法生效判定（§36.2.7 硬规则，2026-10-15 用户定案）：SSB 域（LSB/USB）恒自研——
 * 芯片 SEEK 在补丁固件下不可用（库 seekStationProgress 对 SSB 直接 return），
 * 自研逐格 tune+质量读数不依赖芯片 SEEK；其余域按用户偏好。SSB patch 载入失败
 * 回落 MOD_AM 是不可达防御位（ensurePatchLoaded 恒返 true）——失败态 s_mod 保持
 * SSB → 恒自研，无官方误入面（二审 P1-a）。 */
inline uint8_t radioSeekAlgoEffective(uint8_t pref, uint8_t mod)
{
    if (mod == MOD_LSB || mod == MOD_USB) return RADIO_SEEK_ALGO_CUSTOM;
    return (pref == RADIO_SEEK_ALGO_LIB) ? RADIO_SEEK_ALGO_LIB : RADIO_SEEK_ALGO_CUSTOM;
}

/* 官方搜台拍内收口判定（§36.2.4，真机摸底后定稿）：
 * - VALID：官方单段判定停台（无复测无过峰=与自研的行为差异本体）。autoscan 顶格台=
 *   先存再收尾（一审 P0-3：续扫 +1 步越端帽，芯片钳位/拒收两分支都可原地死循环）；
 *   其余=存台续扫；普通搜台=停台出声。
 * - deadline 到期（一审 P0-1：maxSeekTime 全库仅阻塞包装读，方案 A 下无实体，项目侧
 *   兜底）→ 整圈收尾。
 * - autoscan（WRAP=0）：BLTF 碰端帽即整圈收尾（§35 不环绕，收尾回触发频率）。
 * - 普通搜台（WRAP=1）：库文档明示 BLTF=1 表示 wrapped to original frequency，故
 *   新鲜 BLTF 上升沿 + 回到起点 ±1 格就是本圈完成事件（2.23.96 真机照片「1/41」
 *   驻留约 10s 实锤旧逻辑漏收口）。chipRises 只统计芯片 BLTF 上升沿，不含围栏手工
 *   环绕计数；旧 bltfRises/crossedBack 规则保留，专供围栏世界/异常语义兜底。 */
enum RadioLibRoundAct : uint8_t
{
    RLIB_NONE = 0,     /* 继续扫 */
    RLIB_STOP,         /* 普通搜台停台（VALID） */
    RLIB_STORE_CONT,   /* autoscan 存台后续扫（非顶格） */
    RLIB_STORE_ROUND,  /* autoscan 顶格台：先存再收尾 */
    RLIB_ROUND,        /* 整圈无台收尾（BLTF完成/环绕兜底/碰端帽/deadline） */
};
inline RadioLibRoundAct radioSeekLibRound(bool autoscan, bool up, uint32_t startIdx,
                                          uint32_t curIdx, uint32_t maxIdx,
                                          bool valid, bool bltf, uint32_t bltfRises,
                                          uint32_t chipRises, bool crossedBack,
                                          bool deadlineExpired)
{
    if (valid)
    {
        if (!autoscan) return RLIB_STOP;
        return (curIdx >= maxIdx) ? RLIB_STORE_ROUND : RLIB_STORE_CONT;
    }
    if (deadlineExpired) return RLIB_ROUND;
    if (autoscan)
        return bltf ? RLIB_ROUND : RLIB_NONE;
    /* WRAP=1：芯片新鲜 BLTF 表示已绕回原始频率。±1 格容差覆盖非网格起点/库单位
     * 截断；门位在 autoscan 之后，避免 WRAP=0 的顶格收口被起点位置挡住。 */
    uint32_t diff = curIdx > startIdx ? curIdx - startIdx : startIdx - curIdx;
    if (chipRises >= 1 && diff <= 1) return RLIB_ROUND;
    if (bltfRises >= 2) return RLIB_ROUND;
    if (bltfRises >= 1 && crossedBack &&
        (up ? curIdx >= startIdx : curIdx <= startIdx))
        return RLIB_ROUND;
    return RLIB_NONE;
}

/* ===== 拍频（BFO，仅 SSB） ===== */
#define RADIO_BFO_MAX_HZ 10000
#define RADIO_BFO_STEP_HZ 100
/* BFO 限幅（对齐 100Hz 步进） */
inline int16_t radioBfoClamp(int32_t bfoHz)
{
    if (bfoHz > RADIO_BFO_MAX_HZ) bfoHz = RADIO_BFO_MAX_HZ;
    if (bfoHz < -RADIO_BFO_MAX_HZ) bfoHz = -RADIO_BFO_MAX_HZ;
    return (int16_t)bfoHz;
}

/* ===== 刻度尺档位（下沉纯函数，方案 5.1；取代 UI 内硬编码三分支） ===== */
struct RadioScaleSpan
{
    uint32_t majorKhz, halfKhz, minorKhz, spanKhz;
};
inline RadioScaleSpan radioScaleSpan(uint8_t mod, uint8_t bandId)
{
    if (mod == MOD_FM)
        return {1000, 500, 100, 4000};               /* FM 档：主 1M/半 500k/细 100k */
    const RadioBandInfo &b = RADIO_BANDS[bandId];
    if (b.hiKhz - b.loKhz > 4000)
        return {1000, 500, 100, 4000};               /* SW 档（SW/ALL 宽段） */
    return {100, 50, 10, 400};                       /* MW 档 */
}

/* §25：频率→刻度窗口 x 像素（纯函数，native 可测）。越窗返回 -1（调用方跳过）——
 * 先过滤再减：uint32 直接减会下溢画出"幽灵点"（门户可导入任意频率） */
inline int radioScaleXOf(uint32_t freqKhz, uint32_t leftFreq, uint32_t spanKhz, int w)
{
    if (spanKhz == 0) return -1;
    if (freqKhz < leftFreq) return -1;
    if (freqKhz > leftFreq + spanKhz) return -1;
    return (int)((int64_t)(freqKhz - leftFreq) * w / (int64_t)spanKhz);
}

/* ===== §34 刻度尺波段边界 + 弹簧回弹（纯函数/常量，native 可测） ===== */

/* 刻度带有效区间（波段界向界外放宽 halfKhz 半格；全程 int64——BAND_ALL
 * lo=150k < SW 档 half=500k，uint32 相减下溢成 4.29e9 曾致整尺零绘制）。
 * f0>f1 = 窗口完全在界外（调用方零绘制，无死循环）。 */
struct RadioScaleRange
{
    int64_t f0, f1; /* 画线频率闭区间 [f0, f1] */
};
inline RadioScaleRange radioScaleRange(int64_t loKhz, int64_t hiKhz, int64_t halfKhz,
                                       int64_t leftFreq, int64_t spanKhz)
{
    int64_t lo2 = loKhz - halfKhz;
    if (lo2 < 0) lo2 = loKhz; /* lo<half（ALL 波段）：下界不放宽 */
    int64_t hi2 = hiKhz + halfKhz;
    RadioScaleRange r;
    r.f0 = leftFreq > lo2 ? leftFreq : lo2;
    r.f1 = leftFreq + spanKhz < hi2 ? leftFreq + spanKhz : hi2;
    return r;
}

/* 弹簧回弹查表（24 项×16ms=384ms；round(1000·e^(−t/140)·cos(2πt/260)·min(1,t/32))
 * Python 生成；首项=0[32ms 攻角烘入]、峰 569、谷 −407、末 |−62|≤100、
 * |极值|分窗 569>407>160>100 包络单调衰减。符号即振荡方向，乘幅值即偏移。
 * 头内 static const 表（RADIO_BW_FM 先例，每 TU 一份 48B rodata）——不放
 * RadioBands.cpp：该库设计上不依赖 lib/Radio，跨库 include 破坏独立性） */
#define RADIO_SPRING_N 24
#define RADIO_SPRING_MS 384 /* = RADIO_SPRING_N × 16ms 帧距 */
static const int16_t RADIO_SPRING_TBL[RADIO_SPRING_N] = {
    0, 413, 569, 283, 15, -200, -343, -407, -400, -337, -239, -126,
    -18, 70, 130, 159, 160, 137, 100, 55, 12, -24, -49, -62,
};

/* 弹簧偏移 kHz（纯函数）：msIn=触发后毫秒（UI 侧用 uint32 差值法先算出），
 * 出界/幅值非正返回 0；返回值带符号（负=回弹过冲半周），UI 乘方向 dir 叠加 */
inline int64_t radioSpringOfsKhz(int32_t msIn, int32_t ampKhz)
{
    if (ampKhz <= 0 || msIn < 0 || msIn >= RADIO_SPRING_MS) return 0;
    int32_t idx = msIn / 16;
    if (idx >= RADIO_SPRING_N) return 0;
    return (int64_t)ampKhz * RADIO_SPRING_TBL[idx] / 1000;
}


/* ===== 电台列表（每波段 60 台，批2 20→60 用户定案；NVS 按波段一条 blob 存储+FS 波段文件） ===== */
#define RADIO_PRESET_N 60
#if defined(__cplusplus) && __cplusplus >= 201103L
static_assert(RADIO_PRESET_N <= 127, "RADIO_PRESET_N 超 int8 presetIdx 上限（互审 C-P2-2）");
#endif

/* 台号环绕（1~n；delta 带符号） */
inline int radioPresetWrap(int idx, int delta, int n)
{
    int v = ((idx - 1 + delta) % n + n) % n;
    return v + 1;
}

/* §30.3：非空槽序列定位（纯函数，native 可测）。在按槽号升序收集的非空频率表
 * （0=空槽）中定位当前台：presetIdx（1 基，0=未选）命中取其序（绝对优先，
 * 同菜单 MI_STATION 口径）；未命中按 freqKhz 精确匹配兜底（同「电台N」反查）；
 * 都未命中返回 false。输出 *pos=1 基序号（轮转序）、*total=非空槽总数；
 * 调用方以返回值决定是否显示 */
inline bool radioPresetLocate(const uint32_t presetFreqs[RADIO_PRESET_N],
                              uint16_t presetIdx, uint32_t freqKhz,
                              int *pos, int *total)
{
    int cnt = 0, found = 0;
    for (int p = 0; p < RADIO_PRESET_N; p++)
    {
        uint32_t f = presetFreqs[p];
        if (f == 0) continue;
        cnt++; /* total 完整统计（任何分支都不得截断，native 断言覆盖） */
        if (found == 0 && presetIdx >= 1 && p + 1 == (int)presetIdx) found = cnt;
    }
    if (found == 0) /* 未按槽号命中：频率精确匹配兜底（同「电台N」反查口径） */
    {
        int seq = 0;
        for (int p = 0; p < RADIO_PRESET_N; p++)
        {
            uint32_t f = presetFreqs[p];
            if (f == 0) continue;
            seq++;
            if (f == freqKhz) { found = seq; break; } /* seq 局部计数定位，不影响 cnt */
        }
    }
    if (found == 0)
    {
        *pos = 0;
        *total = 0;
        return false;
    }
    *pos = found;
    *total = cnt;
    return true;
}

/* ===== 瀑布监控窗口（方案附录 E；纯逻辑，native 可测） =====
 * 窗口=波段网格的连续子区间（绝对索引空间）；档位按点数定（W0~W4=25/50/100/200/全段）。 */

/* 窗口区间计算：中心频率+档位点数 → [loIdx, loIdx+count)（绝对索引）。
 * 取整口径（附录 E 互审 P2-1）：startIdx = centerIdx - count/2（左偏取整）；
 * 边界截断：越出 [0, bandCount] 时平移夹紧（count>bandCount 时收缩为全段）。
 * centerKhz 非网格（门户导入预置）时 radioFreqToIndex 取 floor——窗口/竖线仍稳定。 */
inline void radioWfWindow(uint8_t bandId, uint16_t stepKhz, uint32_t centerKhz,
                          uint16_t spanPoints, uint32_t *loIdx, uint16_t *count)
{
    uint32_t bandCount = radioCandidateCount(bandId, stepKhz);
    uint16_t n = spanPoints;
    if (n > bandCount) n = (uint16_t)bandCount;
    if (n == 0) n = 1;
    uint32_t cIdx = radioFreqToIndex(bandId, stepKhz, centerKhz);
    if (cIdx >= bandCount) cIdx = bandCount - 1;
    uint32_t lo = (cIdx > n / 2) ? (cIdx - n / 2) : 0;
    if (lo + n > bandCount) lo = bandCount - n; /* 右边界夹紧（左移） */
    *loIdx = lo;
    *count = n;
}

/* 窗口内环绕推进（附录 E 互审 P0-1：绝对索引+窗口基址环绕，勿用全波段环绕公式）：
 * idx=当前绝对索引 → 下一个绝对索引（窗口内 count 点循环）。 */
inline uint32_t radioWfNextIdx(uint32_t loIdx, uint16_t count, uint32_t idx)
{
    uint32_t rel = (idx + 1 - loIdx) % count;
    return loIdx + rel;
}

/* ===== 信号曲线环形缓冲序还原（§3.1；纯逻辑，native 可测） =====
 * buf=环形缓冲（容量 N），wr=写指针（下一个写位置），count=已写点数（≤N）；
 * 按「最旧→最新」时间序还原到 out；count>cap 时只取最新 cap 点（右侧对齐，
 * 场强页窗长切换 60/30/15s 由 UI 用 cap 表达）。返回还原点数。 */
template <int N>
inline uint16_t radioSigUnwrap(const uint8_t (&buf)[N], uint16_t wr, uint16_t count,
                               uint8_t *out, uint16_t cap)
{
    if (count > N) count = N;
    if (count > cap) count = cap;
    uint16_t start = (uint16_t)((wr + (uint16_t)N - count) % N);
    for (uint16_t i = 0; i < count; i++) out[i] = buf[(start + i) % N];
    return count;
}

/* ===== ETM 扫频段合并（docs/ETM扫频恢复方案.md §4.1；纯逻辑，native 可测） =====
 * 段状态由调用方持有（无文件级隐藏状态）；fromLo 单向扫描 idx 严格递增，
 * 相邻=lastIdx+1==idx，无环绕跨段。段闭合时经 *outIdx 输出段内 max-RSSI
 * 代表点索引（频率由调用方 radioIndexToFreq 换算）。 */
#define RADIO_ETM_MAX_N 256
struct RadioEtmHit
{
    uint32_t freqKhz;
    uint8_t rssi;
    uint8_t snr;
};

/* 段合并状态机（open=有未闭合段；len=段内合格点数） */
struct RadioEtmSeg
{
    bool open;
    uint32_t lastIdx;
    uint32_t bestIdx;
    uint8_t bestRssi;
    uint8_t bestSnr;
    uint16_t len;
};

inline void radioEtmSegReset(RadioEtmSeg *s)
{
    s->open = false;
    s->lastIdx = 0;
    s->bestIdx = 0;
    s->bestRssi = 0;
    s->bestSnr = 0;
    s->len = 0;
}

/* 段合并阈值（互审 P1-6）：FM 网格步进 ≤100k 时 200k 电台带宽跨 2-4 格，
 * ≥2 点成段压邻频泄漏/脉冲噪声；FM@200k 步进单格即一台；
 * AM/SSB=1（9k 栅格单点成台，两段式复测已防瞬态——历史 G.8 P0-1）。
 * mod 取 RadioMod（MOD_FM=0，直接比字面量避免引 RadioBands.h 已在头部引入） */
inline uint8_t radioEtmMinSeg(uint8_t mod, uint16_t stepKhz)
{
    if (mod == 0 /* MOD_FM */)
        return (stepKhz != 0 && stepKhz <= 100) ? 2 : 1;
    return 1;
}

/* 未闭合段闭合输出：len≥minSeg 才产出（返回 true 且 *outIdx=代表点索引） */
inline bool radioEtmFlushSeg(RadioEtmSeg *seg, uint8_t minSeg, uint32_t *outIdx)
{
    bool wasOpen = seg->open;
    seg->open = false;
    if (!wasOpen || seg->len < minSeg) return false;
    *outIdx = seg->bestIdx;
    return true;
}

/* 点判决级：每候选点恰一次调用。首测不达标/复测失败 qualified=false（瞬态点，
 * 不参与段累积——复测值语义由调用方决定喂哪一拍）；qualified=true 时值取复测拍。
 * 相邻合格点累积成段；新点与未闭合段不相邻或失格 → 先闭合旧段（可能产出）。
 * 返回 true=本调用产出一个代表点（*outIdx）。 */
inline bool radioEtmPoint(RadioEtmSeg *seg, bool qualified, uint32_t idx,
                          uint8_t rssi, uint8_t snr, uint8_t minSeg, uint32_t *outIdx)
{
    bool emitted = false;
    if (seg->open && (!qualified || idx != seg->lastIdx + 1))
    {
        /* 段被非相邻点/失格点打断：先闭合旧段 */
        if (radioEtmFlushSeg(seg, minSeg, outIdx)) emitted = true;
    }
    if (!qualified) return emitted;
    if (seg->open && idx == seg->lastIdx + 1)
    {
        seg->len++;
        if (rssi > seg->bestRssi)
        {
            seg->bestRssi = rssi;
            seg->bestSnr = snr;
            seg->bestIdx = idx;
        }
    }
    else
    {
        seg->open = true;
        seg->len = 1;
        seg->bestRssi = rssi;
        seg->bestSnr = snr;
        seg->bestIdx = idx;
    }
    seg->lastIdx = idx;
    return emitted;
}

/* 结果表追加（cap 判满；native 可测 256 上限） */
inline bool radioEtmAppend(RadioEtmHit *tab, uint16_t *count, uint16_t cap,
                           uint32_t freqKhz, uint8_t rssi, uint8_t snr)
{
    if (*count >= cap) return false;
    tab[*count].freqKhz = freqKhz;
    tab[*count].rssi = rssi;
    tab[*count].snr = snr;
    (*count)++;
    return true;
}

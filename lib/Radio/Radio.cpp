/**
 * @file Radio.cpp
 * @brief SI4732 收音机驱动封装层实现（v19 命令协议 + 交互方案 v2.1）
 *
 * 线程模型：radioTask 独占 Wire/SI4735；UI 经命令队列（业务）/调谐槽（连转合并）/
 * pending 原子槽（页面生命周期）投递；UI 读 radio_get_status() 快照。
 * 音频状态唯一出口：applyAudioStateLocked()/applyMuteOnlyLocked()（s_pageMutex 内）。
 * v2 变更（docs/收音机交互方案v2.md）：
 *   - 20 波段表 + 调制模式（bandSwitch(band,mod) 重上电）；SSB patch 按需载入（§SSB v2）
 *   - 带宽/增益/降噪/静噪按调制模式取表、按波段 NVS 记忆（ver=2，电台列表 blob 化）
 *   - 自动搜索存台（复用分步扫描循环 + 停台去重存台，脏标记统一 flush）
 *   - 竞态防护：bandSwitch 入口收尾进行中的扫描；扫描中调谐槽丢弃
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "Radio.h"
#include "AirPlay.h" /* 音源互拦（P3） */
#include <Arduino.h>
#include <Wire.h>
#include <SI4735.h>
#include <Preferences.h>
#include <atomic>
#include <string.h>
#include "esp_heap_caps.h" /* 瀑布行环 PSRAM 分配 */
#include "Pins.h"
#include "ConfigStore.h" /* 预置真源 FS 化（docs/设备配置门户方案.md §B） */
#include "Brightness.h"   /* disp_ampmode_rt（功放 AB/D 模式影子，docs/功放AB-D模式控制方案.md v2） */
#include "esp_rom_sys.h"  /* esp_rom_delay_us（NS4160 一线脉冲 μs 级延时；临界段内不可用 vTaskDelay） */
#include <driver/gpio.h>  /* gpio_set_level（脉冲 bit-bang 直写，绕 Arduino digitalWrite 层） */
#include "VolumeMap.h"     /* 全局音量真源（方案 §3.7.1 真源闭环） */
#include "VolumeMapLogic.h"
#include "NetRadio.h" /* v2.16 出声护栏：netradio_audio_active（NetRadio.h 不依赖 Radio.h，无环） */
#include "ssb_patch.h" /* SSB patch 数据（gen_ssb_patch.py 生成，flash const） */

/* ===== 引擎与任务 ===== */
/* §36：裸读子类——currentStatus 为 protected（SI4735.h:1112），官方搜台分支要
 * READFREQ 裸值又禁用 getFrequency()（其内部 getStatus(0,1) 的 CANCEL=1 会中止在途
 * SEEK，见该函数实现处警示）。微子类公开只读口，不动库文件（免 .pio 补丁重装即失的维护债）。 */
class SI4735Ex : public SI4735
{
public:
    uint16_t readFreqRaw() const
    {
        return (uint16_t)(((uint16_t)currentStatus.resp.READFREQH << 8) |
                          currentStatus.resp.READFREQL);
    }
};

static SI4735Ex s_rx;

/* PSRAM 堆统计损坏定位（2026-11-02，-D WDAV_DIAG 才编译）：radio_init 内部逐句探针 */
#ifdef WDAV_DIAG
static void rsProbe(const char *tag)
{
    multi_heap_info_t hi;
    heap_caps_get_info(&hi, MALLOC_CAP_SPIRAM);
    bool ok = heap_caps_check_integrity_all(false);
    LOG_PRINTF("[psram] %-16s fblocks=%u largest=%u integrity=%d int=%u\n",
                  tag ? tag : "?", (unsigned)hi.free_blocks, (unsigned)hi.largest_free_block,
                  (int)ok, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}
#else
static inline void rsProbe(const char *) {}
#endif

/* 瀑布扫描时序（方案 §23.5 修订）：扫描期库内 setFrequency 尾部 30ms delay 归零——
 * 该 30ms 是为「读回频率精度」（瀑布频率自算无此需求）且与主循环节拍串联白等；
 * tune 建立等待改由 seekStep 定长付（WfTuneWait*，datasheet normal tune 典型值）。
 * FAST tune 撤销（2026-10-02 真机）：SI4732 FAST=invalidated tune，RSSI 读数失效
 * （瀑布大面积黑横纹）且行耗时反常（W0 2.2s/行，比 normal 还慢 3.5 倍）——勿再启用。
 * 出声路径（选频/搜台停台）恢复库默认，行为与原版完全一致 */
static const TickType_t RADIO_WF_TICK_MS = 2; /* 扫描步尾让出节拍（tune 等待已在步内付过）；搜台仍 30ms */
/* §17.22：FM 搜台步尾节拍 30→5ms（读取时序已移步内 STC+12 承担，原 30 系 tune 建立等待兼职；
 * AM 维持 45ms——§24 AGC/解调建立慢）。整段 FM 扫描单点 ~63ms→~38ms（约 1.7x） */
static const TickType_t RADIO_SEEK_FM_TICK_MS = 5;
/* §23.7 定版：轮询 STC（tune complete 置位）替代定长等待——每个频点真锁频完成才读，
 * 慢锁频点不再漏台。STC 后仍需 RSSI 稳定余量：17ms 定长版真机翻车证明 STC 置位≠RSSI
 * 稳定（RSSI/AGC 爬升未完，弱台读出低值）。余量 12ms 与此前 28ms 定长版读点口径一致 */
static const TickType_t WfStcTimeoutMs = 40;  /* STC 轮询上限（正常 15~20ms 置位） */
static const TickType_t WfRssiSettleMs = 12;  /* STC 后 RSSI/AGC 稳定余量 */
/* §38 S5 圈尾复评常量：榜容量/入榜下限（严格大于）/每点驻留（AM 节拍 45ms×~7 拍） */
static const uint8_t RADIO_SEEK_REVAL_N = 4;
static const int RADIO_SEEK_REVAL_FLOOR = 14;
static const TickType_t RevalSettleMs = 300;
/* §39 AM 收敛驻留：可疑频点（RSSI 过门 SNR 未过=收敛中台位指纹）同拍驻留时长——
 * AN332 无 AM RSSI/SNR 收敛规格，12ms settle 系 FM 口径外推（AM 检波收敛更慢） */
static const TickType_t SeekAmSuspectDwellMs = 50;
/* 强台黄标（§23.8 防抖定版）：RSSI≥45 直黄（强能量无需 SNR 佐证，免疫 SNR 建立抖动）；
 * 40~44 段需 SNR≥15（真台 SNR 通常 25+、噪声点 <10，15 两侧余量大）。
 * 教训：原「40 且 SNR≥20」在 SNR 建立（慢于 RSSI）边缘抖动——同一台黄绿交替、顶部滚动时偶现黄条 */
#define WF_YELLOW_RSSI 40        /* SNR 佐证段下界 */
#define WF_YELLOW_RSSI_DIRECT 45 /* 直黄段（不看 SNR） */
#define WF_YELLOW_SNR  15        /* SNR 佐证门槛 */
static void wfScanTiming(bool scanning)
{
    s_rx.setMaxDelaySetFrequency(scanning ? 0 : MAX_DELAY_AFTER_SET_FREQUENCY);
}
static TaskHandle_t s_task = NULL;
static QueueHandle_t s_cmdQueue = NULL;
static Preferences s_prefs;
static bool s_prefsOpen = false;

/* ===== SSB patch 状态镜像（方案 v2 §1.2，互审 P0-1） =====
 * patch 存芯片 RAM，任何域重上电（setFM 无条件 / setAM 跨域 / powerDown / setup 复位）
 * 都会冲掉——库无法从外部查询 lastMode，自维护镜像：
 *   s_chipMode：芯片当前上电域（FM/AM/SSB）；s_patchLoaded：patch 激活态
 *   s_ssbReady（radio_ssb_ready 对外口径）= patch 载入能力（首次成功载入后 true） */
enum ChipMode : uint8_t { CHIP_UNKNOWN = 0, CHIP_FM, CHIP_AM, CHIP_SSB };
static uint8_t s_chipMode = CHIP_UNKNOWN;
static volatile bool s_patchLoaded = false;
static volatile bool s_ssbReady = false;

static void chipMarkFM(void) { s_chipMode = CHIP_FM; s_patchLoaded = false; }
static void chipMarkAM(void)
{
    /* 库 setAM()：lastMode==AM 幂等不重上电（patch 存活）；否则 powerDown 重上电（patch 丢） */
    if (s_chipMode != CHIP_AM) s_patchLoaded = false;
    s_chipMode = CHIP_AM;
}
static void chipMarkSSB(void) { s_chipMode = CHIP_SSB; } /* setSSB() 无 powerDown，patch 保持 */
static void chipMarkReset(void) { s_chipMode = CHIP_UNKNOWN; s_patchLoaded = false; } /* powerDown/setup */

/* patch 按需载入（radio 任务上下文，方案 §1.2 D6 v2：进 SSB 才载，~0.7-1.1s）。
 * 库 loadPatch 内部 queryLibraryId→powerDown + patchPowerUp(AM+PATCH)+download，
 * 调用前置条件=芯片任意态均可（内部自建域）；载后芯片处于 AM 域 patched 态。
 * 库无失败返回值（loadPatch void，waitToSend 无响应时 0xFF 放行），失败表现为 SSB
 * 无声，归真机验收覆盖（方案 §1.5）。 */
static bool ensurePatchLoaded(void)
{
    if (s_patchLoaded) return true;
    s_rx.setI2CFastModeCustom(400000); /* 库示例惯例：载入提速（LCD16x2_ALL_IN_ONE.ino:890） */
    s_rx.loadPatch(ssb_patch_content, sizeof(ssb_patch_content), 1 /* audiobw 默认 */);
    s_rx.setI2CStandardMode(); /* 无条件收尾恢复 100kHz（互审 P2-11a；v2.1.8 API 名） */
    s_patchLoaded = true;
    s_ssbReady = true;
    s_chipMode = CHIP_AM; /* patchPowerUp=AM 域上电 */
    LOG_PRINTF("[radio] ssb patch loaded (%u bytes)\n", (unsigned)sizeof(ssb_patch_content));
    return true;
}

/* ===== 页面会话与代际（方案 4.2） ===== */
static SemaphoreHandle_t s_pageMutex = NULL;
static SemaphoreHandle_t s_slotMutex = NULL;
static std::atomic<bool> s_bgPlay{false};  /* v2.16 后台播放（§18）：离页保持出声，不关功放不掉电（运行位：内部判定专用） */
static bool s_bgPref = false;              /* §30.2：后台播放偏好镜像（=NVS bgplay 键；UI 值列/进页恢复读它；失败/接管等终态只清运行位不动它） */
static std::atomic<uint32_t> s_seekReqGen{0};
static std::atomic<uint32_t> s_seekCancelGen{0};
static std::atomic<uint32_t> s_pageGen{1};
static std::atomic<bool> s_pageActive{false};
static std::atomic<uint32_t> s_leaveReqGen{0};
static std::atomic<uint32_t> s_leaveDoneGen{0};

/* 页面生命周期 pending 槽（claim 协议） */
enum PagePend : uint8_t { PP_NONE, PP_ENTER, PP_LEAVE };
static std::atomic<PagePend> s_pagePend{PP_NONE};
static std::atomic<uint32_t> s_pendGen{0};

/* ===== 命令协议（业务命令队列） ===== */
enum RadioCmdId : uint8_t
{
    RCMD_BAND, RCMD_MOD, RCMD_SEEK, RCMD_AUTOSCAN, RCMD_VOLUME, RCMD_MUTE,
    RCMD_STEP, RCMD_BW, RCMD_GAIN, RCMD_DEN, RCMD_SQUELCH, RCMD_BFO, RCMD_SEEK_THR,
    RCMD_RING_VOL,
    RCMD_STEREO_MODE, RCMD_SEARCH_MODE, RCMD_PRESET_CLEAR, RCMD_PRESET_LOAD,
    RCMD_PRESET_RELOAD, RCMD_PRESET_RELOAD_ALL, RCMD_FM_RELOAD, RCMD_WF, RCMD_WF_SEL, RCMD_PRESET_DEL,
    RCMD_ETM, RCMD_ETM_CLEAR
};
struct RadioCmd
{
    RadioCmdId id;
    int32_t arg0;
    int32_t arg1;
    int32_t arg2;
    uint32_t pageGen;
};
#define CMD_QUEUE_LEN 8

/* ===== 调谐槽（连转合并；s_slotMutex 保护） ===== */
struct TuneSlot
{
    bool valid;
    uint8_t band;
    uint32_t freqKhz;
    uint32_t pageGen;
};
static TuneSlot s_slot = {false, 0, 0, 0};

/* ===== 双静音与音频状态（radio 任务私有） ===== */
static bool s_userMuted = false;
static bool s_tuneMuted = true;   /* 初始静音，PP_ENTER 屏障/最终段控制 */
static bool s_ampOn = false;      /* 功放当前状态（镜像 GPIO10） */
static bool s_ampHold = false;    /* 功放闸门：NetRadio 播放期接管（radio_cmd_amp_hold） */
/* 功放模式补脉冲账本（docs/功放AB-D模式控制方案.md v2 §4.2）：关断后模式不记忆
 * （NS4160 手册 p9 明文）→ 每次 IO10 拉低置失效，下次开启序列内重补一轮 */
static bool s_ampModeApplied = false;
static volatile bool s_ampPulsing = false; /* 脉冲期旗：NetRadio 轮询口 radio_amp_is_on 用 */
/* 跨模块请求（latest-wins 原子标志，不走命令队列——队列可能被音量连发等积压占满，
 * 互斥类状态请求不能容忍投递失败；-1=无新请求，0/1=请求值） */
static std::atomic<int8_t> s_ampHoldReq{-1};
static std::atomic<int8_t> s_powerReq{-1};
/* §28 广播地区请求（latest-wins 原子槽；0=无请求哨兵，合法值=RadioRegionId）：
 * 不走 RCMD 命令队列——队列有 pageGen 丢弃门与芯片未就绪滞留门两个静默窗口，
 * 设置页确认后回页即丢且无反馈（4 轮快审 P1-2） */
static std::atomic<uint8_t> s_regionReq{0};
static uint8_t s_region = RG_DEF;      /* 当前地区（0xFF=出厂默认宽表） */
static uint32_t s_clampPend = 0;       /* §28 地区 clamp FS 写失败补做位图（独立于 s_clearPend：
                                        * 其消费=整波段清空，语义错配会清合法台） */
static uint32_t s_savePend = 0;        /* §29 F4 存台 FS 写失败补做位图（RAM 较新待回写；
                                        * presetReloadFromStore 装载保护依据——置位波段不盲覆盖） */
static bool s_ampDownByBarrier = false; /* ENTER 屏障关了功放 → 下次音频恢复需拉高（withAmp） */

/* ===== 运行态（radio 任务私有） ===== */
static volatile bool s_ready = false;       /* 探测完成（setup 后置位） */
static std::atomic<bool> s_readyFlag{false};
static std::atomic<bool> s_poweredDown{false}; /* atomic 化（标题栏方案 P0-1）：radio_bg_running() 供 UI 任务读；赋值/布尔语境语法全兼容零改点 */
static std::atomic<bool> s_hardDown{false}; /* RADIO_EN(IO15) 轨已拉低（硬下电方案 §3.1）：与 s_poweredDown
                                             * 同置同清，仅复电瞬态两者可不同；独立成旗区分「轨断电」
                                             * 与「芯片软下电」两类语义（复电头只在前者为真时拉轨） */
static uint8_t s_band = BAND_VHF;
static uint8_t s_mod = MOD_FM;
static uint32_t s_freqKhz = 94500;
static uint16_t s_stepKhz = 100;
static uint8_t s_volume = 15; /* 音量 0-31（VolumeMap 收音机槽镜像：统一=gvol/独立=volr；芯片侧经 volmap_to_radio 映射，分源方案 §3.2） */
static volatile int8_t s_ringVol = -1; /* 响铃覆盖音量（-1=未覆盖；闹钟方案 §2.2.3 P1-1） */
static uint8_t s_bwIdx = 0;       /* 带宽表 idx（按调制模式取表） */
/* 增益/降噪/静噪运行态（自由值方案 §3.3；缺省=AGC 开/降噪关/静噪关，与旧档位缺省行为等价） */
static bool s_gainAgc = true;    /* true=AGC 自动；false=手动指数 s_gainVal */
static uint8_t s_gainVal = 0;    /* 手动 AGC 指数（FM 0-26 / AM·SSB 0-37，0=最大增益） */
static uint8_t s_denDb = 0;      /* 软静音最大衰减 dB（0-31，0=关） */
static uint8_t s_sqlDb = 0;      /* 软静音 SNR 门限 dB（FM 0-15 / AM·SSB 0-63，0≈不触发） */
static RadioSeekThr s_seekThr = RADIO_SEEK_THR_DEFAULT; /* 搜台停台阈值（六项优化方案 §A；NVS sk* 四键） */
static uint8_t s_seekAlgo = RADIO_SEEK_ALGO_LIB; /* §36 搜台算法偏好镜像（NVS seekalgo；UI 线程单写，
                                                  * radioTask 起扫时读它落闩锁——生效点=下一次起扫）。
                                                  * §42 出厂默认=官方（推翻 §36 D3 自研默认；SSB 恒自研不受偏好影响） */
static int16_t s_bfoHz = 0;
static uint8_t s_searchMode = SM_AUTO;
static uint8_t s_lastAmBand = BAND_MW; /* 最近 AM 波段（「模式」切回 AM 的落点，NVS lastamband） */
static bool s_forceMono = false;
static int8_t s_presetIdx = 0;
/* 内存批2 B2：预置表 BSS→PSRAM 堆（60 槽后 4.8KB+2.9KB；radio_init 首行 calloc 常驻，
 * 之后所有使用点均已过 init=无空窗）。数组指针类型保 sizeof(行) 语义——互审 B-P1-1：
 * 若退化裸指针，putBytes/memset 的 sizeof 静默变 4B（NVS 只写 4 字节/清空只清 4 字节） */
static uint32_t (*s_presets)[RADIO_PRESET_N]; /* 电台列表（kHz，0=空；uint32：FM 97400 超 16 位） */
/* 编译期硬护栏（2026-11-02 P1-3）：整行必须 = 60 槽×4B。分配只准写 sizeof(*s_presets)，
 * 写 sizeof(**s_presets) 会退化成单元素 4B（历史事故：分 80B 写 4800B 越界 4.7KB） */
static_assert(sizeof(*s_presets) == (size_t)RADIO_PRESET_N * sizeof(uint32_t),
              "presets row must be RADIO_PRESET_N * 4 bytes");
/* 预置台名缓存（仅当前波段；真源=/cfg/radio/bandN.json，门户可编辑） */
static char (*s_presetNames)[CFG_NAME_MAX + 1];
/* 频率别名（独立 freqalias 表；发布缓存+装载临时缓存双缓冲，PSRAM 120×56B×2）。
 * 读文件在临时缓存完成后短锁换指针；显示查询持 s_statusMutex。 */
static CtxFmName *s_freqAliases = NULL;
static CtxFmName *s_freqAliasTmp = NULL;
static int s_freqAliasN = 0;
static uint32_t s_freqAliasRev = 0;
static uint32_t s_freqAliasSession = 0;
static std::atomic<uint32_t> s_freqAliasReqGen{0}; /* RC 写后置位；radioTask 消费 */
static uint32_t s_freqAliasAppliedGen = 0;
static uint32_t s_freqAliasRetryMs = 0;
/* 批2：CFG_SLOTS 波段工作缓冲（PSRAM 常驻；使用域=radio_init（loopTask，先于
 * radioTask 创建）+ radioTask 单写者路径（reload/region/clamp/pend）——串行无竞态，
 * 严禁其它任务上下文引用。互审 C-P0-1：60 槽栈数组 3.3KB/份必爆 radioTask 8K 栈 */
static RadioPresetSlot *s_presetWork = NULL;
static RadioPresetSlot *presetWork(void)
{
    if (!s_presetWork)
    {
        s_presetWork = (RadioPresetSlot *)heap_caps_calloc(CFG_SLOTS, sizeof(RadioPresetSlot),
                                                           MALLOC_CAP_SPIRAM);
        if (!s_presetWork)
            s_presetWork = (RadioPresetSlot *)calloc(CFG_SLOTS, sizeof(RadioPresetSlot));
    }
    return s_presetWork;
}
static ConfigVersion s_presetVer = {};
/* FM 台名表缓存（文本导入域 /cfg/radio/fmnames.json；频率升序，二分查） */
static CtxFmName *s_fmNames = NULL; /* 批3-A #2：BSS→PSRAM（radio_init calloc；6720B） */
static int s_fmN = 0;
static bool s_seeking = false;                 /* 分步扫描进行中 */
static bool s_autoscan = false;                /* 本次扫描为自动搜索存台 */
static uint32_t s_seekToken = 0;               /* 当前扫描代际（activePageGen） */
static bool s_seekDirUp = true;
static uint32_t s_seekStartFreq = 0;
static uint32_t s_seekIdx = 0;                 /* 当前候选索引 */
static uint32_t s_seekCount = 0;               /* 候选总数 */
static uint32_t s_seekSteps = 0;               /* 已扫步数 */
static uint32_t s_blendDefault = 31;           /* FM blend 默认值（0x1105 读回） */
static bool s_blendDefaultValid = false;
static uint32_t s_lastUserTuneMs = 0;          /* NVS 防抖落盘 */
static bool s_dirtyPresets = false;            /* 电台列表脏标记（扫完/取消/离页统一 flush） */
static uint32_t s_nextLeaveRetryMs = 0;        /* NVS flush 退避 */
static uint8_t s_leaveRetryCount = 0;
static bool s_persistFailed = false;
static uint32_t s_lastQueryMs = 0;
static uint32_t s_lastRdsMs = 0;

/* ===== 信号曲线环形缓冲（方案 §3.1；写/清均在 s_statusMutex 临界区） ===== */
#define SIG_HIST_N 600                     /* 100ms/点 × 600 ≈ 60s 窗口（名义值） */
static uint8_t s_sigRssi[SIG_HIST_N];
static uint8_t s_sigSnr[SIG_HIST_N];
static uint16_t s_sigWr = 0;               /* 写指针（下一个写位置） */
static uint16_t s_sigCount = 0;            /* 已写点数（≤SIG_HIST_N；page_enter 清零） */

/* ===== 信号瀑布（扫频 RSSI 瀑布，方案附录 D/E；行环 PSRAM，init 一次性分配常驻） ===== */
static bool s_wfActive = false;            /* radioTask 私有：seekStep 分支门 */
static uint8_t *s_wfBuf = NULL;            /* 行环 [row*COLS+col]（PSRAM；NULL=功能不可用） */
static uint8_t *s_wfCur = NULL;            /* 当前行累积（304B，同块分配） */
static uint16_t s_wfWr = 0, s_wfRowsN = 0; /* 行环写位置/已积累行数（s_statusMutex 保护） */
static uint32_t s_wfRowStartMs = 0;
static uint16_t s_wfRowMs = 0;             /* 最近一行耗时（同锁） */
static uint32_t s_wfLoIdx = 0;             /* 监控窗口起点（波段绝对索引；附录 E P0-1） */
static std::atomic<bool> s_wfPause{false}; /* 选频暂停（附录 F.3；UI 经 radio_wf_paused 读） */
static uint8_t s_wfSpanIdx = 1;            /* 当前档位（W1 默认；附录 E） */
static uint32_t s_wfLoKhz = 0, s_wfHiKhz = 0, s_wfCenterKhz = 0; /* 窗口导出（s_statusMutex） */
const uint16_t RADIO_WF_SPANS[RADIO_WF_SPAN_N] = {10, 20, 50, 100}; /* 附录 F：数倍频宽口径（W4 全段已删） */

/* ===== ETM 扫频（恢复；docs/ETM扫频恢复方案.md §4.1）===== */
enum EtmState : uint8_t { ETM_IDLE = 0, ETM_SCAN, ETM_DONE, ETM_FAILED };
static bool s_etmActive = false;           /* radioTask 私有分支门（seekStep/seekFinish 分流） */
static RadioEtmSeg s_etmSeg;               /* 段合并状态机（radioTask 私有） */
static RadioEtmHit s_etmHits[RADIO_ETM_MAX_N]; /* 2048B .bss（≤16KB 合规，坑 9） */
static uint16_t s_etmCount = 0;            /* s_statusMutex 保护 */
static uint8_t s_etmBand = 0xFF;           /* 结果所属波段（0xFF=无；同锁） */
static uint16_t s_etmStepKhz = 0;          /* 结果/曲线所属步进（etmStart 快照；同锁）——
                                            * ETM 读侧映射一律用它：结果态改步进只影响下一轮扫描，
                                            * 上一轮台标/刻度网格不错位（互审 P1-3 方案 a） */
static std::atomic<uint8_t> s_etmState{ETM_IDLE}; /* atomic 读（UI 免锁态查询） */
/* 扫频 RSSI 波形缓冲（波形图数据源，2026-10-28 用户定案 PSRAM）：idx=网格点直接寻址，
 * seekStep ETM 推进拍每点写（首测值），etmStart 清零；UI 经 radio_etm_curve 整拷。
 * PSRAM 一次分配常驻 1KB（radio_init 期，失败=波形图退化进度条）。 */
#define ETM_CURVE_N RADIO_ETM_GRID_MAX      /* 覆盖全局最大网格（ALL@5k=5971 点；2026-10-29
                                             * ETM 支持ALL——旧 1024 只够 VHF@50k=881） */
static uint8_t *s_etmCurve = NULL;         /* PSRAM；NULL=不可用 */
static uint16_t s_etmCurveN = 0;           /* 已写点数（=已扫到的 idx+1；s_statusMutex） */
static void etmHitAdd(uint32_t bestIdx);  /* 实现在 s_statusMutex 声明之后 */
static void etmSetState(uint8_t st) { s_etmState.store(st); }


/* ===== 状态快照（mutex 保护） ===== */
static SemaphoreHandle_t s_statusMutex = NULL;
static RadioStatus s_status = {};

static void updateSnapshot(void);
static void tuneReleaseEnd(void); /* 扫描结束恢复（锁内代际校验，withAmp=false） */

/* ETM 唯一落表入口（互审 P1-4）：每次 radioEtmPoint/FlushSeg 返回 true 都必须经它；
 * 锁内追加（UI radio_etm_get 整表拷贝同锁，防撕裂 P1-5） */
static void etmHitAdd(uint32_t bestIdx)
{
    uint32_t freq = radioIndexToFreq(s_band, s_stepKhz, bestIdx);
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    radioEtmAppend(s_etmHits, &s_etmCount, RADIO_ETM_MAX_N, freq,
                   s_etmSeg.bestRssi, s_etmSeg.bestSnr);
    xSemaphoreGive(s_statusMutex);
}

/* 波形曲线写点（ETM 波形图，2026-10-28 用户定案）：idx=网格点寻址；首测写、复测达标
 * 覆盖（值取复测拍）；s_etmCurveN=已写点数上沿（UI 波形生长前沿）。锁内（UI 整拷） */
static void etmCurvePut(uint32_t idx, int rssi)
{
    if (!s_etmCurve || idx >= ETM_CURVE_N) return;
    int v = rssi < 0 ? 0 : (rssi > 127 ? 127 : rssi); /* 值域夹紧（sigClamp8 同口径；
                                                       * 该函数定义在文件后段不可前置引用） */
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_etmCurve[idx] = (uint8_t)v;
    if ((uint16_t)(idx + 1) > s_etmCurveN) s_etmCurveN = (uint16_t)(idx + 1);
    xSemaphoreGive(s_statusMutex);
}

static void applyMuteOnlyLocked(void); /* 前置（定义在音频状态区之后） */
/* 应用监控窗口（radioTask 上下文；首启与切档共用）：
 * 由会话中心 s_seekStartFreq（=用户听音频率，勿用扫描中的探头频率 s_freqKhz）
 * 重算窗口并覆盖网格变量；锁内导出 lo/hi/center 并清帧。 */
static void wfApplyWindowLocked(uint8_t spanIdx)
{
    /* 恢复扫描（附录 F.3/P1-1）：选频暂停中切档=先锁内回静音再清暂停
     * （同一 radioTask 上下文，返回主循环前两者生效，无出声泄漏窗口） */
    if (s_wfPause.load())
    {
        xSemaphoreTake(s_pageMutex, portMAX_DELAY);
        s_tuneMuted = true;
        applyMuteOnlyLocked();
        xSemaphoreGive(s_pageMutex);
        s_wfPause.store(false);
    }
    s_wfSpanIdx = spanIdx;
    uint16_t span = RADIO_WF_SPANS[spanIdx];
    uint32_t bandCount = radioCandidateCount(s_band, s_stepKhz);
    if (span > bandCount) span = (uint16_t)bandCount;
    /* 同窗保帧（F.6 P2-4）：档位/中心都没变（选频后原地恢复）→ 保留历史行只重开当前行 */
    bool sameWindow = (s_wfCenterKhz == s_seekStartFreq);
    uint32_t loIdx; uint16_t n;
    radioWfWindow(s_band, s_stepKhz, s_seekStartFreq, span, &loIdx, &n);
    if (sameWindow && loIdx == s_wfLoIdx && n == (uint16_t)s_seekCount) sameWindow = true;
    else sameWindow = false;
    s_wfLoIdx = loIdx;
    s_seekIdx = loIdx;        /* 从窗口头起扫（首拍推到 loIdx+1，整圈恰 n 点） */
    s_seekCount = n;
    s_seekSteps = 0;
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_wfLoKhz = loIdx * s_stepKhz + RADIO_BANDS[s_band].loKhz;
    s_wfHiKhz = (loIdx + n - 1) * s_stepKhz + RADIO_BANDS[s_band].loKhz;
    s_wfCenterKhz = s_seekStartFreq;
    if (!sameWindow)
    {
        s_wfWr = 0;           /* 换窗清帧（频率轴变了旧行无意义；同窗保留） */
        s_wfRowsN = 0;
    }
    s_status.seekTotal = (uint16_t)n;
    xSemaphoreGive(s_statusMutex);
    memset(s_wfCur, 0, RADIO_WF_COLS);
    s_wfRowStartMs = millis();
}

static void updateSnapshot(void)
{
    if (!s_statusMutex) return;
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_status.ready = s_readyFlag.load();
    s_status.powered = !s_poweredDown;
    s_status.seeking = s_seeking;
    s_status.band = s_band;
    s_status.mod = s_mod;
    s_status.freqKhz = s_freqKhz;
    s_status.stepKhz = s_stepKhz;
    s_status.muted = s_userMuted;
    s_status.volume = s_volume;
    s_status.bwIdx = s_bwIdx;
    s_status.gainAgc = s_gainAgc;
    s_status.gainVal = s_gainVal;
    s_status.denDb = s_denDb;
    s_status.squelchDb = s_sqlDb;
    s_status.seekThr[0] = s_seekThr.fmRssi;
    s_status.seekThr[1] = s_seekThr.fmSnr;
    s_status.seekThr[2] = s_seekThr.amRssi;
    s_status.seekThr[3] = s_seekThr.amSnr;
    s_status.bfoHz = s_bfoHz;
    s_status.searchMode = s_searchMode;
    s_status.forceMono = s_forceMono;
    s_status.presetIdx = s_presetIdx;
    s_status.seekDone = (uint16_t)s_seekSteps;
    s_status.seekTotal = (uint16_t)s_seekCount;
    /* §25：seekAuto/seekCompleted/autoscanFound/presetVer 由各自写入点在
     * s_statusMutex 临界区直接落快照结构体（radio_get_status 整体拷贝带出），此处不重复写 */
    xSemaphoreGive(s_statusMutex);
}

void radio_get_status(RadioStatus *out)
{
    if (!out) return;
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    *out = s_status;
    xSemaphoreGive(s_statusMutex);
}

/* 有界等待版（2026-11-17 RC 卡死战役）：超时=false 且 *out 不变，调用方用缓存值兜底 */
bool radio_get_status_t(RadioStatus *out, uint32_t timeoutMs)
{
    if (!out || !s_statusMutex) return false;
    if (xSemaphoreTake(s_statusMutex, pdMS_TO_TICKS(timeoutMs)) != pdTRUE) return false;
    *out = s_status;
    xSemaphoreGive(s_statusMutex);
    return true;
}

bool radio_ready(void) { return s_readyFlag.load(); }
bool radio_ssb_ready(void) { return s_ssbReady; }
bool radio_ssb_enabled(void) { return true; } /* patch 数据已嵌入固件（ssb_patch.c），能力恒可用 */

/* ===== IO3 外部静音窗（PIN_SYS_MUTE：高=静音/低=出声）——SI4732 上下电与功放
 * 开启瞬态的爆音抑制（2026-10-14 方案，互审 PASS-WITH-NITS 吸收版）：
 * 掉电侧点对点包裹（hold→powerDown→release 紧贴，中间不插任何代码——库 powerDown
 * 内 waitToSend 无超时，若挂死=IO3 恒高双声源全哑，残余风险真机观察项）；出声侧
 * 单一喉咙收口（applyAudioStateLocked(true) else 分支内：功放拉高+芯片解除硬静音
 * 全程被罩，出声前一刻才释放）。全部写点在 radioTask 单任务串行，窗口不嵌套；
 * 深睡链（SleepTimer enterDeepSleep）不在本机制内，其拉高幂等兼容（strapping
 * 红线=IO3 永不 pad hold）。禁改用库 setHardwareMuteByMcuPin：radioPowerUp 10ms
 * 自动拉低 mute 不满足稳定窗口径，且 cmd_power(false) 后无人调 radioPowerUp →
 * mute 长期恒高会把网收也硬件静音 */
static bool s_extMute = false;        /* radioTask 内部窗电平镜像（2s 诊断行） */
static uint8_t s_extMuteCnt = 0;      /* 窗口累计数（诊断行） */
static uint32_t s_extMuteHoldMs = 0;  /* 当前窗口起点（时长日志+泄漏守卫阈值） */
static const char *s_extMuteTag = ""; /* 在途窗口 tag（泄漏守卫定位） */
/* cast 跨任务计数窗（音频推送终极形态方案 §6.1）：CastSvc 交接序列在协议任务上下文
 * 挂窗，与 radioTask 内部窗并存——电平=两者取或（任一要求静音即静音），各自释放互不
 * 踩（cast release 不动内部窗，unmute「代释放」只收内部窗）。uint8 单字节+自旋锁护
 * 读改写（协议任务与 radioTask 双写者）。 */
static volatile uint8_t s_castMuteCnt = 0;
static portMUX_TYPE s_castMuteMux = portMUX_INITIALIZER_UNLOCKED;
/* OTA 升级静音位（附录 T；netSvc 单写 radioTask 读，单字节免锁）：升级窗分钟级，
 * 不适用 cast 计数窗的 2s/4s 泄漏守卫语义，故独立于计数窗之外 */
static volatile bool s_otaMute = false;
/* release 前附加等待（powerDown 后输出口瞬态余量；真机仍闻余波再上调，默认 0） */
static const uint32_t RADIO_IO3_RELEASE_MS = 0;

/* 波段轮盘静音方案 §2.1（docs/波段轮盘静音会话与暂停静音方案.md）：功放上电稳定窗——
 * applyAudioStateLocked(true) 内 IO3+芯片软静音双重罩下的等待，功放偏置/充电泵建立
 * 完成后才解芯片软静音（库 setAudioMute 自注不能消上电爆音，SI4735.cpp:1849 需外部
 * 静音电路=IO3 正是这道防线）。部分机型功放特性敏感=轮盘逐格切换爆音恢复侧真根因。
 * 真机校准锚点：仍闻爆音先上调（60→100/150）。已知代价：s_pageMutex 与 LVGL 线程
 * 共享（radio_cmd_page_enter/leave 也取锁），锁内延迟阻塞 UI 至多一帧，方案显式接受 */
static const uint32_t RADIO_AMP_SETTLE_MS = 60;

/* ===== 爆音定位诊断（2026-11-04 互审 Phase2；默认全零=行为与 2.23.246 一致）===== */
volatile uint32_t radio_diagCutDelayMs = 0;  /* x6：chip mute→amp off 间延迟 */
volatile uint32_t radio_diagRelDelayMs = 0;  /* x7：chip unmute→IO3 release 间延迟 */
volatile uint32_t radio_diagAmpSettleMs = 0; /* x8：功放稳定窗覆盖（0=常量） */
volatile uint8_t  radio_diagPendingGate = 0; /* x9：轮盘槽非空不出声 */
volatile uint8_t  radio_diagSuppressBand = 0;/* xA：抑制波段落地 */
void radio_diag_io3_toggle(void)
{
    digitalWrite(PIN_SYS_MUTE, digitalRead(PIN_SYS_MUTE) ? LOW : HIGH);
    LOG_PRINTF("[diag] io3=%d\n", (int)digitalRead(PIN_SYS_MUTE));
}
void radio_diag_amp_toggle(void)
{
    digitalWrite(PIN_AMP_EN, digitalRead(PIN_AMP_EN) ? LOW : HIGH);
    LOG_PRINTF("[diag] amp=%d\n", (int)digitalRead(PIN_AMP_EN));
}

/* ===== NS4160 功放 AB/D 模式补脉冲（docs/功放AB-D模式控制方案.md v2）=====
 * 协议（手册 Dec.2018 V1.0 p8/p9）：高基线上的低凹槽，1 个上升沿=AB类、连续 2 个=D类
 * （绝对模式设定）；高/低宽度均须 1~12μs（取 AMP_PULSE_US=5 正中）；低≥100μs=关断。
 * 硬实时→portMUX 临界段 bit-bang（禁调度/禁中断 ~30μs；本核无 30μs 级时限任务，
 * WiFi 栈在 core0），段内严禁 Serial（日志一律段外）。 */
static portMUX_TYPE s_ampPulseMux = portMUX_INITIALIZER_UNLOCKED;
/* 补脉冲常数（docs/功放AB-D模式控制方案.md v2 §10.5，**2026-11-05 用户真机实测定案**）：
 * 实测=芯片按"每个上升沿翻转一次"工作（开门沿即计数起点）：关断→开门后约在 AB 态，
 * 再发 1 沿→D类（实测 358kHz PWM 载波出现）、再发 2 沿→AB类（载波消失）。
 * 两态均被用户 AM 邻机/频率实测直接证实 → F(AB)=2、F(D)=1（不依赖手册"绝对设定"
 * 解读，手册"1上升沿=AB/连续2=D"须理解为"自开门沿起累计计数"的另一种叙述）。 */
static volatile uint8_t s_ampPulseAB = 2;
static volatile uint8_t s_ampPulseD = 1;

static void ampCtrlPulse(uint8_t n)
{
    if (n == 0) return;
    if (n > AMP_PULSE_N_MAX) n = AMP_PULSE_N_MAX;
    s_ampPulsing = true;
    portENTER_CRITICAL(&s_ampPulseMux);
    for (uint8_t i = 0; i < n; i++)
    {
        gpio_set_level((gpio_num_t)PIN_AMP_CTRL, 0);
        esp_rom_delay_us(AMP_PULSE_US);
        gpio_set_level((gpio_num_t)PIN_AMP_CTRL, 1);
        esp_rom_delay_us(AMP_PULSE_US);
    }
    portEXIT_CRITICAL(&s_ampPulseMux);
    s_ampPulsing = false;
}

/* 功放开启序列内的模式补脉冲。调用前提：IO10 已拉高 ≥1ms（CTRL 退出关断识别）、
 * 输入静音、芯片未解静音（三挂点均满足，方案 §4.3）。幂等：s_ampModeApplied 由每次
 * IO10 拉低置失效，同一工作期内只发一轮（轮盘逐格 bandSwitch 不重复出边沿）。
 * v3（docs/功放AB-D模式控制方案.md §11，2026-11-08）：新第三档「自动」——按声源选档
 * （FM 域→AB 类=防 D 类 PWM 干扰 SI4732 接收；5102 路径→D 类=省电）。声源=挂点上下文
 * 天然携带（§11.2 证明链：IO10 拉高点恒 {FM, FM, 5102}，换源必经拉低），无需新增状态。
 * 手动档（D/A/B）忽略 src，GPIO 序列/脉冲数/时序/日志格式与 v2 完全等价。 */
enum AmpSrc : uint8_t
{
    AMP_SRC_FM = 0,   /* SI4732 输出域（FM/AM/SW/SSB 全域）：挂点 1/2 */
    AMP_SRC_5102 = 1, /* PCM5102 域（网收/推送）：挂点 3 */
};

static void ampModeEnsure(AmpSrc src)
{
    if (s_ampModeApplied) return;
    s_ampModeApplied = true;
    uint8_t target = disp_ampmode_rt(); /* 0=D类 / 1=A/B类 / 2=自动（原子影子，radioTask 不碰 NVS） */
    if (target == 2)
    {
        /* 自动档：FM 域强制 AB（D 类 PWM 实测 358kHz 干扰 SI4732 接收）；5102 路径 D（省电） */
        uint8_t autoAb = (src == AMP_SRC_FM) ? 1 : 0;
        uint8_t n = autoAb ? s_ampPulseAB : s_ampPulseD;
        ampCtrlPulse(n);
        LOG_PRINTF("[radio] ampmode=auto(%s)->%s pulses=%u io10=%d\n",
                      src == AMP_SRC_FM ? "fm" : "5102", autoAb ? "AB" : "D",
                      (unsigned)n, (int)digitalRead(PIN_AMP_CTRL));
        return;
    }
    uint8_t n = (target == 1) ? s_ampPulseAB : s_ampPulseD;
    ampCtrlPulse(n);
    LOG_PRINTF("[radio] ampmode=%s pulses=%u io10=%d\n", target ? "AB" : "D", /* 手动档日志=v2 原格式 */
                  (unsigned)n, (int)digitalRead(PIN_AMP_CTRL));
}

bool radio_amp_is_on(void)
{
    /* NetRadio「等功放交还」轮询专用（互审 P1-3）：补脉冲的 5μs 低电平不得被
     * 5ms 采样误判成"已交还"（否则在功放实际开着时翻 IO14/挂 IO3=爆音 flake） */
    return s_ampOn || s_ampPulsing;
}

void radio_diag_amp_pulses(uint8_t n)
{
    /* a<N>：E5 定标（方案 §3.3）——强制关断(2ms≥TOFF)→开门→250ms 稳定→发 n 脉冲。
     * 直接驱 IO10 不过 s_ampOn 账本：诊断期收音机页须空闲（x 系同纪律），
     * 测后重进收音机页/重启恢复账本。判模式=AM 邻机 450kHz 哨叫/电流/温升 */
    if (n > AMP_PULSE_N_MAX) n = AMP_PULSE_N_MAX;
    digitalWrite(PIN_AMP_CTRL, LOW);
    vTaskDelay(pdMS_TO_TICKS(2));
    digitalWrite(PIN_AMP_CTRL, HIGH);
    vTaskDelay(pdMS_TO_TICKS(250));
    ampCtrlPulse(n);
    LOG_PRINTF("[DIAG] amp open + %u pulses -> io10=%d (AB_const=%u D_const=%u)\n",
                  (unsigned)n, (int)digitalRead(PIN_AMP_CTRL),
                  (unsigned)s_ampPulseAB, (unsigned)s_ampPulseD);
}
void radio_diag_chipmute_toggle(void)
{
    static bool m = false;
    m = !m;
    if (!s_poweredDown) s_rx.setAudioMute(m);
    LOG_PRINTF("[diag] chipmute=%d\n", (int)m);
}
void radio_diag_band(uint8_t band) { radio_cmd_band(band); }
bool radio_diag_wheel_pending(void); /* x9 判据：轮盘槽非空（定义在槽区 :s_wheelBandReq 之后） */

/* 电平重算（唯一写 GPIO 口）：内部窗与 cast 计数窗取或 */
static void extMuteApplyLevel(void)
{
    digitalWrite(PIN_SYS_MUTE, (s_extMute || s_castMuteCnt != 0 || s_otaMute) ? HIGH : LOW);
}

static void extMuteHold(const char *tag)
{
    if (s_extMute) return; /* 已在窗内：幂等（bandSwitch 头 hold → 尾部 unmute 收口代释放） */
    s_extMute = true;
    s_extMuteTag = tag;
    s_extMuteHoldMs = millis();
    extMuteApplyLevel();
    LOG_PRINTF("[radio] extMute on %s\n", tag);
}

static void extMuteRelease(const char *tag)
{
    if (!s_extMute) return; /* 无在途窗口：幂等（fail 分支重复 release / PP_ENTER 独立收口） */
    if (RADIO_IO3_RELEASE_MS) vTaskDelay(pdMS_TO_TICKS(RADIO_IO3_RELEASE_MS));
    s_extMute = false;
    s_extMuteCnt++;
    extMuteApplyLevel(); /* cast 计数窗在挂时电平保持高（交接期静音不被内部窗收口撤掉） */
    LOG_PRINTF("[radio] extMute off %s %lums\n", tag,
                  (unsigned long)(millis() - s_extMuteHoldMs));
}

/* ===== cast 交接静音窗（音频推送终极形态方案 §6.1；跨任务公开接口） =====
 * 需求④原义=IO3 硬件静音：CastSvc take 序列先挂窗（切源前静音）、release 序列/
 * 2s 超时兜底收窗（「不管成败都关静音」）。计数式支持嵌套（AirPlay/DLNA 路径先后
 * 挂窗）；泄漏防线=CastSvc 2s 兜底为主，radioTask 4s 守卫再兜（主循环 leak 分支）。 */
void radio_extmute_hold(const char *tag)
{
    portENTER_CRITICAL(&s_castMuteMux);
    if (s_castMuteCnt < 255)
        s_castMuteCnt++;
    portEXIT_CRITICAL(&s_castMuteMux);
    extMuteApplyLevel();
    LOG_PRINTF("[radio] castMute on %s cnt=%u\n", tag, (unsigned)s_castMuteCnt);
}

void radio_extmute_release(const char *tag)
{
    portENTER_CRITICAL(&s_castMuteMux);
    if (s_castMuteCnt > 0)
        s_castMuteCnt--;
    portEXIT_CRITICAL(&s_castMuteMux);
    extMuteApplyLevel();
    LOG_PRINTF("[radio] castMute off %s cnt=%u\n", tag, (unsigned)s_castMuteCnt);
}

/* 强制清零（互审 P1-3）：交接超时兜底/双 take 交错收口用——任何残留计数一次清，
 * 防「castAp 挂着被 castDl 覆盖无人收」的 4s 全哑窗（4s 守卫是最后闸，不是常规路径） */
void radio_extmute_force_clear(const char *tag)
{
    portENTER_CRITICAL(&s_castMuteMux);
    s_castMuteCnt = 0;
    portEXIT_CRITICAL(&s_castMuteMux);
    extMuteApplyLevel();
    LOG_PRINTF("[radio] castMute CLEAR %s\n", tag);
}

uint8_t radio_extmute_cast_cnt(void) { return s_castMuteCnt; } /* 诊断视图读数 */

/* 全项目 IO3 拉低统一谓词（互审 P2）：内部窗（radioTask extMute）||cast 计数窗||OTA 位——
 * NetRadio 停播链/SleepTimer 回退路径拉 LOW 前必查，防破掉他人静音窗 */
bool radio_extmute_mute_held(void)
{
    return s_extMute || s_castMuteCnt != 0 || s_otaMute;
}

/* ===== OTA 升级静音位（docs/OTA与心跳上报方案.md 附录 T，2026-10-26） =====
 * 升级窗可达分钟级，cast 计数窗的 2s/4s 泄漏守卫语义不适用（互审 P0-2）——独立布尔
 * 位参与电平取或，不受任何泄漏守卫与 force_clear 影响。netSvc 单写，radioTask 读。 */
bool radio_ota_begin(void)
{
    s_otaMute = true;
    extMuteApplyLevel();
    bool pageAct = s_pageActive.load();
    if (!pageAct)
        radio_cmd_power(false); /* 页非活跃才下电：走既有命令链（radioTask 消费，
                                 * pageActive 守卫在消费侧复核）。页活跃只静音不下电——
                                 * 强下电+复电门会造「死芯片 I2C」新暴露面（互审 P0-3
                                 * 修订：FM 无 ESP32 侧内存可腾，静音即达成「停播」） */
    LOG_PRINTF("[radio] ota begin mute=1 pageActive=%d\n", (int)pageAct);
    return !pageAct; /* true=已发起下电，调用方可等 radio_powered()==false */
}

void radio_ota_end(void)
{
    s_otaMute = false;
    extMuteApplyLevel();
    LOG_PRINTLN("[radio] ota end mute=0（已下电的 FM 不自动复电，进页自恢复）");
}

/* ===== 音频状态应用（s_pageMutex 内调用；例外=applyCrossModuleRequests 接管臂与
 * PP_LEAVE 的 s_ampHold 保持直写——与 radioTask 消费同任务串行，无锁安全） ===== */
static void applyAudioStateLocked(bool ampOn)
{
    if (!ampOn)
    {
        /* v9.1 顺序反转（2026-11-05）：芯片软静音先行——原序「先 IO10 LOW 后芯片
         * 静音」在活信号播放中关功放=切断活信号方向边沿咔哒（x2 实验：IO10 翻转
         * 响 3 声=切断活信号方向；正常退出 FM 页走本分支却无人报爆音的历史空白
         * =顺序问题的直接反证）。静音先行后 IO10 关闭时输入已灭=边沿无声（v7
         * 轮盘同原理已验收）。掉电态不发芯片 I2C（直接关功放，芯片已死无信号） */
        if (!s_poweredDown) s_rx.setAudioMute(true);
        digitalWrite(PIN_AMP_EN, LOW);
        s_ampOn = false;
        s_ampModeApplied = false;
    }
    else
    {
        /* v10 出声序重排（2026-11-05，用户现象"切回收音机就爆音"直击点）：原序
         * 「IO10 HIGH 开功放 → … → extMuteRelease（IO3 拉低）」= IO3 拉低边沿发生
         * 在功放开态=咔哒（x1 实验：IO3 边沿自身响）。重排后与 v7 bandSwitch 镜像：
         *   extMuteHold（IO3 高，幂等）
         *   芯片软静音保持
         *   【IO3 释放提前——功放还关着=拉低边沿被物理隔绝】
         *   IO10 HIGH（开功放；输入=芯片静音态=无活信号）
         *   稳定窗 → chip 解静音=出声（数字解静音无边沿，x3 实验）
         * 5 处调用点（PP_ENTER 回页/收藏跳转/搜台收尾/bgGate/bandSwitch 旧路径）全受益 */
        extMuteHold("unmute");
        s_rx.setAudioMute(true);
        extMuteRelease("unmute"); /* ★ IO3 提前释放（功放关期=隔绝；cast 计数窗在挂时
                                   * release 只清本侧账，电平仍被取或保持） */
        if (!s_ampOn)
        {
            digitalWrite(PIN_AMP_EN, HIGH);
            s_ampOn = true;
            /* 功放上电稳定窗：输入=芯片静音态+无活信号；解静音后本就无声时跳过
             * （跳过时也留 2ms——CTRL 退出关断识别 ≥1ms 是补脉冲前提，方案 §4.2） */
            if (!(s_userMuted || s_tuneMuted))
                vTaskDelay(pdMS_TO_TICKS(radio_diagAmpSettleMs ? radio_diagAmpSettleMs
                                                               : RADIO_AMP_SETTLE_MS));
            else
                vTaskDelay(pdMS_TO_TICKS(2));
            ampModeEnsure(AMP_SRC_FM); /* NS4160 模式补脉冲：解静音前/输入静音期（方案 §4.3 挂点1；SI4732 域） */
        }
        s_rx.setAudioMute(s_userMuted || s_tuneMuted); /* 解芯片静音=出声 */
        if (radio_diagRelDelayMs)
            vTaskDelay(pdMS_TO_TICKS(radio_diagRelDelayMs));
    }
}

static void applyMuteOnlyLocked(void)
{
    if (!s_poweredDown) s_rx.setAudioMute(s_userMuted || s_tuneMuted);
}

/* ===== NVS v2（namespace "radio"；方案 5.1：每波段独立记忆 + 电台列表 blob） =====
 * 全局：mono / band / srchmode / lastamband（vol 已退役：音量真源在 VolumeMap，互审 P3）
 * 每波段 b：f{b} 频率 / s{b} 步进 / w{b} 带宽 / o{b} 拍频 / pre{b} 电台 blob（20×4B）；
 *           g2{b} 增益 / d2{b} 降噪 / q2{b} 静噪（自由值方案 §3.2 新键，原芯片值；
 *           旧 g/d/q{b} 表下标键冻结保留作一次性懒迁移源，永不回写） */
static void nvsLoadBandParams(uint8_t band)
{
    const RadioBandInfo &bi = RADIO_BANDS[band];
    char key[12];
    snprintf(key, sizeof(key), "f%d", (int)band);
    uint32_t f = s_prefsOpen ? s_prefs.getULong(key, bi.defaultKhz) : bi.defaultKhz;
    snprintf(key, sizeof(key), "s%d", (int)band);
    uint16_t st = s_prefsOpen ? s_prefs.getUShort(key, bi.stepKhz) : bi.stepKhz;
    bool stepOk = false;
    for (int i = 0; i < radioStepCount(bi); i++)
        if (bi.steps[i] == st) stepOk = true;
    if (!stepOk) st = bi.stepKhz;

    snprintf(key, sizeof(key), "w%d", (int)band);
    uint8_t w = s_prefsOpen ? s_prefs.getUChar(key, 0) : 0;
    /* 增益/降噪/静噪（自由值方案 §3.2）：新键 g2/d2/q2{b} 承载原芯片值。
     * 键不存在（全新/未迁移）→ 懒迁移：读冻结旧键 g/d/q{b} 跑 radio*Mig() 写新键——
     * isKey 判据天然幂等（新值落在旧表宽重叠段也不会二次映射），旧键永不回写（回滚双向安全）。
     * 缺省：g=255(AGC 开，等价旧档 0 行为)/d=0/q=0（关）——禁用 0 当增益缺省（0=手动最大增益）。 */
    uint8_t g = RADIO_GAIN_AGC, d = 0, q = 0;
    if (s_prefsOpen)
    {
        snprintf(key, sizeof(key), "g2%d", (int)band);
        if (s_prefs.isKey(key))
            g = s_prefs.getUChar(key, RADIO_GAIN_AGC);
        else
        {
            snprintf(key, sizeof(key), "g%d", (int)band);
            g = radioGainMig(s_prefs.getUChar(key, 0));
            snprintf(key, sizeof(key), "g2%d", (int)band);
            s_prefs.putUChar(key, g);
        }
        snprintf(key, sizeof(key), "d2%d", (int)band);
        if (s_prefs.isKey(key))
            d = s_prefs.getUChar(key, 0);
        else
        {
            snprintf(key, sizeof(key), "d%d", (int)band);
            d = radioDenMig(s_prefs.getUChar(key, 0));
            snprintf(key, sizeof(key), "d2%d", (int)band);
            s_prefs.putUChar(key, d);
        }
        snprintf(key, sizeof(key), "q2%d", (int)band);
        if (s_prefs.isKey(key))
            q = s_prefs.getUChar(key, 0);
        else
        {
            snprintf(key, sizeof(key), "q%d", (int)band);
            q = radioSqlMig(s_prefs.getUChar(key, 0));
            snprintf(key, sizeof(key), "q2%d", (int)band);
            s_prefs.putUChar(key, q);
        }
    }
    snprintf(key, sizeof(key), "o%d", (int)band);
    uint16_t o = s_prefsOpen ? s_prefs.getUShort(key, 0) : 0;

    /* 写回运行态（bandSwitch 场景仅写该波段参数时由调用方区分）。
     * §28：频率先直比越界判定（地区切换后 NVS 记忆频率可能越新界→落 defaultKhz；
     * 界内保持 alignDown 网格吸附——界内非网格值来自门户导入预置留存） */
    if (!radioBandFreqIn(band, f))
        f = bi.defaultKhz;
    s_freqKhz = radioAlignDown(band, st, f);
    s_stepKhz = st;
    if (w > 6) w = 0;
    s_bwIdx = w;
    /* 域夹紧（自由值方案 §3.2/§3.5）：单点真源 radioGainClamp 族——
     * 按本波段 baseMod 取上限（每波段键天然分域，无跨域漂移）；255=AGC 哨兵直通（互审 P1-2） */
    g = radioGainClamp(bi.baseMod, g);
    s_gainAgc = (g == RADIO_GAIN_AGC);
    s_gainVal = s_gainAgc ? 0 : g;
    s_denDb = radioDenClamp(d);
    s_sqlDb = radioSqlClamp(bi.baseMod, q);
    s_bfoHz = radioBfoClamp((int16_t)o);
}

/* FM 台名表重载（任务上下文；文本导入后 RELOAD 生效）。
 * 批3-A #2（互审 P1-4）：①读侧直接落 s_fmNames（原 tmp[CTX_FM_MAX] 栈副本 6.7KB=
 * radioTask 8K 栈的 82%，fmNamesReload 实测栈帧 0x1a70；失败时 s_fmN=0 不污染旧表）；
 * ②分配失败判空防 NULL 写（门户导入触发链 WifiProv→RCMD 可开机后到达） */
static void fmNamesReload(void)
{
    if (!s_fmNames)
    {
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        s_fmN = 0;
        xSemaphoreGive(s_statusMutex);
        return;
    }
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    int n = 0;
    uint32_t rev = 0;
    if (configGetFmNames(s_fmNames, CTX_FM_MAX, &n, &rev))
        s_fmN = n;
    else if (s_fmN)
        s_fmN = 0;
    xSemaphoreGive(s_statusMutex);
    LOG_PRINTF("[radio] FM 台名表：%d 条（导入域）hwm=%u\n", s_fmN,
                  (unsigned)uxTaskGetStackHighWaterMark(NULL));
}

/* 频率别名表重载：先在临时缓存完整读/校验（不持 s_statusMutex 做 flash IO），
 * 成功再短锁换指针发布；失败保留旧缓存由调用方退避重试。 */
static bool freqAliasesReload(void)
{
    if (!s_freqAliases || !s_freqAliasTmp)
        return false;
    int n = 0;
    uint32_t rev = 0;
    if (!configGetFreqAliases(s_freqAliasTmp, CTX_ALIAS_MAX, &n, &rev))
    {
        LOG_PRINTLN("[radio] freqalias reload fail (keep old cache)");
        return false;
    }
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    CtxFmName *old = s_freqAliases;
    s_freqAliases = s_freqAliasTmp;
    s_freqAliasTmp = old;
    s_freqAliasN = n;
    s_freqAliasRev = rev;
    s_freqAliasSession = configFreqAliasSession();
    xSemaphoreGive(s_statusMutex);
    LOG_PRINTF("[radio] freqalias %d 条 rev=%lu session=%lu\n", n,
                  (unsigned long)rev, (unsigned long)s_freqAliasSession);
    return true;
}

/* radioTask 主循环消费别名刷新代际；失败 1s 退避，新写入使 gen 继续增大。 */
static void consumeFreqAliasReload(uint32_t now)
{
    uint32_t want = s_freqAliasReqGen.load(std::memory_order_acquire);
    if (want == s_freqAliasAppliedGen)
        return;
    if (s_freqAliasRetryMs != 0 && (int32_t)(now - s_freqAliasRetryMs) < 0)
        return;
    if (freqAliasesReload())
    {
        s_freqAliasAppliedGen = want;
        s_freqAliasRetryMs = 0;
    }
    else
        s_freqAliasRetryMs = now + 1000;
}

/* §28 clamp 补做位图持久化（定义在 pending 区；presetReloadFromStore 前向使用） */
static void prefLoadClampPend(void);
static void prefSaveClampPend(void);
/* §29 F4 savePend 位图持久化（同上；nvsLoad 装载须先于 presetReloadFromStore——
 * 装载保护查 s_savePend，互审 P1-6 时序要求） */
static void prefLoadSavePend(void);
static void prefSaveSavePend(void);

/* 从 ConfigStore 重载波段预置（频率到 s_presets + 名称缓存；FS 真源）。
 * §29 F4 装载保护：savePend 置位波段（本机写失败、RAM 较新）不盲覆盖——FS 与 RAM
 * 一致（补做已落盘）则清位照常装载，不一致保留 RAM 交 presetPendRetry 回写；
 * forceAdopt=true 仅门户整表提交 reload 使用（权威端采纳 FS 并撤销本机回写意图）。 */
static void presetReloadFromStore(uint8_t band, bool forceAdopt)
{
    if (band >= CFG_BAND_MAX)
        return;
    RadioPresetSlot *slots = presetWork(); /* 批2：栈数组→模块级 PSRAM 工作缓冲（互审 C-P0-1） */
    if (!slots)
    {
        LOG_PRINTLN("[radio] preset load skip: work buf oom");
        return;
    }
    uint32_t rev = 0;
    int ramN = 0;
    for (int i = 0; i < RADIO_PRESET_N; i++)
        if (s_presets[band][i] != 0)
            ramN++;
    if (!configGetRadioBand(band, slots, &rev))
    {
        /* 无文件/坏文件：RAM 原样保留（现状语义；broken 门户侧另行提示） */
        LOG_PRINTF("[radio] preset load band=%u fs=none ram=%d\n", band, ramN);
        return;
    }
    int fsN = 0;
    for (int i = 0; i < CFG_SLOTS; i++)
        if (slots[i].freqKhz != 0)
            fsN++;
    if (s_savePend & (1u << band))
    {
        bool same = true;
        for (int i = 0; i < RADIO_PRESET_N; i++)
            if (s_presets[band][i] != slots[i].freqKhz) { same = false; break; }
        if (!forceAdopt && !same)
        {
            /* 本机写失败过（RAM 较新）：不盲覆盖（防 FS 空表/旧表吃掉刚搜的台） */
            LOG_PRINTF("[radio] preset load band=%u fs=%d ram=%d (savepend: RAM kept)\n",
                          band, fsN, ramN);
            return;
        }
        s_savePend &= ~(1u << band); /* 补做已落盘（FS==RAM）或门户权威采纳：清位 */
        prefSaveSavePend();
    }
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    bool changed = false;
    for (int i = 0; i < RADIO_PRESET_N; i++)
    {
        /* §28：装载对称 clamp（直比 lo/hi）——防门户/历史数据带越界台进 RAM
         * （切地区后 FS 可能仍存旧地区台；不在此清则点选即 tune 出界频率） */
        if (slots[i].freqKhz != 0 && !radioBandFreqIn(band, slots[i].freqKhz))
        {
            slots[i].freqKhz = 0;
            slots[i].name[0] = 0;
            changed = true;
        }
        s_presets[band][i] = slots[i].freqKhz;
        /* s_presetNames 只有当前波段一份：门户/RC 批量 reload 非当前波段时绝不能
         * 用它覆写，否则切波段前名字串段（2026-11-20 互审 P1）。 */
        if (band == s_band)
            snprintf(s_presetNames[i], sizeof(s_presetNames[0]), "%s", slots[i].name);
    }
    if (band == s_band)
        s_presetVer = configNetVersion();
    if (changed)
    {
        s_dirtyPresets = true;
        if (band == s_band)
            s_status.presetVer++;
    }
    xSemaphoreGive(s_statusMutex);
    if (changed)
    {
        ConfigResult cr = configSetRadioBand(band, slots, rev); /* 清后的表写穿回 FS */
        if (!cr.ok)
        {
            s_clampPend |= (1u << band);
            prefSaveClampPend();
            LOG_PRINTF("[radio] reload clamp FS FAIL band=%u code=%d (clamppend)\n",
                          band, cr.code);
        }
    }
    LOG_PRINTF("[radio] preset load band=%u fs=%d ram=%d adopted\n", band, fsN, ramN);
}

/* NVS→FS 一次性幂等迁移（七轮 P0-6）：NVS "radio"/mig 标志；全部波段文件就绪才置位。
 * 2026-10-04 修复：原实现从未被调用（死代码）且 mig 无条件置位=半途失败永不重试——
 * 现接入 init 链，全部写成功才置位，失败波段下次开机重试（已就绪波段幂等跳过） */
static void presetMigrateFromNvs(void)
{
    uint8_t mig = 0;
    if (s_prefsOpen)
        mig = s_prefs.getUChar("mig", 0);
    if (mig == 1)
        return;
    int pending = 0, failed = 0;
    for (uint8_t b = 0; b < CFG_BAND_MAX; b++)
    {
        RadioPresetSlot *slots = presetWork(); /* 批2：单工作缓冲两用（先探 FS 再装 NVS 内容，
                                                * 探测值随后被 in 覆盖——互审 C-P0-1） */
        if (!slots)
        {
            failed++;
            continue;
        }
        uint32_t rev = 0;
        if (configGetRadioBand(b, slots, &rev) && rev != 0)
            continue; /* 已有 FS 文件（幂等跳过） */
        for (int i = 0; i < CFG_SLOTS; i++)
        {
            slots[i].freqKhz = (i < RADIO_PRESET_N) ? s_presets[b][i] : 0;
            slots[i].name[0] = 0;
        }
        if (!configSetRadioBand(b, slots, 0).ok) /* 不存在→创建 rev=1 */
            failed++;
        pending++;
    }
    (void)pending;
    if (failed == 0 && s_prefsOpen)
        s_prefs.putUChar("mig", 1);
    LOG_PRINTF("[radio] 预置 NVS→FS 迁移：%s（失败 %d 段）\n",
                  failed == 0 ? "完成" : "部分失败", failed);
}

static void nvsLoad(void)
{
    /* 音量真源在 VolumeMap（0-31）；旧 radio/vol 键退役不读（迁移在 volmap_init，
     * 先于本模块 init）。置于 ver 门之前：全新/版本迁移路径也要拿到真源值 */
    s_volume = volmap_get_radio(); /* 分源模式：取收音机槽（统一模式=gvol，分源方案 §3.2） */
    if (!s_prefsOpen) return;
    if (s_prefs.getUChar("ver", 0) != 2)
    {
        /* 首次/版本不符：保留静态初始化默认值，标记版本（v1 旧键作废） */
        s_prefs.putUChar("ver", 2);
        return;
    }
    rsProbe("n1_verg");
    s_forceMono = s_prefs.getBool("mono", false);
    rsProbe("n2_mono");
    /* v3.1 一次性迁移（bfix）：跳过一次"上次波段"恢复，回 VHF 默认——历史存档由
     * 旧版 nvsLoad 恢复波段不带调制模式造成 MW 波段+FM 模式混态（真机 0.89 MHz
     * 根因）；此后照常记忆上次波段。 */
    bool bandFix = (s_prefs.getUChar("bfix", 0) == 0);
    if (bandFix)
        s_prefs.putUChar("bfix", 1);
    uint8_t lastBand = s_prefs.getUChar("band", BAND_VHF);
    if (!bandFix && lastBand < BAND_COUNT) s_band = lastBand;
    /* 恢复波段必须同步基础调制模式：s_mod 静态缺省 MOD_FM，AM 波段不纠正会把
     * 890kHz 按 MHz 拆位显示"0.89"且芯片被按 FM 配置（RadioUI/RadioLogic 双错） */
    s_mod = RADIO_BANDS[s_band].baseMod;
    uint8_t sm = s_prefs.getUChar("srchmode", SM_AUTO);
    if (sm < SM_COUNT) s_searchMode = sm;
    /* 搜台阈值四键（六项优化 §A；§17.22 用户拍板调默认 FM 10/5、AM 10/3）：
     * 装载夹紧堵 NVS 脏值 128-255（第三层防护）；存量迁移——值==旧出厂默认
     * (14/6/14/4) 视为未自定义 → 换新默认（自定义保留；写回随下次 nvsFlushNow） */
    {
        static const RadioSeekThr THR_OLD_DEF = {14, 6, 14, 4}; /* §17.22 迁移锚点=六项优化出厂默认 */
        s_seekThr.fmRssi = radioSeekThrClamp(s_prefs.getUChar("skrfm", RADIO_SEEK_THR_DEFAULT.fmRssi));
        s_seekThr.fmSnr = radioSeekThrClamp(s_prefs.getUChar("sksfm", RADIO_SEEK_THR_DEFAULT.fmSnr));
        s_seekThr.amRssi = radioSeekThrClamp(s_prefs.getUChar("skram", RADIO_SEEK_THR_DEFAULT.amRssi));
        s_seekThr.amSnr = radioSeekThrClamp(s_prefs.getUChar("skas", RADIO_SEEK_THR_DEFAULT.amSnr));
        if (s_seekThr.fmRssi == THR_OLD_DEF.fmRssi) s_seekThr.fmRssi = RADIO_SEEK_THR_DEFAULT.fmRssi;
        if (s_seekThr.fmSnr == THR_OLD_DEF.fmSnr) s_seekThr.fmSnr = RADIO_SEEK_THR_DEFAULT.fmSnr;
        if (s_seekThr.amRssi == THR_OLD_DEF.amRssi) s_seekThr.amRssi = RADIO_SEEK_THR_DEFAULT.amRssi;
        if (s_seekThr.amSnr == THR_OLD_DEF.amSnr) s_seekThr.amSnr = RADIO_SEEK_THR_DEFAULT.amSnr;
    }
    /* §36 搜台算法偏好（§42 出厂默认=官方 LIB，推翻 D3；仅 1 视官方，
     * 0 与越界脏值皆自研[脏值不可达：唯一写点写 0/1]；SSB 域由
     * radioSeekAlgoEffective 恒钳自研不受此偏好影响） */
    {
        uint8_t sa = s_prefs.getUChar("seekalgo", RADIO_SEEK_ALGO_LIB);
        s_seekAlgo = (sa == RADIO_SEEK_ALGO_LIB) ? RADIO_SEEK_ALGO_LIB : RADIO_SEEK_ALGO_CUSTOM;
    }
    uint8_t lam = s_prefs.getUChar("lastamband", BAND_MW);
    if (lam < BAND_COUNT && RADIO_BANDS[lam].baseMod == MOD_AM) s_lastAmBand = lam;

    /* §28 广播地区：region 键读取+应用必须在波段参数/预置装载之前（clamp 用新表）；
     * 非法值回落出厂默认宽表（0xFF=现行为，升级零变化） */
    uint8_t rg = s_prefs.getUChar("region", (uint8_t)RG_DEF);
    if (rg != (uint8_t)RG_DEF && (rg < RG_CN || rg >= RG_ID_MAX))
        rg = (uint8_t)RG_DEF;
    if (rg != (uint8_t)RG_DEF)
        radioRegionApply(rg);
    else
        radioRegionReset();
    s_region = rg;

    /* 当前波段参数 + 各波段电台列表 blob */
    rsProbe("n3_region");
    nvsLoadBandParams(s_band);
    rsProbe("n4_bandparams");
    for (int b = 0; b < BAND_COUNT; b++)
    {
        char pk[12];
        snprintf(pk, sizeof(pk), "pre%d", b);
        uint32_t buf[RADIO_PRESET_N] = {0};
        size_t got = 0;
        if (s_prefsOpen)
        {
            got = s_prefs.getBytes(pk, buf, sizeof(buf));
            /* 批2（互审 C-P0-4）：NVS 旧 blob 兼容——20 槽时代 blob=80B，严格
             * `got != sizeof(buf)` 判废会整表清零（BAND_ALL 波段只存 NVS=升级即丢台）。
             * 旧尺寸→前 20 槽保留后 40 补零（buf 零初始化+只读 got/4 槽）；其余尺寸仍判废 */
            if (got != sizeof(buf) && got != (size_t)20 * sizeof(uint32_t))
                memset(buf, 0, sizeof(buf));
            if (got == (size_t)20 * sizeof(uint32_t))
                LOG_PRINTF("[radio] pre%d legacy 20-slot blob adopted (20 kept)\n", b);
        }
        for (int p = 0; p < RADIO_PRESET_N; p++)
        {
            uint32_t pf = buf[p];
            /* §28：越界判定改直比（原 alignDown 后判界=吸附死检查，97.1 会吸成
             * 95.0 静默变台；口径与 radioBandFreqIn 统一）。NVS 值均为本机所存
             * （网格上），界内原样保留 */
            if (pf != 0 && !radioBandFreqIn((uint8_t)b, pf))
                pf = 0;
            s_presets[b][p] = pf;
        }
#ifdef WDAV_DIAG
        LOG_PRINTF("[psram] band b=%d got=%u ptr=%p\n", b, (unsigned)got, (void *)s_presets[b]);
#endif
        rsProbe("band_loop");
    }
    rsProbe("n5_bandloop");
    /* §29 F4：savePend 装载（须先于 init 链的 presetReloadFromStore——装载保护查位） */
    prefLoadSavePend();
    rsProbe("n6_savepend");
}

/* "全部删除"FS 写失败的补做位图（附录 K）：RAM 位图 + NVS 持久化（掉电/重启后启动补做）。
 * §29 F3：补做消费已从 wprov 收敛到 radioTask（presetPendRetry）——原 wprov 轮询接口
 * radio_preset_pending_bands/clear 退役删除（跨任务快照竞态+动作零日志根除） */
static uint32_t s_clearPend = 0;

static void prefLoadClearPend(void)
{
    if (!s_prefsOpen) return;
    s_clearPend = s_prefs.getULong("clrpend", 0);
}

static void prefSaveClearPend(void)
{
    if (!s_prefsOpen) return;
    s_prefs.putULong("clrpend", s_clearPend);
}

/* §29 F4 存台 FS 写失败补做位图：bit N = 波段 N 的 RAM 表较 FS 新（待回写） */
static void prefLoadSavePend(void)
{
    if (!s_prefsOpen) return;
    s_savePend = s_prefs.getULong("savepend", 0);
}

static void prefSaveSavePend(void)
{
    if (!s_prefsOpen) return;
    s_prefs.putULong("savepend", s_savePend); /* 清位也落盘（防重启复活，clmpend 同款） */
}

/* ===== §28 地区 clamp FS 写失败补做位图（独立于 clearPend——其消费=整波段
 * 清空，语义错配会清合法台；4 轮快审 P0-2） ===== */
static void prefLoadClampPend(void)
{
    if (!s_prefsOpen) return;
    s_clampPend = s_prefs.getULong("clmpend", 0);
}

static void prefSaveClampPend(void)
{
    if (!s_prefsOpen) return;
    if (s_clampPend)
        s_prefs.putULong("clmpend", s_clampPend);
    else
        s_prefs.putULong("clmpend", 0); /* 清位也落盘（防重启复活） */
}


static void nvsFlushNow(void)
{
    if (!s_prefsOpen) return;
    char key[12];
    snprintf(key, sizeof(key), "f%d", (int)s_band);
    s_prefs.putULong(key, s_freqKhz);
    snprintf(key, sizeof(key), "s%d", (int)s_band);
    s_prefs.putUShort(key, s_stepKhz);
    snprintf(key, sizeof(key), "w%d", (int)s_band);
    s_prefs.putUChar(key, s_bwIdx);
    snprintf(key, sizeof(key), "g2%d", (int)s_band); /* 增益/降噪/静噪写新键（自由值方案 §3.2；旧键 g/d/q 冻结作迁移源） */
    s_prefs.putUChar(key, s_gainAgc ? RADIO_GAIN_AGC : s_gainVal);
    snprintf(key, sizeof(key), "d2%d", (int)s_band);
    s_prefs.putUChar(key, s_denDb);
    snprintf(key, sizeof(key), "q2%d", (int)s_band);
    s_prefs.putUChar(key, s_sqlDb);
    snprintf(key, sizeof(key), "o%d", (int)s_band);
    s_prefs.putUShort(key, (uint16_t)s_bfoHz);
    s_prefs.putUChar("band", s_band);
    /* 音量真源=VolumeMap（volmap_notify_radio 已防抖落盘），radio/vol 键退役不再写 */
    s_prefs.putUChar("skrfm", s_seekThr.fmRssi); /* 搜台阈值四键随行落盘（六项优化方案 §A） */
    s_prefs.putUChar("sksfm", s_seekThr.fmSnr);
    s_prefs.putUChar("skram", s_seekThr.amRssi);
    s_prefs.putUChar("skas", s_seekThr.amSnr);
    s_prefs.putBool("mono", s_forceMono);
    s_prefs.putUChar("srchmode", s_searchMode);
    s_prefs.putUChar("lastamband", s_lastAmBand);
    s_prefs.putUChar("region", s_region); /* §28 广播地区（每次 flush 随行，覆盖切换/常规两路径） */
    if (s_clampPend)
        s_prefs.putULong("clmpend", s_clampPend); /* §28 clamp 补做位图（附录 K 同款持久化） */
    if (s_dirtyPresets)
    {
        snprintf(key, sizeof(key), "pre%d", (int)s_band);
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        s_prefs.putBytes(key, s_presets[s_band], sizeof(s_presets[s_band]));
        s_dirtyPresets = false;
        xSemaphoreGive(s_statusMutex);
    }
}

/* ===== 调谐（同波段 setFrequency；波段/模式切换 setFM/setAM 重上电） ===== */
static void tuneLibrary(uint8_t mod, uint32_t freqKhz)
{
    if (mod != MOD_FM)
    {
        /* §24.4 AM 天线调谐电容（SI4732 AM 收不到台的真凶）：
         * ≤1800kHz(MW/LW)=0——芯片自动选电容（AN332 官方推荐）；>1800kHz(SW)=0x0001
         * （AN332 硬性规定，PU2CLR 库注释引 REV1.0 p71/136）。PU2CLR setPowerUp 默认
         * 残留 ANTCAPL=1（SW 口径）且我们从未设过——MW 每次调谐发固定 7.1pF 电容，
         * 磁棒回路严重失谐→灵敏度暴跌，信号再好也搜不到；FM 命令无电容字段不受影响。
         * SSB 频段全在 >1800，同口径 */
        uint16_t capSet = (freqKhz > 1800) ? 1 : 0;
        s_rx.setTuneFrequencyAntennaCapacitor(capSet);
        LOG_PRINTF("[radio][amdiag] tune %lu cap=%u fast=0\n",
                      (unsigned long)freqKhz, capSet);
    }
    /* §8 F1 修复（2026-10-23 真机复现）：库 setPowerUp 无条件置
     * currentFrequencyParams.arg.FAST=1（SI4735.cpp:375），而原实现只在 AM 分支
     * 调 setTuneFrequencyFast(0)——FM 每次冷复电后的 TUNE 都是 FAST=1（invalidated
     * tune），TUNE_STATUS 的 STC/valid 不可靠。tuneVerifyWithRetry 因此在 FM 下
     * 恒误判失败（rb=10660=106.6MHz 本身完全正确，只是 stc=0/fast=1），日志
     * "tuneVerify ENTER FAIL" 后 FM 页被后续互斥掉电=无声。FAST 位对所有调制
     * 模式生效，必须在 setFrequency 前统一清零（normal tune）。 */
    s_rx.setTuneFrequencyFast(0);
    /* §8 F1 第二层修复（2026-10-23 真机）：STC 必须在**发 tune 之前**清。原实现放在
     * tuneVerifyOnce 入口（tune 已发出后才清）——FM 调谐完成快（毫秒级），STC 在清除
     * 前已置位，被 INTACK=1 擦掉后再也等不到 → 60ms 超时恒判 FAIL（rb/fast 全正常、
     * 仅 stc=0 的真相）。清-调-验顺序固定为：先 getStatus(INTACK=1) 清残留，
     * 再 setFrequency，最后只轮询不清。 */
    s_rx.getStatus(1, 0);
    s_rx.setFrequency(radioKhzToLib(mod, freqKhz));
}

/* §8 F1：冷复电稳定窗——AN332 晶振口径 POWER_UP→首根 TUNE ≥500ms（PU2CLR 实发
 * 仅 10ms，SI4735.h MAX_DELAY_AFTER_POWERUP）；本仓开机先例 ≈550ms（rx.setup 内
 * 250ms+探址后 300ms）幸存，对齐取 550。回页冷复电原仅 ~50-60ms 即调谐=网收→FM
 * 回页失谐噪声真根因（docs/收音机无声排查与方案.md §8） */
static const uint32_t RADIO_REPUP_SETTLE_MS = 550;

/* §17.19 A：切台尾部稳定余量（原 200ms 定长静音窗的替代）——调谐正确性由尾部
 * F2b STC 门+回读校验收口（故障自动重调），余量只覆盖 AGC/音频通道爬升。
 * 真机若弱台切台后出声有毛刺/发闷，先上调本值（40→60/80）。 */
static const uint32_t RADIO_BAND_SETTLE_MS = 40;
/* 波段轮盘静音方案 §2.1（互审 P2-5 命名避让 RADIO_REPUP_SETTLE_MS）：跨调制/复轨
 * 档——patch 重载/重上电后音频链爬升更慢，40ms 档在部分机型爆音。分档判据
 * modChanged||wasDown（互审 P1-1：pwrOk 是"轨在且探址成功"恒 true 非复轨标志）。
 * 只覆盖音频链爬升，调谐正确性仍由 F2b 保证；与 RADIO_REPUP_SETTLE_MS（550ms
 * 冷复电晶体稳定窗）语义无关 */
static const uint32_t RADIO_BAND_SETTLE_REPOWER_MS = 120;

/* §8 F1 调谐校验一次：STC 完成门（§23.7 先例：INTACK=1 清残留→轮询）+ 回读对账。
 * 注意 getFrequency 内部 getStatus(0,1) 带 CANCEL=1（可中止在途 seek/tune）——
 * 调用方必须保证 tune 已完成/非扫描态，本函数 STC 门在前即为此。 */
static bool tuneVerifyOnce(uint16_t *readbackLib)
{
    uint32_t t0 = millis();
    /* §8 F1 第二层修复：此处不再清 STC（清除点前移到 tuneLibrary 发 tune 之前）。
     * 这里只轮询——若调谐在进入本函数前已完成，首次读即可见 STC=1。 */
    while (millis() - t0 < 60) /* 单调谐 STC 预算 60ms（瀑布步 40ms 口径放宽） */
    {
        s_rx.getStatus(0, 0);
        if (s_rx.getTuneCompleteTriggered()) break;
        vTaskDelay(1);
    }
    bool stc = s_rx.getTuneCompleteTriggered();
    uint16_t rb = s_rx.getFrequency(); /* TUNE_STATUS 回读（CANCEL=1，STC 已完则无在途对象可中止） */
    if (readbackLib) *readbackLib = rb;
    return radioTuneJudgeOk(s_mod, rb, s_freqKhz, stc);
}

/* §8 F1/F2/F2b 调谐校验+重调（PP_ENTER 冷复电 / bgGate 释出声前 / bandSwitch 尾）：
 * 不符重发 tuneLibrary ≤retries 次（F1 路径已过 550ms 稳定窗，重调点必在窗外生效）；
 * 仍不符 WARN 不阻塞出声（F3 一行一事件取证）。门（互审 P1-3）：!s_seeking（读回
 * CANCEL 会中止扫描）&& !s_poweredDown（掉电不发 I2C）&& s_pageActive（离页不收尾外操作） */
static void tuneVerifyWithRetry(uint8_t retries, const char *tag)
{
    for (uint8_t attempt = 0;; attempt++)
    {
        if (s_seeking || s_poweredDown || !s_pageActive.load()) return;
        uint16_t rb = 0;
        if (tuneVerifyOnce(&rb)) return;
        if (attempt >= retries)
        {
            s_rx.getCurrentReceivedSignalQuality();
            LOG_PRINTF("[radio] tuneVerify %s FAIL rb=%u exp=%lu stc=%d valid=%d fast=%u rssi=%d snr=%d\n",
                          tag, (unsigned)rb, (unsigned long)s_freqKhz,
                          (int)s_rx.getTuneCompleteTriggered(), (int)s_rx.getStatusValid(),
                          (unsigned)s_rx.getTuneFrequecyFast(),
                          s_rx.getCurrentRSSI(), s_rx.getCurrentSNR());
            return;
        }
        LOG_PRINTF("[radio] tuneVerify %s retry%u rb=%u exp=%lu\n",
                      tag, (unsigned)attempt, (unsigned)rb, (unsigned long)s_freqKhz);
        vTaskDelay(pdMS_TO_TICKS(250)); /* F1 窗不足时重调点已 T+~850ms，仍在 500ms 口径外 */
        if (s_seeking || s_poweredDown || !s_pageActive.load()) return;
        tuneLibrary(s_mod, s_freqKhz);
    }
}

/* ===== RADIO_EN(IO15) 硬下电原语（docs/RADIO_EN硬下电方案.md v2，2026-10-26 用户批准） =====
 * RADIO_EN=IO15 仅控收音机电源轨（用户定案；深睡经 SleepTimer RTC pad hold 同轨拉低） */
/* 轨复电+探址证活（方案 §3.3）：轨低则拉高+200ms 稳定窗；探址（内建 RST 脉冲）三试，
 * 失败=false——调用方保持掉电态中止、绝不碰后续 I2C（probeAndSetup 头同不变量：
 * 库 waitToSend 无超时，「ACK 而 CTS 恒 0」的半死芯片会永久自旋拖死 radioTask）。
 * s_readyFlag 恒不清：清了任务环顶部就绪门会把一切复电路径挡死（轨关死锁）。
 * 冷复电一律过本门（不限硬断电）：SleepTimer 深睡回退等「轨被外力动过」的场景由
 * RST 证活兜底（互审 P1-2 廉价兜底；轨单一 owner 重构列后续项） */
static bool railUpAndProbe(void)
{
    if (s_hardDown.load())
    {
        pinMode(PIN_RADIO_EN, OUTPUT);
        digitalWrite(PIN_RADIO_EN, HIGH);
        s_hardDown.store(false);
        vTaskDelay(pdMS_TO_TICKS(200)); /* 轨稳定（probeAndSetup 供电裕量同款） */
    }
    for (int i = 0; i < 3; i++)
    {
        if (s_rx.getDeviceI2CAddress(PIN_SI4732_RST) != 0)
            return true;
        LOG_PRINTF("[radio] railUp probe #%d fail\n", i + 1);
        vTaskDelay(pdMS_TO_TICKS(120));
    }
    return false;
}

/* 硬断电（方案 §3.1）：先芯片软关断（此刻芯片活着，保留已验证无暴音的关断时序），
 * 再 RST 钉低防上拉/ESD 幻影供电（互审 P2-3）、IO15 拉低断轨。调用点须处于
 * !s_poweredDown 态（三处调用点均有幂等守卫），且在 radioTask 上下文 */
static void radioHardPowerCut(void)
{
    /* v10.1（2026-11-05 双模型互审）：关功放前芯片必静——原 v9 只保证「IO3 翻转前
     * 功放关」，缺对称不变量：调用者（bg/OTA/SleepTimer/迟到命令）若没先静音，
     * IO10 LOW 边沿切在活信号上=咔哒（x2 实验方向）。本函数自带芯片静音先行 */
    if (!s_poweredDown) s_rx.setAudioMute(true);
    if (s_ampOn)
    {
        digitalWrite(PIN_AMP_EN, LOW);
        s_ampOn = false;
        s_ampModeApplied = false;
    }
    extMuteHold("hardcut");          /* IO3 罩住软关断+轨塌陷瞬态（功放已关=边沿咔哒隔绝） */
    s_rx.powerDown();
    vTaskDelay(pdMS_TO_TICKS(30));   /* 模拟输出彻底静默裕量（互审 P1-1） */
    digitalWrite(PIN_SI4732_RST, LOW);
    digitalWrite(PIN_RADIO_EN, LOW);
    s_hardDown.store(true);
    s_poweredDown.store(true);
    chipMarkReset(); /* 断电=patch 丢（P0-1 同语义） */
    extMuteRelease("hardcut");
    /* v10.1（双模型互审）：删除 v9 的「if (s_ampHold) 还功放」——断电后立即把功放
     * 拉回=「功放开+DAC 关+芯片死」浮空输入态，随后 doPlay 的 netDacPower(true)
     * 在功放开态给 5102 上电=大爆音（现象④首选链）。功放保持关（静默态），由
     * doPlay 在 DAC 上电稳定 100ms 后经 amp_hold(true) 显式拉起（安全序） */
    LOG_PRINTLN("[radio] RADIO_EN low (hard power cut)");
}

/* 跨模式建立（重上电路径）：掉电先复轨证活+setPowerUp+radioPowerUp，再 setFM/setAM；无音频写。
 * 返回 false=探址失败芯片不可达（调用方保持掉电态中止全部后续 I2C） */
static bool ensurePowered(uint8_t band, uint8_t mod)
{
    if (s_poweredDown)
    {
        if (!railUpAndProbe())
            return false;
        /* 头文件签名 setPowerUp(CTSIEN, GPO2OEN, PATCH, XOSCEN, FUNC, OPMODE)；
         * FUNC 仅分 FM/AM——SSB patch 在域建立后由 ensurePatchLoaded() 按需载入 */
        s_rx.setPowerUp(0, 0, 0,
                        XOSCEN_CRYSTAL,
                        (mod == MOD_FM) ? FM_CURRENT_MODE : AM_CURRENT_MODE,
                        SI473X_ANALOG_AUDIO);
        s_rx.radioPowerUp();
        s_poweredDown = false;
        chipMarkReset(); /* 复电=ROM 固件，patch 丢（P0-1） */
    }
    const RadioBandInfo &bi = RADIO_BANDS[band];
    if (mod == MOD_FM)
    {
        s_rx.setFM(bi.loKhz / 10, bi.hiKhz / 10, radioKhzToLib(mod, s_freqKhz), s_stepKhz / 10);
        chipMarkFM(); /* setFM 无条件 powerDown 重上电，patch 必丢 */
    }
    else
    {
        s_rx.setAM(bi.loKhz, bi.hiKhz, s_freqKhz, s_stepKhz);
        chipMarkAM(); /* 库 setAM 仅跨域时重上电（镜像内判） */
    }
    /* 音频状态不在此写——POWER_UP 复位静音属性由「屏障时功放已关」+
     * 长操作结束回锁内 applyAudioStateLocked()/applyMuteOnlyLocked() 统一兜底 */
    return true;
}

/* 带宽应用（按调制模式取表；PU2CLR：FM=setFmBandwidth / AM·SSB=setBandwidth(attr,mode)） */
static void applyBandwidth(void)
{
    int n = 0;
    const RadioBwOption *t = radioBwTable(s_mod, n);
    uint8_t idx = s_bwIdx < (uint8_t)n ? s_bwIdx : 0;
    if (s_mod == MOD_FM)
        s_rx.setFmBandwidth(t[idx].attr);
    else
        s_rx.setBandwidth(t[idx].attr, (s_mod == MOD_AM) ? 1 : 2);
}

/* 增益应用（自由值方案 §3.3：AGC 开=接管解除；否则关 AGC+设原芯片指数） */
static void applyGain(void)
{
    s_rx.setAGC(s_gainAgc ? 0 : 1, s_gainAgc ? 0 : s_gainVal);
}

/* 波段/模式属性重应用（POWER_UP 恢复默认值；每波段记忆值生效点） */
static void applyBandConfig(uint8_t mod)
{
    if (mod == MOD_FM)
    {
        if (s_blendDefaultValid)
            s_rx.setProperty(0x1105, s_forceMono ? 127 : s_blendDefault);
        else
            s_rx.setProperty(0x1105, s_forceMono ? 127 : 31);
        s_rx.setRdsConfig(1, 2, 2, 2, 2);
        s_rx.setFifoCount(1);
    }
    /* 降噪 = 软静音最大衰减 dB（关=0 禁用软静音）：FM 0x1302 / AM·SSB 0x3302（库封装内部走 0x3302） */
    if (mod == MOD_FM)
        s_rx.setFmSoftMuteMaxAttenuation(s_denDb);
    else
        s_rx.setAmSoftMuteMaxAttenuation(s_denDb);
    /* 静噪 = 软静音 SNR 触发门限 dB（0≈不触发）：
     * FM 0x1303（SMTHR；自由值方案 §2.2 修正——旧代码写 0x1301 实为 FM_SOFT_MUTE_SLOPE 斜率，
     * 静噪从未真正按门限生效）/ AM·SSB 0x3303 库封装。搜台停台门限独立四键 sk*（六项优化 §A） */
    if (mod == MOD_FM)
        s_rx.setProperty(0x1303, s_sqlDb);
    else
        s_rx.setAMSoftMuteSnrThreshold(s_sqlDb);
    applyBandwidth();
    applyGain();
    /* 响铃覆盖期 ring 优先（P1-1）：bandSwitch/PP_ENTER 重应用不改真源值 */
    s_rx.setVolume(s_ringVol < 0 ? volmap_to_radio(s_volume)
                                 : volmap_to_radio((uint8_t)s_ringVol)); /* 全局 0-31 → 芯片 0-63 */
}

/* 信号质量查询（先 getStatus 等 CTS，再 RSQ） */
static inline uint8_t sigClamp8(int v) { return (uint8_t)(v < 0 ? 0 : (v > 127 ? 127 : v)); }
static void querySignal(void)
{
    s_rx.getStatus(0, 0);
    s_rx.getCurrentReceivedSignalQuality();
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_status.rssi = s_rx.getCurrentRSSI();
    s_status.snr = s_rx.getCurrentSNR();
    s_status.stereo = (s_mod == MOD_FM) && !s_forceMono && s_rx.getCurrentPilot();
    /* 曲线采样（方案 §3.1）：临界区内顺手写环形缓冲；采样门=非扫描（选频暂停
     * 除外——频率固定采样有意义，附录 F.6 P1-4a）且非掉电 */
    if ((!s_seeking || s_wfPause.load()) && !s_poweredDown)
    {
        s_sigRssi[s_sigWr] = sigClamp8(s_status.rssi);
        s_sigSnr[s_sigWr] = sigClamp8(s_status.snr);
        s_sigWr = (uint16_t)((s_sigWr + 1) % SIG_HIST_N);
        if (s_sigCount < SIG_HIST_N) s_sigCount++;
    }
    xSemaphoreGive(s_statusMutex);
}

/* RDS 轮询（仅 FM 模式，200ms 周期） */
static void queryRds(void)
{
    if (s_mod != MOD_FM || s_poweredDown) return;
    s_rx.rdsBeginQuery();
    bool synced = s_rx.getRdsSync();
    bool received = s_rx.getRdsReceived();
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_status.rdsSynced = synced;
    if (!synced)
    {
        if (s_status.rdsValid || s_status.rdsText[0])
        {
            s_status.rdsValid = false;
            s_status.rdsName[0] = '\0';
            s_status.rdsText[0] = '\0';
        }
        xSemaphoreGive(s_statusMutex);
        return;
    }
    if (received)
    {
        char *ps = s_rx.getRdsStationName();
        if (ps)
        {
            strncpy(s_status.rdsName, ps, 8);
            s_status.rdsName[8] = '\0';
            s_status.rdsValid = (s_status.rdsName[0] != '\0');
        }
        /* RadioText（2A 组长文本，v2.14 信息条跑马灯内容源；库内缓冲持续累积） */
        char *rt = s_rx.getRdsText2A();
        if (rt && rt[0])
        {
            strncpy(s_status.rdsText, rt, sizeof(s_status.rdsText) - 1);
            s_status.rdsText[sizeof(s_status.rdsText) - 1] = '\0';
        }
        else
        {
            s_status.rdsText[0] = '\0';
        }
        /* RDS CT 校时（有台时自动对时） */
        uint16_t yy, mo, dd, hh, mi;
        if (s_rx.getRdsDateTime(&yy, &mo, &dd, &hh, &mi))
        {
            s_status.timeValid = true;
            s_status.hour = (uint8_t)(hh % 24);
            s_status.minute = (uint8_t)(mi % 60);
        }
    }
    xSemaphoreGive(s_statusMutex);
}

/* RDS 快照清零 */
static void rdsClear(void)
{
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_status.rdsSynced = false;
    s_status.rdsValid = false;
    s_status.rdsName[0] = '\0';
    s_status.rdsText[0] = '\0';
    xSemaphoreGive(s_statusMutex);
}

/* ===== 分步扫描（候选频点索引制，可取消；AUTOSCAN=停台去重存台后继续） ===== */

/* 自动搜索存台：去重（±2 网格点内已有台跳过），存入第一个空槽。
 * s_presets 为 UI 线程读（radio_get_preset）共享，读写均持 s_statusMutex */
static bool s_autoscanDirty = false; /* 批2：扫描期 RAM 脏标（收尾一次整表落盘；互审 C-P1-3：
                                      * 原「每存一台锁内整表 FS 读写」60 台=60 次 ~720KB flash I/O
                                      * 全在 s_statusMutex 内=UI 200ms 刷新全程卡死） */
static bool s_autoscanFull = false;  /* 批2（互审 C-P2-1）：扫描中遇「列表已满新台拒存」
                                      * （seekFinish 清；UI 完成文案据此分流，不再误报
                                      * 「未发现新台」） */

static void autoscanStore(void)
{
    uint32_t step = s_stepKhz;
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    int dupSlot = -1; /* §27 C：重复台槽号（-1=无） */
    for (int p = 0; p < RADIO_PRESET_N && dupSlot < 0; p++)
    {
        uint32_t pf = s_presets[s_band][p];
        if (pf != 0)
        {
            uint32_t diff = pf > s_freqKhz ? pf - s_freqKhz : s_freqKhz - pf;
            if (diff <= 2 * step) dupSlot = p; /* 重复台 */
        }
    }
    if (dupSlot >= 0 && s_presets[s_band][dupSlot] != s_freqKhz)
    {
        /* §27 C（定稿：替换而非跳过）——peakHunt 后存的都是峰值点，同去重域内后到的
         * 峰值点覆盖先到的：已存的偏移台（如 93.9）在下一次搜到真峰（94.0）时被自动
         * 修正。不引入「读旧台 RSSI 比较」的 tune 回路（搜台状态机敏感区减法） */
        s_presets[s_band][dupSlot] = s_freqKhz;
        s_presetNames[dupSlot][0] = 0;
        if (s_band >= CFG_BAND_MAX)
            s_dirtyPresets = true; /* ALL 波段无 FS 域：经 NVS pre%d 遗留链持久化 */
        s_autoscanDirty = true; /* 批2：FS 整表落盘统一收尾（seekFinish） */
        s_status.presetVer++; /* §25：列表/黄点失效信号 */
        LOG_PRINTF("[radio] autoscan replace P%02d -> %lu kHz\n",
                      dupSlot + 1, (unsigned long)s_freqKhz);
    }
    else if (dupSlot < 0)
    {
        bool stored = false;
        for (int p = 0; p < RADIO_PRESET_N; p++)
        {
            if (s_presets[s_band][p] == 0)
            {
                s_presets[s_band][p] = s_freqKhz;
                s_presetNames[p][0] = 0; /* 名称由门户配置（空=走 RDS/表名链） */
                if (s_band >= CFG_BAND_MAX)
                    s_dirtyPresets = true; /* ALL 波段无 FS 域：经 NVS pre%d 遗留链持久化 */
                s_presetIdx = (int8_t)(p + 1);
                s_status.presetIdx = s_presetIdx;
                /* §25：发现计数+预置版本（同临界区；UI 扫描文案与列表/黄点失效信号） */
                if (s_status.autoscanFound < 255) s_status.autoscanFound++;
                s_status.presetVer++;
                s_autoscanDirty = true; /* 批2：FS 整表落盘统一收尾（seekFinish） */
                LOG_PRINTF("[radio] autoscan store P%02d = %lu kHz\n", p + 1, (unsigned long)s_freqKhz);
                stored = true;
                break;
            }
        }
        if (!stored)
        {
            /* 批2（互审 C-P2-1）：60 台满=新台拒存——置满标（UI 完成文案「列表已满」），
             * 不再静默（满表时 found=0 会误报「未发现新台」） */
            s_autoscanFull = true;
            s_status.autoscanFull = true; /* 快照同临界区落（§25 口径；seekStart 清） */
            LOG_PRINTF("[radio] autoscan list FULL (%d/%d) — reject %lu kHz\n",
                          RADIO_PRESET_N, RADIO_PRESET_N, (unsigned long)s_freqKhz);
        }
    }
    xSemaphoreGive(s_statusMutex);
    /* 批2：FS 落盘收敛至 seekFinish 一次整表写（互审 C-P1-3）；clrpend 撤销/失败 savePend
     * 降级链随整表写结果在 seekFinishAutoscanFlush 内统一处理 */
}

/* 批2（互审 C-P1-3）：存台扫描收尾一次整表落盘（radioTask 上下文；代替原「每台一次
 * 锁内整表 FS 读写」）。写冲突/失败走既有 savePend 降级链（presetPendRetry 回写） */
static void seekFinishAutoscanFlush(void)
{
    if (!s_autoscanDirty)
        return;
    s_autoscanDirty = false;
    if (s_band >= CFG_BAND_MAX)
        return; /* ALL 无 FS 域：s_dirtyPresets→nvsFlushNow 既有链 */
    RadioPresetSlot *w = presetWork();
    if (!w)
    {
        s_savePend |= (1u << s_band);
        prefSaveSavePend();
        s_dirtyPresets = true;
        return;
    }
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    for (int p = 0; p < RADIO_PRESET_N; p++)
    {
        w[p].freqKhz = s_presets[s_band][p];
        snprintf(w[p].name, sizeof(w[p].name), "%s", s_presetNames[p]);
    }
    xSemaphoreGive(s_statusMutex);
    uint32_t rev = 0;
    bool exists = false, broken = false;
    configGetRadioBandEx(s_band, w, &rev, &exists, &broken); /* 借缓冲取 rev（内容随即重装） */
    if (exists && !broken)
    {
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        for (int p = 0; p < RADIO_PRESET_N; p++)
        {
            w[p].freqKhz = s_presets[s_band][p];
            snprintf(w[p].name, sizeof(w[p].name), "%s", s_presetNames[p]);
        }
        xSemaphoreGive(s_statusMutex);
    }
    ConfigResult cr = configSetRadioBand(s_band, w, exists && !broken ? rev : 0);
    if (cr.ok)
    {
        if (s_clearPend & (1u << s_band))
        {
            s_clearPend &= ~(1u << s_band); /* §29 F3：落盘成功撤销历史「清空补做」意图 */
            prefSaveClearPend();
            LOG_PRINTF("[radio] clrpend band=%u revoked by autoscan flush\n", s_band);
        }
        LOG_PRINTF("[radio] autoscan flush band=%u ok\n", s_band);
    }
    else
    {
        s_savePend |= (1u << s_band); /* §29 F4：失败降级（RAM 较新待回写） */
        prefSaveSavePend();
        s_dirtyPresets = true;
        LOG_PRINTF("[radio] autoscan flush band=%u FAIL code=%d (savepend)\n", s_band, cr.code);
    }
}

/* 扫描停台候选确认（v2.15）：达标后停留原频点一拍复测，两次均过 radioSeekStopOk
 * 才停台/存台。修「停在噪声上」——设频后 SNR 收敛慢于 RSSI，单次采样会读到上一
 * 频点残留（邻台残留 SNR 高 → 噪声点假停出声无声）；复测一拍即过滤瞬态残留 */
static bool s_seekConfirm = false;
/* §27 A 过峰回定：两段式确认通过后不停台，沿方向再走 2 格逐格比 RSSI，峰值点为
 * 停台/存台频率（治「邻格提前停+去重挡真峰」：93.9 触发→94.0 峰值→停/存 94.0）。
 * peakHunt 拍不做出停台判定、不计圈尾（s_seekIdx 环绕无碍）；取消/离页由 seekStep
 * 入口既有判定覆盖，seekFinish 语义不变（仅停台候选从触发点变峰值点） */
static uint8_t s_peakHunt = 0;      /* 剩余越峰拍数（0=非 peakHunt） */
static int s_peakBestRssi = 0;      /* 峰值 RSSI */
static uint32_t s_peakBestIdx = 0;  /* 峰值网格索引（绝对） */
/* §24 AM 搜台临时覆盖：用户记忆的增益档（ATT 衰减）/窄带宽会把乡下弱台 RSSI 压到
 * 门限之下（ATT36 直接没影）——搜台期间强制 AGC 全开+AM 最宽通道带宽（6.0K，AN332
 * 出厂即 AGC 开），停台/取消/离页经 seekFinish 恢复用户档。瀑布扫描不覆盖（看频谱
 * 要用户带宽下的真实形态）。SSB 不覆盖（搜台语义不同，玩家手动调） */
static bool s_seekGainOvrd = false;
static bool s_savedGainAgc = true;
static uint8_t s_savedGainVal = 0, s_savedBwIdx = 0;
/* §38 S5 圈尾复评态（radioTask 私有；AM 衰落谷漏台对策——首测/复测双落榜的频点
 * 在圈尾逐点驻留 300ms 复评，真台此时多已出谷）。生命周期：seekStart 复位清单
 * 显式清（互审 P0-2：防第二轮扫描复评永不触发/对上轮旧榜复评）+seekFinish 兜底 */
static RadioSeekRevalPt s_revalList[RADIO_SEEK_REVAL_N];
static uint8_t s_revalN = 0, s_revalIdx = 0;
static bool s_revalActive = false, s_revalDone = false;
static uint32_t s_revalT0Ms = 0;
static uint16_t s_amDwellN = 0; /* §39：本圈收敛驻留次数（seekStart 清零/seekFinish 摘要取证） */

/* ===== §36 官方芯片 SEEK 分支态（radioTask 私有；两轮互审定稿） ===== */
static bool s_seekLibAlgo = false;  /* 本次扫描走官方算法闩锁（seekStart 置/seekFinish 唯一出口清） */
static bool s_libLaunched = false;      /* seekStation 已发车（首拍消费 lo 首点标志后发） */
static uint8_t s_libSkipJudge = 0;      /* 发车/续扫后免 VALID 判定拍数（脏位防护） */
static bool s_libPrevBltf = false;      /* BLTF 电平（上升沿检测，二审 P1-c 粘滞防护） */
static uint32_t s_libBltfRises = 0;     /* 芯片 BLTF + 围栏手工环绕的旧兜底总计数 */
static uint32_t s_libChipRises = 0;     /* 仅芯片新鲜 BLTF 0→1（WRAP=1 回原始频率完成事件；
                                         * 不含围栏手工 ++，防围栏首次环绕提前收口） */
static bool s_libBltfCleared = false;   /* 发车后已观测到 BLTF=0（审查 P1-2：上一轮碰帽收尾
                                         * 的 BLTF 残留防护——未清零前电平判据/上升沿计数都冻结） */
static bool s_libParked = false;        /* VALID 停台出口标记（2.23.97：seekFinish 据此免
                                         * CANCEL——芯片已自停驻留，CANCEL 无的放矢） */
static bool s_libCrossed = false;       /* BLTF 后已观测到越过起点对侧（跨越判据前置证明） */
static uint32_t s_libStartIdx = 0;      /* 起始索引 S（环绕跨越判据，一审 P0-2） */
static uint32_t s_libT0Ms = 0;          /* 项目侧 deadline 起点（一审 P0-1：库 maxSeekTime 无实体） */
static uint32_t s_libDeadlineMs = 20000u; /* 本圈限时（seekStart 按段宽自适应：2026-10-29 ALL
                                           * 调查②——20s 定值对全段 2985 点=假完成类，改
                                           * 点数×100ms 钳 [20s,600s]；FM 段 ≈20s 原值不变） */
#define LIB_SEEK_DEADLINE_FLOOR_MS 20000u
#define LIB_SEEK_DEADLINE_CAP_MS 600000u
/* §36.2.3 V1 摸底前定稿常量：芯片 SEEK 是否评估当前频点（§36.5 真机摸底后可改 1）。
 * 0=不评估（PU2CLR 官方用法：原地发车；autoscan 续扫 tune 回存台原格，芯片从下一
 * 频道起评——不重find存台也不漏邻格台）；1=评估（发车/续扫前须偏移 +1 格防原地停） */
#define LIB_SEEK_EVAL_CURRENT 0

/* §36.2.2 起扫属性下装：波段范围/步进/停台阈值按当前波段现值写芯片 seek 属性。
 * 单位（一审已核库注释+示例）：FM 域 10kHz 格（radioKhzToLib），AM 域 kHz 直通；
 * 阈值与 sk* 同域直映（FM RSSI dBµV 0-127 / SNR dB；AM 同域）。 */
static void libSeekSetup(void)
{
    const RadioBandInfo &b = RADIO_BANDS[s_band];
    if (s_mod == MOD_FM)
    {
        s_rx.setSeekFmLimits(radioKhzToLib(MOD_FM, b.loKhz), radioKhzToLib(MOD_FM, b.hiKhz));
        s_rx.setSeekFmSpacing(radioKhzToLib(MOD_FM, s_stepKhz)); /* 50/100/200k → {5,10,20} 全落有效值 */
        s_rx.setSeekFmRssiThreshold(s_seekThr.fmRssi);
        s_rx.setSeekFmSNRThreshold(s_seekThr.fmSnr);
        /* 2.23.94 取证：读回芯片实持属性（AM 真机 2.23.93 疑 AM_SEEK_BAND_* 未生效——
         * LW 41 点扫 10s+ 吻合芯片默认 520-1710 圈；本行定性「写入丢失」还是「芯片忽略」） */
        LOG_PRINTF("[radio] lib props FM rb: lo=%d hi=%d sp=%d rssi=%d snr=%d (want %u/%u/%u/%u/%u)\n",
                      (int)s_rx.getProperty(FM_SEEK_BAND_BOTTOM), (int)s_rx.getProperty(FM_SEEK_BAND_TOP),
                      (int)s_rx.getProperty(FM_SEEK_FREQ_SPACING), (int)s_rx.getProperty(FM_SEEK_TUNE_RSSI_THRESHOLD),
                      (int)s_rx.getProperty(FM_SEEK_TUNE_SNR_THRESHOLD),
                      radioKhzToLib(MOD_FM, b.loKhz), radioKhzToLib(MOD_FM, b.hiKhz),
                      radioKhzToLib(MOD_FM, s_stepKhz), s_seekThr.fmRssi, s_seekThr.fmSnr);
    }
    else
    {
        s_rx.setSeekAmLimits(radioKhzToLib(MOD_AM, b.loKhz), radioKhzToLib(MOD_AM, b.hiKhz));
        s_rx.setSeekAmSpacing((uint16_t)s_stepKhz);
        s_rx.setSeekAmRssiThreshold(s_seekThr.amRssi);
        s_rx.setSeekAmSNRThreshold(s_seekThr.amSnr);
        LOG_PRINTF("[radio] lib props AM rb: lo=%d hi=%d sp=%d rssi=%d snr=%d (want %u/%u/%u/%u/%u)\n",
                      (int)s_rx.getProperty(AM_SEEK_BAND_BOTTOM), (int)s_rx.getProperty(AM_SEEK_BAND_TOP),
                      (int)s_rx.getProperty(AM_SEEK_FREQ_SPACING), (int)s_rx.getProperty(AM_SEEK_RSSI_THRESHOLD),
                      (int)s_rx.getProperty(AM_SEEK_SNR_THRESHOLD),
                      radioKhzToLib(MOD_AM, b.loKhz), radioKhzToLib(MOD_AM, b.hiKhz),
                      (unsigned)s_stepKhz, s_seekThr.amRssi, s_seekThr.amSnr);
    }
}

/* §38 S1 搜台采样读数门：STC 完成轮询+RSSI/AGC 稳定余量（FM/AM 搜台+瀑布共用）。
 * AM 原靠库尾延时 30ms 垫读数（§17.22 口径），§38 定性 AM SNR 建立更慢→判定漏台
 * （§24 注释 30ms 时代「首拍+复测双双读到未稳 SNR→弱台全漏」自证，45ms 是缓解）。
 * 返回 STC 门耗时供 amdiag 取证（AM STC 分布真机核验挂 §38.5） */
static uint32_t seekTuneWait(void)
{
    uint32_t t0 = millis();
    s_rx.getStatus(1, 0);
    while (millis() - t0 < WfStcTimeoutMs)
    {
        s_rx.getStatus(0, 0);
        if (s_rx.getTuneCompleteTriggered()) break;
        vTaskDelay(1);
    }
    vTaskDelay(pdMS_TO_TICKS(WfRssiSettleMs));
    return millis() - t0;
}

static bool seekStart(bool up, bool autoscan, uint32_t pageGen)
{
    if (s_poweredDown) return false; /* belt（互审 P2-1）：掉电态绝不发扫描 I2C——今天靠「扫描需页活跃」
                                * 结构性安全，加同款守卫对齐项目防御哲学（硬下电方案 §3.4）。
                                * 返 bool（ETM 恢复互审 P0-4：etmStart 据此回收 active 标志） */
    s_seekDirUp = up;
    s_autoscan = autoscan;
    s_seekToken = pageGen;
    s_seekStartFreq = s_freqKhz; /* §35 E2=C1：先记触发频率（autoscan 收尾/取消/离页都回它） */
    /* §35 存台扫描起点=波段头（用户定稿：从 lo 扫到 hi，不环绕）；普通 seek
     * 仍从当前频率起（「找下一个台」语义）。瀑布不走 seekStart 起点分支（互斥）；
     * ETM 同 autoscan 从波段头→尾（恢复 D3：结果天然频率升序免排序） */
    bool fromLo = (autoscan || s_etmActive) && !s_wfActive;
    if (fromLo) s_seekDirUp = true; /* §35 互审 P2-6：idx0 单向「步 1..count−1」账目依赖向上（现调用方恒 up=true，防御性钳制） */
    s_seekIdx = fromLo ? 0 : radioFreqToIndex(s_band, s_stepKhz, s_freqKhz);
    s_seekCount = radioCandidateCount(s_band, s_stepKhz);
    s_seekSteps = 0;
    s_seekConfirm = false;
    s_autoscanDirty = false; /* 批2：扫描期 RAM 脏标/满标复位（收尾按本圈状态重新置位） */
    s_autoscanFull = false;
    /* §38 S5 复评态复位（互审 P0-2）：残留旧榜会让第二轮扫描对上轮频点复评，
     * 残留 s_revalDone 会让复评永不触发 */
    s_revalN = 0;
    s_revalIdx = 0;
    s_revalActive = false;
    s_amDwellN = 0; /* §39：本圈驻留计数归零 */
    s_revalDone = false;
    s_peakHunt = 0; /* §27：复位 */
    s_seeking = true;
    /* §36 官方算法闩锁（2.23.93 前移到 §24 AM 覆盖之前：官方=芯片原生行为，不吃
     * 强制宽带覆盖——真机反馈②「自动搜台频宽固定 6K 不跟设定」；自研保留 §24 覆盖）。
     * 闩锁=起扫瞬间读偏好镜像（生效点=下一次起扫；扫描期偏好变更不影响进行中的扫描）。
     * 2026-10-29 ALL 段调查（真机三连证）：芯片不认运行期写入的 AM_SEEK_BAND_*（读回
     * 一致但按内部默认带 ~520-1710 扫）——AM 域 autoscan 官方算法扫错范围后 BLTF 立即
     * 收口回触发频率（用户「ALL 只能到 15000」），恒回落自研逐格扫（不依赖芯片 SEEK）。
     * 算法偏好仍作用于 FM 全部与 AM 普通搜台 */
    s_seekLibAlgo = !s_wfActive && !s_etmActive && /* ETM 恒自研逐点判定（官方 SEEK 无法逐点取样，恢复 §4.1） */
                    !(autoscan && s_mod != MOD_FM) && /* AM 域 autoscan 恒自研（2026-10-29 调查） */
                    radioSeekAlgoEffective(s_seekAlgo, s_mod) == RADIO_SEEK_ALGO_LIB;
    s_libLaunched = false;
    s_libSkipJudge = 0;
    s_libPrevBltf = false;
    s_libBltfRises = 0;
    s_libChipRises = 0;
    s_libBltfCleared = false;
    s_libCrossed = false;
    s_libParked = false;
    s_libT0Ms = millis();
    /* 限时按段宽自适应（2026-10-29 ALL 调查②）：点数×100ms 钳 [20s,600s]——
     * FM 205 点=20.5s≈原值；ALL 2985 点=298s，20s 定值 deadline 假完成类根除 */
    {
        uint32_t d = (uint32_t)s_seekCount * 100u;
        s_libDeadlineMs = d < LIB_SEEK_DEADLINE_FLOOR_MS ? LIB_SEEK_DEADLINE_FLOOR_MS
                          : (d > LIB_SEEK_DEADLINE_CAP_MS ? LIB_SEEK_DEADLINE_CAP_MS : d);
    }
    s_libStartIdx = radioFreqToIndex(s_band, s_stepKhz, s_seekStartFreq);
    if (!s_wfActive && (s_mod == MOD_FM || s_mod == MOD_AM))
        s_rx.setMaxDelaySetFrequency(0); /* §17.22 FM/§38 AM 搜台提速：库尾延时归零（wfScanTiming
                                          * 先例；读数时距改由步内 STC+12 承担）；seekFinish
                                          * 统一恢复 30。官方 AM 无碍：seekStation 尾延时
                                          * 120ms 是库内常量不受本 setter 影响（§38.4） */
    if (s_mod == MOD_AM && !s_wfActive && !s_seekLibAlgo) /* §24：官方模式不覆盖（2.23.93） */
    {
        s_savedGainAgc = s_gainAgc; /* 用户增益成对保存（自由值方案 §3.3） */
        s_savedGainVal = s_gainVal;
        s_savedBwIdx = s_bwIdx;
        s_gainAgc = true; /* AGC 开（出厂即 AGC；手动指数/窄带宽会压弱台 RSSI） */
        /* §38 S2（互审 P1-1）：恒定 4.0K——6.0K 全宽噪声底压 SNR 读数 ~2.5dB
         * （主因#2），窄档（2.0K/1.8K/1.0K/2.5K）压 RSSI；4.0K 取中点 */
        s_bwIdx = 1;
        applyGain();
        applyBandwidth();
        s_seekGainOvrd = true;
    }
    /* v2.8：扫描全程静音（v19 方案 5.2"先静音再动频率"，实现补齐）——
     * 扫频噪声不再外放；恢复由 tuneReleaseEnd 统一覆盖四条路径：
     * 停台出声 / 一圈无台回起始频率出声 / 用户取消出声 / 离页代际失效保持静音。
     * 互审 P1-2：须在 §35 fromLo 起点 tune 之前落地（否则 lo 出声开窗） */
    xSemaphoreTake(s_pageMutex, portMAX_DELAY);
    s_tuneMuted = true;
    applyMuteOnlyLocked();
    xSemaphoreGive(s_pageMutex);
    /* §35 autoscan 起点重置：探头跳波段头（UI 刻度走 v2.9「大差距直接落位」分支）；
     * lo 首点不漏评——tune 后按 seekStep 同口径采样，达标置 s_seekConfirm，
     * 下一拍走既有「候选复测」分支（停留复测→§27 过峰→autoscanStore） */
    if (fromLo)
    {
        s_freqKhz = RADIO_BANDS[s_band].loKhz;
        tuneLibrary(s_mod, s_freqKhz);
        if (s_mod == MOD_FM || s_mod == MOD_AM) /* §17.22/§38 S1：库尾延时已归零，
                                                 * 读数时距由 STC 门+稳定余量承担 */
            seekTuneWait();
        s_rx.getStatus(0, 0);
        s_rx.getCurrentReceivedSignalQuality();
        /* §39 起点同口径收敛驻留（互审 P1-2：MW 头 531kHz 为在用频道，快慢两路
         * 必须一致；每圈一次性 +50ms；复读配对 quality 读） */
        if (s_mod == MOD_AM &&
            (int)s_rx.getCurrentRSSI() >= (int)s_seekThr.amRssi &&
            (int)s_rx.getCurrentSNR() < (int)s_seekThr.amSnr)
        {
            vTaskDelay(pdMS_TO_TICKS(SeekAmSuspectDwellMs));
            s_rx.getStatus(0, 0);
            s_rx.getCurrentReceivedSignalQuality();
            s_amDwellN++;
        }
        if (radioSeekStopOk(s_mod, s_seekThr, s_rx.getCurrentRSSI(), s_rx.getCurrentSNR()))
            s_seekConfirm = true;
        /* 日志分流（互审 P2-11）：ETM 起扫勿误标 autoscan（真机取证口径） */
        LOG_PRINTF("[radio] %s from band head @%lu (trigger %lu)\n",
                      s_etmActive ? "etm" : "autoscan",
                      (unsigned long)s_freqKhz, (unsigned long)s_seekStartFreq);
    }
    /* §36 官方起扫准备：公共段其余（静音窗/fromLo）原样复用——FM 归零保留无碍
     * （seekStation 自带固定 120ms 尾延时，归零只影响 setFrequency 尾部白等，二审 P1-4） */
    if (s_seekLibAlgo)
    {
        libSeekSetup();       /* 波段范围/步进/阈值属性下装（每次起扫按现值写） */
        s_rx.getStatus(1, 0); /* INTACK 清上一调谐 STC/中断残留（VALID 是否随清无本地
                               * 依据，行为列入 V1 摸底；首拍免判停双保险） */
        s_libPrevBltf = s_rx.getBandLimit();
        s_libBltfCleared = !s_libPrevBltf; /* 发车前已见 BLTF=0 即可武装上升沿；防极短
                                            * scan 第一次轮询已 BLTF=1 而漏完成事件 */
        LOG_PRINTF("[radio] lib seek algo @%lu step=%lu S=%lu deadline=%u\n",
                      (unsigned long)s_seekStartFreq, (unsigned long)s_stepKhz,
                      (unsigned long)s_libStartIdx, (unsigned)s_libDeadlineMs);
    }
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_status.seeking = true;
    s_status.seekDone = 0;
    s_status.seekTotal = (uint16_t)s_seekCount;
    /* §25：搜台种类与发现计数（互审 P0-1；completed 由 seekFinish 同拍落） */
    s_status.seekAuto = autoscan;
    s_status.autoscanFound = 0;
    s_status.autoscanFull = false; /* 批2：满标快照随新扫描复位（autoscanStore 置位） */
    xSemaphoreGive(s_statusMutex);
    LOG_PRINTF("[radio] seek start @%lu %s step=%lu autoscan=%d\n",
                  (unsigned long)s_seekStartFreq, up ? "UP" : "DOWN",
                  (unsigned long)s_stepKhz, (int)autoscan);
    rdsClear();
    return true;
}

/* ETM 起扫（恢复方案 §4.1；radioTask 上下文，processCommand/接管路径调用）：
 * 入口守卫（互审 P0-4：失败绝不置 ETM 标志）→ seekStart（fromLo 波段头→尾）→
 * 调用后兜底（seekStart 早退回收 active 防劫持 autoscan） */
static void etmStart(uint32_t pageGen)
{
    /* 2026-10-29 ETM 支持ALL：删 BAND_ALL 拦截（v1.0 定案解除——自研逐点不依赖芯片
     * SEEK，ALL 段 2986 点@10k 实测 530s 可完整扫完；时长预期由 UI 入口 toast 管理）。
     * 其余守卫（掉电/页面/代际）原样 */
    if (s_poweredDown || !s_pageActive.load() ||
        pageGen != s_pageGen.load())
    {
        etmSetState(ETM_FAILED);
        return;
    }
    s_etmActive = true;
    radioEtmSegReset(&s_etmSeg);
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_etmCount = 0;
    s_etmBand = s_band;
    s_etmStepKhz = s_stepKhz; /* 扫描步进快照（互审 P1-3：结果态改步进不错位旧网格） */
    s_etmCurveN = 0;
    if (s_etmCurve) memset(s_etmCurve, 0, ETM_CURVE_N); /* 波形清零（新一轮从左生长） */
    xSemaphoreGive(s_statusMutex);
    etmSetState(ETM_SCAN);
    seekStart(true, false, pageGen); /* 恒向上；fromLo 分支由 s_etmActive 驱动 */
    if (!s_seeking) /* seekStart 早退（掉电 belt）：回收标志（互审 P0-4 兜底） */
    {
        s_etmActive = false;
        etmSetState(ETM_FAILED);
        LOG_PRINTF("[radio] etm start aborted (poweredDown/page)\n");
    }
    else
    {
        LOG_PRINTF("[radio] etm scan begin band=%u step=%lu\n",
                      (unsigned)s_band, (unsigned long)s_stepKhz);
    }
}

/* 扫描结束（统一出口）：停止状态、静音态回到 finalFreq、经代际校验恢复音频；
 * autoscan 收尾统一 flush 电台列表（取消时已存台保留） */
static void seekFinish(uint32_t finalFreqKhz, const char *why)
{
    LOG_PRINTF("[radio] seek end(%s) -> @%lu (start=%lu)\n", why,
                  (unsigned long)finalFreqKhz, (unsigned long)s_seekStartFreq);
    if (s_amDwellN) /* §39：驻留计数摘要（每点耗时实测须含驻留耗时，互审 P2-4） */
        LOG_PRINTF("[radio] seek end dwell=%u\n", (unsigned)s_amDwellN);
    /* §36.2.5 V3 真机结论（2.23.91 用户实报）：tune 不即时中止在途 SEEK——官方
     * round/deadline/取消出口时芯片仍在自主扫，收尾 tune 后芯片内部静音持续到它
     * 自己停台（感知=「已停在频率上但 10 来秒才出声」；自研无此态故无此症）。
     * 收尾统一先发显式 CANCEL（SI4735.h:540 aborts a seek currently in progress；
     * 无在途 SEEK 时无副作用），覆盖 libSeekStep/取消/bandSwitch/离页全部出口 */
    bool libFinish = s_seekLibAlgo;
    bool libParked = libFinish && s_libParked; /* VALID 停台出口：芯片已自停驻留，无需 CANCEL */
    uint32_t libT0 = millis();
    if (libFinish && !libParked)
    {
        s_rx.getStatus(1, 1);
        vTaskDelay(pdMS_TO_TICKS(20)); /* 中止窗口：让芯片结束当前信道评估再收调谐
                                        *（防紧随的 tune 被忙态丢弃，2.23.93 加固） */
        s_rx.getStatus(0, 0);
    }
    s_seeking = false;
    s_seekLibAlgo = false; /* §36 官方闩锁清除（唯一出口） */
    s_seekConfirm = false;
    /* §38 S5 复评态兜底清（互审 P0-2）：正常出口在 seekStep 复评拍内，取消/离页
     * 路径走到这里必须同清，否则残留 active 态污染下一轮 */
    s_revalActive = false;
    s_revalN = 0;
    s_revalDone = false;
    bool wasAuto = s_autoscan;
    s_autoscan = false;
    s_wfActive = false; /* 瀑布退出唯一出口（取消/离页/切波段均经此；帧数据保留供再看） */
    s_wfPause.store(false); /* 选频暂停同清（F.6 P1-1：唯一出口不变式） */
    if (s_etmActive) /* ETM 收尾门（恢复互审 P0-2：只有 ETM 会话才动 ETM 态——任何普通
                      * 扫描收尾不得触碰，否则瀑布 cancel→进 ETM 场景被误置 DONE） */
    {
        s_etmActive = false;
        uint32_t bestIdx = 0;
        if (radioEtmFlushSeg(&s_etmSeg, radioEtmMinSeg(s_mod, s_stepKhz), &bestIdx))
            etmHitAdd(bestIdx); /* 取消/离页/切波段路径的未闭合段兜底（P1-4） */
        etmSetState(ETM_DONE); /* why="etm" 使 seekCompleted=false（现行口径不变）；
                                * ETM 完成判定只认 radio_etm_state()==2（互审 P2-10） */
    }
    wfScanTiming(false); /* 兜底恢复：后续出声路径（搜台/调谐）回库默认 delay（§23.5） */
    if (s_seekGainOvrd)
    {
        s_gainAgc = s_savedGainAgc; /* 用户增益成对还原 */
        s_gainVal = s_savedGainVal;
        s_bwIdx = s_savedBwIdx;
        applyGain();
        applyBandwidth();
        s_seekGainOvrd = false;
    }
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_status.seeking = false;
    /* §25（互审 P0-1）：完成标志与 seeking=false 同拍落——stop/round=自然完成，
     * cancel/cancel-page/cancel-pause=未完成（UI 下降沿仅在 seekAuto&&completed 弹 toast）；
     * seekAuto 不清（保到下次 seekStart，UI 文案分支与下降沿判定用） */
    s_status.seekCompleted = (strcmp(why, "stop") == 0 || strcmp(why, "round") == 0);
    xSemaphoreGive(s_statusMutex);
    s_freqKhz = finalFreqKhz;
    tuneLibrary(s_mod, s_freqKhz);
    s_rx.getStatus(0, 0);
    if (libFinish)
    {
        /* §36.2.5 2.23.93 加固：VERIFIED TUNE——保证解除静音前芯片已完成一次真实
         * 调谐（STC 门内确认；250ms 未完成重发 tune 一次，覆盖 CANCEL 后忙态丢命令、
         * STC 缺席=芯片音频门不开两类残留静音源）。fromLo 轮询同款 Pattern */
        bool stc = false;
        for (int attempt = 0; attempt < 2 && !stc; attempt++)
        {
            if (attempt > 0)
                tuneLibrary(s_mod, s_freqKhz); /* 首次 STC 缺席：重发 tune */
            uint32_t t0 = millis();
            s_rx.getStatus(1, 0); /* INTACK 清残留，STC 归零起测 */
            while (millis() - t0 < 250)
            {
                s_rx.getStatus(0, 0);
                /* 2.23.97：完成判据=STC 或 回读==目标——FM 停台出口芯片已驻留目标，
                 * 同频重调视为无操作不置 STC（真机 stc=0 白等 595ms 实锤）；频率到位
                 * 即音频通路成立，比 STC 更本质 */
                if (s_rx.getTuneCompleteTriggered() ||
                    radioLibToKhz(s_mod, s_rx.readFreqRaw()) == s_freqKhz)
                { stc = true; break; }
                vTaskDelay(1);
            }
        }
        LOG_PRINTF("[radio] lib finish stc=%d @%lu (cancel->unmute %lums)\n",
                      (int)stc, (unsigned long)finalFreqKhz,
                      (unsigned long)(millis() - libT0));
    }
    s_lastUserTuneMs = millis(); /* §17.21 修复：搜台停台=用户选择——补防抖戳（原仅自动搜台
                                  * 因 wasAuto 分支顺带 nvsFlushNow 幸存；普通搜台停台频率
                                  * 页内切波段即丢。cancel 路径=回原频率，重存幂等无害） */
    if (wasAuto)
        seekFinishAutoscanFlush(); /* 批2（互审 C-P1-3）：整表一次落盘（代替每台锁内 FS 写）。
                                    * 满标快照保留（UI 下降沿文案消费，下一轮 seekStart 清） */
    if (wasAuto && s_dirtyPresets) nvsFlushNow();
    tuneReleaseEnd(); /* withAmp=false；token 失效自动保持静音 */
}

/* 瀑布行 commit（一圈结束；radioTask 上下文）：当前行入环+清累积+计行耗时 */
static void wfRowCommit(void)
{
    if (s_wfBuf && s_wfCur)
    {
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        memcpy(s_wfBuf + (size_t)s_wfWr * RADIO_WF_COLS, s_wfCur, RADIO_WF_COLS);
        s_wfWr = (uint16_t)((s_wfWr + 1) % RADIO_WF_ROWS);
        if (s_wfRowsN < RADIO_WF_ROWS) s_wfRowsN++;
        s_wfRowMs = (uint16_t)(millis() - s_wfRowStartMs);
        xSemaphoreGive(s_statusMutex);
    }
    /* 不 memset（§23.9）：本圈 rel==1 桶的左锚依赖上一圈残值（见 seekStep 插值注释）；
     * 环内每列每圈必被覆盖（桶为列的完整划分），无陈旧泄漏。换窗清基线仍在 wfApplyWindowLocked */
    s_wfRowStartMs = millis();
}

/* 取消/代际失效判定（附录 F.6 P0-1 抽共用；v2.17 §21.2 拆分原因定落点）：
 * SC_USER=用户取消（搜台中拨轮/按键/长按、开后台接管）→停扫描当前频点；
 * SC_PAGE=页面失效/换会话 →回起始频率（进页记忆频率语义不变） */
enum SeekCancelWhy { SC_NONE = 0, SC_USER, SC_PAGE };
static SeekCancelWhy seekCancelReason(void)
{
    bool userActive = s_pageActive.load() && (s_pageGen.load() == s_seekToken);
    if (s_seekCancelGen.load() >= s_seekReqGen.load()) return SC_USER;
    if (!userActive) return SC_PAGE;
    return SC_NONE;
}

/* 扫描单步（主循环调用，每步 ~30ms）；返回 true=扫描已结束 */
/* §36.2.4 官方算法逐拍步（非阻塞驱动芯片 SEEK；节拍/取消/静音/统一出口全链复用）。
 * 裸读状态：getStatus(0,0)+currentStatus.resp.READFREQ——禁用 getFrequency()
 * （内部 getStatus(0,1) 带 CANCEL=1 会中止在途 SEEK，getFrequency 实现处既有警示）。 */
static bool libSeekStep(void)
{
    /* 取消：与自研同款原子判定（SC_USER=就地出声；SC_PAGE=回起始频率） */
    SeekCancelWhy cw = seekCancelReason();
    if (cw != SC_NONE)
    {
        seekFinish(cw == SC_USER ? s_freqKhz : s_seekStartFreq,
                   cw == SC_USER ? "cancel-user" : "cancel-page");
        return true;
    }
    /* 首拍：消费 autoscan 波段头首点采样（公共段 fromLo 置位的 s_seekConfirm；二审
     * P0-B——V1 两分支下发车后芯片都不会回评 lo，不消费即系统性丢波段头首点） */
    if (!s_libLaunched)
    {
        if (s_autoscan && s_seekConfirm)
        {
            s_seekConfirm = false;
            autoscanStore(); /* lo 点先存/去重（s_freqKhz=lo，fromLo 已落） */
        }
        s_rx.seekStation(s_seekDirUp ? 1 : 0, s_autoscan ? 0 : 1);
        /* WRAP：普通搜台=1（无台环绕找一圈，自研同语义）；autoscan=0（§35 到尾即停） */
        s_libLaunched = true;
        s_libSkipJudge = 1; /* 发车拍免 VALID 判定（发车前 getStatus(1,0) 清残留+本拍双保险） */
        LOG_PRINTF("[radio] lib seek launched %s wrap=%d S=%lu\n",
                      s_seekDirUp ? "UP" : "DOWN", s_autoscan ? 0 : 1,
                      (unsigned long)s_libStartIdx);
        return false;
    }
    s_rx.getStatus(0, 0);
    uint16_t raw = s_rx.readFreqRaw(); /* 子类裸读（currentStatus=protected） */
    uint32_t f = radioLibToKhz(s_mod, raw);
    if (f != 0) s_freqKhz = f; /* 脏 0 读防护（审查 P2-5）：保留上一值，防取消落点/频率窗取 0 */
    bool bltf = s_rx.getBandLimit();
    uint32_t curIdx = radioFreqToIndex(s_band, s_stepKhz, s_freqKhz);
    /* BLTF 残留防护（审查 P1-2）：上一轮碰帽收尾可能残留 BLTF=1——未观测到清零前，
     * 上升沿计数与电平判据都冻结（autoscan 电平收口在调用侧 gated，见下） */
    if (!bltf) s_libBltfCleared = true;
    if (s_libBltfCleared && bltf && !s_libPrevBltf)
    {
        s_libBltfRises++;
        s_libChipRises++;
        LOG_PRINTF("[radio] lib bltf rise f=%lu idx=%lu S=%lu chip=%u total=%u fence=0\n",
                      (unsigned long)s_freqKhz, (unsigned long)curIdx,
                      (unsigned long)s_libStartIdx, (unsigned)s_libChipRises,
                      (unsigned)s_libBltfRises);
    }
    s_libPrevBltf = bltf;
    if (s_libBltfRises >= 1 && !s_libCrossed &&
        (s_seekDirUp ? curIdx < s_libStartIdx : curIdx > s_libStartIdx))
        s_libCrossed = true; /* 已在绕帽后段（对侧观测证明） */
    if (s_libSkipJudge > 0)
    {
        s_libSkipJudge--; /* 发车/续扫首拍只跟频率不判停 */
        return false;
    }
    /* §36 围栏（2.23.94）：不赌芯片按 AM_SEEK_BAND_* 属性扫（真机 2.23.93：LW 41 点
     * 扫 10s+，吻合芯片默认 520-1710 圈=属性未生效）——READFREQ 一出我方波段界即强制
     * 收本段：autoscan=到波段尾收尾（§35 语义不变）；普通搜台=手动环绕（CANCEL 本段→
     * tune 对端→WRAP=0 重发车，计一次环绕，双环绕/deadline 收口语义不变式仍兜底） */
    if (s_freqKhz > RADIO_BANDS[s_band].hiKhz || s_freqKhz < RADIO_BANDS[s_band].loKhz)
    {
        if (s_autoscan)
        {
            seekFinish(s_seekStartFreq, "round");
            return true;
        }
        s_libBltfRises++; /* 手动环绕等价一次端帽环绕（双环绕收口共用计数） */
        if (s_libBltfRises >= 2)
        {
            seekFinish(s_seekStartFreq, "round");
            return true;
        }
        s_rx.getStatus(1, 1); /* CANCEL 本段（V3：tune 不中止在途 SEEK） */
        s_freqKhz = radioIndexToFreq(s_band, s_stepKhz, s_seekDirUp ? 0 : s_seekCount - 1);
        tuneLibrary(s_mod, s_freqKhz);
        s_rx.getStatus(1, 0);
        s_rx.seekStation(s_seekDirUp ? 1 : 0, 0); /* WRAP=0：出界即围栏收，不靠芯片环绕 */
        s_libSkipJudge = 1;
        s_libPrevBltf = false;
        s_libBltfCleared = false;
        s_libChipRises = 0; /* 围栏后 WRAP=0 的 BLTF=碰端帽，不得污染 WRAP=1 完成事件 */
        LOG_PRINTF("[radio] lib fence wrap -> @%lu rises=%u\n",
                      (unsigned long)s_freqKhz, (unsigned)s_libBltfRises);
        return false;
    }
    /* §37：扫频进度发布（互审 P2-1：围栏判界之后写，出界拍不发布脏值）——
     * 复用自研 s_seekSteps 计数器与 updateSnapshot 发布链，UI 进度文案数据源 */
    s_seekSteps = radioSeekSweepPos(s_seekDirUp, curIdx, s_libStartIdx, s_seekCount);
    RadioLibRoundAct act = radioSeekLibRound(
        s_autoscan, s_seekDirUp, s_libStartIdx, curIdx, s_seekCount - 1,
        s_rx.getStatusValid(), bltf && s_libBltfCleared, s_libBltfRises,
        s_libChipRises, s_libCrossed,
        (millis() - s_libT0Ms) > s_libDeadlineMs);
    switch (act)
    {
    case RLIB_STOP:
        /* VALID 只有与 STC 同拍才证明芯片已自停驻留；VALID 残留/瞬真时回落 seekFinish
         * 的 CANCEL 防护（实现复审 P1，避免撤掉 2.23.91 实锤的 V3 保险） */
        s_libParked = s_rx.getTuneCompleteTriggered();
        seekFinish(s_freqKhz, "stop");
        return true;
    case RLIB_STORE_CONT:
    {
        autoscanStore(); /* 存/去重替换/发现计数复用（s_freqKhz=芯片停台） */
        uint32_t contFreq = s_freqKhz;
#if LIB_SEEK_EVAL_CURRENT
        {
            uint32_t ni = radioFreqToIndex(s_band, s_stepKhz, s_freqKhz) + 1;
            if (ni > s_seekCount - 1)
            {
                seekFinish(s_seekStartFreq, "round");
                return true;
            }
            contFreq = radioIndexToFreq(s_band, s_stepKhz, ni);
        }
#endif
        /* V1=0（默认）：tune 回存台原格再发车，芯片自动从下一频道起评（不重find存台
         * 也不漏邻格台）；顶格台不会到此（RLIB_STORE_ROUND 拦截） */
        s_freqKhz = contFreq;
        tuneLibrary(s_mod, s_freqKhz);
        s_rx.getStatus(1, 0); /* 清存台 tune 的中断残留 */
        s_rx.seekStation(1, 0); /* autoscan 恒向上、WRAP=0 */
        s_libSkipJudge = 1;
        s_libPrevBltf = false;
        s_libBltfCleared = false; /* 续扫重置（BLTF 残留防护对每段发车独立生效） */
        s_libCrossed = false;
        LOG_PRINTF("[radio] lib autoscan cont @%lu found=%u\n",
                      (unsigned long)s_freqKhz, s_status.autoscanFound);
        return false;
    }
    case RLIB_STORE_ROUND:
        autoscanStore(); /* 顶格台先存再收尾（镜像自研「放行存台链再收尾」口径，二审 P2-4） */
        seekFinish(s_seekStartFreq, "round");
        return true;
    case RLIB_ROUND:
        seekFinish(s_seekStartFreq, "round");
        return true;
    case RLIB_NONE:
    default:
        return false;
    }
}

static bool seekStep(void)
{
    /* §36：官方算法闩锁分支（与自研分支互斥；取消/节拍/静音/统一出口全链同款） */
    if (s_seekLibAlgo) return libSeekStep();
    /* 取消判定（v2.17 §21.2）：用户取消落扫描当前频点（动了拨轮=「就停这」，落点即出声），
     * 页面失效/换会话回起始频率（进页记忆语义不变） */
    SeekCancelWhy cw = seekCancelReason();
    if (cw != SC_NONE)
    {
        seekFinish(cw == SC_USER ? s_freqKhz : s_seekStartFreq,
                   cw == SC_USER ? "cancel-user" : "cancel-page");
        return true;
    }
    /* §38 S5 复评拍（置于取消判定后、圈尾判定前；return 阻断本拍推进段）：
     * 每点 tune 已在进入拍完成，驻留 300ms 远超 STC+settle 预算（不调 seekTuneWait）。
     * 过线=相位五元组齐置（互审 P0-1：peakHunt 链依赖 s_seekIdx/s_freqKhz/
     * s_peakBestRssi/s_peakBestIdx 同相位，旧值=圈尾格与榜点脱钩会存错频率） */
    if (s_revalActive)
    {
        if (millis() - s_revalT0Ms < RevalSettleMs) return false; /* 驻留中 */
        s_rx.getStatus(0, 0);
        s_rx.getCurrentReceivedSignalQuality();
        int rssi = s_rx.getCurrentRSSI();
        LOG_PRINTF("[radio] reval point f=%lu rssi=%d snr=%d\n",
                      (unsigned long)s_freqKhz, rssi, s_rx.getCurrentSNR());
        if (radioSeekStopOk(s_mod, s_seekThr, rssi, s_rx.getCurrentSNR()))
        {
            s_revalActive = false;
            s_seekIdx = s_revalList[s_revalIdx].idx;
            s_peakBestRssi = rssi;
            s_peakBestIdx = s_seekIdx;
            s_peakHunt = 2; /* 复评驻留即加强版确认，直走 peakHunt 存/停链 */
            LOG_PRINTF("[radio] reval pass @%lu rssi=%d\n",
                          (unsigned long)s_freqKhz, rssi);
            return false;
        }
        s_revalIdx++;
        if (s_revalIdx < s_revalN)
        {
            s_freqKhz = radioIndexToFreq(s_band, s_stepKhz, s_revalList[s_revalIdx].idx);
            tuneLibrary(s_mod, s_freqKhz);
            s_revalT0Ms = millis();
            return false;
        }
        s_revalActive = false;
        LOG_PRINTF("[radio] reval exhaust -> round\n");
        seekFinish(s_seekStartFreq, "round");
        return true;
    }
    /* §35：autoscan 从 idx0 起步=「先推进后评估」结构下 idx0 由起点采样评、
     * idx1..maxIdx 由步 1..count−1 评——走完 hi 即止（count−1），不环绕回 lo；
     * 普通 seek 仍走满 count 步（环绕回起点=其「找台一圈」语义本身）；
     * ETM 同 autoscan 从波段头→尾（恢复 D3） */
    uint32_t roundSteps = ((s_autoscan || s_etmActive) && !s_wfActive) ? s_seekCount - 1 : s_seekCount;
    /* 互审 P0-1：推进到 maxIdx 那拍首测达标置 confirm，下一拍若先收尾=顶格台
     * （108.0/1701 等合法频道位）复测/过峰存台链被吞、系统性漏存——须放行复测
     * 后再收尾（过峰存台后下一拍自然命中）；普通 seek 维持旧口径零影响；
     * 恢复互审 P1-2：ETM 同款扩（顶格台复测放行后才进圈尾收尾） */
    if (s_seekSteps >= roundSteps && s_peakHunt == 0 &&
        (!(s_autoscan || s_etmActive) || !s_seekConfirm)) /* §27：peakHunt 拍不计圈尾（可跨圈取峰） */
    {
        if (s_wfActive)
        {
            /* 瀑布：一圈=一行，commit 后立即下一圈（持续扫；不出声不停车不走 seekFinish） */
            wfRowCommit();
            s_seekSteps = 0;
            return false;
        }
        /* ETM 圈尾：未闭合段 flush 后收尾（复评/peakHunt 为 autoscan/seek 专属，
         * ETM 分支自闭环——恢复 §4.1 分流 2） */
        if (s_etmActive)
        {
            uint32_t bestIdx = 0;
            if (radioEtmFlushSeg(&s_etmSeg, radioEtmMinSeg(s_mod, s_stepKhz), &bestIdx))
                etmHitAdd(bestIdx);
            seekFinish(s_seekStartFreq, "etm");
            return true;
        }
        /* §38 S5 圈尾复评入口（门控=榜非空即复评，互审 P1-4：普通搜台走到圈尾=一圈
         * 未停台；autoscan 走到圈尾可能存过台但复测失败的漏存点仍在榜里）——每点
         * 驻留 300ms 复评，全不过线才原收尾；s_revalDone 只复评一轮防循环 */
        if (s_mod == MOD_AM && s_revalN > 0 && !s_revalDone)
        {
            s_revalDone = true;
            s_revalActive = true;
            s_revalIdx = 0;
            s_freqKhz = radioIndexToFreq(s_band, s_stepKhz, s_revalList[0].idx);
            tuneLibrary(s_mod, s_freqKhz);
            s_revalT0Ms = millis();
            LOG_PRINTF("[radio] reval begin n=%u\n", (unsigned)s_revalN);
            return false;
        }
        /* 一圈结束：普通搜台停在起始频率；存台扫描存满圈同样回起始频率 */
        seekFinish(s_seekStartFreq, "round");
        return true;
    }
    /* 候选复测：停留原频点重读一次信号质量（不推进索引） */
    if (s_seekConfirm)
    {
        s_seekConfirm = false;
        /* §17.22：FM 小节拍（5ms）下补足复测过滤窗——原 30ms 节拍兼职瞬态过滤，防噪声点假停；
         * §38 S3：AM 同补 25ms（AM 无此窗时复测距首测仅 ~45ms，衰落/未稳读数双落榜） */
        if (!s_wfActive && (s_mod == MOD_FM || s_mod == MOD_AM))
            vTaskDelay(pdMS_TO_TICKS(25));
        s_rx.getStatus(0, 0);
        s_rx.getCurrentReceivedSignalQuality();
        if (radioSeekStopOk(s_mod, s_seekThr, s_rx.getCurrentRSSI(), s_rx.getCurrentSNR()))
        {
            /* ETM 分流（恢复互审 P1-3）：复测达标落点判决（值取复测拍），不 peakHunt、
             * 不 autoscanStore；段闭合输出经 etmHitAdd 落表（P1-4 唯一入口） */
            if (s_etmActive)
            {
                etmCurvePut(s_seekIdx, s_rx.getCurrentRSSI()); /* 复测值覆盖首测（波形终值） */
                uint32_t bestIdx = 0;
                if (radioEtmPoint(&s_etmSeg, true, s_seekIdx,
                                  (uint8_t)s_rx.getCurrentRSSI(), (uint8_t)s_rx.getCurrentSNR(),
                                  radioEtmMinSeg(s_mod, s_stepKhz), &bestIdx))
                    etmHitAdd(bestIdx);
                return false;
            }
            /* §27 A：确认通过后进入越峰（不停台）——沿方向再走 2 格，峰值点为停/存候选 */
            s_peakHunt = 2;
            s_peakBestRssi = s_rx.getCurrentRSSI();
            s_peakBestIdx = s_seekIdx;
            LOG_PRINTF("[radio] peak hunt start @%lu rssi=%d\n",
                          (unsigned long)s_freqKhz, s_peakBestRssi);
            return false;
        }
        else
        {
            LOG_PRINTF("[radio] seek retest fail @%lu rssi=%d snr=%d\n",
                          (unsigned long)s_freqKhz, s_rx.getCurrentRSSI(), s_rx.getCurrentSNR());
            /* ETM 分流（恢复互审 P1-3）：复测失败=瞬态，段在此闭合（否则相邻合格点
             * 跨失败点续段会把两台并一台） */
            if (s_etmActive)
            {
                uint32_t bestIdx = 0;
                if (radioEtmPoint(&s_etmSeg, false, s_seekIdx,
                                  (uint8_t)s_rx.getCurrentRSSI(), (uint8_t)s_rx.getCurrentSNR(),
                                  radioEtmMinSeg(s_mod, s_stepKhz), &bestIdx))
                    etmHitAdd(bestIdx);
            }
        }
        /* 复测不过：瞬态残留，落入下方继续推进 */
    }
    /* 下一个候选频点：瀑布=窗口基址环绕（附录 E P0-1：绝对索引+窗口内循环，
     * 勿落全波段环绕——W0~W3 会第一拍脱窗扫到波段底）；seek=全波段环绕（原逻辑） */
    if (s_wfActive)
    {
        s_seekIdx = radioWfNextIdx(s_wfLoIdx, (uint16_t)s_seekCount, s_seekIdx);
    }
    else
    {
        uint32_t maxIdx = s_seekCount - 1;
        s_seekIdx = s_seekDirUp ? (s_seekIdx >= maxIdx ? 0 : s_seekIdx + 1)
                                : (s_seekIdx == 0 ? maxIdx : s_seekIdx - 1);
    }
    s_seekSteps++;
    s_freqKhz = radioIndexToFreq(s_band, s_stepKhz, s_seekIdx);
    tuneLibrary(s_mod, s_freqKhz);
    /* §17.22：WF 与 FM 搜台共用 STC 完成门+12ms 稳定——FM 原靠库尾延时 30ms 垫读数，
     * 归零后由本段承担（读数时距与旧口径持平）；§38 S1：AM 同门（§24 自证 30ms 时代
     * 「首拍+复测双双读到未稳 SNR→弱台全漏」，45ms 节拍是缓解非根治） */
    uint32_t stcW = 0; /* §38：STC 门耗时（amdiag 取证 AM STC 分布，互审 P1-3） */
    if (s_wfActive || s_mod == MOD_FM || s_mod == MOD_AM)
    {
        /* §23.7：轮询 STC（tune complete）替代定长等待；INTACK=1 清上一频点残留
         * （对进行中 tune 无害，完成时重置位），INTACK=0 保留轮询读 */
        stcW = seekTuneWait();
    }
    s_rx.getStatus(0, 0);
    s_rx.getCurrentReceivedSignalQuality();
    if (s_wfActive)
    {
        /* 瀑布：每点一拍（不复测不停台），RSSI 区间填充列桶（附录 E P1-1：
         * 桶=[rel*COLS/count, (rel+1)*COLS/count) 整段取 max——窄档 25 点在
         * 304 列上单点成柱会是稀疏竖线阵；count≥COLS 时退化为单桶=原降采样） */
        uint8_t v = sigClamp8(s_rx.getCurrentRSSI());
        /* bit7=强台黄标（§23.7/23.8：45 直黄 / 40~44 段 SNR≥15 佐证）。UI 侧 (v&0x7F) 取
         * 强度、&0x80 染黄——本桶各列按插值后列值≥40 渐染，防黄柱增宽 */
        bool yellow = (v >= WF_YELLOW_RSSI_DIRECT ||
                       (v >= WF_YELLOW_RSSI && sigClamp8(s_rx.getCurrentSNR()) >= WF_YELLOW_SNR));
        uint32_t rel = s_seekIdx - s_wfLoIdx;
        uint32_t c0 = rel * RADIO_WF_COLS / s_seekCount;
        uint32_t c1 = (rel + 1) * RADIO_WF_COLS / s_seekCount;
        if (c1 <= c0) c1 = c0 + 1;
        if (c1 > RADIO_WF_COLS) c1 = RADIO_WF_COLS;
        /* §23.9 桶内线性插值（阶梯→斜坡）：本桶各列从「左邻值」线性过渡到本点值。
         * 左邻=前一桶末列：rel≥2 时是同一圈刚填的前一点值；rel==1 时该列尚未被本圈写，
         * 恰为上一圈窗口首点值（commit 不再 memset，见 wfRowCommit）——无缝且零额外状态。
         * 行首桶（rel=0，最后填）无左邻=平铺。不做 3-tap 类平滑：保峰不削台（VBW 式平滑
         * 会压窄峰）。对齐 gqrx 频谱 polyline；SDR++ 瀑布最近邻（缩小 max 聚合），
         * 我们是点→多列的放大场景，插值是正解 */
        uint8_t left = (c0 > 0) ? (s_wfCur[c0 - 1] & 0x7F) : v;
        uint32_t span = c1 - c0;
        for (uint32_t c = c0; c < c1; c++)
        {
            int32_t val = (int32_t)left +
                          ((int32_t)v - (int32_t)left) * (int32_t)(c - c0 + 1) / (int32_t)span;
            uint8_t out = (uint8_t)val;
            if (yellow && out >= WF_YELLOW_RSSI) out |= 0x80;
            s_wfCur[c] = out;
        }
        return false;
    }
    /* §39 AM 收敛驻留（互审 P1-1 钉死：WF 块后、amdiag/喂榜前，复读值供下游）：
     * 可疑频点指纹=RSSI 过门但 SNR 未过（收敛中台位；AN332 无 AM 收敛规格，12ms
     * settle 系 FM 口径外推）。同拍驻留 50ms 复读一次再走既有 stopOk 判定——判定
     * 逻辑零改动只补时间；驻留不可能放宽判据（噪声点过门必须复读时 SNR≥amSnr）。
     * peakHunt 拍显式排除；复评态全路径 return 天然不可达；复读必配对 quality 读
     * （getter 读缓存） */
    if (s_mod == MOD_AM && s_peakHunt == 0 &&
        (int)s_rx.getCurrentRSSI() >= (int)s_seekThr.amRssi &&
        (int)s_rx.getCurrentSNR() < (int)s_seekThr.amSnr)
    {
        int rssi0 = s_rx.getCurrentRSSI(), snr0 = s_rx.getCurrentSNR();
        vTaskDelay(pdMS_TO_TICKS(SeekAmSuspectDwellMs));
        s_rx.getStatus(0, 0);
        s_rx.getCurrentReceivedSignalQuality();
        s_amDwellN++;
        LOG_PRINTF("[radio][amdiag] dwell f=%lu rssi=%d->%d snr=%d->%d step=%u/%u\n",
                      (unsigned long)s_freqKhz, rssi0, s_rx.getCurrentRSSI(),
                      snr0, s_rx.getCurrentSNR(),
                      (unsigned)s_seekSteps, (unsigned)s_seekCount);
    }
    /* §24 取证：AM 搜台能量概览（每 10 点一行——全频段 RSSI≈0 = 接收链死/天线，
     * RSSI 正常不达标 = 判定问题；ANTCAP 修复生效性据此判读） */
    if (s_mod != MOD_FM && (s_seekSteps % 10) == 0)
        LOG_PRINTF("[radio][amdiag] scan %lu rssi=%d snr=%d step=%u/%u stcW=%lu\n",
                      (unsigned long)s_freqKhz, s_rx.getCurrentRSSI(), s_rx.getCurrentSNR(),
                      (unsigned)s_seekSteps, (unsigned)s_seekCount, (unsigned long)stcW);
    /* §38 S5 复评榜喂点（互审 P0-1 衍生约束：peakHunt/复评态不喂——peakHunt 拍在
     * 上方分支已 return，复评态在函数头已 return，此处天然仅推进拍到达）；
     * ETM 不喂（复评为 autoscan/seek 专属，恢复 §4.1 分流 1） */
    if (s_mod == MOD_AM && !s_wfActive && !s_etmActive && !s_revalActive && s_peakHunt == 0)
        s_revalN = radioSeekRevalFeed(
            s_revalList, s_revalN, RADIO_SEEK_REVAL_N,
            radioFreqToIndex(s_band, s_stepKhz, s_freqKhz),
            s_rx.getCurrentRSSI(), RADIO_SEEK_REVAL_FLOOR);
    /* §27 A：peakHunt 拍——本格 RSSI 与峰值比较；2 格走完停/存峰值点。
     * peakHunt 期间不再触发停台判定（避免越峰途中二次进入确认态） */
    if (s_peakHunt > 0)
    {
        int rssi = s_rx.getCurrentRSSI();
        if (rssi > s_peakBestRssi)
        {
            s_peakBestRssi = rssi;
            s_peakBestIdx = s_seekIdx;
        }
        if (--s_peakHunt == 0)
        {
            uint32_t peakFreq = radioIndexToFreq(s_band, s_stepKhz, s_peakBestIdx);
            LOG_PRINTF("[radio] peak hunt -> @%lu rssi=%d (trigger %lu)\n",
                          (unsigned long)peakFreq, s_peakBestRssi, (unsigned long)s_freqKhz);
            if (s_autoscan)
            {
                if (peakFreq != s_freqKhz)
                {
                    s_freqKhz = peakFreq;
                    tuneLibrary(s_mod, s_freqKhz); /* 探头落到峰值点（下一圈从此续扫） */
                    s_rx.getStatus(0, 0);
                }
                autoscanStore(); /* 存峰值点（去重替换逻辑见 autoscanStore §27 C） */
                return false;    /* 继续扫 */
            }
            seekFinish(peakFreq, "stop"); /* 普通搜台：停峰值点出声 */
            return true;
        }
        return false;
    }
    if (radioSeekStopOk(s_mod, s_seekThr, s_rx.getCurrentRSSI(), s_rx.getCurrentSNR()))
    {
        if (s_etmActive) etmCurvePut(s_seekIdx, s_rx.getCurrentRSSI()); /* 首测值（复测达标时覆盖） */
        LOG_PRINTF("[radio] seek cand @%lu rssi=%d snr=%d\n",
                      (unsigned long)s_freqKhz, s_rx.getCurrentRSSI(), s_rx.getCurrentSNR());
        s_seekConfirm = true; /* 首测达标：停留一拍复测，复测过才停/存 */
        return false;
    }
    /* ETM 分流（恢复 §4.1 分流 4）：首测不达标点判决（false；前段可能在此闭合产出） */
    if (s_etmActive)
    {
        etmCurvePut(s_seekIdx, s_rx.getCurrentRSSI()); /* 噪底点也入波形（全景曲线） */
        uint32_t bestIdx = 0;
        if (radioEtmPoint(&s_etmSeg, false, s_seekIdx,
                          (uint8_t)s_rx.getCurrentRSSI(), (uint8_t)s_rx.getCurrentSNR(),
                          radioEtmMinSeg(s_mod, s_stepKhz), &bestIdx))
            etmHitAdd(bestIdx);
    }
    return false;
}

/* 扫描/调谐槽结束恢复：withAmp 动态判定——ENTER 屏障关了功放则恢复需拉高 */
static void tuneReleaseEnd(void)
{
    xSemaphoreTake(s_pageMutex, portMAX_DELAY);
    bool ok = s_pageActive.load() && s_pageGen.load() == s_seekToken;
    if (ok)
    {
        s_tuneMuted = false;
        if (s_ampDownByBarrier)
        {
            applyAudioStateLocked(true); /* 含功放拉高 */
            s_ampDownByBarrier = false;
        }
        else
        {
            applyMuteOnlyLocked();
        }
    }
    /* 失败：保持 tuneMuted=true 不写芯片（离页窗口绝不出声）；屏障标志保留给收尾 */
    xSemaphoreGive(s_pageMutex);
}

/* ===== 波段/模式切换（跨模式重上电协议；v2 参数化 mod） =====
 * mod 归一化：VHF 波段固定 FM；LSB/USB 走按需 patch 载入（失败防御性回落 AM）
 * 竞态防护（互审 P1）：入口强制收尾进行中的扫描，避免与 seekStep 交错 */
static void bandSwitch(uint8_t newBand, uint8_t newMod, uint32_t pageGen)
{
    if (s_seeking) seekFinish(s_seekStartFreq, "cancel");
    /* 瀑布帧随波段失效（频率轴变了旧行无意义）；ETM 结果同失效（清表在 seekFinish
     * 之后——早于收尾会被 ETM 兜底 flush 回写，恢复互审 P1-10 顺序定案） */
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_wfRowsN = 0;
    s_wfLoKhz = s_wfHiKhz = s_wfCenterKhz = 0; /* 窗口导出同清（附录 E P1-2 生命周期） */
    s_etmCount = 0;
    s_etmBand = 0xFF;
    xSemaphoreGive(s_statusMutex);
    etmSetState(ETM_IDLE);

    /* mod 合法性归一化 */
    const RadioBandInfo &bi = RADIO_BANDS[newBand];
    uint8_t m = newMod;
    if (bi.baseMod == MOD_FM) m = MOD_FM; /* VHF 固定 FM */
    else if (m != MOD_AM && m != MOD_LSB && m != MOD_USB) m = MOD_AM;

    /* 提交侧已过滤 pageGen；长操作前/后再校验 */
    {
        xSemaphoreTake(s_pageMutex, portMAX_DELAY);
        bool ok = s_pageActive.load() && s_pageGen.load() == pageGen;
        xSemaphoreGive(s_pageMutex);
        if (!ok) return;
    }
    xSemaphoreTake(s_pageMutex, portMAX_DELAY);
    s_tuneMuted = true;
    /* v7 切声序列（2026-11-04 用户定案策略：先关功放，再关硬件静音）：
     * 步骤0 芯片软静音（无声学边沿，先压信号）→ 步骤1 关功放（输入已静）→
     * 步骤2 IO3 拉高——【关键：功放已关=IO3 边沿咔哒被物理隔绝】（x1 实验：
     * IO3 边沿自身响=元凶一号；IO10 边沿单方向响=元凶二号，x2 实验）。IO3 的
     * 两个边沿（此处拉高+尾部拉低）全部落在功放关闭期，咔哒到不了扬声器 */
    if (!s_poweredDown) s_rx.setAudioMute(true);
    if (radio_diagCutDelayMs) /* x6 诊断：chip mute→amp off 间等待（静音生效时间实验） */
        vTaskDelay(pdMS_TO_TICKS(radio_diagCutDelayMs));
    digitalWrite(PIN_AMP_EN, LOW); /* 步骤1：关功放（页活跃前提原为开态，账本同步） */
    s_ampOn = false;
    s_ampModeApplied = false; /* NS4160 关断不记忆：下次开门重补脉冲（方案 §4.2） */
    extMuteHold("band"); /* 步骤2：IO3 拉高（走窗账本；此时功放已关=边沿咔哒隔绝） */
    xSemaphoreGive(s_pageMutex);

    bool modChanged = (m != s_mod);
    /* 防抖窗口内切波段：先落盘当前波段参数（自由值方案 §3.3 互审 P2-2）——
     * 否则下行覆写 RAM 态后，g2/d2/q2 的 1.5s 窗口内编辑随切波段丢失 */
    if (s_lastUserTuneMs != 0)
    {
        nvsFlushNow();
        s_lastUserTuneMs = 0;
    }
    uint8_t oldBand = s_band;
    s_band = newBand;
    s_mod = m;
    if (newBand != oldBand)
    {
        /* s_presetNames 只有当前波段一份：先清旧波段名字，再让 reload 装新波段。
         * 否则 reload 的文件缺失/损坏/savePend 提前返回会把上一段同槽位名留给新段
         * （2026-11-20 完成度审查 P1-2）。 */
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        if (s_presetNames)
            memset(s_presetNames, 0, (size_t)RADIO_PRESET_N * sizeof(s_presetNames[0]));
        xSemaphoreGive(s_statusMutex);
    }
    if (m != MOD_FM)
        s_lastAmBand = newBand; /* 记忆最近 AM 波段（「模式」切回 AM 的落点） */
    /* 恢复该波段记忆参数（频率/步进/带宽/增益/降噪/静噪/拍频） */
    nvsLoadBandParams(newBand);
    presetReloadFromStore(newBand, false); /* 预置频率+名称随波段重载（FS 真源；§29 F4 装载保护生效） */
    rdsClear();

    /* SSB 域建立序（方案 §1.2，互审 P0-1/P0-2）：ensurePowered 建 AM 域 →
     * 按需载 patch（幂等，~1s）→ 重应用属性（patch 重上电复位）→ setSSB → BFO → 调谐 */
    uint32_t bsT0 = millis();        /* §17.19 A：切台全程耗时机（真机参数校准锚点） */
    s_rx.setMaxDelaySetFrequency(0); /* §17.19 A：调谐尾延时归零（wfScanTiming 先例；只降状态读精度，
                                      * 调谐完整性由尾部 F2b 校验收口）——恢复点在末次调谐后 */
    bool wasDown = s_poweredDown; /* 方案 §2.1 分档捕获（互审 P1-1：须在 ensurePowered
                                   * 前；收音机页活跃内恒 false，防御位） */
    bool pwrOk = ensurePowered(newBand, m); /* 重上电（含 lastMode 陷阱处理 / chipMark 维护）；
                                             * false=探址失败芯片不可达（硬下电方案 §3.3） */
    if (pwrOk)
    {
        /* v6：FM 域 setFM 库内无条件重上电（SI4735.cpp:790）会复位 mute 属性——
         * 复轨完成后第一笔 I2C 立即补写静音，把失控窗压到 <5ms（功放保持开场景
         * 的唯一残留暴露面） */
        if (!s_poweredDown) s_rx.setAudioMute(true);
        if (m == MOD_LSB || m == MOD_USB)
        {
            if (!ensurePatchLoaded())
                m = s_mod = MOD_AM; /* 载入失败回落 AM（库无失败信号，防御位） */
        }
        applyBandConfig(m);              /* 重应用属性（每波段记忆档位；SSB 在 patch 后跑） */
        if (m == MOD_LSB || m == MOD_USB)
        {
            s_rx.setSSB(m == MOD_USB ? 2 : 1); /* P0-2 补齐：USBLSB 位（1=LSB 2=USB），无 powerDown patch 保持 */
            chipMarkSSB();
            if (modChanged)
                s_rx.setSSBBfo(s_bfoHz);     /* SSB 拍频随模式建立 */
        }
        tuneLibrary(m, s_freqKhz);
    }
    s_rx.setMaxDelaySetFrequency(MAX_DELAY_AFTER_SET_FREQUENCY); /* §17.19 A：恢复全局口径（此后本函数无常态调谐） */
    if (pwrOk)
    {
        s_rx.getStatus(0, 0);
        /* §17.19 A：原 200ms 定长静音窗 → F2b STC 门+回读校验（故障自动重调）+40ms 余量。
         * F2b 由「事后兜底」升为「静音窗收口」——§8 分层设计本意（校验不过=自动补调，不退回失谐） */
        tuneVerifyWithRetry(1, "band");
        /* §2.1 分档：跨调制/复轨走加长档（patch 重载/重上电音频链爬升慢，40ms 在
         * 部分机型爆音；wasDown 为防御位，跨域必被 modChanged 覆盖——互审 P1-1）。
         * :2396 patch 载入失败回落 AM 时 modChanged 已按原 m 算好，偏保守多给，接受 */
        bool repower = modChanged || wasDown;
        vTaskDelay(pdMS_TO_TICKS(repower ? RADIO_BAND_SETTLE_REPOWER_MS : RADIO_BAND_SETTLE_MS));
    }
    else
        LOG_PRINTLN("[radio] bandSwitch: rail up FAIL —— stay poweredDown");
    LOG_PRINTF("[radio] bandSwitch -> %u took=%lums\n",
                  (unsigned)newBand, (unsigned long)(millis() - bsT0));

    xSemaphoreTake(s_pageMutex, portMAX_DELAY);
    bool ok = pwrOk && s_pageActive.load() && s_pageGen.load() == pageGen;
    /* x9 诊断（互审 Phase2 候选3）：轮盘槽非空=用户还在转，不出声（保持静音态：
     * 功放关+IO3 窗挂+芯片静音，下一刀头部幂等重入）——消刀间出声 blip；停手后
     * 最后一次 bandSwitch 尾部槽已空→正常出声，无哑窗 */
    bool blipGate = radio_diagPendingGate && radio_diag_wheel_pending();
    if (ok && blipGate)
    {
        LOG_PRINTLN("[radio] band gate: pending wheel req, stay muted");
    }
    else if (ok)
    {
        /* v7 出声序列（切声序列的镜像）：步骤3 IO3 先释放（功放还关着=IO3 边沿
         * 咔哒被隔绝）→ 步骤4 开功放（芯片静音在挂=输入静音态，上电瞬态最小）→
         * 步骤5 功放稳定窗 → 步骤6 芯片解静音=出声。IO10 上电方向边沿若响，发生
         * 在输入静音期（剩余唯一候选，方向待用户 x2 实验确认） */
        s_tuneMuted = false;
        extMuteRelease("band"); /* 步骤3：IO3 拉低（功放还关=咔哒隔绝） */
        digitalWrite(PIN_AMP_EN, HIGH); /* 步骤4：开功放 */
        s_ampOn = true;
        if (!(s_userMuted || s_tuneMuted)) /* 步骤5：功放稳定窗（解静音后本就无声则跳过） */
            vTaskDelay(pdMS_TO_TICKS(radio_diagAmpSettleMs ? radio_diagAmpSettleMs
                                                           : RADIO_AMP_SETTLE_MS));
        else
            vTaskDelay(pdMS_TO_TICKS(2)); /* 跳窗也留 2ms：CTRL 退出关断识别 ≥1ms */
        ampModeEnsure(AMP_SRC_FM); /* 步骤5.5：模式补脉冲（方案 §4.3 挂点2，步骤6 解静音前；SI4732 域） */
        applyMuteOnlyLocked(); /* 步骤6：芯片解静音=出声（含用户静音语义） */
    }
    else
    {
        /* fail：保持静音态——IO3 窗释放（功放还关=咔哒隔绝），功放保持关+芯片静音
         * （切换失败=静音合理；离页断声由 PP_LEAVE 链收口） */
        s_tuneMuted = true;
        applyMuteOnlyLocked();
        extMuteRelease("band");
    }
    xSemaphoreGive(s_pageMutex);
    updateSnapshot();
}

/* ===== 离页收尾 ===== */
static void leaveFinalizeOnce(void)
{
    uint32_t targetGen = s_leaveReqGen.load();
    /* RDS 清零 + 搜台状态复位 + autoscan 脏数据落盘 */
    rdsClear();
    if (s_seeking) seekFinish(s_seekStartFreq, "cancel");
    /* ETM 兜底（恢复互审 P0-4 第 3 防线）：seekFinish 门已覆盖扫描中路径；此处拦
     * 「etmStart 早退后 s_etmActive 残留」等异常态，防劫持后续 autoscan */
    if (s_etmActive)
    {
        s_etmActive = false;
        etmSetState(ETM_IDLE);
    }
    if (s_dirtyPresets) nvsFlushNow();
    /* NVS flush（单次） */
    nvsFlushNow();
    /* 仅代际匹配才推进（flush 失败不推进，由退避重试） */
    if (s_leaveReqGen.load() == targetGen)
        s_leaveDoneGen.store(targetGen);
}

/* ===== 跨模块请求应用（radioTask 上下文；latest-wins，免疫队列积压） ===== */
/* ===== §28 广播地区切换（radioTask 上下文；s_regionReq 原子槽消费） =====
 * 离页/关机态全程安全（4 轮快审核对）：改表/清数据/落盘均纯 RAM 或 FS；
 * 唯一 I2C 点（tune）与 seekFinish 的 tuneLibrary 均 page_active/扫描中门控。
 * handler 不带 bandSwitch 的 pageActive&&pageGen 前置守门——离页正是常态入口。 */
static void regionApplyNow(uint8_t regionId)
{
    /* 1. 收尾进行中扫描（仅扫描中才发生——seekFinish 含 tuneLibrary 发 I2C，
     *    扫描中芯片必然在跑；离页掉电态 s_seeking 必 false） */
    if (s_seeking)
        seekFinish(s_seekStartFreq, "cancel");
    /* 瀑布帧随波段范围失效（bandSwitch 先例：旧行频率轴对新表无意义）；ETM 结果
     * 同失效（lo/hi 变化旧结果可能越界；同锁清，恢复互审 P1-10） */
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_wfRowsN = 0;
    s_wfLoKhz = s_wfHiKhz = s_wfCenterKhz = 0;
    s_etmCount = 0;
    s_etmBand = 0xFF;
    xSemaphoreGive(s_statusMutex);
    etmSetState(ETM_IDLE);
    /* 清调谐槽（波段不变时 bandSwitch 天然过滤失效，残留槽可落地越界频率） */
    s_slot.valid = false;

    /* 2. 应用地区（RadioBands 单写者协议：radioTask 唯一写侧；单次整表 memcpy） */
    uint32_t mask = (regionId == (uint8_t)RG_DEF) ? radioRegionReset()
                                                  : radioRegionApply(regionId);
    s_region = regionId;

    /* 3. 当前频率 clamp——无条件执行（4 轮快审 P0-1：离页也做，纯 RAM 无 I2C；
     *    下方 flush 落盘的即 clamp 后值，回页 setFM 必收界内频率） */
    uint32_t oldFreq = s_freqKhz;
    if (!radioBandFreqIn(s_band, s_freqKhz))
        s_freqKhz = RADIO_BANDS[s_band].defaultKhz;
    else
        s_freqKhz = radioAlignDown(s_band, s_stepKhz, s_freqKhz); /* 界内保持网格吸附 */

    /* 4. 掩码受影响波段（lo/hi 变化者）预置重 clamp——与当前波段解耦
     *    （在 MW 波段切日本也要清 VHF 越界台）；每台对齐删除台路径四件套 */
    bool presetChanged = false;
    int regionCleared = 0; /* §29 F5：清台计数（判别日志——T3「切地区清台被记作丢台」对账） */
    if (mask)
    {
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        for (uint8_t b = 0; b < BAND_COUNT; b++)
        {
            if (!(mask & (1u << b)))
                continue;
            for (int p = 0; p < RADIO_PRESET_N; p++)
            {
                uint32_t pf = s_presets[b][p];
                if (pf != 0 && !radioBandFreqIn(b, pf))
                {
                    s_presets[b][p] = 0;
                    regionCleared++;
                    if (b == s_band)
                    {
                        s_presetNames[p][0] = 0;
                        if (s_presetIdx == (int8_t)(p + 1))
                            s_presetIdx = 0;
                    }
                    presetChanged = true;
                }
            }
        }
        if (presetChanged)
        {
            s_dirtyPresets = true;
            s_status.presetVer++; /* 列表/黄点失效信号（删除台路径同款） */
        }
        xSemaphoreGive(s_statusMutex);
    }
    /* FS 写穿（受影响波段整表一次；ALL=19 无 FS 域走 NVS dirty 先例；
     * 写失败置独立 clamppend 位图——严禁复用 s_clearPend：其消费=整波段清空） */
    if (mask)
    {
        for (uint8_t b = 0; b < BAND_COUNT; b++)
        {
            if (!(mask & (1u << b)) || b >= CFG_BAND_MAX)
                continue;
            RadioPresetSlot *in = presetWork(); /* 批2：栈数组→工作缓冲（互审 C-P0-1） */
            if (!in)
                break; /* OOM：mask 位保留，补做循环重试 */
            uint32_t rev = 0;
            bool exists = false, broken = false;
            configGetRadioBandEx(b, in, &rev, &exists, &broken);
            bool any = false;
            for (int p = 0; p < CFG_SLOTS; p++)
            {
                if (in[p].freqKhz != 0 && !radioBandFreqIn(b, in[p].freqKhz))
                {
                    in[p].freqKhz = 0;
                    in[p].name[0] = 0;
                    any = true;
                }
            }
            if (!any)
                continue; /* 磁盘无越界台（RAM 已清/本就干净）：不写 FS */
            ConfigResult cr = configSetRadioBand(b, in, exists ? rev : 0);
            if (!cr.ok)
            {
                s_clampPend |= (1u << b); /* radioTask 补做循环幂等重试 */
                prefSaveClampPend();
                LOG_PRINTF("[radio] region clamp FS FAIL band=%u code=%d (clamppend)\n",
                              b, cr.code);
            }
        }
    }

    /* 5. 重调谐仅 page_active（离页掉电态 tune 无意义且扰状态）；同频不重发 */
    if (s_pageActive.load() && !s_poweredDown && s_freqKhz != oldFreq)
    {
        tuneLibrary(s_mod, s_freqKhz);
        s_rx.getStatus(0, 0);
    }

    /* 6. 落盘（region 键+f%d clamp 后频率+pre%d）+ 完成信号 */
    nvsFlushNow();
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_status.region = s_region;
    s_status.regionVer++; /* 设置页 toast/值列驱动（原子槽无反馈问题的完成信号） */
    xSemaphoreGive(s_statusMutex);
    updateSnapshot();
    LOG_PRINTF("[radio] region apply id=%u mask=%lu freq=%lu->%lu cleared=%d\n",
                  regionId, (unsigned long)mask,
                  (unsigned long)oldFreq, (unsigned long)s_freqKhz, regionCleared);
}

/* §28 clamp 补做（radioTask 上下文；主循环挂点仅 !s_seeking+节流）：
 * 重读该波段 rev→重做直比 clamp→configSetRadioBand(expectedRev=rev)，rev 冲突
 * 下轮重试；成功或无 FS 文件即清位 */
static void clampPendRetry(void)
{
    uint32_t pend = s_clampPend;
    if (!pend)
        return;
    for (uint8_t b = 0; b < CFG_BAND_MAX; b++)
    {
        if (!(pend & (1u << b)))
            continue;
        RadioPresetSlot *in = presetWork(); /* 批2：栈数组→工作缓冲（互审 C-P0-1） */
        if (!in)
            return; /* OOM：位保留下次重试 */
        uint32_t rev = 0;
        bool exists = false, broken = false;
        configGetRadioBandEx(b, in, &rev, &exists, &broken);
        if (!exists)
        {
            s_clampPend &= ~(1u << b); /* 无文件=无台可清，位作废 */
            continue;
        }
        bool changed = false;
        for (int p = 0; p < CFG_SLOTS; p++)
        {
            if (in[p].freqKhz != 0 && !radioBandFreqIn(b, in[p].freqKhz))
            {
                in[p].freqKhz = 0;
                in[p].name[0] = 0;
                changed = true;
            }
        }
        if (!changed)
        {
            s_clampPend &= ~(1u << b);
            continue;
        }
        ConfigResult r = configSetRadioBand(b, in, rev);
        if (r.ok)
        {
            s_clampPend &= ~(1u << b);
            if (b == s_band)
            {
                xSemaphoreTake(s_statusMutex, portMAX_DELAY);
                s_status.presetVer++;
                xSemaphoreGive(s_statusMutex);
                updateSnapshot();
            }
            LOG_PRINTF("[radio] clamp pend band=%u done\n", b);
        }
    }
    prefSaveClampPend();
}

/* §29 F3/F4 clearPend+savePend 补做（radioTask 上下文，单写者——原 wprov 轮询退役）：
 * clearPend 先仲裁——RAM 非空=用户已有新数据（转 savePend 回写，撤销清空意图），
 * RAM 空=维持清空意图 configClearRadioBand；savePend 逐槽重放差异槽 configSetRadioSlot
 * （disk-latest 基线天然保留 FS 已有台名，免 rev 免 merge）。主循环挂点仅 !s_seeking+节流 */
static void presetPendRetry(void)
{
    uint32_t cpend = s_clearPend;
    for (uint8_t b = 0; cpend && b < CFG_BAND_MAX; b++)
    {
        if (!(cpend & (1u << b)))
            continue;
        bool ramEmpty = true;
        for (int p = 0; p < RADIO_PRESET_N; p++)
        {
            if (s_presets[b][p] != 0) { ramEmpty = false; break; }
        }
        if (ramEmpty)
        {
            ConfigResult r = configClearRadioBand(b);
            if (r.ok)
            {
                s_clearPend &= ~(1u << b);
                LOG_PRINTF("[radio] clrpend band=%u cleared (RAM empty)\n", b);
            }
            else
                LOG_PRINTF("[radio] clrpend band=%u FS FAIL code=%d (retry)\n", b, r.code);
        }
        else
        {
            /* 新数据推翻旧清空意图：转 savePend（把 RAM 表回写 FS） */
            s_clearPend &= ~(1u << b);
            s_savePend |= (1u << b);
            LOG_PRINTF("[radio] clrpend band=%u revoked (RAM has stations -> savepend)\n", b);
        }
    }
    if (cpend != s_clearPend)
        prefSaveClearPend();
    uint32_t spend = s_savePend;
    for (uint8_t b = 0; spend && b < CFG_BAND_MAX; b++)
    {
        if (!(spend & (1u << b)))
            continue;
        RadioPresetSlot *disk = presetWork(); /* 批2：栈数组→工作缓冲（互审 C-P0-1） */
        if (!disk)
            break; /* OOM：savePend 位保留重试 */
        uint32_t rev = 0;
        bool exists = false, broken = false;
        configGetRadioBandEx(b, disk, &rev, &exists, &broken);
        bool ok = true;
        int n = 0;
        for (int p = 0; p < CFG_SLOTS && ok; p++)
        {
            uint32_t rf;
            xSemaphoreTake(s_statusMutex, portMAX_DELAY);
            rf = s_presets[b][p];
            xSemaphoreGive(s_statusMutex);
            if (rf == 0)
                continue; /* RAM 空槽不动 FS（补写语义：只补台不删台） */
            n++;
            if (disk[p].freqKhz != rf)
            {
                ConfigResult r = configSetRadioSlot(b, (uint8_t)p, rf, disk[p].name); /* 名沿用 FS 基线 */
                if (!r.ok)
                {
                    ok = false;
                    LOG_PRINTF("[radio] savepend band=%u P%02d FS FAIL code=%d (retry)\n",
                                  b, p + 1, r.code);
                }
            }
        }
        if (ok)
        {
            s_savePend &= ~(1u << b);
            LOG_PRINTF("[radio] savepend band=%u done (%d slots)\n", b, n);
            if (b == s_band)
            {
                xSemaphoreTake(s_statusMutex, portMAX_DELAY);
                s_status.presetVer++; /* 列表/黄点失效信号（回写落地） */
                xSemaphoreGive(s_statusMutex);
            }
        }
    }
    if (spend != s_savePend)
        prefSaveSavePend();
}

static void applyCrossModuleRequests(void)
{
    int8_t v = s_powerReq.exchange(-1);
    if (v >= 0)
    {
        /* 2.23.84 曾删 !s_pageActive 守卫修「轮盘切网收串音」；2026-10-23 真机复现
         * NET→FM 无声暴露其代价：请求在切页动画窗入队，执行时收音机页 ENTER 已完成，
         * 于是把刚复电的芯片掉电（[radio] ENTER done: amp=1 后 3ms 即
         * cmd_power: SI4732 powerDown）。现在网收侧已有 500ms 周期重发
         * （NetRadio.cpp 互斥重发块），单发丢失会自愈——恢复守卫：
         * 收音机前台页活跃时拒绝掉电；网收真正接管（收音机页不活跃）时照常执行，
         * 串音修复不回归。极端时序重回收音机页仍由 PP_ENTER→ensurePowered 复电。 */
        if (s_pageActive.load())
        {
            LOG_PRINTLN("[radio] cmd_power ignored (radio page active)");
        }
        else
        {
            if (!s_poweredDown)
            {
                radioHardPowerCut(); /* 硬断电（软关断→30ms→RST 钉低→IO15 拉低，含 IO3 罩窗；
                                      * 网收/推送接管=FM 彻底断电，2026-10-26 用户定案） */
                LOG_PRINTLN("[radio] cmd_power: SI4732 hard power cut");
                updateSnapshot();
            }
            s_bgPlay = false; /* v2.16：网收接管=收音机后台终结（§18.6 P1-2）；标题栏方案 P0-1：移出掉电守卫——掉电态到达的 cmd_power(0) 原先漏清=僵尸位 */
        }
        /* v==1（复电）：页活跃=PP_ENTER→ensurePowered() 既有路径负责（不在此做，
         * 避免与进页链竞争）；**页外=2.24.14 FM 恢复账的后台自动恢复**（推送抢断
         * FM 后推送结束，castSvc release 尾 radio_cmd_power(true) 到达此处——
         * ensurePowered 原频率复电+bg 出声；s_bgPlay 置内存位不走 NVS 偏好接口，
         * 用户回 FM 页 PP_ENTER 正常接管，离页 bg 语义延续）。 */
        if (v == 1 && !s_pageActive.load() && s_poweredDown)
        {
            if (ensurePowered(s_band, s_mod))
            {
                xSemaphoreTake(s_pageMutex, portMAX_DELAY);
                tuneVerifyWithRetry(1, "bgRestore");
                s_bgPlay.store(true); /* 页外出声=bg 运行位（§18.6 P0-1：bg 出声中功放不拉低） */
                applyAudioStateLocked(true);
                xSemaphoreGive(s_pageMutex);
                LOG_PRINTLN("[radio] bgRestore: FM back on air (push ended)");
            }
            else
            {
                LOG_PRINTLN("[radio] bgRestore: ensurePowered FAIL (rail/probe)");
            }
        }
    }
    v = s_ampHoldReq.exchange(-1);
    if (v >= 0)
    {
        s_ampHold = (v != 0);
        if (s_ampHold)
        {
            if (!s_pageActive.load()) /* 页面互斥：收音机页活跃时不接管 */
            {
                bool wasOn = s_ampOn; /* 归属探针（方案 §11.2 A6）：FM 后台窗 take 先 hold 后 power(false)
                                       * 时会出现「功放已开仍消费 hold」——正常应被影子态短路（applied=true），
                                       * 此处仅取证，不改变行为 */
                digitalWrite(PIN_AMP_EN, HIGH);
                s_ampOn = true;
                if (wasOn && !s_ampModeApplied)
                    LOG_PRINTLN("[radio] amp_hold while amp on (bg?) - re-ensure");
                /* 挂点3（方案 §4.3）：开门后 ≥1ms 再补脉冲；此刻流连接尚未开始=无 PCM
                 * （netDacPower(true) 在 hold 请求之前、连接成功在其后），FM 不在本页=双源皆静。
                 * 自动档下本挂点=5102 路径 → D 类（方案 §11） */
                vTaskDelay(pdMS_TO_TICKS(2));
                ampModeEnsure(AMP_SRC_5102);
            }
        }
        else if (!s_pageActive.load() && !s_bgPlay.load()) /* 交还：非收音机页且非后台（v2.16：bg 出声中不许拉低，§18.6 P0-1） */
        {
            digitalWrite(PIN_AMP_EN, LOW);
            s_ampOn = false;
            s_ampModeApplied = false; /* 关断不记忆：下次开门重补（方案 §4.2） */
        }
        LOG_PRINTF("[radio] amp_hold=%d pageActive=%d -> amp=%d powered=%d\n",
                      (int)s_ampHold, (int)s_pageActive.load(), (int)s_ampOn, (int)!s_poweredDown);
        updateSnapshot();
    }
    /* §28 广播地区（latest-wins 原子槽；0=无请求，合法 id=1..5/0xFF） */
    uint8_t rg = s_regionReq.exchange(0);
    if (rg != 0)
        regionApplyNow(rg);
}

/* ===== §17.19 B 轮盘波段 latest-wins 单槽（快转只落最终值，不排队积压） =====
 * 提交（UI 线程）=先写 gen 后写 band（band 为提交点）；消费（radioTask 每圈顶部）=
 * 双读校验后 CAS 清槽。快转期间新值覆盖旧值——被顶掉的中间波段请求自然消失。
 * 与队列 RCMD_BAND 并行的原因：queue 语义=逐条执行（5 连转=5 次完整切换积压），
 * 槽语义=只认最新（手停→出声 = 最后切换剩余时间）。 */
static std::atomic<uint32_t> s_wheelBandReq{0xFFFFFFFFu}; /* 0xFFFFFFFF=空槽 */
static std::atomic<uint32_t> s_wheelBandGen{0};

bool radio_diag_wheel_pending(void) { return s_wheelBandReq.load() != 0xFFFFFFFFu; }

static void consumeWheelBandReq(void)
{
    uint32_t b1 = s_wheelBandReq.load();
    if (b1 == 0xFFFFFFFFu) return;
    /* xA 诊断（UI-only 实验）：丢弃落地请求但照常清槽——轮盘动画/机械照跑，
     * 切波段音频动作全无；若仍闻每格咔哒=源在 UI/电源/机械而非音频链 */
    if (radio_diagSuppressBand)
    {
        uint32_t expect = b1;
        s_wheelBandReq.compare_exchange_strong(expect, 0xFFFFFFFFu);
        LOG_PRINTF("[diag] suppress band %u\n", (unsigned)b1);
        return;
    }
    uint32_t g = s_wheelBandGen.load();
    uint32_t b2 = s_wheelBandReq.load();
    if (b2 != b1) return; /* 采样期被新值覆盖：本轮弃采，下圈落最新（latest-wins 语义） */
    uint32_t expect = b1;
    if (!s_wheelBandReq.compare_exchange_strong(expect, 0xFFFFFFFFu)) return; /* 并发新值：让位 */
    if (g != s_pageGen.load() || !s_pageActive.load()) return; /* 陈旧覆盖/离页：丢弃（对齐 processCommand 代际语义） */
    uint8_t nb = (uint8_t)b1;
    if (nb < BAND_COUNT && (nb != s_band || s_mod != RADIO_BANDS[nb].baseMod))
        bandSwitch(nb, RADIO_BANDS[nb].baseMod, g); /* 同波段 no-op 守卫（对齐 RCMD_BAND 路径） */
}

/* v2.16 出声护栏挂起标志（PP_ENTER 时网收流仍在；主循环 active 清零后补恢复） */
static bool s_bgGate = false;

/* ===== 命令处理（业务命令；pageGen 过滤） ===== */
static void processCommand(const RadioCmd &c)
{
    if (c.pageGen != s_pageGen.load()) return; /* 旧会话命令丢弃 */
    switch (c.id)
    {
    case RCMD_BAND:
    {
        uint8_t nb = (uint8_t)c.arg0;
        if (nb < BAND_COUNT && (nb != s_band || s_mod != RADIO_BANDS[nb].baseMod))
            bandSwitch(nb, RADIO_BANDS[nb].baseMod, c.pageGen);
        break;
    }
    case RCMD_MOD:
    {
        uint8_t nm = (uint8_t)c.arg0;
        if (nm >= MOD_COUNT) break;
        /* 波段落点（方案 3.1 模式项）：切 FM→VHF；从 VHF 切 AM 类→记忆的最近 AM 波段 */
        uint8_t tb = s_band;
        if (nm == MOD_FM) tb = BAND_VHF;
        else if (RADIO_BANDS[s_band].baseMod == MOD_FM) tb = s_lastAmBand;
        if (tb != s_band || nm != s_mod)
            bandSwitch(tb, nm, c.pageGen);
        break;
    }
    case RCMD_SEEK:
    case RCMD_AUTOSCAN:
    {
        if (!s_pageActive.load()) break;
        if (s_seeking) break; /* 防御（附录 E P2-6）：运行中的瀑布不被迟到 seek 劫持 */
        if (c.arg1 <= (int32_t)s_seekCancelGen.load()) break; /* 已取消的滞留 SEEK */
        s_presetIdx = 0;
        /* v2.6 真机修复：扫描令牌=会话代际（方案 4.2 activePageGen=cmd.pageGen）。
         * 原误传 arg1（seekReqGen 请求计数）→ seekStep 的 s_pageGen==s_seekToken 恒假，
         * 扫描第一步即取消，真机 AUTO 搜台永久失效 */
        seekStart(c.arg0 != 0, c.id == RCMD_AUTOSCAN, c.pageGen);
        break;
    }
        case RCMD_WF:
        {
            if (!s_pageActive.load()) break;
            if (c.arg1 <= (int32_t)s_seekCancelGen.load()) break; /* 已取消的滞留请求（同 seek 守卫） */
            if (!s_wfBuf || !s_wfCur) break; /* PSRAM 未分配：瀑布不可用 */
            uint8_t spanIdx = (uint8_t)c.arg2;
            if (spanIdx >= RADIO_WF_SPAN_N) spanIdx = RADIO_WF_SPAN_N - 1;
            if (s_wfActive)
            {
                /* 原地换窗（附录 E 互审 P0-2：切档不取消不重启——`if (s_seeking) break`
                 * 会把切档静默丢弃；换窗=纯计算+清帧，零音频扰动）。
                 * §23.5：可能从选频暂停（delay 已恢复 30）回到扫描，重开归零 */
                wfScanTiming(true);
                wfApplyWindowLocked(spanIdx);
                break;
            }
            if (s_seeking) break; /* 其他扫描在跑：不抢 */
            s_presetIdx = 0;
            s_wfActive = true;
            wfScanTiming(true); /* §23.5：扫描期库 delay 归零（tune 等待移步内） */
            seekStart(true, false, c.pageGen); /* 同款骨架：恒向上/静音/代际/进度归零 */
            wfApplyWindowLocked(spanIdx);      /* 覆盖网格=监控窗口（附录 E P0-1） */
            break;
        }
    case RCMD_WF_SEL:
    {
        /* 选频模式（附录 F.3；协议三步+状态门=F.6 P1-2）：
         * 进入(0,0)=暂停+tune 窗口中心+出声；移动(±1,n)=窗口网格夹紧 tune 出声 */
        if (!s_pageActive.load()) break;
        if (c.arg1 <= (int32_t)s_seekCancelGen.load()) break;
        if (!s_wfActive || !s_seeking) break;
        uint32_t selIdx;
        if (c.arg0 == 0)
        {
            if (s_wfPause.load()) break; /* 已在选频态：进入请求过期 */
            s_wfPause.store(true);
            selIdx = s_wfLoIdx + s_seekCount / 2; /* 窗口中心（首格仅进入不移动） */
        }
        else
        {
            if (!s_wfPause.load()) break; /* 未进入选频：移动请求无会话依据 */
            int steps = (int)c.arg2;
            if (steps < 1) steps = 1;
            int dir = (c.arg0 > 0) ? 1 : -1;
            int64_t ni = (int64_t)radioFreqToIndex(s_band, s_stepKhz, s_freqKhz)
                       + (int64_t)dir * steps;
            if (ni < (int64_t)s_wfLoIdx) ni = (int64_t)s_wfLoIdx; /* 窗口边界即停 */
            if (ni > (int64_t)(s_wfLoIdx + s_seekCount - 1)) ni = (int64_t)(s_wfLoIdx + s_seekCount - 1);
            selIdx = (uint32_t)ni;
        }
        s_freqKhz = radioIndexToFreq(s_band, s_stepKhz, selIdx);
        wfScanTiming(false); /* §23.5：出声路径恢复库默认 delay；恢复扫描时 RCMD_WF 重开 */
        tuneLibrary(s_mod, s_freqKhz); /* 顺序（P1-1）：tune（仍静音）→RSQ→锁内解静音 */
        s_rx.getStatus(0, 0);
        s_seekStartFreq = s_freqKhz;  /* 恢复点=最后选中（长按/双击/离页出声保留） */
        s_presetIdx = 0;              /* 选中非预置（F.6 P2-5） */
        s_lastUserTuneMs = millis();  /* NVS 防抖落盘（选频结果重启不丢） */
        rdsClear();
        tuneReleaseEnd();             /* 代际校验+amp 屏障分支+解静音出声（复用既有语义） */
        updateSnapshot();
        break;
    }
    case RCMD_VOLUME:
    {
        /* v 语义=全局音量 0-31（方案 §3.7）：模块内单向映射到芯片 0-63，
         * 并写真源 VolumeMap（另一台进页时从真源读同步）。
         * 响铃覆盖期（P1-1）芯片音量由 ring 通道接管，此处只写真源不写芯片 */
        int v = c.arg0;
        if (v < 0) v = 0;
        if (v > 31) v = 31;
        s_volume = (uint8_t)v;
        /* §31-无声 S1（用户拍板）：动音量=想听声——顺带解除 userMuted 卡死
         * （全仓无 mute(false) 调用点，睡眠静音残留曾致收音机永久无声；
         * docs/收音机无声排查与方案.md §4-S1）。芯片解除静音唯一出口=
         * applyMuteOnlyLocked（须持 s_pageMutex）；进页同步命令每次必发=切页自愈兜底 */
        if (s_userMuted)
        {
            s_userMuted = false;
            xSemaphoreTake(s_pageMutex, portMAX_DELAY);
            applyMuteOnlyLocked();
            xSemaphoreGive(s_pageMutex);
            LOG_PRINTLN("[radio] volume cmd clears userMuted (S1)");
        }
        if (s_ringVol < 0 && !s_poweredDown) /* 掉电态不发芯片 I2C（硬下电方案 §3.4；复电后 applyBandConfig 重放） */
            s_rx.setVolume(volmap_to_radio(s_volume));
        volmap_notify_radio(s_volume); /* 分源模式：写回收音机槽（分源方案 §3.2） */
        break;
    }
    case RCMD_RING_VOL:
    {
        /* 响铃音量覆盖（闹钟方案 §2.2.3，P1-1）：只改芯片音量不碰 volmap 真源；
         * arg0=-1 撤销恢复真源。0-31 档与全局同刻度 */
        int v = c.arg0;
        if (v > 31) v = 31;
        s_ringVol = (int8_t)v;
        if (!s_poweredDown) /* 同上：断电期只记镜像（闹钟铃音量在 FM 断电期到达的防死总线门），复电后重放真源 */
            s_rx.setVolume(s_ringVol < 0 ? volmap_to_radio(s_volume)
                                         : volmap_to_radio((uint8_t)s_ringVol));
        break;
    }
    case RCMD_MUTE:
        s_userMuted = (c.arg0 != 0);
        xSemaphoreTake(s_pageMutex, portMAX_DELAY);
        applyMuteOnlyLocked();
        xSemaphoreGive(s_pageMutex);
        break;
    case RCMD_STEP:
    {
        if (s_seeking)
        {
            /* 扫描中丢弃（会破坏 s_seekIdx/s_seekCount 索引网格）——补日志（互审 P1-2：
             * UI 侧 toast「扫描中不能改步进」，此处留任务侧取证） */
            LOG_PRINTF("[radio] step change dropped (seeking)\n");
            break;
        }
        bool hit = false;
        for (int i = 0; i < radioStepCount(RADIO_BANDS[s_band]); i++)
            if (RADIO_BANDS[s_band].steps[i] == (uint16_t)c.arg0)
            {
                s_stepKhz = (uint16_t)c.arg0;
                hit = true;
                break;
            }
        if (hit)
        {
            xSemaphoreTake(s_statusMutex, portMAX_DELAY);
            s_status.stepKhz = s_stepKhz; /* 即时回显（互审 P1-1：照 seek_thr 模式——
                                           * ADJ 弹窗 adjRefresh 读快照，无回显=转格不动/连拨丢格） */
            xSemaphoreGive(s_statusMutex);
        }
        s_freqKhz = radioAlignDown(s_band, s_stepKhz, s_freqKhz);
        tuneLibrary(s_mod, s_freqKhz);
        s_rx.getStatus(0, 0);
        s_lastUserTuneMs = millis(); /* §17.21：改步进=用户选择（频率经重对齐可能变化）——补防抖戳 */
        break;
    }
    case RCMD_BW:
    {
        int n = 0;
        radioBwTable(s_mod, n);
        if (c.arg0 >= 0 && c.arg0 < n) { s_bwIdx = (uint8_t)c.arg0; applyBandwidth(); }
        break;
    }
    case RCMD_GAIN:
        /* 增益（自由值方案 §3.3）：255=AGC 开；否则=手动指数（按当前 mod 域夹紧，
         * 调指数即自动退出 AGC 一步到位）。置防抖戳确保落盘（现制缺失补齐） */
        if (c.arg0 == RADIO_GAIN_AGC)
        {
            s_gainAgc = true;
            applyGain();
            s_lastUserTuneMs = millis();
        }
        else if (c.arg0 >= 0 && c.arg0 <= radioGainMaxOf(s_mod))
        {
            s_gainAgc = false;
            s_gainVal = (uint8_t)c.arg0;
            applyGain();
            s_lastUserTuneMs = millis();
        }
        break;
    case RCMD_DEN:
        /* 降噪 = 软静音最大衰减 dB（0-31，0=关）：即改即写芯片 */
        if (c.arg0 >= 0 && c.arg0 <= RADIO_DEN_MAX)
        {
            s_denDb = (uint8_t)c.arg0;
            if (s_mod == MOD_FM) s_rx.setFmSoftMuteMaxAttenuation(s_denDb);
            else s_rx.setAmSoftMuteMaxAttenuation(s_denDb);
            s_lastUserTuneMs = millis();
        }
        break;
    case RCMD_SQUELCH:
        /* 静噪 = 软静音 SNR 门限 dB（0≈不触发）：纯芯片属性与扫描停台判定无关
         * （停台走 sk* 四键 radioSeekStopOk），不设 seeking 守卫、扫描中即改即生效。
         * FM 写 0x1303（SMTHR；自由值方案 §2.2 修正旧 0x1301=斜率错位） */
        if (c.arg0 >= 0 && c.arg0 <= radioSqlMaxOf(s_mod))
        {
            s_sqlDb = (uint8_t)c.arg0;
            if (s_mod == MOD_FM) s_rx.setProperty(0x1303, s_sqlDb);
            else s_rx.setAMSoftMuteSnrThreshold(s_sqlDb);
            s_lastUserTuneMs = millis();
        }
        break;
    case RCMD_SEEK_THR:
        /* 搜台阈值（六项优化方案 §A）：seeking 守卫同 RCMD_SQUELCH——扫描中换门限
         * 不可复现，UI 侧给「搜台中，稍后生效」反馈；不写芯片 0x1403/0x3403 属性 */
        if (s_seeking) break;
        if (c.arg0 >= 0 && c.arg0 < 4 && c.arg1 >= 0 && c.arg1 <= RADIO_SEEK_THR_MAX)
        {
            uint8_t v = (uint8_t)c.arg1;
            switch (c.arg0)
            {
            case 0: s_seekThr.fmRssi = v; break;
            case 1: s_seekThr.fmSnr = v; break;
            case 2: s_seekThr.amRssi = v; break;
            default: s_seekThr.amSnr = v; break;
            }
            s_lastUserTuneMs = millis(); /* 置防抖时间戳（与选频路径同款机制；同拍取象写穿无害，审核 P2-7） */
        }
        break;
    case RCMD_BFO:
        s_bfoHz = radioBfoClamp(c.arg0);
        if ((s_mod == MOD_LSB || s_mod == MOD_USB) && s_ssbReady)
            s_rx.setSSBBfo(s_bfoHz);
        break;
    case RCMD_STEREO_MODE:
        s_forceMono = (c.arg0 != 0);
        if (s_mod == MOD_FM)
            s_rx.setProperty(0x1105, s_forceMono ? 127 : (s_blendDefaultValid ? s_blendDefault : 31));
        break;
    case RCMD_SEARCH_MODE:
        if (c.arg0 >= 0 && c.arg0 < SM_COUNT) s_searchMode = (uint8_t)c.arg0;
        break;
    case RCMD_PRESET_CLEAR:
    {
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        memset(s_presets[s_band], 0, sizeof(s_presets[s_band]));
        s_dirtyPresets = true;
        s_presetIdx = 0;
        s_status.presetIdx = 0;
        s_status.presetVer++; /* §25：列表/黄点失效信号 */
        xSemaphoreGive(s_statusMutex);
        nvsFlushNow();
        /* 附录 K J.3：写穿 FS（此前只清 RAM/NVS → 门户幽灵台/换波段复活）；
         * 写失败（只读/未挂载）置 pending 位图，由 wprov 任务恢复可写后补做。
         * ALL 波段（>=CFG_BAND_MAX）无 FS 域：NVS 已清即终态，不置 pending
         * （消费循环只扫 0..18，置位会永久悬挂） */
        ConfigResult cr = configClearRadioBand(s_band);
        if (!cr.ok)
        {
            if (s_band < CFG_BAND_MAX)
            {
                s_clearPend |= (1u << s_band);
                prefSaveClearPend();
            }
            LOG_PRINTF("[radio] clear write-through FAIL band=%u code=%d (%s)\n",
                          s_band, cr.code,
                          s_band < CFG_BAND_MAX ? "pending" : "ALL: NVS 终态");
        }
        LOG_PRINTF("[radio] preset clear band=%u stackHWM=%u\n",
                      s_band, (unsigned)uxTaskGetStackHighWaterMark(NULL));
        break;
    }
    case RCMD_PRESET_RELOAD: /* 门户整表提交后刷新（版本比对+强制重载） */
        /* §29 F2：重载提交的波段（c.arg0）而非当前波段；forceAdopt=门户权威——
         * 盲覆盖采纳 FS 并撤销本机 savePend 回写意图 */
        if (c.arg0 >= 0 && c.arg0 < CFG_BAND_MAX)
            presetReloadFromStore((uint8_t)c.arg0, true);
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        s_status.presetVer++; /* §25：整表变化=列表/黄点失效 */
        xSemaphoreGive(s_statusMutex);
        break;
    case RCMD_PRESET_RELOAD_ALL: /* RC 批量预置表全量替换后刷新（2026-11-15）：radioTask
                                  * 内循环全部存储波段逐个 forceAdopt——单命令不撞 8 深
                                  * 队列（逐波段 19 连发会静默丢弃并被 savePend 补做回写污染）；
                                  * 每波段 presetVer++ 合并为一播 */
        for (uint8_t rb = 0; rb < CFG_BAND_MAX; rb++)
            presetReloadFromStore(rb, true);
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        s_status.presetVer++;
        xSemaphoreGive(s_statusMutex);
        LOG_PRINTF("[radio] preset reload ALL bands done\n");
        break;
    case RCMD_FM_RELOAD: /* 文本导入后刷新 FM 台名表 */
        fmNamesReload();
        break;
    case RCMD_PRESET_LOAD:
    {
        int idx = c.arg0;
        if (idx >= 1 && idx <= RADIO_PRESET_N && s_presets[s_band][idx - 1] != 0)
        {
            s_freqKhz = s_presets[s_band][idx - 1];
            tuneLibrary(s_mod, s_freqKhz);
            s_rx.getStatus(0, 0);
            s_presetIdx = (int8_t)idx;
            rdsClear();
            /* §17.21 修复：选台=用户选择——补置防抖戳（原缺失：切波段预落盘/1.5s 落盘
             * 双双跳过，页内轮盘来回切波段时该频率永不落盘→切回即回默认） */
            s_lastUserTuneMs = millis();
        }
        break;
    }
    case RCMD_PRESET_DEL:
    {
        /* §25：单台删除（UI 长按两段确认后提交；1 基 idx；异步命令）。
         * 顺序=先 FS 后 RAM：FS 失败（只读/未挂载）RAM 不动=天然回滚（防重启台复活），
         * ver 不 bump → UI 无「已删除」反馈；扫描期护栏（autoscanStore 依赖 s_presetIdx）。
         * ALL 波段（>=CFG_BAND_MAX）无 FS 域：跳过写穿，RAM+dirty 走 NVS pre%d 持久化 */
        if (s_seeking) break;
        if (c.arg0 < 1 || c.arg0 > RADIO_PRESET_N) break;
        int di = (int)c.arg0 - 1;
        if (s_presets[s_band][di] == 0) break;
        if (s_band < CFG_BAND_MAX)
        {
            ConfigResult cr = configSetRadioSlot(s_band, (uint8_t)di, 0, "");
            if (!cr.ok)
            {
                LOG_PRINTF("[radio] preset del P%02d FAIL code=%d (RAM kept)\n",
                              (int)c.arg0, cr.code);
                break;
            }
        }
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        s_presets[s_band][di] = 0;
        s_presetNames[di][0] = 0;
        s_dirtyPresets = true;
        if (s_presetIdx == (int8_t)c.arg0) s_presetIdx = 0; /* 正播该台：退出列表态，频率保持出声 */
        s_status.presetVer++; /* §25：UI 列表重建+「已删除」toast 信号 */
        xSemaphoreGive(s_statusMutex);
        nvsFlushNow();
        updateSnapshot();
        LOG_PRINTF("[radio] preset del P%02d ok\n", (int)c.arg0);
        break;
    }
    case RCMD_ETM:
    {
        /* ETM 扫频（恢复方案 §4.1；接管式=互审 P1-1 a 案）：见在途扫描不等待——
         * 静音罩住收尾（避免 seekFinish→tuneReleaseEnd 出声窗）后立即收编，再起扫。
         * wait/超时/UI 重发链不存在（历史 G.0 的 P0-3/P1-8 坑随链删除） */
        if (!s_pageActive.load()) break;
        if (c.arg1 <= (int32_t)s_seekCancelGen.load()) break; /* 已取消的滞留请求（同 seek 守卫） */
        if (s_seeking)
        {
            s_tuneMuted = true; /* 罩住 seekFinish 的出声恢复；出声由新扫描收尾恢复 */
            seekFinish(s_freqKhz, "cancel-etm");
            LOG_PRINTF("[radio] etm takeover (prev scan absorbed)\n");
        }
        etmStart(c.pageGen);
        break;
    }
    case RCMD_ETM_CLEAR:
    {
        /* 清结果表（结果页「清空」操作项；UI 留页空态） */
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        s_etmCount = 0;
        xSemaphoreGive(s_statusMutex);
        etmSetState(ETM_IDLE);
        break;
    }
    }
    updateSnapshot();
}

/* ===== 调谐槽消费 ===== */
static void consumeTuneSlot(void)
{
    TuneSlot local;
    xSemaphoreTake(s_slotMutex, portMAX_DELAY);
    if (!s_slot.valid)
    {
        xSemaphoreGive(s_slotMutex);
        return;
    }
    if (s_slot.band != s_band)
    {
        /* §7.33：波段切换命令还在队列/切换中（跨波段收藏跳转：favPlay 先发
         * RCMD_BAND 再设槽）——原实现「无条件先清再查波段」在主循环节拍内
         * 几乎必然先于 bandSwitch 生效清掉槽=跨波段收藏的频率调谐丢失（用户
         * 实报「电台有波段再频率的关系」断裂）。槽保留待下轮消费；页进/离页
         * 已有显式清槽（radio_cmd_page_enter/leave），无跨页陈旧风险 */
        xSemaphoreGive(s_slotMutex);
        return;
    }
    if (s_seeking)
    {
        s_slot.valid = false; /* 竞态防护（互审 P1）：扫描中丢弃滞留调谐槽 */
        xSemaphoreGive(s_slotMutex);
        return;
    }
    local = s_slot;
    s_slot.valid = false;
    xSemaphoreGive(s_slotMutex);
    if (local.pageGen != s_pageGen.load()) return;
    if (!s_pageActive.load()) return;
    /* 静音态调谐 + 完成后恢复（收藏跳转无声修复 2.23.145）：
     * 开声门=槽自身代际（页活跃+gen 匹配即解静音；ampDownByBarrier=进页屏障欠的
     * 功放一并补上）。原直呼 tuneReleaseEnd()（门=s_pageGen==s_seekToken）只在
     * 「本会话起过扫」时才开声——页内拨轮调谐无所谓（PP_ENTER 已开声，其 false
     * 分支只是不解静音），但收藏跳转是唯一「页外提交+PP_ENTER 见有效槽跳过开声」
     * 的流：同波段 RCMD_BAND 被 no-op、槽路径又被 seekToken 门拦住=屏障静音+功放
     * 关永不恢复→页面在播、无输出。扫描链语义不动（wfSel/seekFinish 仍走
     * tuneReleaseEnd 的 seekToken 门）。 */
    s_freqKhz = local.freqKhz;
    tuneLibrary(s_mod, s_freqKhz);
    s_rx.getStatus(0, 0);
    s_presetIdx = 0; /* 直接调谐=非预置（恢复互审 P2-14：ETM 结果页直达/收藏跳转防陈旧「电台N」徽章；
                      * RCMD_SEEK/WF/WF_SEL/BAND 各分支同口径先例） */
    rdsClear();
    xSemaphoreTake(s_pageMutex, portMAX_DELAY);
    if (s_pageActive.load() && s_pageGen.load() == local.pageGen)
    {
        s_tuneMuted = false;
        if (s_ampDownByBarrier)
        {
            applyAudioStateLocked(true); /* 含功放拉高（进页屏障欠账；PP_ENTER hasSlot 让位的收口） */
            s_ampDownByBarrier = false;
        }
        else
        {
            applyMuteOnlyLocked(); /* 常规页内调谐：功放未动，仅解调谐静音 */
        }
    }
    xSemaphoreGive(s_pageMutex);
    updateSnapshot();
}

/* ===== pending 槽 claim（claim 协议） ===== */
static void consumePending(void)
{
    PagePend p = s_pagePend.load();
    if (p == PP_NONE) return;
    uint32_t g = s_pendGen.load();

    xSemaphoreTake(s_pageMutex, portMAX_DELAY);
    p = s_pagePend.load();
    g = s_pendGen.load();
    if (p == PP_NONE) { xSemaphoreGive(s_pageMutex); return; }

    if (p == PP_ENTER)
    {
        bool ok = s_pageActive.load() && g == s_pageGen.load();
        if (!ok)
        {
            s_pagePend = PP_NONE; /* 旧 ENTER 丢弃 */
            s_bgPlay = false; /* 标题栏方案 P0-1：进页命令作废，:3276 恢复的 bg 偏好必须回收（否则主菜单 FM 标识亮而无声） */
            xSemaphoreGive(s_pageMutex);
            return;
        }
        /* 安全屏障（同临界区）：静音+关功放 */
        s_tuneMuted = true;
        applyAudioStateLocked(false);
        s_ampDownByBarrier = true; /* 下次音频恢复需含功放拉高 */
        s_pagePend = PP_NONE; /* claim 取走，腾空槽（必须在锁内） */
        xSemaphoreGive(s_pageMutex);

        /* 离页补偿（权威时序，带退避） */
        uint8_t retry = 0;
        while (s_leaveDoneGen.load() < s_leaveReqGen.load() && retry < 3)
        {
            leaveFinalizeOnce();
            if (s_leaveDoneGen.load() >= s_leaveReqGen.load()) break;
            retry++;
            vTaskDelay(pdMS_TO_TICKS(500));
        }

        /* 长操作前复核 */
        xSemaphoreTake(s_pageMutex, portMAX_DELAY);
        bool stillOk = s_pageActive.load() && g == s_pageGen.load();
        xSemaphoreGive(s_pageMutex);
        if (!stillOk)
        {
            s_bgPlay = false; /* 标题栏方案 P0-1：页面已过期，bg 恢复作废（同丢弃分支） */
            return; /* 放弃，不做任何 I2C */
        }

        /* 长操作 */
        bool coldRepup = s_poweredDown; /* §8 F1：冷复电判定须在 ensurePowered 前读取 */
        bool pwrOk = ensurePowered(s_band, s_mod); /* 复电/模式建立（含 lastMode 陷阱 / chipMark）；
                                                    * false=探址失败芯片不可达（硬下电方案 §3.3） */
        if (pwrOk && coldRepup)
            vTaskDelay(pdMS_TO_TICKS(RADIO_REPUP_SETTLE_MS)); /* §8 F1：冷晶体稳定窗（原调谐后 200ms 并入此处前移） */
        if (pwrOk)
        {
            if (s_mod == MOD_LSB || s_mod == MOD_USB)
            {
                /* SSB 复电重载（P0-1：复电=patch 丢，按需重载后重建 SSB 解调） */
                if (!ensurePatchLoaded())
                    s_mod = MOD_AM;
                else
                {
                    s_rx.setSSB(s_mod == MOD_USB ? 2 : 1);
                    chipMarkSSB();
                }
            }
            applyBandConfig(s_mod);        /* 重应用属性（当前波段记忆档位） */
            /* 静音态恢复记忆频率（当前 s_freqKhz 已是记忆值） */
            tuneLibrary(s_mod, s_freqKhz);
            if ((s_mod == MOD_LSB || s_mod == MOD_USB) && s_patchLoaded)
                s_rx.setSSBBfo(s_bfoHz);
            if (coldRepup)
                tuneVerifyWithRetry(2, "ENTER"); /* §8 F1：STC 门+回读对账，不符重调 ≤2（网收→FM 失谐修复主路径） */
            else
            {
                s_rx.getStatus(0, 0);
                vTaskDelay(pdMS_TO_TICKS(200));
            }
        }
        else
            LOG_PRINTLN("[radio] ENTER: rail up FAIL —— stay poweredDown (re-enter page to retry)");

        /* 最终段 */
        xSemaphoreTake(s_pageMutex, portMAX_DELAY);
        bool finOk = s_pageActive.load() && g == s_pageGen.load();
        if (finOk)
        {
            /* 有效 TuneSlot：不开功放，交由调谐槽消费路径（tuneReleaseEnd 动态 withAmp） */
            xSemaphoreTake(s_slotMutex, portMAX_DELAY);
            bool hasSlot = s_slot.valid && s_slot.pageGen == g && s_slot.band == s_band;
            xSemaphoreGive(s_slotMutex);
            if (!hasSlot)
            {
                if (netradio_audio_active())
                {
                    /* v2.16 出声护栏（§18.6 P0-2）：网收流仍在（STOP 迟到/丢包兜底窗口）→ 不拉功放防双声源，挂 s_bgGate 由主循环在 active 清零后补恢复 */
                    s_bgGate = true;
                    LOG_PRINTLN("[radio] ENTER gate: net audio still active");
                }
                else if (pwrOk) /* 探址失败=芯片不可达：保持静音+功放关（re-enter 重试），绝不写死总线 */
                {
                    s_tuneMuted = false;
                    applyAudioStateLocked(true);
                    s_ampDownByBarrier = false;
                }
            }
            LOG_PRINTF("[radio] ENTER done: amp=%d tuneMuted=%d userMuted=%d vol=%u\n",
                          (int)s_ampOn, (int)s_tuneMuted, (int)s_userMuted, s_volume);
        }
        else
        {
            s_tuneMuted = true;
            applyAudioStateLocked(false);
            s_bgPlay = false; /* 标题栏方案 P0-1：页已销毁且静音，「后台出声」不成立，防僵尸位 */
            LOG_PRINTLN("[radio] ENTER aborted (page gone)");
        }
        xSemaphoreGive(s_pageMutex);
        updateSnapshot();
    }
    else /* PP_LEAVE */
    {
        /* 音频收尾（同临界区）：v2.16 bg 分叉——保持出声态，不静音不关功放（§18.2） */
        bool bg = s_bgPlay.load();
        if (!bg)
        {
            s_tuneMuted = false;
            /* v10.1（双模型互审 P0-4）：删除「amp kept (net takeover)」捷径——该分支
             * 在 s_ampHold 为真时跳过静音序（芯片静音+关功放），致随后的
             * radioHardPowerCut 以 IO10 LOW 切断活 FM（x2 实验方向=咔哒），且 s_ampHold
             * 可能陈旧（网收迟到命令/已死会话），账-物理分离。统一走静音序：芯片先静音
             * →关功放（边沿输入已灭）→hardcut IO3 翻转（功放关=隔绝）。网收接管场景
             * 由 doPlay 在离页完成后（v9.1 状态等待+amp_hold(true)）重新拉起功放——
             * 多一次开关边沿但输入已静（5102 上电稳定+无 PCM），安全优先于零边沿。
             * 历史 84 串音修复目标（FFT 有数据无声）由 500ms 重发（已加音频活性门）
             * + doPlay 重申 amp_hold(true) 覆盖 */
            applyAudioStateLocked(false);
        }
        s_pagePend = PP_NONE; /* claim 取走（原缺失：槽不清导致每圈重入本分支——
                                 反复对掉电芯片发 I2C powerDown + 无条件 NVS flush，
                                 主循环被拖慢 15 倍，跨模块命令消费被拖垮） */
        xSemaphoreGive(s_pageMutex);
        leaveFinalizeOnce();
        if (s_leaveDoneGen.load() < s_leaveReqGen.load())
        {
            s_nextLeaveRetryMs = millis() + 500;
            s_leaveRetryCount = 0;
        }

        if (!bg && !s_pageActive.load() && !s_poweredDown) /* 幂等：掉电后重复 I2C 无意义；v2.16 bg 不掉电 */
        {
            radioHardPowerCut(); /* 硬断电（含 IO3 罩窗）：FM 关闭=彻底断电（2026-10-26 用户定案） */
            LOG_PRINTLN("[radio] PP_LEAVE: RADIO_EN hard cut");
        }
        s_presetIdx = 0;
        updateSnapshot();
    }
}

/* 探址 + setup + 波段建立（可重入；成功返回 true）
 * 接线结论（两个实机项目交叉对照，2025-09 确认）：
 *   - RST = GPIO16；GPIO3 = 外接功放 MUTE（高=静音，setup 后置 LOW）；I2C 100kHz
 *   - 探址失败不调任何后续 I2C（库 waitToSend 会死等 CTS 卡死任务） */
static bool probeAndSetup(void)
{
    /* 轨不变量自拥（互审 P1-3）：不再默认 main.cpp 已拉高——开机/降级重试路径统一保证 */
    pinMode(PIN_RADIO_EN, OUTPUT);
    digitalWrite(PIN_RADIO_EN, HIGH);
    s_hardDown = false;
    Wire.begin(PIN_SI4732_SDA, PIN_SI4732_SCL, 300000); /* 2026-10-31 用户定案转正 300kHz
                                                         * （原 100k；400k 弱上拉不稳前科；
                                                         * 300k 曾于分支 exp/i2c300k 真机
                                                         * 试手感 beta 2.23.62~69）——搜台每点
                                                         * 3 笔 I2C 事务耗时降至 1/3 */
    vTaskDelay(pdMS_TO_TICKS(200)); /* 供电（RADIO_EN）稳定裕量 */

    int16_t addr = 0;
    for (int i = 0; i < 3 && addr == 0; i++)
    {
        addr = s_rx.getDeviceI2CAddress(PIN_SI4732_RST);
        LOG_PRINTF("[radio] I2C addr probe #%d = 0x%02X %s\n", i + 1, (unsigned)addr,
                      addr ? "OK" : "(no response)");
        if (addr == 0) vTaskDelay(pdMS_TO_TICKS(500));
    }
    if (addr == 0)
    {
        LOG_PRINTLN("[radio] SI4732 not responding —— degraded, will retry");
        return false;
    }

    s_rx.setup(PIN_SI4732_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(300));
    s_rx.getFirmware();

    /* 功放硬件静音脚 GPIO3 置 LOW（LOW=出声，高=静音）——没声音问题的根因修复 */
    pinMode(PIN_SYS_MUTE, OUTPUT);
    digitalWrite(PIN_SYS_MUTE, LOW);

    int32_t bv = s_rx.getProperty(0x1105);
    if (bv >= 0 && bv <= 127)
    {
        s_blendDefault = (uint32_t)bv;
        s_blendDefaultValid = true;
        LOG_PRINTF("[radio] I2C OK, blend default(0x1105)=%d\n", (int)bv);
    }
    else
    {
        LOG_PRINTF("[radio] I2C FAIL: getProperty(0x1105)=%d\n", (int)bv);
    }

    applyBandConfig(s_mod);
    tuneLibrary(s_mod, s_freqKhz);
    s_ready = true;
    s_readyFlag = true;
    /* 开机/待机断轨（硬下电方案 §3.5，2026-10-26 用户批准）：探测证活后无人用=断电——
     * 「从未进 FM 页」按用户语义也是关闭态；首次进页付一次冷启（~1s，静音窗罩住）。
     * 页活跃/页面挂起（PP_ENTER 在途）/后台位任一存在则不切 */
    if (!s_pageActive.load() && s_pagePend.load() == PP_NONE && !s_bgPlay.load())
    {
        radioHardPowerCut();
        LOG_PRINTLN("[radio] boot idle: RADIO_EN cut (no radio page pending)");
    }
    updateSnapshot();
    return true;
}

/* ===== radio 任务主循环 ===== */
static void radioTask(void *)
{
    probeAndSetup();

    uint32_t now;
    for (;;)
    {
        now = millis();

        /* 0. 频率别名配置刷新（配置级，先于芯片就绪/扫描提前返回消费；
         * 不持 s_statusMutex 做 flash IO，失败 1s 退避）。 */
        consumeFreqAliasReload(now);

        /* 0. 未就绪守卫：芯片未上线时每 3s 重试建链，跳过一切 I2C（waitToSend 死等防护） */
        if (!s_readyFlag.load())
        {
            static uint32_t s_retryMs = 0;
            if (now - s_retryMs >= 3000)
            {
                s_retryMs = now;
                probeAndSetup();
            }
            vTaskDelay(pdMS_TO_TICKS(300));
            continue;
        }

        /* 0.5 IO3 泄漏自愈（互审 G-3）：窗口合法上限=bandSwitch 含 patch+tune 重试
         * ~2s；超 4s 仍在窗=未枚举的异常出口泄漏 → WARN+释放，防 IO3 恒高把共享
         * 功放上的网收也硬件静音（bandSwitch fail 分支是已知的既有闸门，此处兜未知的） */
        if (s_extMute && now - s_extMuteHoldMs > 4000)
        {
            LOG_PRINTF("[radio] extMute LEAK tag=%s %lums -> release\n",
                          s_extMuteTag, (unsigned long)(now - s_extMuteHoldMs));
            extMuteRelease("leak");
        }
        /* cast 计数窗泄漏兜底（方案 §6.1）：CastSvc 2s 兜底失效的极端（tick 停摆）
         * 才会走到这里；4s 恒高=网收/FM 全哑，宁撤勿哑 */
        {
            static uint32_t s_castMuteSinceMs = 0;
            if (s_castMuteCnt != 0)
            {
                if (s_castMuteSinceMs == 0)
                    s_castMuteSinceMs = now;
                else if (now - s_castMuteSinceMs > 4000)
                {
                    LOG_PRINTLN("[radio] castMute LEAK >4s -> force release");
                    portENTER_CRITICAL(&s_castMuteMux);
                    s_castMuteCnt = 0;
                    portEXIT_CRITICAL(&s_castMuteMux);
                    s_castMuteSinceMs = 0;
                    extMuteApplyLevel();
                }
            }
            else
                s_castMuteSinceMs = 0; /* 窗清零即复位计时锚（下次挂窗重新起算） */
        }

        /* 1. pending 槽（claim 协议） */
        consumePending();

        /* 1.5 跨模块请求（功放闸门/电源；原子标志，latest-wins） */
        applyCrossModuleRequests();

        /* 1.6 §17.19 B：轮盘波段 latest-wins 槽（快转只落最终值；长操作在 radioTask 单线程内保序） */
        consumeWheelBandReq();

        /* 2. NVS flush 退避重试（常驻，不依赖 ENTER） */
        if (s_leaveDoneGen.load() < s_leaveReqGen.load() && !s_persistFailed &&
            (int32_t)(now - s_nextLeaveRetryMs) >= 0)
        {
            leaveFinalizeOnce();
            if (s_leaveDoneGen.load() < s_leaveReqGen.load())
            {
                s_leaveRetryCount++;
                if (s_leaveRetryCount >= 3) s_persistFailed = true;
                else s_nextLeaveRetryMs = now + 500;
            }
        }

        /* 3. 业务命令队列（非阻塞取空） */
        RadioCmd c;
        while (xQueueReceive(s_cmdQueue, &c, 0) == pdTRUE)
            processCommand(c);

        /* 4. 调谐槽 */
        consumeTuneSlot();

        /* 5. 分步扫描步进（每步 ~30ms；进度同步快照供 UI 显示）。
         * 选频暂停（附录 F.3/P0-1）：不推进不 commit，但取消/代际失效仍需评估
         * （否则长按/双击的 cancel 无人发现→状态机死锁）；不 continue=走正常
         * 100ms 节拍（querySignal/RDS 照跑，选频听台 RDS 正常） */
        if (s_seeking)
        {
            if (s_wfPause.load())
            {
                /* 选频暂停态取消（v2.17 维持回起始：用户未提此场景，§21.2 范围外） */
                if (seekCancelReason() != SC_NONE) seekFinish(s_seekStartFreq, "cancel-pause");
            }
            else
            {
                seekStep();
                if (!s_wfActive)
                    querySignal(); /* §37：搜台期 RSSI/SNR 条实时跟随——原 100ms 周期查询
                                    * 被本分支 continue 跳过，两根条冻结在进扫前值（官方
                                    * 模式扫得久故显眼，真机 2.23.95 用户指认）。芯片扫到
                                    * 哪条形图跟到哪，与指针/大数字同源；曲线采样门自带
                                    * !s_seeking（§3.1）不受影响；瀑布不查（2ms 拍吃不下
                                    * 这笔 I2C，且信号页覆盖层本就看不见条形图） */
                updateSnapshot();
                /* §23.5：瀑布步内已等 tune 建立期，步尾仅 2ms 让出。
                 * §24：AM 搜台节拍 30→45ms（AM AGC/解调建立比 FM 慢，30ms 首拍+复测
                 * 双双读到未稳 SNR → 弱台全漏）；FM 30ms 不动 */
                vTaskDelay(pdMS_TO_TICKS(s_wfActive ? RADIO_WF_TICK_MS
                                                    : (s_mod == MOD_FM ? RADIO_SEEK_FM_TICK_MS : 45)));
                continue;
            }
        }

        /* 6. NVS 防抖落盘（调谐停止 1.5s） */
        if (s_lastUserTuneMs != 0 && (now - s_lastUserTuneMs) > 1500)
        {
            nvsFlushNow();
            s_lastUserTuneMs = 0;
        }

        /* §29 clearPend/savePend 补做（radioTask 单写者；节流同 clamp 款——
         * 仅 !s_seeking 防扫描节拍被 ms 级 FS 写穿插；退避 30s 封顶） */
        if ((s_clearPend || s_savePend) && !s_seeking)
        {
            static uint32_t s_pendLastMs = 0;
            static uint32_t s_pendBackoffMs = 1000;
            if (now - s_pendLastMs > s_pendBackoffMs)
            {
                uint32_t before = s_clearPend | s_savePend;
                s_pendLastMs = now;
                presetPendRetry();
                uint32_t after = s_clearPend | s_savePend;
                if (after == 0)
                    s_pendBackoffMs = 1000;
                else if (after == before) /* 本轮无进展=仍只读，翻倍退避 */
                    s_pendBackoffMs = (s_pendBackoffMs < 30000) ? s_pendBackoffMs * 2 : 30000;
            }
        }

        /* §28 clamp 补做（仅 !s_seeking——防瀑布 30ms 节拍穿插数百 ms 级 FS 写；
         * 节流 ≥1s+指数退避 30s 上限，FS 只读时不每拍打门） */
        if (s_clampPend && !s_seeking)
        {
            static uint32_t s_clampLastMs = 0;
            static uint32_t s_clampBackoffMs = 1000;
            if (now - s_clampLastMs > s_clampBackoffMs)
            {
                uint32_t before = s_clampPend;
                s_clampLastMs = now;
                clampPendRetry();
                if (s_clampPend == 0)
                    s_clampBackoffMs = 1000;
                else if (s_clampPend == before) /* 本轮无进展=仍只读，翻倍退避 */
                    s_clampBackoffMs = (s_clampBackoffMs < 30000) ? s_clampBackoffMs * 2 : 30000;
            }
        }

        /* v2.16 出声护栏补恢复：网收流清零后补做恢复出声（§18.6 P0-2） */
        if (s_bgGate)
        {
            if (!s_pageActive.load())
            {
                s_bgGate = false; /* 又离页：PP_LEAVE 自行收尾，仅撤护栏 */
            }
            else if (!netradio_audio_active())
            {
                s_bgGate = false;
                tuneVerifyWithRetry(1, "bgGate"); /* §8 F2：出声前合判兜底（覆盖挂起窗 1-4s 内
                    未知扰动；读回原语带 CANCEL——!s_seeking 门内，挂起窗内开扫描则本轮跳过） */
                if (s_pageActive.load()) /* 校验延时窗内可能离页（PP_LEAVE 自行收尾） */
                {
                    xSemaphoreTake(s_pageMutex, portMAX_DELAY);
                    s_tuneMuted = false;
                    applyAudioStateLocked(true);
                    s_ampDownByBarrier = false;
                    xSemaphoreGive(s_pageMutex);
                    LOG_PRINTLN("[radio] bgGate released: net audio cleared");
                }
            }
        }

        /* 7. 周期状态查询（100ms；FM RDS 200ms；诊断日志 2s 限流）；
         * v2.16 门控放宽：bg 中 RSSI/RDS 续更（重进页状态即时正确） */
        if (s_readyFlag.load() && !s_poweredDown &&
            (s_pageActive.load() || s_bgPlay.load()) &&
            (now - s_lastQueryMs) >= 100)
        {
            querySignal();
            s_lastQueryMs = now;
            if (s_mod == MOD_FM && (now - s_lastRdsMs) >= 200)
            {
                queryRds();
                s_lastRdsMs = now;
            }
            static uint32_t s_diagMs = 0;
            if (s_pageActive.load() && now - s_diagMs >= 2000) /* v2.16：诊断仅前台，防 bg 刷屏（§18.6 P1） */
            {
                s_diagMs = now;
                RadioStatus st;
                radio_get_status(&st);
                LOG_PRINTF("[radio] band=%u mod=%u freq=%lu rssi=%d snr=%d amp=%d "
                              "userMuted=%d tuneMuted=%d seeking=%d io3=%d n=%u\n",
                              st.band, st.mod, (unsigned long)st.freqKhz, st.rssi, st.snr,
                              (int)s_ampOn, (int)s_userMuted, (int)s_tuneMuted,
                              (int)st.seeking, (int)s_extMute, (unsigned)s_extMuteCnt);
            }
        }

        /* §17.19 C：尾部让出改「等命令可读（peek 不取；唤醒后回圈顶部收敛处理）或 5ms 超时」——
         * 命令/波段槽/进离页取用延迟 0-100ms → ~0-5ms（<100ms 跟手目标的必要条件；
         * 定时门控业务均 now 时间戳判定，周转加快无副作用） */
        RadioCmd wakeProbe;
        (void)xQueuePeek(s_cmdQueue, &wakeProbe, pdMS_TO_TICKS(5));
    }
}

/* ===== 公开 API（提交侧；UI/loopTask 上下文调用） ===== */

static SemaphoreHandle_t s_initMutex = NULL;

void radio_init(void)
{
    if (s_task) return; /* 幂等 */
    s_initMutex = xSemaphoreCreateMutex();
    xSemaphoreTake(s_initMutex, portMAX_DELAY);
    if (s_task) { xSemaphoreGive(s_initMutex); return; }

    /* 内存批2 B2：预置表两阵 BSS→PSRAM（一次 calloc 常驻；必须先于一切 s_presets
     * 使用点=nvsLoad/后续 reload/migrate 全部在本函数内或 radioTask——无空窗）
     * ⚠ 2026-11-02 P1-3 根修：这里曾写 sizeof(**s_presets)——`**` 取到的是元素
     * （uint32_t=4B），于是只分配 BAND_COUNT*4=80B，而 nvsLoad/存台按
     * [波段][60 槽] 写 4800B → 溢出 4.7KB 踩烂 PSRAM 空闲链表（fblocks/largest 恒 0、
     * 92B 块尾 canary 被清零、轮盘门 psLargest 恒 0）。缺陷由 v2.23.200（ba4962a
     * 内存批2 B2）引入，是当前树内每次启动必发的确定性写者；190~199 段的旧「恒 0」
     * 现象未单独取证。
     * 数组指针类型的"整行"必须用 sizeof(*s_presets)。禁止改回 `**`（配有 static_assert）。 */
    s_presets = (uint32_t (*)[RADIO_PRESET_N])heap_caps_calloc(
        BAND_COUNT, sizeof(*s_presets), MALLOC_CAP_SPIRAM);
    if (!s_presets)
        s_presets = (uint32_t (*)[RADIO_PRESET_N])calloc(BAND_COUNT, sizeof(*s_presets));
    s_presetNames = (char (*)[CFG_NAME_MAX + 1])heap_caps_calloc(
        RADIO_PRESET_N, CFG_NAME_MAX + 1, MALLOC_CAP_SPIRAM);
    if (!s_presetNames)
        s_presetNames = (char (*)[CFG_NAME_MAX + 1])calloc(RADIO_PRESET_N, CFG_NAME_MAX + 1);
    /* 批3-A #2：FM 台名表 BSS→PSRAM（6720B；失败=台名反查禁用，fmNamesReload 判空） */
    s_fmNames = (CtxFmName *)heap_caps_calloc(CTX_FM_MAX, sizeof(CtxFmName), MALLOC_CAP_SPIRAM);
    if (!s_fmNames)
        s_fmNames = (CtxFmName *)calloc(CTX_FM_MAX, sizeof(CtxFmName));
    /* 频率别名双缓存（发布 + 装载临时；120×56B×2≈13.4KB PSRAM）。失败=别名功能禁用。 */
    s_freqAliases = (CtxFmName *)heap_caps_calloc(CTX_ALIAS_MAX, sizeof(CtxFmName), MALLOC_CAP_SPIRAM);
    if (!s_freqAliases)
        s_freqAliases = (CtxFmName *)calloc(CTX_ALIAS_MAX, sizeof(CtxFmName));
    s_freqAliasTmp = (CtxFmName *)heap_caps_calloc(CTX_ALIAS_MAX, sizeof(CtxFmName), MALLOC_CAP_SPIRAM);
    if (!s_freqAliasTmp)
        s_freqAliasTmp = (CtxFmName *)calloc(CTX_ALIAS_MAX, sizeof(CtxFmName));
    if (!s_freqAliases || !s_freqAliasTmp)
    {
        if (s_freqAliases) { free(s_freqAliases); s_freqAliases = NULL; }
        if (s_freqAliasTmp) { free(s_freqAliasTmp); s_freqAliasTmp = NULL; }
        LOG_PRINTLN("[radio] freqalias cache alloc FAIL -- feature disabled");
    }
    s_freqAliasSession = configFreqAliasSession();
    if (!s_presets || !s_presetNames || !s_fmNames)
        LOG_PRINTLN("[radio] FATAL: preset tables alloc failed");

    s_statusMutex = xSemaphoreCreateMutex();
    s_pageMutex = xSemaphoreCreateMutex();
    s_slotMutex = xSemaphoreCreateMutex();
    s_cmdQueue = xQueueCreate(CMD_QUEUE_LEN, sizeof(RadioCmd));
    /* mutex 创建失败：调谐槽禁用；其余关键对象失败直接挂起 */
    if (!s_statusMutex || !s_pageMutex || !s_slotMutex || !s_cmdQueue)
    {
        LOG_PRINTLN("[radio] FATAL: kernel object create failed");
        xSemaphoreGive(s_initMutex);
        return;
    }
    /* NVS */
    s_prefsOpen = s_prefs.begin("radio", false);
    s_bgPref = s_prefsOpen && s_prefs.getUChar("bgplay", 0) != 0; /* §30.2：后台偏好镜像（缺键/打开失败=关） */

    /* 瀑布行环（PSRAM 一次性常驻 ~36KB+304B；失败=瀑布功能降级不可用，其余不受影响） */
    s_wfBuf = (uint8_t *)heap_caps_malloc((size_t)RADIO_WF_COLS * RADIO_WF_ROWS, MALLOC_CAP_SPIRAM);
    s_wfCur = (uint8_t *)malloc(RADIO_WF_COLS);
    if (!s_wfBuf || !s_wfCur)
    {
        LOG_PRINTF("[radio] waterfall buf alloc FAIL (wf=%p cur=%p) -- feature disabled\n",
                      s_wfBuf, s_wfCur);
        if (s_wfBuf) { heap_caps_free(s_wfBuf); s_wfBuf = NULL; }
        if (s_wfCur) { free(s_wfCur); s_wfCur = NULL; }
    }
    /* ETM 扫频曲线缓冲（PSRAM 1KB 常驻；失败=波形图退化进度条，2026-10-28 用户定案） */
    s_etmCurve = (uint8_t *)heap_caps_calloc(1, ETM_CURVE_N, MALLOC_CAP_SPIRAM);
    if (!s_etmCurve)
    {
        s_etmCurve = (uint8_t *)calloc(1, ETM_CURVE_N);
        if (!s_etmCurve)
            LOG_PRINTLN("[radio] etm curve buf alloc FAIL -- wave degrades to bar");
    }

#ifdef WDAV_DIAG
    /* rowsz 必须是 240（RADIO_PRESET_N*4）；打印曾出现 4 就是 sizeof(**p) 陷阱复现 */
    LOG_PRINTF("[psram] alloc presets=%p rowsz=%u bands=%d tot=%u names=%p fm=%p wf=%p curve=%p\n",
                  (void *)s_presets, (unsigned)sizeof(*s_presets), (int)BAND_COUNT,
                  (unsigned)((size_t)BAND_COUNT * sizeof(*s_presets)),
                  (void *)s_presetNames, (void *)s_fmNames, (void *)s_wfBuf, (void *)s_etmCurve);
#endif
    rsProbe("r0_allocs");
    nvsLoad();
    rsProbe("r1_nvsLoad");
    /* 电台列表 FS 真源接管（2026-10-04 丢台修复）：nvsLoad 仍读 NVS pre%d 作迁移源，
     * 随后一次性迁移到 ConfigStore 波段文件并把当前波段切回 FS 真源——此前搜台存台只写
     * FS 而启动装载只读 NVS，重启必丢（写读错位根因）。
     * configStoreInit 在 radio_init 之前完成挂载（main.cpp 顺序保证） */
    presetMigrateFromNvs();
    rsProbe("r2_migrate");
    presetReloadFromStore(s_band, false);
    rsProbe("r3_reload");
    /* 频率别名启动装载（ConfigStore 已挂载；失败置代际差让 radioTask 退避重试） */
    if (freqAliasesReload())
        s_freqAliasAppliedGen = s_freqAliasReqGen.load(std::memory_order_acquire);
    else
        s_freqAliasReqGen.store(1, std::memory_order_release);
    rsProbe("r3b_alias");
    prefLoadClearPend(); /* 启动补做：§29 F3 起由 radioTask 节流补做（原 wprov 轮询退役） */
    prefLoadClampPend(); /* §28 地区 clamp 补做位图启动装载（否则重试前重启即丢） */
    rsProbe("r4_pref"); /* 偏好项装载之后 */
    /* §29 F5：三态位图开机快照（clrpend/savepend 残留即后台清空/回写在途，T1 判别锚点） */
    LOG_PRINTF("[radio] pend bits: clrpend=%lu clmpend=%lu savepend=%lu\n",
                  (unsigned long)s_clearPend, (unsigned long)s_clampPend, (unsigned long)s_savePend);
    s_status.region = s_region; /* 快照初值（0=非法 id，不可零初始化）；regionVer 由应用点自增 */
    updateSnapshot();

    pinMode(PIN_AMP_EN, OUTPUT);
    digitalWrite(PIN_AMP_EN, LOW); /* 非收音机页功放保持低（main.cpp 已不拉高） */
    pinMode(PIN_SI4732_RST, OUTPUT);
    digitalWrite(PIN_SI4732_RST, LOW);

    rsProbe("r5_pre_task");
    xTaskCreate(radioTask, "radio", 8192, NULL, 1, &s_task); /* 4096→8192：FS 写链（writeAtomic）深度参照 wprov 爆栈教训；附录 K */
    rsProbe("r6_task_created");
    xSemaphoreGive(s_initMutex);
}

uint32_t radio_cmd_page_enter(void)
{
    /* §7.25：不再在此 abortSession——RadioUI 紧接着调 cast_arb_take(RADIO)，
     * 本函数先 abort 会把 clientConnected 清掉，导致 cast_arb_take 误判「无 AP 会话」
     * 而跳过 rtsp_server_drop_clients（真机：进 FM 后手机仍显示投送已连接）。
     * 拆会话统一由 cast_arb_take 的 AP 分支完成（abort+drop 一次收口）。 */
    uint32_t g;
    xSemaphoreTake(s_pageMutex, portMAX_DELAY);
    g = s_pageGen.load() + 1;
    s_pageGen.store(g);
    s_pageActive.store(true);
    s_tuneMuted = true;
    s_bgPlay.store(s_bgPref); /* §30.2：重进页=恢复用户后台偏好（原 §18「回前台清 bg」；radio_init 不恢复——上电未进页时运行位必须 false，防功放闸门 1640 常开漏电） */
    s_ampHoldReq.store(-1);  /* 接管会话：旧跨模块请求作废（§18.6 P0-3 latest-wins） */
    s_powerReq.store(-1);
    s_ampHold = false;
    xSemaphoreTake(s_slotMutex, portMAX_DELAY);
    s_slot.valid = false;
    xSemaphoreGive(s_slotMutex);
    s_pendGen.store(g);
    s_pagePend.store(PP_ENTER);
    xSemaphoreGive(s_pageMutex);
    /* 曲线缓冲清零（方案 §3.1 互审 P1-6）：防上会话旧曲线与本次数据无接缝粘连；
     * bgPlay 后台期采样连续（不清），回前台进页时清=从此刻重新积累 */
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_sigWr = 0;
    s_sigCount = 0;
    xSemaphoreGive(s_statusMutex);
    return g;
}

void radio_cmd_page_leave(uint32_t expectedPageGen)
{
    xSemaphoreTake(s_pageMutex, portMAX_DELAY);
    if (!s_pageActive.load() || s_pageGen.load() != expectedPageGen)
    {
        xSemaphoreGive(s_pageMutex);
        return; /* 迟到/重复离页丢弃 */
    }
    s_pageActive.store(false);
    s_pageGen.store(s_pageGen.load() + 1);
    s_seekCancelGen.store(s_seekReqGen.load());
    xSemaphoreTake(s_slotMutex, portMAX_DELAY);
    s_slot.valid = false;
    xSemaphoreGive(s_slotMutex);
    s_leaveReqGen.store(s_leaveReqGen.load() + 1);
    s_pendGen.store(expectedPageGen);
    s_pagePend.store(PP_LEAVE);
    xSemaphoreGive(s_pageMutex);
}

void radio_cmd_amp_hold(bool hold)
{
    s_ampHoldReq.store(hold ? 1 : 0); /* latest-wins；radioTask 每圈应用，免疫队列积压 */
}

void radio_cmd_power(bool on)
{
    s_powerReq.store(on ? 1 : 0);
}

void radio_cmd_bg_play(bool bg)
{
    /* v2.16 后台播放（§18.2）；§30.2 记忆化：偏好镜像+NVS 同步直写（低频操作，
     * 对齐 disp_set_animfx 惯例），重启后进页恢复。
     * 开启时若在扫描先取消（seekStep 下一拍 seekFinish 恢复出声） */
    s_bgPlay.store(bg);
    s_bgPref = bg;
    if (s_prefsOpen) s_prefs.putUChar("bgplay", bg ? 1 : 0);
    if (bg)
        s_seekCancelGen.store(s_seekReqGen.load());
}

bool radio_bg_play_get(void) { return s_bgPref; } /* §30.2：值列显示偏好（分叉窗口显示「下次进页将恢复的值」） */

bool radio_bg_running(void)
{
    /* 标题栏方案 §C.5：主菜单「FM 后台」标识判据=运行位+上电位双判。
     * s_bgPlay 语义是「用户要离页出声」，芯片掉电（s_poweredDown）时必无声——
     * 竞态窗内残留的 bg 位（ENTER 丢弃/aborted 路径另有显式清位兜底）由本判据终筛 */
    return s_bgPlay.load() && !s_poweredDown.load();
}

bool radio_powered(void) { return !s_poweredDown.load(); } /* §7.17：抢占判定（FM 前台播=上电，无论 bg 位） */
bool radio_page_active(void) { return s_pageActive.load(); } /* 远程控制方案 §5.3 查询口（与命令硬门同源） */

/* ===== §28 广播地区（设置页入口；latest-wins 原子槽） ===== */
void radio_region_request(uint8_t regionId)
{
    if (regionId == (uint8_t)RG_DEF || (regionId >= RG_CN && regionId < RG_ID_MAX))
        s_regionReq.store(regionId); /* radioTask 每圈消费（applyCrossModuleRequests） */
}

uint8_t radio_region_get(void)
{
    return s_region;
}

/* 调谐释放（tuneRelease 语义）：由 tuneReleaseEnd() 封装使用 */

void radio_cmd_tune(uint8_t band, uint32_t freqKhz)
{
    if (!s_pageActive.load()) return;
    xSemaphoreTake(s_slotMutex, portMAX_DELAY);
    s_slot.valid = true;
    s_slot.band = band;
    s_slot.freqKhz = freqKhz;
    s_slot.pageGen = s_pageGen.load();
    xSemaphoreGive(s_slotMutex);
    s_lastUserTuneMs = millis();
    rdsClear();
}

void radio_cmd_seek(bool up)
{
    if (!s_pageActive.load()) return;
    uint32_t g = s_seekReqGen.load() + 1;
    s_seekReqGen.store(g);
    RadioCmd c = {RCMD_SEEK, up ? 1 : 0, (int32_t)g, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
}

void radio_cmd_autoscan(void)
{
    if (!s_pageActive.load()) return;
    uint32_t g = s_seekReqGen.load() + 1;
    s_seekReqGen.store(g);
    RadioCmd c = {RCMD_AUTOSCAN, 1, (int32_t)g, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
}

void radio_cmd_seek_cancel(void)
{
    s_seekCancelGen.store(s_seekReqGen.load());
}

/* ===== §36 搜台算法双引擎（docs/收音机交互方案v2.md §36） ===== */

uint8_t radio_seek_algo_get(void) { return s_seekAlgo; } /* 菜单值列（=偏好镜像，radio_bg_play_get 同款口径） */

void radio_cmd_seek_algo(uint8_t algo)
{
    /* 直写镜像+立即落盘（radio_cmd_bg_play 同款；无芯片即时动作——生效点=下一次
     * 起扫闩锁，扫描期变更不影响进行中的扫描，§36.2 P1-b） */
    uint8_t v = (algo == RADIO_SEEK_ALGO_LIB) ? RADIO_SEEK_ALGO_LIB : RADIO_SEEK_ALGO_CUSTOM;
    s_seekAlgo = v;
    if (s_prefsOpen) s_prefs.putUChar("seekalgo", v);
}

/* ===== 信号曲线 API（docs/信号曲线与ETM扫频方案.md）===== */

uint16_t radio_get_sig_history(uint8_t *rssiOut, uint8_t *snrOut, uint16_t cap)
{
    if (!rssiOut || !snrOut || cap == 0) return 0;
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    uint16_t n = radioSigUnwrap(s_sigRssi, s_sigWr, s_sigCount, rssiOut, cap);
    radioSigUnwrap(s_sigSnr, s_sigWr, s_sigCount, snrOut, cap);
    xSemaphoreGive(s_statusMutex);
    return n;
}

/* ===== 信号瀑布（扫频 RSSI 瀑布，方案附录 D）===== */

void radio_cmd_waterfall(uint8_t spanIdx)
{
    if (!s_pageActive.load()) return;
    if (!s_wfBuf || !s_wfCur) return;
    if (spanIdx >= RADIO_WF_SPAN_N) spanIdx = RADIO_WF_SPAN_N - 1;
    uint32_t g = s_seekReqGen.load() + 1;
    s_seekReqGen.store(g);
    RadioCmd c = {RCMD_WF, 1, (int32_t)g, (int32_t)spanIdx, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
}

void radio_cmd_wf_sel(int dir, int steps)
{
    if (!s_pageActive.load()) return;
    if (!s_wfBuf || !s_wfCur) return;
    uint32_t g = s_seekReqGen.load() + 1;
    s_seekReqGen.store(g);
    RadioCmd c = {RCMD_WF_SEL, dir, (int32_t)g, steps, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
}

uint8_t radio_wf_ready(void) { return (s_wfBuf && s_wfCur) ? 1 : 0; }
uint8_t radio_wf_paused(void) { return s_wfPause.load() ? 1 : 0; }

int radio_wf_get_frame(uint8_t *out)
{
    if (!out || !s_wfBuf) return 0;
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    int rows = s_wfRowsN;
    /* 行 0=最新（顶部）：从环写位向前回溯 */
    for (int r = 0; r < rows; r++)
    {
        uint16_t src = (uint16_t)((s_wfWr + RADIO_WF_ROWS - (uint16_t)r) % RADIO_WF_ROWS);
        memcpy(out + (size_t)r * RADIO_WF_COLS, s_wfBuf + (size_t)src * RADIO_WF_COLS, RADIO_WF_COLS);
    }
    xSemaphoreGive(s_statusMutex);
    return rows;
}

uint16_t radio_wf_row_ms(void)
{
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    uint16_t v = s_wfRowMs;
    xSemaphoreGive(s_statusMutex);
    return v;
}

void radio_wf_window(uint32_t *loKhz, uint32_t *hiKhz, uint32_t *centerKhz)
{
    uint32_t lo = 0, hi = 0, c = 0;
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    lo = s_wfLoKhz;
    hi = s_wfHiKhz;
    c = s_wfCenterKhz;
    xSemaphoreGive(s_statusMutex);
    if (loKhz) *loKhz = lo;
    if (hiKhz) *hiKhz = hi;
    if (centerKhz) *centerKhz = c;
}

/* ===== ETM 扫频（恢复方案 §4.1 提交侧；协议逐字对齐 radio_cmd_autoscan） ===== */
void radio_cmd_etm_scan(void)
{
    uint32_t g = s_seekReqGen.load() + 1;
    s_seekReqGen.store(g);
    RadioCmd c = {RCMD_ETM, 1, (int32_t)g, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
}

void radio_cmd_etm_clear(void)
{
    RadioCmd c = {RCMD_ETM_CLEAR, 1, 0, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
}

uint8_t radio_etm_state(void) { return s_etmState.load(); }

int radio_etm_count(void)
{
    if (!s_statusMutex) return 0; /* native/sim 无锁环境 */
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    int n = (int)s_etmCount;
    xSemaphoreGive(s_statusMutex);
    return n;
}

uint8_t radio_etm_band(void)
{
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    uint8_t b = s_etmBand;
    xSemaphoreGive(s_statusMutex);
    return b;
}

uint16_t radio_etm_step(void)
{
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    uint16_t v = s_etmStepKhz;
    xSemaphoreGive(s_statusMutex);
    return v; /* 0=从未扫过（调用方回退 st.stepKhz） */
}

int radio_etm_get(RadioEtmHit *out, int cap)
{
    if (!out || cap <= 0 || !s_statusMutex) return 0;
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    int n = (int)s_etmCount;
    if (n > cap) n = cap;
    if (n > 0) memcpy(out, s_etmHits, (size_t)n * sizeof(RadioEtmHit));
    xSemaphoreGive(s_statusMutex);
    return n;
}

bool radio_etm_ready(void) { return s_etmState.load() != ETM_SCAN; }

int radio_etm_curve(uint8_t *out, int cap)
{
    if (!out || cap <= 0 || !s_etmCurve || !s_statusMutex) return 0;
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    int n = (int)s_etmCurveN;
    if (n > cap) n = cap;
    if (n > 0) memcpy(out, s_etmCurve, (size_t)n);
    xSemaphoreGive(s_statusMutex);
    return n;
}

void radio_cmd_band(uint8_t band)
{
    if (band >= BAND_COUNT) return;
    RadioCmd c = {RCMD_BAND, band, 0, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
}

void radio_cmd_wheel_band(uint8_t band)
{
    /* §17.19 B：latest-wins 单槽提交（先 gen 后 band=提交点；消费侧双读校验后 CAS 清） */
    if (band >= BAND_COUNT) return;
    s_wheelBandGen.store(s_pageGen.load());
    s_wheelBandReq.store(band);
}

void radio_cmd_mod(uint8_t mod)
{
    if (mod >= MOD_COUNT) return;
    RadioCmd c = {RCMD_MOD, mod, 0, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
}

/* ===== Popup value misalignment fix (user feedback 2026-10-12 "popup 5 menu 4"): immediate command echo =====
 * After the UI thread dispatches a command, it immediately writes the target value into s_status (within the s_statusMutex critical section), so the popup
 * and menu value column become consistent at the same source and same moment; after radioTask consumes it, statusSync overwrites it with the
 * actually applied value (normally idempotent; in extreme cases of lost commands, the next round of sync self-heals back to the true value).
 * Only writes the s_status shadow without touching the module true value (true value single-writer remains radioTask); domain clamping is the same rule as the RCMD consumption side
 * (mod is taken from the current snapshot; mod does not change during the popup modal period). The following six user-adjustable commands are all connected */
void radio_cmd_volume(int v)
{
    if (v < 0) v = 0;
    if (v > 31) v = 31; /* Global volume contract 0-31 */
    RadioCmd c = {RCMD_VOLUME, v, 0, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
    if (s_statusMutex) /* Immediate command echo (native lock-free environment, e.g. sim stub, is not needed) */
    {
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        s_status.volume = (uint8_t)v;
        xSemaphoreGive(s_statusMutex);
    }
}

void radio_cmd_ring_vol(int v)
{
    /* -1=撤销覆盖恢复 volmap 真源；0-31=响铃覆盖（int32 arg0 直接承载） */
    RadioCmd c = {RCMD_RING_VOL, v, 0, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
}

void radio_cmd_mute(bool mute)
{
    RadioCmd c = {RCMD_MUTE, mute ? 1 : 0, 0, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
}

void radio_cmd_step(uint16_t stepKhz)
{
    RadioCmd c = {RCMD_STEP, stepKhz, 0, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
}

void radio_cmd_bw(uint8_t idx)
{
    RadioCmd c = {RCMD_BW, idx, 0, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
}

void radio_cmd_gain(uint8_t v) /* 255=AGC; 0-domain upper limit=manual index (free-value scheme §3.3) */
{
    RadioCmd c = {RCMD_GAIN, v, 0, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
    if (s_statusMutex) /* Immediate command echo (AGC mutual exclusion single-value isomorphic echo) */
    {
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        if (v == RADIO_GAIN_AGC)
        {
            s_status.gainAgc = true;
            s_status.gainVal = 0;
        }
        else
        {
            s_status.gainAgc = false;
            s_status.gainVal = radioGainClamp(s_status.mod, v);
        }
        xSemaphoreGive(s_statusMutex);
    }
}

void radio_cmd_den(uint8_t db) /* 0-31 dB */
{
    RadioCmd c = {RCMD_DEN, db, 0, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
    if (s_statusMutex)
    {
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        s_status.denDb = radioDenClamp(db);
        xSemaphoreGive(s_statusMutex);
    }
}

void radio_cmd_squelch(uint8_t db) /* FM 0-15 / AM·SSB 0-63 dB */
{
    RadioCmd c = {RCMD_SQUELCH, db, 0, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
    if (s_statusMutex)
    {
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        s_status.squelchDb = radioSqlClamp(s_status.mod, db);
        xSemaphoreGive(s_statusMutex);
    }
}

void radio_cmd_seek_thr(uint8_t kind, uint8_t val)
{
    RadioCmd c = {RCMD_SEEK_THR, kind, (int16_t)val, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
    if (s_statusMutex && kind < 4) /* Immediate command echo: threshold four-field same-source refresh (sig4 accompanying, see RadioUI) */
    {
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        s_status.seekThr[kind] = radioSeekThrClamp(val);
        xSemaphoreGive(s_statusMutex);
    }
}

void radio_cmd_bfo(int hz)
{
    RadioCmd c = {RCMD_BFO, hz, 0, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
    if (s_statusMutex)
    {
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        s_status.bfoHz = radioBfoClamp(hz);
        xSemaphoreGive(s_statusMutex);
    }
}

void radio_cmd_stereo_mode(bool forceMono)
{
    RadioCmd c = {RCMD_STEREO_MODE, forceMono ? 1 : 0, 0, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
}

void radio_cmd_search_mode(uint8_t mode)
{
    if (mode >= SM_COUNT) return;
    RadioCmd c = {RCMD_SEARCH_MODE, mode, 0, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
}

void radio_cmd_preset_clear(void)
{
    RadioCmd c = {RCMD_PRESET_CLEAR, 0, 0, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
}

void radio_cmd_preset_load(int idx)
{
    RadioCmd c = {RCMD_PRESET_LOAD, idx, 0, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
}

uint32_t radio_get_preset(uint8_t band, int idx)
{
    if (band >= BAND_COUNT || idx < 1 || idx > RADIO_PRESET_N) return 0;
    /* s_presets 由 radio 任务写；走 statusMutex 串行化 */
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    uint32_t f = s_presets[band][idx - 1];
    xSemaphoreGive(s_statusMutex);
    return f;
}

/* 批2（互审 C-P1-4）：频率→槽号单锁反查（1 基；0=无）——原 UI 三处每 200ms 刷新
 * 逐槽 radio_get_preset×60（=60 次取锁/拍），60 槽后放大 3 倍改单锁一次 */
int radio_preset_find_by_freq(uint8_t band, uint32_t freqKhz)
{
    if (band >= BAND_COUNT || freqKhz == 0) return 0;
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    int hit = 0;
    for (int p = 0; p < RADIO_PRESET_N; p++)
    {
        if (s_presets[band][p] == freqKhz)
        {
            hit = p + 1;
            break;
        }
    }
    xSemaphoreGive(s_statusMutex);
    return hit;
}

int radio_get_preset_count(uint8_t band)
{
    if (band >= BAND_COUNT) return 0;
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    int n = 0;
    for (int p = 0; p < RADIO_PRESET_N; p++)
        if (s_presets[band][p] != 0) n++;
    xSemaphoreGive(s_statusMutex);
    return n;
}

/* §25：单台删除提交（1 基 idx；异步命令；band 随命令下发防迟到切波段错删） */
void radio_cmd_preset_del(uint8_t band, uint8_t idx)
{
    if (band >= BAND_COUNT) return;
    if (idx < 1 || idx > RADIO_PRESET_N) return;
    RadioCmd c = {RCMD_PRESET_DEL, idx, band, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
}

/* §25：预置整表批读（单次锁；UI 黄点缓存用——绘制回调内逐槽取锁会与
 * autoscanStore 的持锁 FS 写相互阻塞，帧率/拨轮丢格历史教训） */
void radio_get_presets(uint8_t band, uint32_t out[RADIO_PRESET_N])
{
    if (!out || band >= BAND_COUNT) return;
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    memcpy(out, s_presets[band], sizeof(uint32_t) * RADIO_PRESET_N);
    xSemaphoreGive(s_statusMutex);
}

/* 有界等待版（2026-11-17 RC 卡死战役）：超时=false 且 out 不变 */
bool radio_get_presets_t(uint8_t band, uint32_t out[RADIO_PRESET_N], uint32_t timeoutMs)
{
    if (!out || band >= BAND_COUNT || !s_statusMutex) return false;
    if (xSemaphoreTake(s_statusMutex, pdMS_TO_TICKS(timeoutMs)) != pdTRUE) return false;
    memcpy(out, s_presets[band], sizeof(uint32_t) * RADIO_PRESET_N);
    xSemaphoreGive(s_statusMutex);
    return true;
}

/* ===== 预置门户集成（docs/设备配置门户方案.md §B） ===== */

/* 门户整表提交后刷新设备端（投递 RELOAD 命令到 radio 任务） */
void radio_cmd_preset_reload(uint8_t band)
{
    if (band >= CFG_BAND_MAX)
        return;
    RadioCmd c = {RCMD_PRESET_RELOAD, band, 0, 0, s_pageGen.load()}; /* §29 F2：补 pageGen（零值恒被 processCommand 过滤=死信） */
    xQueueSend(s_cmdQueue, &c, 0);
}

/* RC 批量预置表全量替换后刷新（2026-11-15）：单条 ALL 命令，radioTask 内循环
 * 全部存储波段 forceAdopt——逐波段连发会撞 8 深队列静默丢弃，并被 savePend
 * 补做循环「只补台不删台」回写污染（互审 P0-1）。 */
void radio_cmd_preset_reload_all(void)
{
    RadioCmd c = {RCMD_PRESET_RELOAD_ALL, 0, 0, 0, s_pageGen.load()};
    xQueueSend(s_cmdQueue, &c, 0);
}

/* 预置台名（用户配置；空串=未配置，UI 走 RDS/表名链）。线程安全：读缓存（波段切换时整表刷新） */
const char *radio_get_preset_name(uint8_t band, int idx)
{
    if (band != s_band || idx < 1 || idx > RADIO_PRESET_N)
        return "";
    return s_presetNames[idx - 1];
}

/* 调用方已持 s_statusMutex 的别名二分（精确 kHz，不做 100k 取整）。 */
static bool aliasLookupLocked(uint32_t freqKhz, char *out, size_t cap)
{
    int lo = 0, hi = s_freqAliasN - 1;
    const char *hit = NULL;
    while (lo <= hi)
    {
        int mid = (lo + hi) / 2;
        if (s_freqAliases[mid].freqKhz == freqKhz)
        {
            hit = s_freqAliases[mid].name;
            break;
        }
        if (s_freqAliases[mid].freqKhz < freqKhz)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    if (!hit)
        return false;
    snprintf(out, cap, "%s", hit);
    return out[0] != 0;
}

/* UI 路径：可等待（显示链每帧取，锁被短时占用正常） */
bool radio_freq_alias_lookup(uint32_t freqKhz, char *out, size_t cap)
{
    if (!out || cap == 0)
        return false;
    out[0] = 0;
    if (!s_statusMutex)
        return false;
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    bool ok = aliasLookupLocked(freqKhz, out, cap);
    xSemaphoreGive(s_statusMutex);
    return ok;
}

/* RC 路径：有界等待（对齐 radio_get_status_t/radio_get_presets_t——持锁任务停摆
 * 不得把 rcTask 钉死；超时按无别名处理，页面下一次状态拍再校正）。 */
bool radio_freq_alias_lookup_t(uint32_t freqKhz, char *out, size_t cap, uint32_t timeoutMs)
{
    if (!out || cap == 0)
        return false;
    out[0] = 0;
    if (!s_statusMutex)
        return false;
    if (xSemaphoreTake(s_statusMutex, pdMS_TO_TICKS(timeoutMs)) != pdTRUE)
    {
        LOG_PRINTLN("[radio] alias lock timeout");
        return false;
    }
    bool ok = aliasLookupLocked(freqKhz, out, cap);
    xSemaphoreGive(s_statusMutex);
    return ok;
}

uint32_t radio_freq_alias_rev(void)
{
    if (!s_statusMutex)
        return 0;
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    uint32_t v = s_freqAliasRev;
    xSemaphoreGive(s_statusMutex);
    return v;
}

uint32_t radio_freq_alias_rev_t(uint32_t timeoutMs)
{
    if (!s_statusMutex)
        return 0;
    if (xSemaphoreTake(s_statusMutex, pdMS_TO_TICKS(timeoutMs)) != pdTRUE)
    {
        LOG_PRINTLN("[radio] alias rev lock timeout");
        return 0;
    }
    uint32_t v = s_freqAliasRev;
    xSemaphoreGive(s_statusMutex);
    return v;
}

uint32_t radio_freq_alias_session(void)
{
    /* 本启动常量（init/reload 写入）；32-bit 对齐读写，不因状态锁超时输出 0
     * （0 会被页面误判“设备重启”）。 */
    return s_freqAliasSession;
}

uint32_t radio_freq_alias_session_t(uint32_t timeoutMs)
{
    (void)timeoutMs;
    return s_freqAliasSession;
}

void radio_freq_alias_request_reload(void)
{
    s_freqAliasReqGen.fetch_add(1, std::memory_order_release);
}

static bool fmNameLookupLocked(uint32_t freqKhz, char *out, size_t cap)
{
    uint32_t g = (freqKhz / 100) * 100;
    int lo = 0, hi = s_fmN - 1;
    const char *hit = NULL;
    while (lo <= hi)
    {
        int mid = (lo + hi) / 2;
        if (s_fmNames[mid].freqKhz == g)
        {
            hit = s_fmNames[mid].name;
            break;
        }
        if (s_fmNames[mid].freqKhz < g)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    if (!hit)
        return false;
    snprintf(out, cap, "%s", hit);
    return out[0] != 0;
}

bool radio_fmname_lookup(uint32_t freqKhz, char *out, size_t cap)
{
    if (!out || cap == 0)
        return false;
    out[0] = 0;
    if (!s_statusMutex)
        return false;
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    bool ok = fmNameLookupLocked(freqKhz, out, cap);
    xSemaphoreGive(s_statusMutex);
    return ok;
}

bool radio_fmname_lookup_t(uint32_t freqKhz, char *out, size_t cap, uint32_t timeoutMs)
{
    if (!out || cap == 0)
        return false;
    out[0] = 0;
    if (!s_statusMutex)
        return false;
    if (xSemaphoreTake(s_statusMutex, pdMS_TO_TICKS(timeoutMs)) != pdTRUE)
    {
        LOG_PRINTLN("[radio] fmname lock timeout");
        return false;
    }
    bool ok = fmNameLookupLocked(freqKhz, out, cap);
    xSemaphoreGive(s_statusMutex);
    return ok;
}

void radio_cmd_fm_reload(void)
{
    RadioCmd c = {RCMD_FM_RELOAD, 0, 0, 0, s_pageGen.load()}; /* §29 F2：补 pageGen（同 preset_reload 死信） */
    xQueueSend(s_cmdQueue, &c, 0);
}

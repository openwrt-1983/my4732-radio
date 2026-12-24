/**
 * @file NetRadio.cpp
 * @brief 网络收音机任务层实现（docs/网络收音机方案.md v1.1 §2）
 *
 * 仅在固件环境编译（sim/native 构建走显式清单，不含本文件）。
 * 关键约定：
 *   - Audio 实例必须在 netRadioTask 内懒构造（库构造函数即装 I2S 驱动并自建
 *     "PeriodicTask" 3300B/优先级4，全局实例会破坏懒启动省内存收益）；
 *   - WiFi 事件回调只置标志，重连/重播在任务内执行；
 *   - connecttohost 为同步阻塞（DNS/TCP/HTTP 头），超时 3s/6s，期间命令排队；
 *   - NVS 对齐 Radio 惯例：变更防抖 + 离页统一落盘。
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "NetRadio.h"
#include "CastServiceLogic.h" /* 终态全收判定纯函数（§7.6 v2 刀3；header-only） */
#include "NetTimeSync.h" /* §17.14 对时公共方法（kick 投旗零栈耗；configTzTime 只在 8K timesync 任务——§17.13d 栈禁区纪律） */
#include "WifiCloseDelay.h" /* §17.15 延时关网纯核（挂臂/tick 判定；IO 只在本任务上下文） */
#include "OtaAgent.h" /* ota_busy：升级中不接管 WiFi/不起播（附录 Q P1-1 音频红线） */
#include <Arduino.h>
#include <WiFi.h>
#include <Audio.h>
#include <Preferences.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <atomic>
#include "../../include/MemPolicy.h" /* 2.25.13 全局 PSRAM 阈值 */
#include <esp_heap_caps.h> /* §7.11 v2-24：heap_caps_malloc_extmem_enable——装载前 512/
                           * 卸载后 4096；§17.21 轮盘创建窗合并后为第二写者（其开窗探针
                           * 按 512 协作归还，双写者对账见 RadioUiWheel.cpp 窗注释） */
#include <lwip/sockets.h>  /* §7.27 连接预检（netTcpProbeUrl）：非阻塞 connect 硬预算 */
#include <netdb.h>         /* gethostbyname */
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include "Pins.h"
#include "ConfigStore.h" /* 运行时目录后端（docs/设备配置门户方案.md §4） */
#include "Radio.h"
#include "CastService.h" /* cast_arb_take/CAST_OWNER_NET 登记+Dlna 让位（音频推送终极形态方案.md §6.5） */
/* §7.9 刀B1：AirPlay 让位收口进 cast_arb_take（原前置 abortSession 已删，码审
 * P2-11 本 include 无引用一并移除——CastService.h 自带 AirPlay 依赖） */
/* radio_cmd_amp_hold/power：功放闸门与 SI4732 互斥（单一 owner 在 Radio 侧） */
#include "VolumeMap.h"     /* 全局音量真源（方案 §3.7.1 真源闭环） */
#include "VolumeMapLogic.h"
#include "NetConfigData.h" /* 分类电台表（生成；仅本 TU include，UI 走访问器） */
#include "QtfmStations.h"  /* QTFM 内置精选台表（生成；方案 §7） */
#include "QtfmSign.h"      /* QTFM 直播流签名（防御层，方案 §3.4/§4） */
#include "NetSrc.h"        /* 播放源枚举与视图过滤（方案 §3.2） */
#include "PodSub.h"       /* 2.25.0 播客源：主题/节目/URL 访问 */
extern "C" bool audioI2sChanAvailable(void); /* Audio 停车通道查询（doPlay 诊断/ensureAudio 共用） */
#include "NetLogo.h"       /* 台标图取图（docs/网络收音机台标图方案.md v1.2；生命周期收口在 handleCmd） */

/* ===== 命令协议 ===== */
enum NetCmdId : uint8_t
{
    NCMD_PAGE_ENTER, NCMD_PAGE_LEAVE, NCMD_PLAY, NCMD_STOP, NCMD_VOLUME, NCMD_MUTE,
    NCMD_STOP_STREAM, /* 六修方案 §2.A T0：轻量停流（切源/切类「先停旧」用；不动 bg/WiFi/任务） */
    NCMD_PAUSE, NCMD_FLUSH, NCMD_SET_SRC, NCMD_WIFI_FORCE_OFF, /* §17.15 空闲窗口立即释放 */
    NCMD_EXT_ENTER,  /* ext 外源会话 ensure（WiFi 意图先行；方案 §5.3.1） */
    NCMD_PLAY_EXT,   /* ext 外源播放受理（URL 走旁路槽；方案 §5.3.2） */
    NCMD_PAUSE_SET,  /* 幂等暂停置位（DMR 独立动作；方案 §5.3.6） */
    NCMD_RESTORE_BG  /* 2.26.2 订阅刷新结束：页外恢复会话（want/bg 运行位由任务内单写者置） */
};
struct NetCmd
{
    NetCmdId id;
    int32_t arg0;
    int32_t arg1; /* PLAY: 台 idx */
    uint32_t gen; /* page_leave 代际校验 */
};
#define NET_CMD_QUEUE_LEN 8
#define NET_TASK_STACK 14336 /* 字节；v2-14 内部 RAM 回收：16384→14336（实测水位 12452B，余 1.9K） */
#define NET_TASK_PRIO 2       /* 与库音频任务同为 prio2/core0（实测 Audio.cpp 任务创建处；原注释"低于库(4)"有误，
                                 * 是否提音频任务优先级待 D.2 遥测基线后定 —— 方案附录 D.2 第二步） */
#define NET_AUDIO_MIN_BLOCK (6 * 1024)  /* Audio 装载水位下限①：最大连续内部块（3.4.7 内部需求
                                         * 只有 ≤1KB 级 DMA 块，大缓冲全走 PSRAM；32K 连续块门槛
                                         * 会把配网碎片化后的堆永远挡在门外=真机"播不了"根因） */
#define NET_AUDIO_MIN_FREE (28 * 1024)  /* Audio 装载水位下限②：内部总空闲=构造实测 ~13K+系统保底 15K
                                         * （2.23.159 终态全收重校准：40K 为 2026-09-28 配网碎片时代保守值，
                                         * drawbuf/InBuffer 等 PSRAM 迁移后布局已变；28K 仍高于当年
                                         * LoadProhibited 形态 ~8K，真机回归确认——互审 P2-3） */
#define WIFI_TIMEOUT_MS 15000
#define WIFI_RETRY_MAX 4
#define WIFI_RETRY_GAP_MS 2000

/* ===== 共享状态（s_statusMutex 保护） ===== */
static SemaphoreHandle_t s_statusMutex = NULL;
static QueueHandle_t s_cmdQueue = NULL;
static NetRadioStatus s_status = {};
static std::atomic<uint32_t> s_pageGen{0};
static std::atomic<bool> s_pageActive{false};
static volatile bool s_taskRunning = false;
static SemaphoreHandle_t s_taskCreateMutex = NULL; /* 建任务互斥（互审 P1-2：page/ext 双入口并发防双任务） */
/* §7.13.5 刀4 任务栈/TCB 静态化（互审 P0-1：ESP-IDF Xtensa portSTACK_TYPE=uint8_t，
 * 数组元素数=NET_TASK_STACK 个字节；alignas(16)=portBYTE_ALIGNMENT；禁 PSRAM 栈
 * ——xTaskCreateStaticPinnedToCore 内部 RAM 断言）。静态化根治「碎片化下凑不出
 * 14336B 连续块」的动态建栈死路（真机二测：int 37K/largest 恒 12788B 无限 defer）。
 * BSS +14688B（栈 14336+TCB 352）：任务存活期与堆 malloc 净零，非任务态各水位门
 * 恒 -14.3K（Cast 重门 36K/wheel 8K/wifiBegin 25K 等充裕，清单见 §7.13.7） */
static StackType_t s_taskStack[NET_TASK_STACK] __attribute__((aligned(16)));
static TaskHandle_t s_taskHandle = NULL; /* 静态创建必须给句柄缓冲；删除后置 NULL 防悬空误查 */
static volatile bool s_taskExited = false; /* 任务尾置位（阻塞自停前）；creator 同步删后清 */
static SemaphoreHandle_t s_exitSem = NULL; /* 永不 give：任务尾阻塞点（eBlocked 供外部 vTaskDelete 同步收账） */
static StaticTask_t s_taskTCB; /* 码审 P2：置于栈数组声明之后（高地址；溢出 canary 已开） */
static uint8_t s_wifiIdx = 0; /* WiFi 候选凭证序号（NVS 记忆上次成功） */
static bool s_paused = false;          /* 暂停态（单击切换） */
static uint32_t s_brEma = 0;           /* 码率 EMA（bps；ADTS 逐帧值抖动，平滑后显示） */
/* 实时 L/R 电平（PCM 回调计算，原子读写；0~100 平方根感知映射 + 快攻慢放） */
static std::atomic<uint16_t> s_lvlL{0};
static std::atomic<uint16_t> s_lvlR{0};
/* PCM 断流探测（方案附录 D.2 第一步，零行为变更纯遥测）：回调记时间戳；
 * >80ms 判断流（I2S DMA 深 46ms，可闻卡顿 80~200ms，300ms 窗会全漏——互审 P1）；
 * 开播窗由 armed 基线排除（doPlay 复位，首个 PCM 回调再武装），否则每次切台污染一次 */
static std::atomic<uint32_t> s_lastPcmMs{0};
static std::atomic<bool> s_pcmArmed{false};
/* §7.19 验收基建：首帧 PCM 计数（会话级；解静音/交接验收判据） */
static std::atomic<uint32_t> s_firstPcmSeq{0};
static std::atomic<bool> s_pcmCounted{false};
static uint32_t s_pcmDrops = 0, s_pcmMaxGap = 0;     /* 断流计数/最大间隙（自上台累计） */
static uint32_t s_loopMaxGap = 0, s_loopCallMax = 0; /* 取流任务自身停顿/loop() 单次最大（遥测周期内） */
static uint32_t s_playMs = 0;          /* 当前台累计播放 ms（暂停不计） */
static uint32_t s_playLastMs = 0;      /* 播放时长累计基准 */
/* 播放请求槽（latest-wins；pack==0=无请求）：connecttohost 阻塞期间新请求不丢失，
 * 当前连接返回后下一圈立即执行最新请求（跨时间竞态根治）。
 * §7.9 刀C2（互审 P1-1）：ms+cat+idx 打包单 64 位原子——原 cat 与时间戳两次独立
 * store 与 NCMD_STOP 清槽交错可误清刚提交的本地播放意图（TOCTOU，命令消费延迟窗
 * 可达秒级：connecttohost 3~6s）；打包后单 store 不可分。STOP 清槽改条件式：
 * 仅当播放意图比停止意图旧（cast_play_survives_stop 有符号差防 49.7 天回绕） */
static std::atomic<uint64_t> s_playReqPack{0};
static std::atomic<uint32_t> s_stopWantMs{0}; /* 最近一次 netradio_cmd_stop 戳（清槽新旧判据；互审 P1-1） */
/* v2.16 后台播放（§18）：bg=离页保留播放/WiFi；stopWant=无损停止原子标志（命令满队丢包时主循环兜底收尾） */
static std::atomic<bool> s_bgPlay{false};
static std::atomic<bool> s_stopWant{false};
static bool s_bgPref = false; /* §30.2：后台偏好镜像（=NVS bg 键；UI 值列/PAGE_ENTER 恢复读它；失败终结/STOP 只清运行位不动它） */
static uint8_t s_specStyle = 0; /* 频谱风格镜像（=NVS specstyle 键；0=柱状 1=山脊线；频谱风格方案 §2.2） */
static uint8_t s_uiPref = 0; /* 界面偏好镜像（=NVS uipref 键；0=列表 1=播放页；界面与双击改绑方案 §2.2） */

/* ---- ext 外源会话（DLNA 推送；docs/DLNA音频渲染器方案.md §5.3）----
 * s_extMode=true 期间：wifiWant 持网、doPlay 走旁路槽、EOF/stall 不重连、
 * 让位判据（sessActive）覆盖。终态经 extStopFull 完整收尾并置 s_extEnd 门闩。
 * v3.0 WebDAV 立项（docs/WebDAV订阅播放方案.md §3.1-i）：终态按发起者分双槽
 * （DLNA/WEBDAV 各写各读，Dlna::tick 与 WebDav worker 互不抢消费）；s_extTag=
 * 当前（或最近）会话发起者，写点经它路由。 */
static std::atomic<bool> s_extMode{false};
/* 2.25.0 播客会话：普通台路径 + 文件语义（EOF=播完停止，不自动重播） */
static std::atomic<bool> s_podMode{false};
/* 2.26.39 播客连播（用户拍板方案 A：EOF→自动下一集，到尾停止）：
 * s_curPlayUrl=当前会话 URL 账（doPlay 受理段写，任务上下文）——EOF 事件自带
 * URL，与账比对可识别「旧流迟到 EOF」（WebDAV 2.3.6 真机实锤同款：换集瞬间
 * 旧流 EOF 迟到新曲起播后上报，不比对会把新会话误判播完→连播跳集）。
 * 513B 静态 BSS（<16KB 限制内）；非播客会话也写（无害，podMode 分支才读） */
static char s_curPlayUrl[513];
static std::atomic<int> s_extEnd[2]{(int)EXT_END_NONE, (int)EXT_END_NONE};
static std::atomic<uint8_t> s_extTag{(uint8_t)NET_EXT_TAG_DLNA}; /* 会话归属（PLAY_EXT 入参落位，会话期稳定） */
uint32_t s_lastCtorTryMs = 0; /* §7.8 刀3：Audio 构造重试节流锚（ensureAudio 用；PLAY_EXT 受理复位） */
/* 终态全收退栈请求（§7.5）：置位=ext 会话已终结、音频已卸载、任务待退；清零=已退
 * 或新会话再入撤销。ext_enter/page_enter 建任务前等本位清零（防双任务双循环） */
static std::atomic<bool> s_taskExitReq{false};
static volatile bool s_parkBypass = false; /* 窗口停车旁路（页面活跃门；netradio_park_for_window 置/清） */
/* 收集请求（互审三轮 P0-A）：extStopFull 会从 onAudioEvent（Audio::loop 成员栈内）
 * 进入——该栈内 delete=this UAF，只置位；netRadioTask 在 s_audio->loop() 返回后的
 * 循环点消费执行 */
static std::atomic<bool> s_collectReq{false};
/* ext 会话意图位（互审三轮 P1-B）：EXT_ENTER 不置 s_extMode（防 evt_eof/页进入误判
 * ext），退位判定改看本位——EXT_ENTER 置位、PLAY_EXT/STOP 清除、5s 超时回收 */
static std::atomic<bool> s_extIntent{false};
static std::atomic<uint32_t> s_extIntentMs{0};
/* ext 持有位（§10 真机根修）：ext_enter 的唯一调用方=定阅播放页（浏览期持网数分钟，
 * 远超 extIntent 5s 窗）——页面在场期间任务主循环离页兜底不得收它的 WiFi。
 * 只由 ext_enter/ext_leave 置清（页面存活域，不随 STOP/终态清） */
static std::atomic<bool> s_extHold{false};
/* URL/标题旁路槽（latest-wins）：写者=Dlna 协议任务，读者=本任务 doPlay；
 * 跨任务堆外固定缓冲 + s_statusMutex 拷贝（互审 P1-1：不用堆指针防 UAF）。
 * 513B=DLNA URI 上限 512+NUL（CFG_URL_MAX=160 是目录表上限，ext 不受它约束）。
 * 内存批 1 B5：四槽 BSS→PSRAM 堆（netRadioTask 入口 calloc 一次性常驻；具名常量
 * 容量替代 sizeof——互审 B-P1-1；分配失败=槽禁用（cmdPlayExt 拒收+读侧跳过），
 * 禁 NULL 解引用——互审 B-P1-4）。 */
#define EXT_REQ_URL_CAP 513
#define EXT_REQ_TITLE_CAP 48
#define EXT_ID3_CAP 64
static char *s_extReqUrl = NULL;
static char *s_extReqTitle = NULL;
/* v3.1：ext Basic 凭据（模块级存续——任务退栈/重建不丢；WebDAV 用，DLNA 不写=空） */
static char s_extAuthUser[48] = {0};
static char s_extAuthPwd[48] = {0};
static bool s_extArmed = false;   /* doPlay 连接成功置位（decode-fail 探针武装） */
static uint32_t s_extSilentMs = 0; /* 探针静默起点 */
static uint32_t s_extNoPcmMs = 0;  /* 无 PCM 保持窗锚（2.23.141：加密内容判死） */
static uint32_t s_extDurLast = 0;  /* 已写入快照的时长（去重写） */
static uint32_t s_status_fileDur_cached = 0xFFFFFFFFu; /* 通用文件时长去重缓存（RC 进度条） */
static bool s_status_fileSeek_cached = false;          /* 通用文件可 seek 去重缓存 */
/* §7.9 刀D：ext seek latest-wins 槽（NET_SEEK_NONE=无；DLNA REL_TIME 拖动连发只执行
 * 最后一次）+任务侧采样可 seek 位（时长>0 且 Audio::seekSupported；SOAP 门 710 判据） */
#define NET_SEEK_NONE 0xFFFFFFFFu
static std::atomic<uint32_t> s_seekReqSec{NET_SEEK_NONE};
static std::atomic<bool> s_extSeekable{false};
/* ext 会话 ID3 元数据（2.23.147）：evt_id3data 解出（推流内嵌标签），播放页显示源。
 * 控制点（QQ音乐/网易云）DC:title 只给 CDN 文件名=同名 bug 的根治数据源 */
static char *s_extId3Title = NULL;   /* 同 B5：PSRAM 堆（任务入口 calloc） */
static char *s_extId3Artist = NULL;
static char *s_extId3Album = NULL;
/* B5：PSRAM 优先 calloc（两级分配；全败返 NULL=调用方禁用该槽） */
static char *psCallocSafe(size_t n)
{
    char *p = (char *)heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM);
    if (p)
        return p;
    return (char *)calloc(1, n);
}
/* B5：ID3 三槽安全清零（calloc 全败时为 NULL，禁解引用） */
static inline void extId3ClearAll(void)
{
    if (s_extId3Title)
        s_extId3Title[0] = 0;
    if (s_extId3Artist)
        s_extId3Artist[0] = 0;
    if (s_extId3Album)
        s_extId3Album[0] = 0;
}
/* 会话活跃判据（互审 P0-3）：页活动/后台/ext 任一=有人要听。
 * 全仓让位/兜底判据统一走本函数，禁再散写三元组合（grep s_pageActive 复核纪律） */
static bool sessActive(void)
{
    return s_pageActive.load() || s_bgPlay.load() || s_extMode.load();
}

/* ---- 断流自愈加固（docs/网络收音机断流自愈加固方案.md §2.3/§2.4/§2.5）---- */
static std::atomic<bool> s_reconnFlag{false}; /* 重连窗标志（netlogo 静默窗判据；看门狗置位/播放态清位） */
static bool s_stallStop = false;              /* 停播位（退避终态；用户选台/切源/进页清） */
static uint32_t s_wdMs[3] = {0, 0, 0};        /* 看门狗触发时戳环（90s 内 ≥3 次→停播位） */
static int s_wdN = 0;
static uint32_t s_recnLib = 0, s_recnWd = 0;  /* 分源重连计数（遥测） */
static int s_gateSkipN = 0;                   /* 水位门连续跳过计数（≥5→停播位） */
/* D.3 解码停摆专账（docs/网收可视化音量无关与解码停摆看门狗误杀修复方案.md §7.2，
 * 互审 P0-3：D.1 的 s_wdN 随连接成功清零+窗口槽未写先读=双重失效死账，D.3 不复用） */
static uint32_t s_d3Ms[3] = {0, 0, 0};        /* D.3 停摆重连时戳环（90s 内 ≥3 次→停播位） */
static int s_d3N = 0;
/* 失武装锚点（互审 P1-3）：s_pcmArmed 置 false 的时刻（doPlay/暂停恢复各记）——
 * 未武装分支的停摆判据用「距锚点 8s」而非 s_playMs（后者不随恢复复位，
 * 恢复瞬间 armed=false+bf>150K 会误杀，正是 :1555 注释防的形态） */
static uint32_t s_noPcmAnchorMs = 0;
static uint32_t s_feBfBase = 0; /* 未武装窗 bf 进展基线（锚置位采样）：慢线路境外源
                                 * （RTT 343ms/丢包 66%）起播 TLS 握手 2.9s+moov 慢拉
                                 * 远超 8s 固定窗——bf 有净增长=数据在来不判死，
                                 * bf 停涨 8s 才判死（2026-11-15 用户慢源 E24 起播
                                 * 误杀实锤；基线三处锚点同步采样） */




/* ===== 任务私有 ===== */
static Audio *s_audio = NULL;
static std::atomic<bool> s_audioUnloading{false}; /* 卸载进行中（频谱/水位读侧取零值路径，互审 P0-1 读窗） */
static bool s_wifiWant = false;     /* 会话内需要 WiFi */
static WifiKeep s_wifiKeep = {false, 0}; /* §17.15 延时关网锚（判定核在 WifiCloseDelay.h） */

/* §7.30 BUG-3：保窗挂 modem sleep 的低水位门——modem sleep 每次进/出走一对
 * phy 重初始化（IDF 拆建 PLL 跟踪定时器），堆未稳（largest<8K）时唤醒路径
 * phy_track_pll_init 的 esp_timer_create NO_MEM → ESP_ERROR_CHECK abort
 * （bootcnt 497 实锤：音频拆除未完 setSleep(true) 后 350ms 即崩）。不足则保
 * 持 awake（无 phy 进出循环；窗到期 WIFI_OFF 全断不受影响；push 启用态另有
 * CastSvc 每拍强制 awake 兜底）。有意降级：低水位窗内功耗升、可接受。 */
static void wifiKeepSleepArm(void)
{
    /* RC 远程在持不挂 modem sleep（2026-11-15 加载慢根修）：DTIM 省电节奏把
     * RC 响应拖到秒级，网页点台/列表全被拖死（全网同症，标准修法保持 awake）。 */
    if (wifiHoldRcActive())
    {
        LOG_PRINTF("[netradio] keep-window sleep skipped: RC hold\n");
        return;
    }
    uint32_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    if (largest >= 8192)
        WiFi.setSleep(true);
    else
        LOG_PRINTF("[netradio] keep-window sleep skipped: largest=%u\n", (unsigned)largest);
}

static int16_t s_curCat = -1; /* 当前分类 idx（可为 QTFM 虚拟分类段 120..151，int16 域，方案 §3.2 v2） */
static int s_curIdx = -1;     /* 分类内台 idx */
static uint8_t s_src = NSRC_RADIO; /* 播放源（NVS "src"；快照经 s_status.src，方案 §5） */
static bool s_tzKicked = false;     /* 会话 SNTP 非阻塞触发标志（PAGE_ENTER 清零，方案 §4） */
/* 六修 §2.A T3：升 atomic——写者三方（音频任务 evt_eof/stall、本任务、UI 任务
 * cmd_play/cmd_stop_stream），对齐 s_stopWant 既有跨任务旗标口径 */
static std::atomic<bool> s_pendingPlay{false}; /* WiFi 连上/恢复后要播 */
/* §7.15 切源恢复：连接失败退避重播（用户报障 2026-10-22——DLNA 抢播后回网收页
 * 自动重播恰逢切源内存悬崖（int=1K，socket 105 实录），3 连败落 NP_IDLE+errInfo
 * 「网络错误」后无任何重试链=死态（stall 看门狗只管播放中断流，IDLE 不管）。
 * 页面活跃时挂退避锚，主循环到期重播（doPlay 起点自清 errInfo）；5 次封顶防
 * 悬崖期风暴，仍败维持 errInfo 由用户切台收口） */
static volatile uint32_t s_replayAtMs = 0; /* 退避重播到期锚（0=无在途） */
static uint8_t s_replayN = 0;              /* 连败轮次（成功播起即清；PAGE_ENTER 也清=每次新跳转重置预算） */
static uint32_t s_ppStuckMs = 0;           /* §7.17 装载门卡死计时（pendingPlay 60s 无法装载→受控重启） */

/* ===== 附录 F：PCM5102 电源会话化（IO14=PIN_PCM5102_EN 电源控制使能） =====
 * 拉高=doPlay 连接起点（先于 amp_hold 请求）；拉低=全部停播终态/收尾链（无条件）。
 * 电平镜像去重：翻转才写+才打日志（挂点存在重复调用场景，日志对账干净）。
 * **2.23.83 上电延时（用户拍板）**：IO14 经外部电路控制 PCM5102 电源轨——
 * 低→高翻转后 vTaskDelay(100ms) 等芯片上电稳定再继续（起播/开功放）；已高
 * （幂等跳过）不延时；拉低不延时。上下文=netradio 任务，vTaskDelay 安全。 */
static int8_t s_dacLvl = 0;
/* 2.23.121：DAC 电源占用旗（AirPlay 仲裁持有期间=1；amp_hold 同款全局语义）。
 * 网收各停播终态的 netDacPower(false) 被门控——防异步停播链在 AirPlay 仲裁
 * 拉高 IO14 之后数十毫秒再拉低（DAC 断电=AirPlay 有数据无声音，120 真机实锤）。
 * volatile uint8 跨任务单字节原子；归还走 netradio_dac_release() 统一清旗。 */
volatile uint8_t g_dacHold = 0;
static void netDacPower(bool on)
{
    if (!on && g_dacHold) return; /* 持有期间禁止拉低（见上） */
    int8_t v = on ? 1 : 0;
    if (v == s_dacLvl) return;
    /* v10.1（双模型互审 P0-3）：IO14 翻转前功放必关——IO14=5102 电源+（部分机型）
     * 音源切换，其翻转是音频事件（上电/切源瞬态直通功放）。本守卫覆盖一切调用者
     * （doPlay/PAGE_LEAVE 迟到链/STOP/give-up/stall-stop/AirPlay 仲裁）：
     * IO10 还开着→请求交还并读回确认（≤300ms）；超时**不翻 IO14**（宁可不播不爆） */
    if (radio_amp_is_on()) /* radio_amp_is_on 而非 digitalRead：脉冲期 5μs 低不得误判（互审 P1-3） */
    {
        radio_cmd_amp_hold(false);
        uint32_t t0 = millis();
        while (radio_amp_is_on() && millis() - t0 < 300)
            vTaskDelay(pdMS_TO_TICKS(5));
        if (radio_amp_is_on())
        {
            LOG_PRINTF("[netradio] dac power=%d DEFER (amp still on)\n", (int)v);
            return; /* 不翻：s_dacLvl 未变，下次调用重试 */
        }
    }
    s_dacLvl = v;
    digitalWrite(PIN_PCM5102_EN, v);
    LOG_PRINTF("[netradio] dac power=%d\n", (int)v);
    if (on)
        vTaskDelay(pdMS_TO_TICKS(100)); /* 上电稳定窗（低→高翻转后） */
}

/* 2.23.121：AirPlay 仲裁的 DAC 占用/归还入口（AirPlayUI apArbitrate 调用）。
 * acquire=置旗+上电（镜像去重：已高则幂等跳过、低→高自带 100ms 稳定窗）；
 * release=清旗+拉低（此后网收完全接管，时序与无 AirPlay 一致）。 */
void netradio_dac_acquire(void)
{
    g_dacHold = 1;
    netDacPower(true);
}
void netradio_dac_release(void)
{
    g_dacHold = 0;
    netDacPower(false);
}

/* ===== IO3 硬件静音窗（2026-10-14 暂停静音方案，互审 PASS-WITH-NITS 五必改吸收版） =====
 * PIN_SYS_MUTE（高=静音/低=出声，共享功放静音线）暂停状态窗：前台暂停全程
 * HIGH 罩住 pauseResume 清缓冲 click 与后续 I2S 欠载循环噪声；恢复=先播后放
 * （用户拍板反序：恢复瞬间 DMA 欠载，先解除静音反而放走突变），过渡期按
 * 「首 PCM 到达+ε」精准释放、1.5s 锚点强制兜底。与 Radio 侧 extMute（846f576）
 * 两套账互不知晓、电平自洽——Radio 写点全是 HIGH→LOW 破窗方向（响铃复电收口等），
 * hold 无条件 assert 电平即为此自愈（账 true 物理被写 LOW 后下一拍恢复）；本侧
 * 是唯一「持久 HIGH」来源，出口=恢复过渡到期/PAGE_LEAVE/STOP/doPlay 失败/一致性
 * 守卫，守卫兜一切漏枚举（收音机接管/闹钟/未来新出口）。已知残留（注释级，接受）：
 * 过渡挂着时切页=守卫停摆窗被 Radio 收口收回，后果一声 click，链路最终收敛。
 * 全部写点在 netradio 任务上下文（PCM 锚除外，atomic）；sim 不编本文件（radio_stub
 * 全桩），深睡链零改动（屏障走 STOP 已撤窗，enterDeepSleep 拉高幂等，重启清零） */
static bool s_hwMute = false;              /* IO3 电平账 */
static bool s_stallMuted = false;          /* 断供静音闸在挂（2026-11-05；仅 netradio 任务读写） */
static uint32_t s_hwMuteRelMs = 0;         /* 恢复过渡起点（0=无过渡；仅 netradio 任务读写） */
static std::atomic<uint32_t> s_hwMutePcmMs{0}; /* 过渡期首个 PCM 到达（PCM 回调任务写） */
static const uint32_t NET_HW_MUTE_PCM_EPS_MS = 30;  /* 首 PCM 后余量（DMA 预填充期） */
static const uint32_t NET_HW_MUTE_REL_MAX_MS = 1500; /* 锚点强制释放上限（防过渡挂死） */
/* 断供静音阈值（2026-11-05 用户报「播放中但只有噪声」）：I2S DMA 深度仅 46ms
 * （音频交付粒度 vs DMA 深度实测），断供即刻 DMA 循环重放旧描述符=刺耳噪声而非
 * 静音，直到 D.1 的 2s 重连。阈值 200ms=深度 4 倍余量（容忍解码抖动误闸） */
static const uint32_t NET_STALL_MUTE_MS = 200;

static void netMuteChainDump(const char *ctx); /* 前置（实现需 s_stopIdle，见 :430 区） */

static void netHwMuteHold(const char *tag)
{
    if (strcmp(tag, "stall") != 0)
        s_stallMuted = false; /* 他路静音（暂停/停播/受理）接管=断供闸让位 */
    digitalWrite(PIN_SYS_MUTE, HIGH); /* 无条件 assert（治他方写 LOW 后账-物理失配） */
    if (!s_hwMute)
    {
        s_hwMute = true;
        LOG_PRINTF("[netradio] hwMute on %s\n", tag);
    }
    netMuteChainDump(tag); /* 2.26.14 静音链取证：每次过渡全链快照（翻台无声案） */
}

static void netHwMuteRelease(const char *tag)
{
    /* 戳清零收口在本函数（互审必改 2：任何释放路径统一清，防过渡挂死抑制守卫）；
     * 在账判定之前——账已 false 的迟到释放也要清干净 */
    s_hwMuteRelMs = 0;
    s_hwMutePcmMs.store(0);
    if (!s_hwMute) return;
    s_hwMute = false;
    /* IO3 拉低统一谓词（音频推送终极形态方案 §6.1；互审 P2：内部窗||cast 窗取或）——
     * 任一静音窗在挂都不拉低，本侧 release 只清自己的账 */
    if (!radio_extmute_mute_held())
        digitalWrite(PIN_SYS_MUTE, LOW);
    LOG_PRINTF("[netradio] hwMute off %s\n", tag);
    netMuteChainDump(tag); /* 2.26.14 静音链取证 */
}

/* ===== 停播静息静音（2026-11-04 用户需求：网收不在播放就要静音）=====
 * 场景：水位门停播/STOP/STOP_STREAM/give-up 等停播终态时用户还在页上（页活跃）——
 * 原链反而撤 IO3 窗+IO14 断电（5102 断电输出悬空拾取数字噪声）+功放页活跃守卫
 * 不许关=噪声直通（用户报"内存不足爆大量噪声"实锤）。本函数在停播终态的
 * netDacPower(false) 之前调用：会话在场（页活跃/ext/bg）→ 无缝保持 IO3 静音窗
 * （s_stopIdle=守卫豁免旗），直到下次起播（doPlay 过渡链释放）或离页（PAGE_LEAVE
 * 收口）才撤——"不在播放=静音"字面实现 */
static bool s_stopIdle = false;
static void netStopIdleMuteHold(void)
{
    /* v8（2026-11-04 用户定案：IO3 必须跟功放开关走）——IO3 拉高前先关功放并读回
     * 确认实际电平变低，IO3 边沿咔哒被物理隔绝；随后调用方的 netDacPower(false)
     * 断电噪声也被关功放隔绝。只按页活跃单判据（bg/extMode 采样会残留：bg 停播后
     * 页早已离开、extStopFull 随后清 extMode——两者都无收口者，窗会挂死）；
     * 500ms 功放维持重发块由 !s_stopIdle 抑制（静息态不再开功放） */
    if (s_pageActive.load())
    {
        s_stopIdle = true;
        /* v9.1（2026-11-05）：Audio 软静音先行——网收域的"芯片静音等价物"（x3 实验：
         * 数字静音翻转无声学边沿）。先压住 PCM 路径，后续 IO10 关闭/IO3 拉高时输入
         * 已静=全部边沿无声。对象停播后即被收集销毁，mute 态无残留 */
        if (s_audio) s_audio->setMute(true);
        if (!cast_arb_active()) /* §13.8：推送会话在持不得交还功放闸（AirPlay 抢占场景；
                                 * IO3 有 castMute 窗罩=HIGH 幂等无咔哒） */
        {
            radio_cmd_amp_hold(false); /* 交还功放闸（投递；radioTask 消费拉低 IO10） */
            uint32_t t0 = millis();
            while (radio_amp_is_on() && millis() - t0 < 300) /* 读回验证经 API：脉冲期不误判（P1-3） */
                vTaskDelay(pdMS_TO_TICKS(5)); /* 读回验证：等 IO10 实际关断（竞态超时则 IO3 照挂） */
        }
        netHwMuteHold("stop-idle"); /* IO3 拉高——功放已关=边沿咔哒被隔绝 */
    }
    else
    {
        s_stopIdle = false;
        netHwMuteRelease("stop-idle"); /* 页外：撤窗（原终态语义） */
    }
}

/* 2.26.14 静音链全量取证（翻台无声案，用户复现「翻台/换分类后不出声、退页恢复」）：
 * 一行打出五层静音账+物理电平对照——软账 hwMute / IO3 实测电平 / 断供闸 stallMuted /
 * 停播静息 stopIdle / Audio 库软静音 getMute（NetRadio.cpp 唯一 setMute(true) 在
 * netStopIdleMuteHold，若对象经 collectExtTerminal !gone 回挂复用则残留）/ 功放 /
 * DAC（账+hold 旗）/ 解码运行+PCM 武装。任何一位与「应出声」矛盾即悬挂态实锤。
 * sim 不编本文件（radio_stub 全桩），仅真机诊断路径 */
static void netMuteChainDump(const char *ctx)
{
    bool run = s_audio && s_audio->isRunning();
    LOG_PRINTF("[mute] %s hw=%d io3=%d stall=%d idle=%d soft=%d amp=%d dac=%d(hold%u) run=%d armed=%d pause=%d page=%d relMs=%u\n",
                  ctx,
                  (int)s_hwMute, (int)digitalRead(PIN_SYS_MUTE),
                  (int)s_stallMuted, (int)s_stopIdle,
                  s_audio ? (int)s_audio->getMute() : -1,
                  (int)radio_amp_is_on(),
                  (int)s_dacLvl, (unsigned)g_dacHold,
                  (int)run, (int)s_pcmArmed.load(),
                  (int)s_paused, (int)s_pageActive.load(),
                  (unsigned)s_hwMuteRelMs);
}
void netradio_debug_mute_dump(void) { netMuteChainDump("req"); } /* '~m' 串口钩子入口 */

static bool s_connectedOnce = false;
static bool s_wifiGaveUp = false; /* give-up 后停摆（2026-11-02：原实现 rc 越界后每循环
                                     +1，255 回绕又复活 → 永不真正放弃） */
static uint32_t s_wifiStartMs = 0;
static uint32_t s_nextRetryMs = 0;
static uint32_t s_lastHeapMs = 0;
static Preferences s_prefs;

/* ===== 运行时目录缓存（ConfigStore 后端；门户方案 §4）=====
 * 仅缓存索引 + 当前类"名称/id/status"（≤128×53B≈6.8KB 固定）；URL 不缓存，
 * 播放按 id 经 ConfigStore 流式现读（分页 20 台/次，峰值 <4KB）。
 * 批3-A #1：六散数组 BSS→PSRAM 单块（struct RcCache；netradio_init 一次性 calloc 常驻，
 * s_rcMu 锁内访问——互审核验全读写点均在锁内；行宽具名常量防扁指针 sizeof 退化，互审
 * P1-5；分配失败 rcReload*Locked 首行判空防 NULL 写=订阅/本地目录不可用，QTFM 可用，互审 P1-3）。 */
struct RcCache
{
    uint16_t catId[CFG_CAT_MAX];
    char catName[CFG_CAT_MAX][CFG_NAME_MAX + 1];
    int count[CFG_CAT_MAX];
    char names[CFG_STN_MAX][CFG_NAME_MAX + 1];
    uint8_t status[CFG_STN_MAX]; /* 注：当前唯一写点在 reload（保留待用，互审 P2-3） */
    uint16_t stnId[CFG_STN_MAX];
};
static RcCache *s_rc = NULL;
static bool s_rcValid = false;
static ConfigVersion s_rcVer = {};
static int s_rcN = 0;
static int s_rcNamesCat = -1;   /* 名称缓存对应的类（类内序） */
static int s_rcNameN = 0;
static uint16_t s_curCatId = 0, s_curStnId = 0; /* NVS ver3 稳定 id */

/* 目录缓存互斥锁（v3.1 加固）：rcTick/访问器在 netRadioTask 与 LVGL 线程并发进入，
 * 无锁双线程重建同一份 static 缓存是数据竞争（真机"进页死机"嫌疑之一）。
 * 持锁期间会做 ConfigStore 读盘（内部另有自己的锁，无嵌套无死锁）。 */
static SemaphoreHandle_t s_rcMu = NULL;
static void rcLock(void)
{
    if (s_rcMu) xSemaphoreTake(s_rcMu, portMAX_DELAY);
}
static void rcUnlock(void)
{
    if (s_rcMu) xSemaphoreGive(s_rcMu);
}

static bool rcCatIsQtfm(int cat) { return netSrcIsQtfmCat(cat); }
static bool rcCatIsPod(int cat) { return netSrcIsPodCat(cat); }
static bool rcCatOk(int cat) { return rcCatIsQtfm(cat) || rcCatIsPod(cat) || (cat >= 0 && cat < s_rcN); }

static int rcCount(int cat)
{
    if (rcCatIsQtfm(cat)) /* QTFM 虚拟分类段：查分类表台数（方案 §3.2 v2） */
    {
        int i = cat - (int)NRC_QTFM_CAT;
        return (i >= 0 && i < QTFM_CAT_N) ? (int)QTFM_CATS[i].cnt : 0;
    }
    if (rcCatIsPod(cat)) /* 播客虚拟分类段：PodSub 节目数 */
    {
        int i = cat - (int)NRC_POD_CAT;
        return (i >= 0 && i < NRC_POD_FEED_MAX) ? podsub_feed_ep_count(i) : 0;
    }
    return (cat >= 0 && cat < s_rcN) ? s_rc->count[cat] : 0;
}

/* 以下三个函数均为"锁内"实现（调用方必须已持 s_rcMu） */
static void rcReloadIndexLocked(void)
{
    if (!s_rc)
    {
        /* 批3-A #1（互审 P1-3）：分配失败=订阅/本地目录不可用（QTFM 虚拟类不受影响）；
         * 置 s_rcN=0 保持全部读点短路，防 NULL 写 */
        s_rcN = 0;
        s_rcValid = false;
        return;
    }
    NetCatEntry e[CFG_CAT_MAX];
    int n = 0;
    ConfigVersion v = {};
    if (!configGetNetIndex(e, &n, &v))
    {
        LOG_PRINTLN("[netradio] rcReloadIndex: configGetNetIndex fail");
        return;
    }
    s_rcN = n;
    for (int i = 0; i < n; i++)
    {
        s_rc->catId[i] = e[i].id;
        snprintf(s_rc->catName[i], sizeof(s_rc->catName[i]), "%s", e[i].name);
        s_rc->count[i] = e[i].count;
    }
    s_rcVer = v;
    s_rcValid = true;
    s_rcNamesCat = -1; /* 名称缓存失效 */
    LOG_PRINTF("[netradio] rcReloadIndex: cats=%d ver=%u/%u\n", n, (unsigned)v.epoch, (unsigned)v.gen);
}

static uint32_t s_rcNameTryMs = 0; /* 0 行装载限频锚（2.26.16；0=从未装载） */
static void rcReloadNamesLocked(int cat)
{
    /* 2.26.16 0 行装载限频：上次装载得 0 行（账未挂戳）且 1s 内——直接返回，
     * 消费点回退 rcCount；防真 0 台分类每渲染帧重复扫文件 */
    if (s_rcNameN == 0 && s_rcNamesCat == -1 && s_rcNameTryMs != 0 &&
        (uint32_t)(millis() - s_rcNameTryMs) < 1000)
        return;
    s_rcNameN = 0;
    s_rcNamesCat = -1;
    if (!s_rc || cat < 0 || cat >= s_rcN)
        return;
    /* 分页读缓冲放堆不放栈：20 台 ×~212B ≈ 4.2KB，LVGL 线程 loopTask 栈仅 8KB，
     * 栈上摆这个数组再叠 LVGL 深调用链是溢出隐患（v3.1 加固） */
    NetStationRec *st = (NetStationRec *)malloc(20 * sizeof(NetStationRec));
    if (!st)
    {
        LOG_PRINTLN("[netradio] rcReloadNames: page malloc fail（名称降级为空）");
        return;
    }
    int got = 0, page = 0;
    do
    {
        if (!configGetNetStationPage(s_rc->catId[cat], page * 20, st, 20, &got))
            break;
        for (int i = 0; i < got && s_rcNameN < CFG_STN_MAX; i++)
        {
            s_rc->stnId[s_rcNameN] = st[i].id;
            s_rc->status[s_rcNameN] = st[i].status;
            snprintf(s_rc->names[s_rcNameN], sizeof(s_rc->names[0]), "%s", st[i].name);
            s_rcNameN++;
        }
        page++;
    } while (got == 20);
    free(st);
    /* 2.26.16 根修（用户实锤「港湾分类 26 台列表页显示 0」）：仅非 0 行挂分类戳。
     * 读得 0 条而台账 rcCount>0=ConfigStore 实读可疑（文件瞬时态/扫描边界）——
     * 旧代码无条件挂戳会让 station_count（cat==s_rcNamesCat 分支）恒信 0，三方账
     * 分裂（弹层/RC 走 rcCount=26，列表页走名称账=0）；不挂戳 → station_count
     * 回退 rcCount 真值，station_name/rcCurUrl 各消费点下次查询自动重装载（渲染
     * 帧天然重试，限频锚压到 1s 一次）。真 0 台分类不受影响：rcCount=0 回退等价。
     * 不用版本差强制重建——可疑 0 时 gen++ 会造成锁内每秒全量重建死循环。 */
    if (s_rcNameN > 0)
        s_rcNamesCat = cat;
    s_rcNameTryMs = millis(); /* 无论成败记锚：0 行装载 1s 内不重复扫文件 */
    LOG_PRINTF("[netradio] rcReloadNames: cat=%d names=%d%s\n", cat, s_rcNameN,
                  (s_rcNameN == 0 && rcCount(cat) > 0) ? " SUSPECT(rcCount>0,unpinned)" : "");
}

/* 任务循环调用：版本比对自动失效（门户修改 gen 变化 → 下一 tick 重建） */
static int n0_aux = 0; /* ver2→3 迁移首台探测辅助 */

static void rcTickLocked(void)
{
    ConfigVersion v = configNetVersion();
    if (!s_rcValid || v.epoch != s_rcVer.epoch || v.gen != s_rcVer.gen)
    {
        rcReloadIndexLocked();
        s_rcNameTryMs = 0; /* 2.26.16：目录换版=数据真变，重装载不受 0 行限频锚拦 */
        if (!rcCatOk(s_curCat)) /* 真实类消失才重置；QTFM 虚拟类保留（方案 §3.3 #4） */
            s_curCat = 0;
        rcReloadNamesLocked(s_curCat);
        if (s_curIdx >= rcCount(s_curCat))
            s_curIdx = 0;
        /* ver2 索引 → ver3 稳定 id（一次性迁移：按当时位置映射） */
        if (s_curCatId == 0 && s_curCat < s_rcN)
        {
            s_curCatId = s_rc->catId[s_curCat];
            NetStationRec r0;
            if (s_curStnId == 0 && configGetNetStationPage(s_curCatId, 0, &r0, 1, &n0_aux) && n0_aux > 0)
                s_curStnId = r0.id;
            s_prefs.putUChar("ver", 3);
            s_prefs.putUShort("catId", s_curCatId);
            s_prefs.putUShort("stnId", s_curStnId);
            LOG_PRINTF("[netradio] ver3 迁移: catId=%u stnId=%u\n", s_curCatId, s_curStnId);
        }
    }
}
static void rcTick(void)
{
    if (!s_rcMu) return; /* init 未跑（防御：访问器可能先于任务存在） */
    rcLock();
    rcTickLocked();
    rcUnlock();
}
void netradio_catalog_reload(void) { rcTick(); } /* 版本比对自动失效；钩子保留（门户调用语义显式化） */
/* 播放用 URL 现读（按稳定 id；拷贝到调用方缓冲，播放器不持目录指针）。
 * v3.1 守卫：名称/id 缓存必须属当前分类且 idx 在界内——否则旧实现可能拿别的
 * 分类的 id 表索引出错误 id（表现为 "url read fail" 或播错台）。 */
static bool rcCurUrl(char *out, size_t cap)
{
    /* §7.16/#4 v3 RAM 缓存优先：悬崖底（int<8K）ConfigStore 目录文件的 fopen 走
     * __sfp 新 FILE 槽→锁 malloc OOM→abort（stress 三轮实锤，FILE 槽 per-REENT
     * 预初始化也防不住高水位）。上次台重复播放（回页自愈/退避重播=本刀主战场）
     * 命中缓存零文件读；换台/目录翻版才走现读并回填缓存。
     * 内存批 1 B5：缓存 BSS→PSRAM 堆（任务入口一次 calloc；NULL=禁缓存直读，
     * 功能降级不拒播——互审 B-P1-4）。 */
    static char *s_urlCache = NULL; /* 首调懒分配（rcCurUrl 恒任务上下文） */
    if (!s_urlCache)
        s_urlCache = psCallocSafe(768);
    static int16_t s_urlCacheCat = -1;
    static int16_t s_urlCacheIdx = -1;
    static ConfigVersion s_urlCacheVer = {};
    /* QTFM 虚拟分类段：URL 模板现场拼（分类表偏移+台 idx；签名在 doPlay 钩子，方案 §3.3 #7） */
    if (rcCatIsQtfm(s_curCat))
    {
        int ci = s_curCat - (int)NRC_QTFM_CAT;
        if (ci < 0 || ci >= QTFM_CAT_N || s_curIdx < 0 || s_curIdx >= (int)QTFM_CATS[ci].cnt)
            return false;
        snprintf(out, cap, QTFM_URL_TPL, QTFM_STATIONS[QTFM_CATS[ci].off + s_curIdx].cid);
        return out[0] != 0;
    }
    /* 播客虚拟分类段：PodSub 文件按 idx 现读（不走 ConfigStore URL 缓存） */
    if (rcCatIsPod(s_curCat))
    {
        int fi = s_curCat - (int)NRC_POD_CAT;
        return podsub_ep_url(fi, s_curIdx, out, cap);
    }
    if (s_urlCache && s_urlCache[0] && s_urlCacheCat == s_curCat && s_urlCacheIdx == s_curIdx &&
        s_urlCacheVer.epoch == s_rcVer.epoch && s_urlCacheVer.gen == s_rcVer.gen)
    {
        snprintf(out, cap, "%s", s_urlCache);
        return true;
    }
    /* §7.16/#4 悬崖水位门（真机机制定案）：ESP-IDF newlib 移植的 __sfp 对**每次
     * fopen（含复用槽）都 malloc 新锁**（32 槽预建也防不住）——极限坑（largest
     * <200B）下 lock malloc OOM→abort→panic。**门值 1024B 纯极限线**：锁 76B+
     * FILE 槽 ~100B 有 5× 余量；v1 的 8K 是错值——网收播放态 largest 常态即
     * ~1.1K（gate 日志实证），8K 门把正常起播全挡死（all 4 FAIL 回归实录）。 */
    if (heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) < 1024)
    {
        LOG_PRINTLN("[netradio] rcCurUrl: low mem defer (no fopen at cliff)");
        return false;
    }
    NetStationRec rec;
    bool ok = false;
    rcLock();
    rcTickLocked();
    if (s_rcNamesCat != s_curCat)
        rcReloadNamesLocked(s_curCat);
    if (s_curCat >= 0 && s_curCat < s_rcN && s_curIdx >= 0 && s_curIdx < s_rcNameN)
        ok = configGetNetStationById(s_rc->catId[s_curCat], s_rc->stnId[s_curIdx], &rec);
    rcUnlock();
    if (!ok)
        return false;
    snprintf(out, cap, "%s", rec.url);
    if (out[0] && s_urlCache)
    {
        snprintf(s_urlCache, 768, "%s", rec.url);
        s_urlCacheCat = s_curCat;
        s_urlCacheIdx = s_curIdx;
        s_urlCacheVer = s_rcVer;
    }
    return out[0] != 0;
}

static bool s_prefsOpen = false;
static bool s_nvsDirty = false;
static uint32_t s_nvsDirtyAtMs = 0;

/* ===== 快照工具 ===== */
static void snapWifi(uint8_t ws)
{
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_status.wifiState = ws;
    xSemaphoreGive(s_statusMutex);
}
static void snapPlay(uint8_t ps)
{
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_status.playState = ps;
    xSemaphoreGive(s_statusMutex);
}
static void snapErr(const char *msg)
{
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    snprintf(s_status.errInfo, sizeof(s_status.errInfo), "%s", msg ? msg : "");
    xSemaphoreGive(s_statusMutex);
}

/* ICY/ID3 动态文本清洗（播放页 v2.4）：保留 ASCII 与合法 UTF-8 多字节序列
 * （中文节目名在 font_cn_14 子集内正常显示；子集外字符显示方块，可经
 * gen_fonts CHARS 增补）；仅控制字符→空格、非法序列折叠 '?'。
 * 旧版 asciiFold 把一切多字节折叠 '?' → 中文节目名全变 ????（用户反馈根因） */
static void textSanitize(char *s)
{
    char *w = s;
    while (*s)
    {
        unsigned char c = (unsigned char)*s;
        if (c < 0x20) { s++; *w++ = ' '; continue; } /* 控制字符→空格 */
        if (c < 0x80) { *w++ = *s++; continue; }
        int n = (c >= 0xF0) ? 4 : (c >= 0xE0) ? 3 : 2;
        int ok = 1;
        for (int i = 1; i < n; i++)
            if (((unsigned char)s[i] & 0xC0) != 0x80) { ok = 0; break; }
        if (ok) { while (n--) *w++ = *s++; } /* 合法多字节原样保留 */
        else { s++; *w++ = '?'; }            /* 非法首字节/截断序列 */
    }
    *w = 0;
}

/* ===== NVS（namespace "netradio"；ver/音量/电台） ===== */
static void nvsLoad(void)
{
    s_prefsOpen = s_prefs.begin("netradio", false);
    if (s_prefsOpen)
    {
        uint8_t ver = s_prefs.getUChar("ver", 0);
        if (ver > 3) /* 未来版本：重置（当前最高 3） */
        {
            s_prefs.clear();
            ver = 0;
        }
        if (ver < 2) /* v0/v1：旧单表键失效 */
            s_prefs.clear();
        /* 音量真源=VolumeMap（netradio/vol 键退役不读，迁移在 volmap_init） */
        s_wifiIdx = s_prefs.getUChar("wifi", 0);
        if (s_wifiIdx >= wifiStoreCount()) s_wifiIdx = 0;
        s_curCat = (int16_t)s_prefs.getUChar("cat", 0); /* 虚拟段 151 仍在 u8 域 */
        s_curIdx = (int16_t)s_prefs.getUShort("stn0", 0); /* v2 台表扩到 291：u8→u16（旧 u8 值读回 0=回落首台，可接受） */
        uint8_t sv = s_prefs.getUChar("src", NSRC_RADIO); /* 播放源记忆（方案 §5） */
        s_src = netSrcValid(sv) ? sv : NSRC_RADIO;
        /* 2.25.0 源重命名迁移：旧 src=1（老订阅/RbSync）的类域是 ConfigStore 0..7
         * → 新 src=0（订阅），数据不动；播客类 160+ 不受影响。 */
        if (s_src == NSRC_PODCAST && s_curCat >= 0 && s_curCat < CFG_CAT_MAX) s_src = NSRC_RADIO;
        if (ver >= 3) /* v3：稳定 id（门户目录编辑后索引会漂移，以 id 为准） */
        {
            s_curCatId = s_prefs.getUShort("catId", 0);
            s_curStnId = s_prefs.getUShort("stnId", 0);
        }
        s_bgPref = s_prefs.getUChar("bg", 0) != 0; /* §30.2：后台偏好镜像（缺键=关） */
        s_specStyle = netradioSpecStyleSanitize((uint8_t)s_prefs.getUChar("specstyle", 0)); /* 频谱风格（非法归 0） */
        s_uiPref = netradioUiPrefSanitize((uint8_t)s_prefs.getUChar("uipref", 0)); /* 界面偏好（非法归 0=列表） */
        /* 位置越界最终防御在 rcTick 目录就绪后做（此处表还可能未加载） */
    }
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_status.volume = volmap_get_net(); /* 分源模式：取网收槽（统一模式=gvol，分源方案 §3.2） */
    s_status.muted = false;
    s_status.src = s_src;
    xSemaphoreGive(s_statusMutex);
}
static void nvsFlush(void)
{
    if (!s_prefsOpen || !s_nvsDirty) return;
    /* 音量真源=VolumeMap（volmap_notify_net 防抖落盘），netradio/vol 键退役不再写 */
    s_prefs.putUChar("wifi", s_wifiIdx);
    s_prefs.putUChar("cat", (uint8_t)(s_curCat < 0 ? 0 : s_curCat));
    s_prefs.putUShort("stn0", (uint16_t)(s_curIdx < 0 ? 0 : s_curIdx)); /* v2 u16（291 台 > 255）；putXxx 即时提交 */
    s_prefs.putUChar("src", s_src); /* 播放源（120=QTFM 虚拟类在 u8 域内，方案 §5） */
    s_nvsDirty = false;
}
static void nvsMarkDirty(void)
{
    s_nvsDirty = true;
    s_nvsDirtyAtMs = millis();
}

/* ===== ext 外源会话终态收尾（任务上下文专用；方案 §5.3.4） =====
 * 完整收尾：停流→清暂停→窗撤→DAC 拉低→快照 IDLE→交还功放→清 ext 会话位→
 * 置门闩→WiFi 走 §17.15 延时关网窗（与 PAGE_LEAVE/STOP 同款）。
 * 不清 s_extReqUrl（保留供手机端 Play 重播同曲目）。 */
/* 收集执行体（互审三轮 P0-A；§7.6 v2 刀3 起页面/ext/bg 通用，请求经
 * requestCollectAudio() 置位）：只准在 netRadioTask 循环顶（s_audio->loop() 已
 * 返回、无 Audio 成员帧）消费。卸载失败（任务未退）不置退栈位：对象保留、
 * 任务继续伺服下次再收（互审 P2-残3） */
static void collectExtTerminal(void)
{
    if (!s_audio)
    {
        /* 码审 P1-1 防御：装载失败残留的 512 在此兜底恢复（幂等无害） */
        heap_caps_malloc_extmem_enable(APP_EXTMEM_THRESHOLD);
        LOG_PRINTLN("[heapwin] extmem 4096 <- ext-load-fail");
        s_taskExitReq.store(true);
        return;
    }
    {
        s_audioUnloading.store(true);
        vTaskDelay(pdMS_TO_TICKS(60)); /* LVGL 频谱等读侧轮空一帧以上（互审 P0-1 读窗） */
        Audio *victim = s_audio;
        s_audio = nullptr;
        bool gone = victim->prepareUnload();
        if (gone)
        {
            delete victim;
            s_audioUnloading.store(false);
            /* §7.11 v2-24：音频卸载=会话内存模式结束，恢复出厂阈值 4096（页退/STOP/
             * 终态全收都经本点；bg 离页 keep-playing 分支不进=播放期保持 512 ✓）。
             * !gone（task stuck 回挂）保持 512=对象仍在、会话模式语义仍成立 */
            heap_caps_malloc_extmem_enable(APP_EXTMEM_THRESHOLD);
            LOG_PRINTF("[netradio] audio down (collected), heap=%u (extmem restored)\n",
                          (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        }
        else
        {
            s_audio = victim; /* 任务未退（罕见卡死）：回挂保守不删，下次播放继续用 */
            s_audioUnloading.store(false);
            LOG_PRINTLN("[netradio] audio unload deferred (task stuck)");
            return; /* 不退栈：任务还在伺服这个对象 */
        }
    }
    s_taskExitReq.store(true);
}

/* 收集请求入口（§7.6 v2 刀3）：任何 STOP/extStopFull 都请求——页面态也收
 * （音频对象 ~13K 不随「停了未收」滞留成误拒温床）；busy 守卫在消费点
 * （防误删同批 PLAY 的新会话，互审四轮 P0-4）。只置位不执行：调用可能在
 * Audio::loop 成员栈内（互审三轮 P0-A，栈内 delete=this UAF） */
static void requestCollectAudio(void)
{
    s_collectReq.store(true);
}

static void extStopFull(const char *why, NetExtEnd reason)
{
    if (s_audio && s_audio->isRunning())
        s_audio->stopSong();
    s_paused = false;
    s_pendingPlay = false;
    if (!cast_arb_active()) /* §13.8：推送会话在持时不得交还功放闸（迟到 false 覆盖
                              * take 的 true=抢占无声根因；主闸，tick 镜像对账兜底）。
                              * v8：交还提前到静息 hold 之前（IO3 跟功放开关走） */
        radio_cmd_amp_hold(false);
    netStopIdleMuteHold(); /* 停播静息静音：先关功放（读回确认）再 IO3 拉高=边沿咔哒隔绝；
                            * 页外=撤窗原语义。netDacPower(false) 在其后=断电噪声也被隔绝 */
    netDacPower(false); /* 附录 F：停播终态（g_dacHold 持有期内部自门控） */
    snapPlay(NP_IDLE);
    s_extMode.store(false);
    s_extEnd[s_extTag.load()].store((int)reason); /* v3.0：按会话归属落槽（DLNA/WEBDAV 各自消费） */
    s_extArmed = false;
    s_extSeekable.store(false); /* §7.9 刀D：会话终态 seek 能力清位 */
    s_seekReqSec.store(NET_SEEK_NONE);
    s_status_fileDur_cached = 0xFFFFFFFFu; /* 通用文件时长/可 seek 清位（RC 进度条） */
    s_status_fileSeek_cached = false;
    s_bgPlay = false; /* 互审四轮 P1-5③：ext 终结清 bg 运行位——防僵尸 bg 挡任务退栈 */
    s_extSilentMs = 0;
    s_extNoPcmMs = 0;
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    extId3ClearAll();
    xSemaphoreGive(s_statusMutex);
    s_wifiWant = false;
    if (g_wifiOwner == WIFI_OWNER_NETRADIO && WiFi.status() == WL_CONNECTED)
    {
        wifiKeepSleepArm(); /* §7.30 BUG-3：低水位不进 modem sleep */
        wifiKeepArm(s_wifiKeep, millis());
        LOG_PRINTLN("[netradio] ext stop: wifi keep window armed");
    }
    else if (g_wifiOwner == WIFI_OWNER_NETRADIO)
    {
        /* 2.26.8（互审 P1-3 真洞）：关网前复核推送 hold 位——AirPlay/DLNA 会话
         * 建立窗（SETUP/握手）恰逢本分支会硬拆网=推送握手断网。有任一 hold
         * （WIFI_HOLD_AIRPLAY/DLNA）或推送窗口在 → 只挂 keep 窗移交持有，不关网。 */
        if (wifiHoldActive() || cast_push_window_active())
        {
            wifiKeepArm(s_wifiKeep, millis());
            LOG_PRINTLN("[netradio] ext stop: push hold active -> keep window (no wifi off)");
        }
        else
        {
            WiFi.disconnect(true);
            WiFi.mode(WIFI_OFF);
            g_wifiOwner = WIFI_OWNER_NONE;
        }
    }
    snapWifi(NW_OFF);
    LOG_PRINTF("[netradio] ext stop (%s, reason=%d)\n", why, (int)reason);
    /* 终态全收（§7.5）：EOF/stall/decode-fail/connect-fail 终态走本路径不发 STOP
     * （互审 P0-2）；只置位——本函数可能处于 Audio::loop 成员栈内（onAudioEvent），
     * delete 由 netRadioTask 循环顶消费（互审三轮 P0-A）。任务一并退栈（§7.5） */
    requestCollectAudio();
    s_taskExitReq.store(true);
}

/* ===== 播放控制（任务上下文） ===== */
/* 播放当前台；功放闸门先接管（等收音机页 LV_EVENT_DELETE/PP_LEAVE 收尾裕量） */
static bool ensureAudio(void); /* 前置声明（§7.5）：doPlay 自助装载，实现在音频懒装载区 */

/* §7.29 保底块 2.0（精确窗口版）：https 握手+首记录解密窗内 esp-aes 需要
 * ~2K 连续内部 DMA 块，碎片堆上会取不到（真机多轮实证）。开机持 4K，仅在
 * https 连接尝试循环前释放、循环结束立即回收——窗口内只有 probe+TLS 握手，
 * 无构造/无会话期裸奔/无播放期重持（前几轮失败模式全部规避）。分配失败=
 * 特性静默关闭。 */
static uint8_t* s_tlsReserve = NULL;
static void tlsReserveInit(void)
{
    if (s_tlsReserve)
        return;
    s_tlsReserve = (uint8_t*)heap_caps_malloc(4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT | MALLOC_CAP_DMA);
}
static void tlsReserveRelease(void)
{
    if (s_tlsReserve)
    {
        heap_caps_free(s_tlsReserve);
        s_tlsReserve = NULL;
    }
}

/* §7.27 连接预检（2026-10-23 真机 r1 实证）：Audio 库普通 http 路径走
 * m_client->connect(host,port) 2 参形式（Audio.cpp:832），**无连接超时**——
 * SYN 黑洞（跨境台拒连/丢包窗）挂 lwip 重传退表 ~2min/次，doPlay 三次尝试
 * 上限=6min 死寂（r1 实测 109s 无 playing 无 error、tele 全静默、页面僵
 * 「连接中」）。本预检在 connecttohost 前以 §11.1 存活模式（O_NONBLOCK+短轮询；
 * 本构建 select/SO_RCVTIMEO 不可信）用硬预算探 TCP 可达：靠重入 connect 的
 * EISCONN/EALREADY 判完成态，不碰 select。失败快速进退避重播链（§7.15）。
 * DNS（gethostbyname）不在预算内——黑洞主体在 SYN，DNS 失败自有秒级重试。
 * 资产：一个 fd、零堆缓冲，maxblk 贴地（实测 1396B）也安全。 */
static bool netTcpProbeUrl(const char* url, uint32_t budgetMs)
{
    const char* p = strstr(url, "://");
    if (!p)
        return true; /* 无法识别的形态：保守放行不拦 */
    p += 3;
    char host[128];
    uint16_t port = 80;
    const char* slash = strchr(p, '/');
    size_t hn = slash ? (size_t)(slash - p) : strlen(p);
    if (hn == 0 || hn >= sizeof(host))
        return true;
    memcpy(host, p, hn);
    host[hn] = 0;
    char* colon = strchr(host, ':');
    if (colon)
    {
        *colon = 0;
        long pv = atol(colon + 1);
        if (pv > 0 && pv < 65536)
            port = (uint16_t)pv;
    }
    else if (strncmp(url, "https", 5) == 0)
        port = 443;
    if (!host[0])
        return true;

    struct hostent* he = gethostbyname(host);
    if (!he || he->h_addrtype != AF_INET || !he->h_addr_list[0])
    {
        /* 一次重试：页进入冷窗 DNS 瞬断（真机 lhttp 首查失败、400ms 后成功
         * 两轮实证）——不重试则白付一轮 3s 退避重播 */
        vTaskDelay(pdMS_TO_TICKS(400));
        he = gethostbyname(host);
    }
    if (!he || he->h_addrtype != AF_INET || !he->h_addr_list[0])
    {
        LOG_PRINTF("[netradio] tcp probe: dns fail %s\n", host);
        return false;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return false;
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0)
        fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    memcpy(&sa.sin_addr, he->h_addr_list[0], sizeof(struct in_addr));
    uint32_t t0 = millis();
    bool ok = false;
    if (connect(fd, (struct sockaddr*)&sa, sizeof(sa)) == 0)
        ok = true;
    else
    {
        while (millis() - t0 < budgetMs)
        {
            vTaskDelay(pdMS_TO_TICKS(50));
            int r = connect(fd, (struct sockaddr*)&sa, sizeof(sa));
            if (r == 0 || errno == EISCONN)
            {
                ok = true;
                break;
            }
            if (errno != EALREADY && errno != EINPROGRESS)
                break; /* ECONNREFUSED/ENETUNREACH 等立判 */
        }
    }
    close(fd);
    LOG_PRINTF("[netradio] tcp probe %s:%u %s (%ums)\n", host, (unsigned)port,
                  ok ? "ok" : "FAIL", (unsigned)(millis() - t0));
    return ok;
}

/* UTF-8 整字符截断（cap 含 NUL；语义与 ConfigTxtParse.h ctxClipUtf8 逐字节一致）：
 * 字节 snprintf 截断会劈开多字节字符——播客集标题 48B 窗真机实证吐出非法 UTF-8
 * （末字节 \xe7\xba 半个汉字）→ RC status JSON 被写坏 → 页面 fetch().json() 解析
 * 失败 UI 冻结在旧台名（误感知「播放源没切过去」，2026-11-14 实锤）。
 * 遇残缺序列按单字节落（防御性，不无限循环）。 */
static void netClipUtf8(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src), keep = 0, i = 0;
    if (cap == 0)
        return;
    while (i < n)
    {
        unsigned char c = (unsigned char)src[i];
        size_t w = (c < 0x80) ? 1 : (c < 0xE0) ? 2 : (c < 0xF0) ? 3 : 4;
        if (i + w > n)
            w = 1; /* 残缺序列尾：按单字节收尾 */
        if (keep + w > cap - 1)
            break;
        keep += w;
        i += w;
    }
    memcpy(dst, src, keep);
    dst[keep] = 0;
}

static void doPlay(void)
{
    char playUrl[513]; /* ext URI 上限 512（CFG_URL_MAX=160 只约束目录表，方案 §5.3.2） */
    char nameBuf[49];
    bool ext = s_extMode.load();
    s_podMode.store(!ext && rcCatIsPod(s_curCat)); /* 播客文件语义（EOF 停止） */
    if (ext)
    {
        /* ext 外源：URL/标题取旁路槽（跨任务经 s_statusMutex 拷贝，互审 P1-1） */
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        snprintf(playUrl, sizeof(playUrl), "%s", s_extReqUrl ? s_extReqUrl : "");
        snprintf(nameBuf, sizeof(nameBuf), "%s", s_extReqTitle ? s_extReqTitle : "");
        xSemaphoreGive(s_statusMutex);
        if (!playUrl[0])
            return;
        if (s_audio)
            s_audio->setExtCTProbe(true); /* v2-22：手机本地分享服务 CT 取证 */
    }
    else if (s_audio)
        s_audio->setExtCTProbe(false);
    else
    {
        rcTick();
        if (!rcCatOk(s_curCat)) /* 真实类或 QTFM 虚拟类（方案 §3.3 #3） */
            return;
        if (s_curIdx < 0 || s_curIdx >= rcCount(s_curCat))
            return;
    }
    /* 六修 §2.A T1 受理即停旧（串播根治）：唯一停旧点原在 :1028（URL 读/签名之后），
     * 其前 4 个早退点（URL 读失败退避 3s×5/ensureAudio 失败/QTFM 签名超长）期间旧流
     * 照响而 UI 已受理新台＝「播的与选的不是同一个」。前置到一切早退点之前＝换台
     * 意图确认即静默。暂停洞确定性收编：暂停态 m_f_running=false，stopSong 关流分支
     * 不进、socket 悬置——先 pauseResume 恢复运行位（IO3 静音窗仍挂着，无声）才关得
     * 了流。2.23.81 崩因实为 DAC 轨浪涌（播放页方案 F.9），本路径不开合 DAC。
     * stopSong 取解码互斥最长 1s（Audio.cpp:3333）。不调 zeroI2Sbuff（private 且通道
     * enabled 态恒 INVALID_STATE，≈46ms DMA 尾音为已接受代价——互审 P0-1）。 */
    if (s_audio)
    {
        if (s_paused && !s_audio->isRunning())
            s_audio->pauseResume(); /* 恢复运行位（不产生可闻声：暂停窗在罩） */
        if (s_audio->isRunning())
            s_audio->stopSong();
    }
    /* v11（互审 P0-1 快路径）：FM 终结命令前置——bg 后台位在挂时 radio_powered()
     * 恒真，若只靠状态等待后的 power(false)，等待必烧满 1.5s（hardcut 是唯一能翻
     * 假者）→FM 可闻 1.5~2s。前置让 hardcut 尽早执行→等待首拍即退出。幂等
     * （!s_poweredDown 守卫+无条件清 s_bgPlay，重复发送零 I2C）；页活跃时消费侧
     * 丢弃（NET→FM 无声防护不回归） */
    radio_cmd_power(false);
    /* §7.35 URL 先于 Audio 装载（非 ext 路径）：原序 ensureAudio→读 URL——Audio
     * 装载开 extmem 512 窗把内部堆压到地板（叠加 LVGL 侧建页/载名单并发分配），
     * rcCurUrl 的 fopen 每次撞悬崖门=「卸载出窗重试」退避循环（装载→撞→卸→再装载）
     * 真机 v197 三轮实锤（largest 36/532 循环）。URL 解析只需目录读（不需要
     * Audio），提前到窗前=堆健康时完成；装载挪到 URL 在手之后。ext 分支不涉
     * 目录读，维持原位。 */
    if (!ext)
    {
        bool urlOk = false;
        char earlyUrl[513];
        for (int ur = 0; ur < 3 && !urlOk; ur++)
        {
            if (ur)
                vTaskDelay(pdMS_TO_TICKS(150));
            urlOk = rcCurUrl(earlyUrl, sizeof(earlyUrl));
            if (!urlOk && heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) < 2048)
                break; /* 悬崖早退（§7.30 BUG-2）——窗前阶段仍见悬崖=别的持有者，交退避 */
        }
        if (!urlOk)
        {
            LOG_PRINTLN("[netradio] doPlay: url 现读失败（窗前，挂退避重播）");
            if (s_pageActive.load() && !s_extMode.load() && !s_podMode.load() && s_replayN < 5)
            {
                if (s_audio)
                    requestCollectAudio();
                /* v10.1（双模型互审 4.3）：失败路径补静息收尾——清上轮残留的
                 * 5102 上电/功放 H（否则重试成功时 netDacPower(true) 在功放开态
                 * 上电=大爆音；netDacPower 另有 IO10 守卫兜底）。两者幂等 */
                netStopIdleMuteHold();
                netDacPower(false);
                s_replayN++;
                s_replayAtMs = millis() + 3000;
                char msg[24];
                snprintf(msg, sizeof(msg), "重试 %d/5", (int)s_replayN);
                snapErr(msg);
                LOG_PRINTF("[netradio] ui-state=%s\n", msg);
            }
            else
                snapErr("connect failed");
            return;
        }
        /* 早读的 URL 交给既有流程：抄入 playUrl（下方 ext/非 ext 身份块之后的
         * URL 段将命中 rcCurUrl 的 RAM 缓存——同 (cat,idx,ver) 命中零 fopen） */
        snprintf(playUrl, sizeof(playUrl), "%s", earlyUrl);
        /* 六修 §2.A T4 让位检查①：早读窗（重试 3×150ms）内新播放意图入槽则本
         * doPlay 中止（旧流已被 T1 停），主循环下拍消费新槽——防旧目标白连 */
        if (cast_play_cat(s_playReqPack.load()) != -2)
            return;
    }
    /* 【v11 P0-2 最小案】ensureAudio+失败块后移到状态等待之后（原位此处）——
     * 切页窗内（收音机页 250ms 动画后 DELETE，两页共存内存峰值）装载撞悬崖=重启
     * FM→网收必现"内存不足"根因；等待后收音机页已删=内存已释放。台名身份快照
     * （下方 v2.21.4 块）仍前置（600ms 预览名窗纪律不回归）。URL 早读窗的让位
     * 检查①（上方）保留；ensureAudio 后的让位检查②随迁 */
    /* 台位身份先行落快照（v2.21.4 修"切台名回跳"）：UI 停转 600ms 即清预览名，
     * 本函数前部还有 stopSong+SI4732 掉电+300ms 裕量——快照若在那之后才翻新台名，
     * 播放页会先显示新台（预览）→闪回旧台（快照滞后）→再回新台。身份与意图一致，
     * 受理即翻名；连接失败由 playState/errInfo 如实表达。
     * ext 分支：目录身份置 -1，标题=推送名（DLNA 曲目名显示通道） */
    if (ext)
    {
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        s_status.catIdx = -1;
        s_status.stationIdx = -1;
        netClipUtf8(s_status.stationName, sizeof(s_status.stationName), nameBuf);
        s_status.streamTitle[0] = 0;
        s_status.extDurSec = 0;
        s_status.fileDurSec = 0;
        s_status.fileSeekable = false;
        xSemaphoreGive(s_statusMutex);
        s_extDurLast = 0;
        s_status_fileDur_cached = 0xFFFFFFFFu;
        s_status_fileSeek_cached = false;
    }
    else
    {
        rcLock();
        if (rcCatIsQtfm(s_curCat)) /* QTFM 虚拟分类段：常量表直读（方案 §3.3 #5） */
        {
            int ci = s_curCat - (int)NRC_QTFM_CAT;
            netClipUtf8(nameBuf, sizeof(nameBuf),
                     (ci >= 0 && ci < QTFM_CAT_N && s_curIdx >= 0 && s_curIdx < (int)QTFM_CATS[ci].cnt)
                         ? QTFM_STATIONS[QTFM_CATS[ci].off + s_curIdx].name
                         : "");
        }
        else if (rcCatIsPod(s_curCat)) /* 播客：节目标题（标题缓存预加载） */
        {
            int fi = s_curCat - (int)NRC_POD_CAT;
            podsub_preload_feed(fi);
            netClipUtf8(nameBuf, sizeof(nameBuf),
                     (fi >= 0 && fi < NRC_POD_FEED_MAX) ? podsub_ep_name(fi, s_curIdx) : "");
        }
        else
            netClipUtf8(nameBuf, sizeof(nameBuf),
                     (s_curCat == s_rcNamesCat && s_curIdx >= 0 && s_curIdx < s_rcNameN) ? s_rc->names[s_curIdx] : "");
        rcUnlock();
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        s_status.catIdx = s_curCat;
        s_status.stationIdx = (int16_t)s_curIdx;
        netClipUtf8(s_status.stationName, sizeof(s_status.stationName), nameBuf);
        s_status.streamTitle[0] = 0;
        xSemaphoreGive(s_statusMutex);
        /* §7.15 刀2 补（实机 3 轮抓现场 runner：AirPlay 抢播回页→extmem 512 悬崖
         * int=7.8K→littlefs cache 分配失败→rcCurUrl 假性「目录损坏」→直接 return
         * 无重试无 replay=死态真凶）。瞬时读失败重试 2 次；仍败且页面活跃挂 replay
         * 锚（复用退避重播，悬崖退去后重进 doPlay 再读）——真目录损坏由 5 轮封顶
         * 兜住转「网络错误」由用户切台收口，语义不变 */
        bool urlOk = false;
        for (int ur = 0; ur < 3 && !urlOk; ur++)
        {
            if (ur)
                vTaskDelay(pdMS_TO_TICKS(150));
            urlOk = rcCurUrl(playUrl, sizeof(playUrl));
            /* §7.30 BUG-2：悬崖底早退——littlefs/extmem 窗是秒级，150ms 重试
             * 必然同败且每次 fopen 都踩 __sfp lock malloc abort 线（bootcnt 495
             * 实锤）；立即交下方 replay 退避（3s×5，窗退后自然恢复） */
            if (!urlOk && heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) < 2048)
            {
                LOG_PRINTF("[netradio] url retry bail: cliff largest=%u\n",
                              (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
                break;
            }
        }
        if (!urlOk)
        {
            /* §7.32 M-A v2（favnet_diag 全量窗实锤）：URL 重读失败=堆地板被
             * **半开 Audio 会话**钉死——connect 失败后 Audio 不拆，extmem 512
             * 装载窗持续持有 → largest 恒 ~628 → 每次重试的 rcCurUrl 都撞悬崖
             * 门（no fopen at cliff）→ 5/5 全灭=「网络错误不处理」。
             * 修法（窄）：卸 Audio（collectExtTerminal 即恢复 extmem 窗，任务
             * 不退、页面不动——v193 死端教训：不碰任务退出/页面自愈）+ 原退避
             * 锚 3s 后重播（锚在循环顶消费，条件 s_audio==NULL 恰好满足）。
             * 无 Audio（首进未装载）时 collect 幂等无害。 */
            LOG_PRINTLN("[netradio] doPlay: url 现读失败（卸载出窗+退避重播）");
            if (s_pageActive.load() && !s_extMode.load() && !s_podMode.load() && s_replayN < 5)
            {
                if (s_audio)
                    requestCollectAudio(); /* 拆半开会话=抬地板（extmem 恢复） */
                /* v10.1（双模型互审 4.3）：同首处——补静息收尾清残留（幂等） */
                netStopIdleMuteHold();
                netDacPower(false);
                s_replayN++;
                s_replayAtMs = millis() + 3000;
                char msg[24];
                snprintf(msg, sizeof(msg), "重试 %d/5", (int)s_replayN);
                snapErr(msg);
                LOG_PRINTF("[netradio] ui-state=%s\n", msg); /* §7.32 可视化锚 */
            }
            else
            {
                snapErr("connect failed"); /* 退避耗尽 → 终态（UI 映射网络错误） */
            }
            return;
        }
        /* QTFM 签名钩子（唯一点，方案 §3.4/§4）：谓词=URL 识别（含种子表蜻蜓链）。
         * 时间不可得→qtfm_sign_url 内部降级裸链；顺手非阻塞触发一次 SNTP（对齐成功的
         * 后续播放自动升级签名连接；SNTP 走 tcpip 线程，与 netSvc 借网态对时同构安全） */
        if (qtfm_is_qtfm_url(playUrl))
        {
            if (!qtfm_time_ok() && !s_tzKicked)
            {
                s_tzKicked = true;
                netimesync_kick(); /* §17.14 P0-1（互审）：走 8K timesync 任务（netRadioTask 余栈 1.9K 不可直调 configTzTime；kick 自带 WiFi+IP 门） */
            }
            if (!qtfm_sign_url(playUrl, sizeof(playUrl)))
            {
                LOG_PRINTLN("[netradio] doPlay: qtfm 签名 URL 超长");
                snapErr("qtfm url fail");
                return;
            }
        }
    }
    LOG_PRINTF("[netradio] doPlay url=%.80s heap=%u maxblk=%u\n", playUrl,
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    {
        RadioStatus rst; /* 诊断：SI4732 应处于掉电态（powered=0），否则传统台声混入功放 */
        radio_get_status(&rst);
        LOG_PRINTF("[netradio] radio state: powered=%d\n", (int)rst.powered);
    }
    if (s_audio && s_audio->isRunning())
        s_audio->stopSong(); /* 防御：清旧流状态再连（同页重入/连续换台场景） */
    s_playMs = 0;      /* 换台复位播放时长 */
    s_status_fileDur_cached = 0xFFFFFFFFu; /* 换台清通用文件时长/可 seek（RC 进度条归零） */
    s_status_fileSeek_cached = false;
    {
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        s_status.fileDurSec = 0;
        s_status.fileSeekable = false;
        xSemaphoreGive(s_statusMutex);
    }
    s_pcmArmed.store(false);   /* 断流探测重武装：等新台首个 PCM 回调（排除开播窗） */
    s_noPcmAnchorMs = millis(); /* 失武装锚（互审 P1-3）：未武装停摆判据的 8s 窗起点 */
    s_feBfBase = s_audio ? s_audio->inBufferFilled() / 1024 : 0; /* bf 进展基线（慢源起播不误杀） */
    s_pcmCounted.store(false);
    s_pcmDrops = 0;
    s_pcmMaxGap = 0;
    s_playLastMs = millis();
    if (s_paused)
    {
        /* v9.1：暂停中换台——IO3 窗不在受理段释放（见下），此处不再补罩
         * （补罩=功放开态 IO3 拉高边沿=咔哒，互审 P2-7 语义由受理段释放接管） */
    }
    s_paused = false;
    s_stopIdle = false; /* 新会话受理：静息豁免撤 */
    /* 2.26.14 软静音残留根修（翻台无声案，真机 [mute] soft=1 铁证）：停播静息链
     * netStopIdleMuteHold 的 s_audio->setMute(true) 是全文件唯一写点，设计假设
     * 「对象停播后即被收集销毁、mute 态无残留」——但对象复用路径（collectExtTerminal
     * !gone 回挂/收集 busy 跳过/连续 doPlay 不经收集）会把 mute=true 带进后续所有
     * 会话：IO3/功放/DAC 全正常释放、PCM 在流（FFT 跳），库内软静音吃掉输出=无声；
     * 退页走 requestCollectAudio 销毁对象才恢复=用户「退页又能出声」实锤机制。
     * 新会话受理=静息语义终结，此处对称清位（幂等；新建对象构造初值亦 false） */
    if (s_audio)
        s_audio->setMute(false);
    s_brEma = 0;

    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_status.bitrateKbps = 0; /* 防上一台码率残留 */
    xSemaphoreGive(s_statusMutex);
    /* v9（互审 P0-2/P1-3，docs/FM切网收切换爆音竞态方案.md）：跨模块命令前先等
     * 收音机页离页链消费完成——原定长 300ms 只是概率降低（DELETE 时刻=create 剩余
     * 时间+250ms 动画，超预算即竞态重开）。状态等待=结构保证：radio_powered() 在
     * radioHardPowerCut 末尾才翻假=PP_LEAVE 已消费完的精确信号（此期间功放已被
     * PP_LEAVE 关闭、SI4732 已掉电，IO3 翻转全被隔绝）。快速往返防僵尸：
     * sessActive() 门拦死会话投递（互审 P1-3） */
    {
        uint32_t t0 = millis();
        while ((radio_page_active() || radio_powered()) && millis() - t0 < 1500)
            vTaskDelay(pdMS_TO_TICKS(20));
        if (!sessActive())
            return; /* 300ms~1.5s 窗内用户已退回收音机页：不投任何跨模块命令
                     * （防僵尸 s_ampHold=true——下一次离开 FM 页时 PP_LEAVE 走
                     * "amp kept"→hardcut 功放开态翻 IO3=爆音随机化，互审 P1-3） */
        /* v9.1：受理段释放 IO3 窗（暂停/静息残留）——此刻功放已被 PP_LEAVE 关闭
         * （状态等待保证），IO3 拉低边沿被物理隔绝=起播全程零 IO3 边沿。原过渡链
         * （连接成功记锚→首 PCM 释放）作废：首 PCM 时功放已开（IO10 HIGH）=释放
         * 边沿咔哒。连接期 5102 无 PCM 数据=无欠载噪声，原窗罩目标不存在 */
        netHwMuteRelease("doplay-pre");
    }
    radio_cmd_power(false); /* 互斥：SI4732 掉电（幂等兜底——PP_LEAVE 链通常已掉电） */
    /* 【v11 后移落点】ensureAudio+失败块（原 :1026 起）——此刻收音机页已删=内存
     * 已释放；失败早退点在 power(false) 之后=FM 终结命令必达（问题①结构洞修复）。
     * 失败补静息收尾（互审 P1-4）：doplay-pre release 已在等待块执行过，此处停播
     * 语义必须自洽（不在播放=静音） */
    ensureAudio();
    if (!s_audio)
    {
        /* Audio 未装载（内存守门中）：重挂待播，重试经本函数再装载 */
        s_pendingPlay = true;
        snapErr("内存不足");
        netStopIdleMuteHold();   /* 静息：关功放+IO3 隔绝窗（幂等） */
        netDacPower(false);      /* 清 DAC（IO10 守卫内；幂等） */
        return;
    }
    /* 六修 §2.A T4 让位检查②：ensureAudio 构造窗内新意图入槽同理让位 */
    if (cast_play_cat(s_playReqPack.load()) != -2)
    {
        return;
    }
    netDacPower(true);      /* 附录 F：DAC 上电（100ms 稳定窗，仅低→高翻转时等） */
    radio_cmd_amp_hold(true); /* 功放接管（IO10 上电边沿时 DAC 已稳定+无 PCM=输入静默） */
    snapErr("启动中"); /* §7.32 可视化：装载/连接过程态（成功/失败由后续态覆盖；省略号无意义，用户定案 2026-11-05） */
    LOG_PRINTLN("[netradio] ui-state=启动中");
    snapPlay(NP_CONNECTING);
    /* 2.26.39 连播：当前会话 URL 记账（EOF 比对防旧流迟到误判；任务上下文写，
     * 音频事件侧读——`m.msg` 为流 URL，与账不等即旧流残留） */
    snprintf(s_curPlayUrl, sizeof(s_curPlayUrl), "%s", playUrl);

    /* v2-6 连接保活：单次 connect 仍为库内阻塞调用，但最多尝试 3 次——瞬时失败自愈，
     * 且每次尝试前让位于更新切台请求/离页（主循环立即消费命令，按键不再长死窗）。
     * 不改库超时（m_timeout_ms=250 是每读超时，调大反而拖长失败等待） */
    tlsReserveRelease(); /* §7.29 保底 2.0：仅 https 握手窗让出（下方循环后立即回收） */
    bool ok = false;
    for (int attempt = 0; attempt < 3 && !ok; attempt++)
    {
        if (cast_play_cat(s_playReqPack.load()) != -2) break; /* 更新切台请求：立即让位（latest-wins） */
        if (!sessActive()) break; /* 页外/非后台/非 ext：让位，主循环兜底收尾（v2.16；ext 判据 §5.3.4） */
        if (!netTcpProbeUrl(playUrl, 2500)) break; /* §7.27：SYN 黑洞/拒连 2.5s 快速失败，不进库内无界 connect */
        /* v3.1+3.6（N-2）：ext 会话带 Basic 凭据——**仅 WEBDAV tag 消费**，杜绝 DLNA 把
         * WebDAV 凭据发给第三方媒体服务器。DLNA 不设槽=空凭据行为不变。 */
        {
            uint8_t curTag = netradio_ext_owner();
            bool isWdav = (curTag == NET_EXT_TAG_WEBDAV);
            LOG_PRINTF("[wdav] doPlay ext=%d tag=%d isWdav=%d user='%s' pwd_len=%d url=%.60s\n",
                          (int)ext, (int)curTag, (int)isWdav, s_extAuthUser,
                          (int)strlen(s_extAuthPwd), playUrl); /* 诊断 */
            if (ext && isWdav && s_extAuthUser[0])
                ok = s_audio->connecttohost(playUrl, s_extAuthUser, s_extAuthPwd);
            else
                ok = s_audio->connecttohost(playUrl); /* 按 id 现读的本地副本（不持目录指针） */
        }
        if (!ok && attempt < 2)
        {
            s_audio->stopSong();
            vTaskDelay(pdMS_TO_TICKS(150));
        }
    }
    tlsReserveInit(); /* §7.29 保底 2.0：握手窗结束即回收 */
    if (!ok && !sessActive())
        netDacPower(false); /* 附录 F：让位路径纵深防御（正常由离页链兜底收尾） */
    LOG_PRINTF("[netradio] connecttohost %s heap=%u\n",
                  ok ? "OK" : "FAIL",
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    if (ok)
    {
        s_replayN = 0;   /* §7.15：连播成功清退避轮次（新失败序列重新计数） */
        snapErr("");     /* §7.32 可视化：起播成功清过程态（启动中/重试 n/5） */
        /* 2.23.86 纵深防御：连接成功=音频会话确立，再断言一次功放接管（latest-wins
         * 幂等零副作用）——覆盖首发请求被收音机页切页窗吞掉的回归类（结构性修复在
         * Radio PP_LEAVE 的 s_ampHold 保持，本行不替代它，只对未来同类吞请求免疫） */
        radio_cmd_amp_hold(true);
        s_extArmed = ext; /* decode-fail 探针武装（仅 ext；方案 §5.3.5） */
        /* v9.1：原过渡锚块（if (s_hwMute) 记锚→首 PCM 释放）随受理段释放作废——
         * IO3 已在受理段（功放关期）拉低，起播出声零 IO3 边沿 */
        snapPlay(NP_PLAYING);
        s_reconnFlag.store(false); /* 重连窗关（netlogo 静默窗解除，§2.3） */
        s_wdN = 0;                 /* 正常开播：退避计数清（§2.4） */
        s_gateSkipN = 0;
        LOG_PRINTF("[netradio] playing bg=%d page=%d\n",
                      (int)s_bgPlay.load(), (int)s_pageActive.load());
    }
    else
    {
        s_audio->stopSong();
        netStopIdleMuteHold(); /* 静息静音 v8：先交还功放（读回确认）+IO3 拉高=咔哒隔绝 */
        netDacPower(false); /* 附录 F：失败停留也不占 DAC（重试走 doPlay 拉高链，间隔≫斜坡无 pop；
                             * v8：断电在静息 hold 之后=噪声被关功放隔绝 */
        if (ext)
        {
            /* ext 连接失败=会话终态（方案 §5.3.5：手机端显式报错不静音挂死） */
            snapErr("connect failed");
            extStopFull("connect-fail", EXT_END_CONNECT_FAIL);
        }
        else if (s_pageActive.load() || s_bgPlay.load()) /* v2.16 bg 下失败也要更新状态（否则快照停在播放中） */
        {
            snapPlay(NP_IDLE);
            snapErr("connect failed");
            LOG_PRINTLN("[netradio] connecttohost failed");
            if (s_bgPlay.load())
            {
                s_bgPlay = false; /* 彻底失败：终结后台，防僵尸态（§18.6 P1） */
                s_stopWant = true; /* 主循环兜底收尾（断网/交还功放） */
                s_stopWantMs.store(millis()); /* §7.9 刀C2：兜底 STOP 清槽用新旧判据 */
            }
            /* §7.15：页面活跃退避重播（替代死态）——ext 会话不重播（手机端显式报错
             * 语义，§5.3.5）；每轮退避 3s，5 轮封顶 */
            if (!ext && !s_podMode.load() && s_pageActive.load() && s_replayN < 5)
            {
                s_replayN++;
                s_replayAtMs = millis() + 3000;
                char msg[24];
                snprintf(msg, sizeof(msg), "重试 %d/5", (int)s_replayN);
                snapErr(msg);
                LOG_PRINTF("[netradio] ui-state=%s\n", msg); /* §7.32 可视化锚 */
                LOG_PRINTF("[netradio] replay backoff #%d in 3s\n", (int)s_replayN);
            }
        }
    }
}

/* ===== WiFi（任务上下文；多候选，NVS 记住上次成功序号） ===== */
/* s_wifiIdx 声明在文件头（任务私有区） */

/* WiFi 事件计数（D.2 证伪"WiFi 被抢占/掉线"假设）：sta_disconnected/sta_connected/
 * sta_got_ip 各计一次，进遥测行——黑障期若 disconnected 不涨且 RSSI 稳，则断供在
 * 服务器/链路侧而非本机射频/驱动 */
static volatile uint32_t s_wifiDiscEv = 0, s_wifiConnEv = 0, s_wifiIpEv = 0;

static void wifiEvtCb(WiFiEvent_t ev, WiFiEventInfo_t)
{
    if (ev == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) s_wifiDiscEv++;
    else if (ev == ARDUINO_EVENT_WIFI_STA_CONNECTED) s_wifiConnEv++;
    else if (ev == ARDUINO_EVENT_WIFI_STA_GOT_IP) s_wifiIpEv++;
}

static uint8_t s_wstoreVer = 0; /* 凭据仓版本快照（WiFi设置方案 §8 D1：置顶/删除后优先网络先行） */

/* §17.15 空闲窗口真关断（仅任务上下文调用）：完整拆除+消费锚。
 * owner 放宽含 NONE（give-up 无主空转残留也允许清，互审 P2-4）；
 * 他方 owner（WEATHER 借用/OTA 接管）不可达——tick/FORCE 条件前置拦截 */
static void wifiIdleCloseNow(const char *why)
{
    if (wifiHoldActive())
    {
        LOG_PRINTF("[netradio] wifi idle close skipped (%s): hold active\n", why);
        wifiKeepCancel(s_wifiKeep); /* 窗口取消，关网责任交还持有方 */
        return;
    }
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF); /* 释放射频与 lwIP 动态内存（原 PAGE_LEAVE/STOP 语义） */
    if (g_wifiOwner == WIFI_OWNER_NETRADIO || g_wifiOwner == WIFI_OWNER_NONE)
        g_wifiOwner = WIFI_OWNER_NONE;
    wifiKeepCancel(s_wifiKeep);
    snapWifi(NW_OFF);
    LOG_PRINTF("[netradio] wifi idle close (%s)\n", why);
}

static void wifiBegin(void)
{
    /* 2.23.133：内部堆水位门——WiFi 连接固有成本 ~36K（130 真机：begin 过程
     * 47K→11K），低水位 begin 会撞 IDF phy_track_pll_init 的 esp_timer_create
     * NO_MEM → ESP_ERROR_CHECK abort() 死机重启（132 真机崩溃实锤）。不足则
     * 推迟，靠状态机重试；内存回升后自然恢复。 */
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < 25000)
    {
        LOG_PRINTF("[netradio] wifiBegin deferred: low mem int=%lu\n",
                      (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        return;
    }
    if (s_wstoreVer != wifiStoreVer())
    {
        s_wstoreVer = wifiStoreVer();
        s_wifiIdx = 0; /* 仓变（置顶/删除/新配网）→ 重试 [0]=优先网络；NVS "wifi" 键连接成功路径自会记录 */
    }
    char ssid[WSTORE_SSID_MAX + 1], pass[WSTORE_PASS_MAX + 1];
    if (!wifiStoreGet(s_wifiIdx, ssid, sizeof(ssid), pass, sizeof(pass)))
    {
        LOG_PRINTLN("[netradio] wifiBegin: 凭据仓为空（首次引导未配网）");
        snapWifi(NW_FAILED);
        snapErr("no wifi creds");
        return;
    }
    if (ota_busy())
    { /* 升级中（下载/写 flash）：不得接管 WiFi/起播——flash 写期间双核 XIP 停摆会
       * 卡死音频，且抢占归属会掐断 OTA 下载自愈（附录 Q P1-1） */
        snapErr("系统升级中");
        return;
    }
    g_wifiOwner = WIFI_OWNER_NETRADIO; /* 归属声明：迟到的他方离页断网不得掐断本会话（方案 §3.3） */
    s_wifiGaveUp = false; /* 2026-11-02 互审新 P1：显式发起即解除停摆——否则 give-up 后
                           * begin 失败（false 分支）会让 NW_FAILED 直接 break、owner 悬挂 */
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false); /* 降低流抖动（方案 2.1） */
    static bool s_evtHooked = false;
    if (!s_evtHooked)
    {
        WiFi.onEvent(wifiEvtCb); /* 事件计数只挂一次（重复挂会翻倍计数） */
        s_evtHooked = true;
    }
    LOG_PRINTF("[netradio] wifiBegin: %s\n", ssid);
    /* 2026-11-02：统一换网入口（断开+沉降+begin 重试）。返回 false=本次没真正发起
     * （驱动 connecting 被拒/低内存/该条不存在）——直接走失败态，免空等 15s 超时。 */
    if (!wifiCredsBeginAt(s_wifiIdx))
    {
        snapWifi(NW_FAILED);
        snapErr("wifi begin fail");
        s_nextRetryMs = millis() + WIFI_RETRY_GAP_MS;
        return;
    }
    s_wifiStartMs = millis();
    s_wifiGaveUp = false; /* 新一次尝试（用户点播/重进页/首连）：解除 give-up 停摆 */
    snapWifi(NW_CONNECTING);
    LOG_PRINTLN("[netradio] wifiBegin (STA)");
}

static void wifiMachine(void)
{
    wl_status_t st = WiFi.status();
    bool nowConnected = (st == WL_CONNECTED);

    /* 运行中掉线：库会报 eof_stream（见回调），这里只做状态与重播标记。
     * wasConnected 仅在本模块需要 WiFi 期间跟踪并随离网复位：他方（Weather）用网
     * 期间的连接状态不得污染本标志，否则重进本页未连上时会误报一次 wifi lost（方案 §3.3） */
    static bool wasConnected = false;
    if (!s_wifiWant)
    {
        wasConnected = false;
        return;
    }
    if (wasConnected && !nowConnected)
    {
        if (!s_paused) s_pendingPlay = true; /* 暂停中掉线不自动重播（保持暂停语义） */
        snapPlay(NP_RECONNECT);
        snapErr("wifi lost");
    }
    wasConnected = nowConnected;

    /* SNTP 对时已移除（v1）：SNTP 的 DNS 回调在自定义任务上下文触发
     * udp_new 无锁断言（实测崩溃，sntp_stop 同样断言）。
     * 顶栏时钟暂显 --:--:--；v2 改用 HTTP Date 头对时（纯 socket，无 SNTP） */    if (nowConnected)
    {
        s_wifiGaveUp = false; /* 已连（含他方代连）：解除停摆，防后续碎片化看门狗被永久豁免 */
        if (s_status.wifiState != NW_CONNECTED)
        {
            snapWifi(NW_CONNECTED);
            wifiStoreSetLastGood(s_wifiIdx); /* 2026-11-02：共享记忆供 netSvc/推送起步 */
            s_nvsDirty = true; /* wifiIdx 落盘随防抖 flush */
            xSemaphoreTake(s_statusMutex, portMAX_DELAY);
            s_status.retryCount = 0;
            xSemaphoreGive(s_statusMutex);
        }
        /* 六修 §2.A T2 空槽判据：播放槽非空（用户显式换台意图在场）时 pendingPlay
         * 不抢跑——原序 wifiMachine 先于槽消费，旧台的断流复播（evt_eof/stall 置）
         * 会先于新台 doPlay 复活旧流（串播主根因 R3）。留给 :1995 槽消费点直起新台 */
        /* 2.26.1 根修（v5 全场景真机实测：一次运行 7541 次 doPlay 风暴）：原实现
         * 每 loop（10ms）见 pendingPlay 就 doPlay——ensureAudio 撞内存门失败时
         * doPlay 自身置回 pendingPlay=true，下一拍再进=无人限速的死循环（串口/
         * CPU 被灌满，AP 输出起不来、DL/播客全链劣化）。只加 3s 节流、不改触发
         * 范围——ext（PLAY_EXT 置 pendingPlay）与普通选台/WiFi 恢复同门，触发
         * 语义零变化（首轮 v5 曾加 s_audio 前置误杀 ext 起播=DLNA 推流全哑，
         * 已回退）。恢复重试=本分支唯一入口（任务退出态由 NetRadioUI heal
         * 复活页面重进；勿再加第二个退避块，双引擎会互相抢跑）。 */
        if (s_pendingPlay && cast_play_cat(s_playReqPack.load()) == -2)
        {
            static uint32_t s_pendTryMs = 0;
            uint32_t nowMs = millis();
            /* IP 就绪门：DHCP 未完成（localIP=0）不起播，pendingPlay 保持到下个循环
             * （wifiMachine 每 loop 跑，IP 就绪后 ≤3s 自动起播——v2.5 健壮性，
             * 修传统收音机切回时 WL_CONNECTED 先于 DHCP 的竞态） */
            if (nowMs - s_pendTryMs >= 3000 && WiFi.localIP() != IPAddress(0, 0, 0, 0))
            {
                s_pendTryMs = nowMs;
                netimesync_kick(); /* §17.14：有网就对时（投旗零栈耗；configTzTime 在 8K timesync 任务——§17.13d 纪律） */
                s_pendingPlay = false;
                doPlay();
            }
        }
        return;
    }

    switch (s_status.wifiState)
    {
    case NW_CONNECTED:
        /* v2.16 bg 自愈（§18.6 P1）：快照停在已连但链路已断（如他方掐断）→ 转重连，不然 bg 会话永久卡死 */
        snapWifi(NW_CONNECTING);
        wifiBegin();
        break;
    case NW_CONNECTING:
    {
        /* 2026-11-02 快速失败：AP 不在/密码错时驱动 1~2s 内就发终态断开事件，
         * 不再干等 15s；以事件 reason 为准（status 会被 Arduino 自动重连翻转清零） */
        uint32_t tm = wifiRetryLastTerminalMs();
        bool fastFail = wrFailFastDueSince(tm, s_wifiStartMs, millis(),
                                           WR_FAILFAST_SETTLE_MS, WR_FAILFAST_HOLD_MS);
        if (fastFail || millis() - s_wifiStartMs > WIFI_TIMEOUT_MS)
        {
            snapWifi(NW_FAILED);
            snapErr(fastFail ? "wifi no ap" : "wifi timeout");
            if (fastFail)
                LOG_PRINTF("[netradio] wifi fast-fail (reason=%u, %ums ago) -> next cred\n",
                              (unsigned)wifiRetryLastTerminalReason(),
                              (unsigned)(millis() - tm));
            if (!wifiHoldActive()) /* 复核 P2-2：AirPlay 等持有方在网时不拆（3s 让位宽限窗内防误杀） */
                WiFi.disconnect();
            s_nextRetryMs = millis() + WIFI_RETRY_GAP_MS;
        }
        break;
    }
    case NW_FAILED:
        if (s_wifiGaveUp)
            break; /* give-up 后停摆：等下一点播/重进页（wifiBegin 清旗） */
        if (millis() >= s_nextRetryMs)
        {
            xSemaphoreTake(s_statusMutex, portMAX_DELAY);
            uint8_t rc = s_status.retryCount + 1;
            s_status.retryCount = rc;
            xSemaphoreGive(s_statusMutex);
            if (rc <= WIFI_RETRY_MAX)
            {
                uint8_t n = wifiStoreCount();
                if (n)
                    s_wifiIdx = (s_wifiIdx + 1) % n; /* 轮换候选凭证（v2 凭据仓） */
                LOG_PRINTF("[netradio] wifi retry %u/%u (cred[%u])\n",
                              (unsigned)rc, (unsigned)WIFI_RETRY_MAX, (unsigned)s_wifiIdx);
                wifiBegin();
            }
            else
            {
                snapErr("wifi give up");
                s_wifiGaveUp = true; /* 停摆（防 rc 越界回绕复活；见静态注） */
                /* 2026-11-02 互审 P2-2：**不清 pendingPlay**——后台播放/页面等待仍需要
                 * 「网恢复即续播」；改由装载门看门狗用 !s_wifiGaveUp 排除受控重启，
                 * 并清退避重播锚（give-up 后 doPlay 只会空失败、还会把 rc 清零复活重试）。 */
                s_replayAtMs = 0;
                s_replayN = 0;
                LOG_PRINTF("[netradio] wifi give up (%u attempts)\n",
                              (unsigned)WIFI_RETRY_MAX + 1);
                if (g_wifiOwner == WIFI_OWNER_NETRADIO)
                    g_wifiOwner = WIFI_OWNER_NONE; /* v2.16：释放归属供天气自连（不断网，会话仍悬 */
                /* v8 顺序：先静息 hold（内部交还功放+读回确认+IO3 拉高=咔哒隔绝），
                 * 再 DAC 断电（断电噪声被关功放隔绝） */
                netStopIdleMuteHold();
                netDacPower(false); /* 附录 F：give-up 悬置窗口——无人再自动重试，不占 DAC */
            }
        }
        break;
    default:
        break;
    }
}

/* ===== 命令消费（任务上下文） ===== */
/* 暂停/续播翻转（NCMD_PAUSE 与 NCMD_PAUSE_SET 共用核；方案 §5.3.6）。
 * 暂停静音统一化（波段轮盘静音方案 §2.2，2026-11-03 用户定案）：ext/bg 不再豁免——
 * IO3=全系统静音脚且三声源互斥保证暂停时刻无他源在播，挂窗无误杀面（旧 §8-D5
 * 「页外窗被守卫撤销」前提随守卫收紧失效，守卫条件同步改为 !s_paused） */
static void doPauseToggle(void)
{
    /* 库 3.4.7 pauseResume() 翻转 m_f_running → 暂停后 isRunning()=false，
     * 旧守卫 if(isRunning()) 把"恢复"也拦死（第二次点击被静默丢弃，卡死暂停态）。
     * 正确条件=有流会话：运行中，或已暂停（连接仍在）；以库返回值为准对齐状态 */
    if (s_audio && (s_audio->isRunning() || s_paused))
    {
        if (s_audio->pauseResume())
        {
            s_paused = !s_paused;
            if (s_paused)
            {
                /* 暂停状态窗：暂停全程硬件静音（罩清缓冲 click+欠载循环噪声）——
                 * 前台/ext/bg 统一（方案 §2.2） */
                netHwMuteHold("pause");
            }
            else
            {
                /* 恢复=先播后放（用户拍板）：hold 幂等补罩（防暂停洞重进页窗不在）
                 * → 记过渡，主循环按首 PCM+ε/1.5s 锚点释放；s_pcmArmed 复位对齐
                 * doPlay 开播基线（互审必改 5：防暂停>2s 恢复瞬间撞看门狗重连） */
                s_pcmArmed.store(false);
                s_noPcmAnchorMs = millis(); /* 失武装锚同步刷新（互审 P1-3：恢复宽限 8s） */
                s_feBfBase = s_audio ? s_audio->inBufferFilled() / 1024 : 0;
                netHwMuteHold("resume");
                s_hwMuteRelMs = millis();
                s_hwMutePcmMs.store(0);
            }
            snapPlay(s_paused ? NP_PAUSED : NP_PLAYING);
            LOG_PRINTF("[netradio] pauseResume -> %s\n", s_paused ? "paused" : "playing");
        }
        else
        {
            s_paused = false; /* 库拒绝（无流会话，如 stopSong 后残留标志）：对齐本地 */
            netHwMuteRelease("pause-rej"); /* 无流会话=窗必撤（互审 D） */
        }
    }
}

static void handleCmd(const NetCmd &c)
{
    switch (c.id)
    {
    case NCMD_PAGE_ENTER:
    {
        /* 任务创建在 netradio_cmd_page_enter()（外部入口，防 --gc-sections 回收
         * 仅被队列引用的任务体）；此处只做会话态与 WiFi 启动 */
        LOG_PRINTF("[netradio] cmd PAGE_ENTER (taskRunning=%d wifi=%d)\n",
                      (int)s_taskRunning, (int)(WiFi.status() == WL_CONNECTED));
        snapErr(""); /* §7.13 码审 P2-1：进页=新会话，清上次会话遗留 errInfo（防自愈成功后顶栏恒 ERR） */
        s_replayN = 0; /* §7.15：进页=新会话，退避轮次与在途锚一并清（重获完整 5 轮预算） */
        s_replayAtMs = 0;
        if (s_extMode.load())
            extStopFull("page-enter", EXT_END_SUPERSEDED); /* 进页=明确意图切换音源（方案 §5.3.10） */
        wifiKeepCancel(s_wifiKeep); /* §17.15：窗口期重进页=无条件取消延时关断（含
                                       wifiBegin 早退路径，互审 P2-1） */
        /* 音量真源读同步（方案 §3.7.1 演进，分源方案 §3.2）：独立模式取网收槽（互不对齐），
         * 统一模式=gvol（传统收音机调过音后，进本页对齐全局值） */
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        s_status.volume = volmap_get_net();
        xSemaphoreGive(s_statusMutex);
        /* 后台回灌（音量失灵修复 §A，互审 P1-5）：bg 播放期间传统收音机页调过音时，
         * 音频链还停在旧档——幂等回灌一次（差异才写，避免打断） */
        if (s_audio && (int)s_audio->getVolume() != (int)volmap_to_net(s_status.volume))
            s_audio->setVolume(s_status.muted ? 0 : volmap_to_net(s_status.volume));
        s_wifiWant = true;
        s_tzKicked = false; /* 会话 SNTP 触发标志复位（方案 §4 会话定义=PAGE_ENTER） */
        /* v2.16 后台接管：正播/暂停中重进页 → 只恢复会话，不断流重连（§18.6）。
         * §30.2：bgTakeover 判定必须先按运行位算完（偏好不得参与接管判定），
         * 分支尾才恢复偏好——两分支均 s_bgPlay=pref：偏好=开时重进页后离页继续播
         * （用户要的「记住」），=关时与旧行为全同 */
        bool bgTakeover = s_bgPlay.load() &&
                          (s_paused || (s_audio && s_audio->isRunning()));
        netlogo_init(); /* 台标图会话(重)进入：失效 LRU 延后在此释放；bg 接管幂等（方案 §4） */
        if (bgTakeover)
        {
            s_bgPlay = s_bgPref;
            s_stopWant = false; /* 对齐 cmd_bg_play(true) 语义：防满队未消费的 stopWant 在离页兜底掐掉刚恢复的后台（互审 P1-2） */
        }
        else
        {
            s_bgPlay = s_bgPref; /* 冷进页同样恢复偏好（§30.2） */
            /* §7.34 跳转竞态修复：收藏跳转已先 pack 目标播放槽（favPlay 新序）——
             * 此时不再挂「自动播上次台」，否则上次台（可能连不上的死台）的
             * connect/5×3s 退避排在目标之前，页面长时间停留在错误台的重试态=
             * 「跳过去节目不显示」。槽非空=跳转目标在场，交给播放槽消费点直
             * 播目标；空槽=普通进页，维持上次台自动播语义。 */
            if (cast_play_cat(s_playReqPack.load()) == -2)
                s_pendingPlay = true; /* 进页自动播上次分类的上次台（语义下沉到任务侧：
                                         UI 层不再发 play(-1)，避免与定点 play 的槽竞态） */
        }
        if (WiFi.status() != WL_CONNECTED)
            wifiBegin();
        else
        {
            g_wifiOwner = WIFI_OWNER_NETRADIO; /* 已连复用也必须接管归属：否则他方迟到的
                                                  PAGE_LEAVE 会按 owner==self 断掉本会话（真机竞态实测） */
            WiFi.setSleep(false); /* §17.15：窗口期关联处于 modem sleep，接管即恢复流低时延档（互审 P1-3） */
            snapWifi(NW_CONNECTED);
        }
        /* 2.25.0：进页自动播延迟 500ms——页面创建/LVGL 对象树在 LVGL 任务并发进行，
         * 立即 doPlay 会撞创建窗（播客 373 行首帧更重）导致 ensureAudio 水位门失败
         * 并进入重试环。延迟让页面创建收尾（UI 仍显示「启动中」）。 */
        vTaskDelay(pdMS_TO_TICKS(500));
        break;
    }

    case NCMD_PAGE_LEAVE:
        if (c.gen != s_pageGen.load()) /* 迟到命令丢弃（对齐 radio_cmd_page_leave 协议） */
            break;
        LOG_PRINTLN("[netradio] cmd PAGE_LEAVE (stop+WIFI_OFF)");
        if (s_bgPlay.load() || s_extMode.load())
        {
            /* v2.16 后台播放：仅结束会话，不停流/不断网（wifiWant 保持供自愈链）。
             * ext 外源会话同语义（方案 §5.3.4：DLNA 推送不等价于页活动） */
            s_pageActive.store(false);
            s_stopIdle = false;
            netHwMuteRelease("leave-bg"); /* 前台暂停终结：窗撤（挂后台的暂停无声无爆音，窗不占线） */
            LOG_PRINTLN("[netradio] PAGE_LEAVE bg/ext: keep playing");
            break;
        }
        s_playReqPack.store(0); /* 未执行的播放请求作废 */
        s_replayAtMs = 0; /* §7.15：退避重播锚随页作废（防跨会话泄漏） */

        /* §13.8 守卫：推送会话在持（抢页切走后的网收页 DELETE 是迟到 false 写者）
         * 不得交还功放闸——否则覆盖 take 的 true=推送无声 */
        if (!cast_arb_active())
            radio_cmd_amp_hold(false); /* 功放闸门交还（在代际校验内：同页重入的旧 DELETE 被丢弃，不误关功放） */
        netHwMuteRelease("leave"); /* 前台暂停终结：窗撤（!bg 分支；流悬置洞不碰=既有挂账）；stopIdle 旗随页清 */
        s_stopIdle = false;
        if (s_audio && s_audio->isRunning()) /* 2.23.81 回退：暂停守卫收编（||s_paused）与 80 版漂移崩时间相关，二分止损——暂停洞（流悬置）另行修复 */
            s_audio->stopSong();
        s_pendingPlay = false;
        s_paused = false; /* 互审四轮 P1-5：原不清暂停位——busy 守卫会把收集永久 defer */
        requestCollectAudio(); /* 刀3：退页也收集音频（互审四轮 P0-1）→ 回 S4 ~62K */
        s_taskExitReq.store(true); /* 页已退=任务一并退栈 */
        netDacPower(false); /* 附录 F：停播终态拉低 DAC（先于 IDLE 快照发布） */
        snapPlay(NP_IDLE);
        netlogo_shutdown(); /* 台标图：停任务（join≤2s），先于 WiFi 拆除（方案 §4 P0-4）；LRU 延后释放 */
        s_wifiWant = false;
        if (g_wifiOwner == WIFI_OWNER_NETRADIO && WiFi.status() == WL_CONNECTED)
        {
            /* §17.15：退页不立即断网——保关联 WIFI_IDLE_KEEP_MS（modem sleep 省电）；
             * 窗口内重进页=接管秒连；到期/他方请求释放才真关（wifiIdleCloseNow） */
            wifiKeepSleepArm(); /* §7.30 BUG-3：低水位不进 modem sleep */
            wifiKeepArm(s_wifiKeep, millis());
            LOG_PRINTLN("[netradio] PAGE_LEAVE: wifi keep window armed");
        }
        else if (g_wifiOwner == WIFI_OWNER_NETRADIO)
        {
            WiFi.disconnect(true); /* 未关联（FAILED/give-up）：无窗口可保，直接拆除（原行为） */
            WiFi.mode(WIFI_OFF);
            g_wifiOwner = WIFI_OWNER_NONE;
        }
        else /* Weather 已接管会话：迟到的断网只让位，不动射频（方案 §3.3） */
            LOG_PRINTLN("[netradio] skip WIFI_OFF (owner != netradio)");
        snapWifi(NW_OFF);
        nvsFlush(); /* 离页统一落盘（对齐 Radio 惯例） */
        s_pageActive.store(false);
        break;

    case NCMD_STOP:
    {
        /* v2.16 完整收尾（§18.6 P0-4）：任何 STOP（页内/外部/睡眠）=会话终结全交还，无功放/WiFi 残留。顺序：停流 → 清暂停 → 先罩 NP_IDLE（OTA/Sleep 屏障预算） → 交还功放 → 清 bg/wifiWant/播放槽 → 最后断网 */
        LOG_PRINTLN("[netradio] cmd STOP (full teardown)");
        /* ext 外源会话一并终结（方案 §5.3.3 清理写点：OTA/睡眠/AirPlay 仲裁/DLNA 页
         * 停止都经此口）。暂停中 Stop 与网收既有「暂停洞」（流悬置，2.23.81 回退预算
         * 保护的挂账）同语义——不动共享守卫，下次 doPlay 的 stopSong/重连自愈 */
        bool wasExt = s_extMode.load(); /* 终态全收判据（§7.5）：清零前取样 */
        s_extMode.store(false);
        s_podMode.store(false); /* 2.26.39：STOP 后清连播旗——防停播后旧流迟到 EOF 触发连播复活 */
        s_extIntent.store(false); /* 会话终结（互审三轮 P1-B） */
        s_extEnd[s_extTag.load()].store((int)EXT_END_SUPERSEDED); /* v3.0：按会话归属落槽（无条件写=防僵尸 URL 重播语义保持，NetRadio.h §5.3.3） */
        s_extArmed = false;
        s_extSeekable.store(false); /* 码审 P2-12：跨会话残值清位（对齐 extStopFull） */
        if (s_audio && s_audio->isRunning()) /* 2.23.81 回退：暂停守卫收编（||s_paused）与 80 版漂移崩时间相关，二分止损 */
            s_audio->stopSong();
        s_paused = false; /* 修暂停态残留（isRunning 在暂停态恒假） */
        s_pendingPlay = false;
        netlogo_shutdown(); /* 台标图：先置失效旗（UI 藏图）再停任务，先于 snapPlay/断网（方案 §4 复核 P2-2） */
        if (!cast_arb_active()) /* §13.8 守卫：推送在持不交还功放（被抢占的 STOP 终态） */
            radio_cmd_amp_hold(false);
        /* v8 静息静音：页活跃=先交还功放（读回确认 IO10 关）再 IO3 拉高（咔哒被隔绝）；
         * 页非活跃（OTA/深睡屏障/bg 已清）=撤窗原语义（深睡 pad hold 随后接管）。
         * netDacPower 挪在其后=5102 断电噪声也被关功放隔绝 */
        if (s_pageActive.load())
        {
            s_stopIdle = true;
            uint32_t t0 = millis();
            while (radio_amp_is_on() && millis() - t0 < 300) /* API 读点：脉冲期不误判（P1-3） */
                vTaskDelay(pdMS_TO_TICKS(5));
            netHwMuteHold("stop-idle");
        }
        else
        {
            s_stopIdle = false;
            netHwMuteRelease("stop"); /* 会话终结=窗撤（深睡屏障 barrierNetIdle 亦走此路径） */
        }
        netDacPower(false); /* 附录 F：停播终态拉低 DAC（v8：断电在功放关+IO3 静音之后=噪声隔绝） */
        snapPlay(NP_IDLE);
        s_bgPlay = false;
        s_stopWant = false;
        s_wifiWant = false;
        /* §7.9 刀C2（互审 P1-1）：清播放槽改条件式——仅当播放意图比本次停止旧（接管链
         * stopStream 投出的 STOP 在 netradio_cmd_play 写槽后到时，新本地意图须存活；
         * 单原子打包读出比较，无 TOCTOU）。seek 槽一并作废（互审 P2-5 跨会话残留） */
        {
            uint64_t pr = s_playReqPack.load();
            if (!cast_play_survives_stop(pr, s_stopWantMs.load()))
                s_playReqPack.store(0);
        }
        s_seekReqSec.store(NET_SEEK_NONE);
        if (g_wifiOwner == WIFI_OWNER_NETRADIO && WiFi.status() == WL_CONNECTED)
        {
            /* §17.15：STOP 同样改挂延时锚（radioCreate 互斥/轮盘切传统波段/Sleep 屏障）；
             * 深睡屏障另有 FORCE_OFF 立即释放，不依赖锚到期 */
            wifiKeepSleepArm(); /* §7.30 BUG-3：低水位不进 modem sleep */
            wifiKeepArm(s_wifiKeep, millis());
            LOG_PRINTLN("[netradio] STOP: wifi keep window armed");
        }
        else if (g_wifiOwner == WIFI_OWNER_NETRADIO)
        {
            WiFi.disconnect(true);
            WiFi.mode(WIFI_OFF);
            g_wifiOwner = WIFI_OWNER_NONE;
        }
        /* 终态全收（§7.6 v2 刀3）：任何 STOP 都请求音频收集（页面态也收——
         * 音频对象 ~13K 不随「停了未收」滞留）；任务退栈仅 ext 终态/bg 停止
         * （页面任务留存供页内复用）。消费在循环顶收集点（busy 守卫，P0-A/P0-4） */
        requestCollectAudio();
        if (wasExt || !s_pageActive.load())
            s_taskExitReq.store(true);
        snapWifi(NW_OFF);
        break;
    }

    case NCMD_STOP_STREAM:
        /* 六修 §2.A T0 轻量停流：切源/切类「先停旧」专用——只停流+清复播意图，
         * 不动 bg 偏好/WiFi/功放/任务生命周期（页面在场、目录同步照常要网；
         * 与 NCMD_STOP 的全收尾语义互补）。ext 会话不经此口（DLNA 有自身终态链） */
        if (s_extMode.load())
            break;
        LOG_PRINTLN("[netradio] cmd STOP_STREAM (stream only)");
        if (s_audio)
        {
            if (s_paused && !s_audio->isRunning())
                s_audio->pauseResume(); /* 暂停洞：恢复运行位才关得了流（同 T1） */
            if (s_audio->isRunning())
                s_audio->stopSong();
        }
        s_paused = false;
        /* v8：不碰 IO3（零边沿原则）——切源间隙 5102 不断电+无数据=静音输出无噪声源，
         * 挂/撤 IO3 窗都只白添一声边沿咔哒；新 PLAY 的 doPlay 过渡链照常接管 */
        s_pendingPlay = false;
        s_replayAtMs = 0;
        s_replayN = 0;
        s_stallStop = false;
        snapErr("");
        snapPlay(NP_IDLE);
        break;

    case NCMD_WIFI_FORCE_OFF:
        /* §17.15：空闲窗口立即释放（netSvc OTA 会话/门户入口/深睡屏障请求）。
         * 双门：owner 必须归自己或无主（防误拆 OTA/PROV 会话连接）+ 仅窗口真空闲
         * （页活动/后台播/借位中/升级在途）——任一不满足 no-op，请求方超时后
         * 回落原借用等待逻辑 */
        if (g_wifiOwner != WIFI_OWNER_NETRADIO && g_wifiOwner != WIFI_OWNER_NONE)
        {
            LOG_PRINTLN("[netradio] FORCE_OFF: owner busy, noop");
            break;
        }
        if (s_wifiWant || s_pageActive.load() || s_bgPlay.load() || s_extMode.load() ||
            wifiHoldActive() || ota_busy())
        {
            LOG_PRINTLN("[netradio] FORCE_OFF: busy, noop");
            break;
        }
        wifiIdleCloseNow("force release");
        break;

    case NCMD_VOLUME:
    {
        /* v 语义=全局音量 0-31（方案 §3.7）：模块内单向映射到芯片 0-21；
         * 静音门：muted 时芯片写 0（修复存量缺陷——静音中调音会直接出声），
         * 解除静音由 NCMD_MUTE 恢复映射值；写真源 VolumeMap 供另一台读同步 */
        int v = (int)c.arg0;
        if (v < 0) v = 0;
        if (v > 31) v = 31;
        bool muted;
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        s_status.volume = (uint8_t)v;
        muted = s_status.muted;
        xSemaphoreGive(s_statusMutex);
        if (s_audio) s_audio->setVolume(muted ? 0 : volmap_to_net((uint8_t)v));
        volmap_notify_net((uint8_t)v); /* 分源模式：写回网收槽（分源方案 §3.2） */
        LOG_PRINTF("[netradio] vol g=%d -> net=%d muted=%d\n", v,
                      (int)volmap_to_net((uint8_t)v), (int)muted); /* 取证（音量失灵修复 §A） */
        break;
    }

    case NCMD_PAUSE:
        doPauseToggle(); /* 翻转制（网收页单击语义） */
        break;

    case NCMD_PAUSE_SET:
        /* DMR 幂等暂停置位（方案 §5.3.6）：差分当前态，连发不反转（互审 P1-4） */
        if (s_paused != (bool)c.arg0)
            doPauseToggle();
        break;

    case NCMD_EXT_ENTER:
    {
        /* ext 会话 ensure（方案 §5.3.1）：WiFi 意图先行，不置 pageActive。
         * 任务创建在外部入口 netradio_cmd_ext_enter()（对齐 page_enter 惯例） */
        LOG_PRINTF("[netradio] cmd EXT_ENTER (wifi=%d)\n", (int)(WiFi.status() == WL_CONNECTED));
        wifiKeepCancel(s_wifiKeep); /* 取消挂着的延时关网窗（ext 收尾会重挂） */
        s_wifiWant = true;
        if (WiFi.status() != WL_CONNECTED)
            wifiBegin();
        else
        {
            g_wifiOwner = WIFI_OWNER_NETRADIO; /* 已连复用也接管归属（对齐 PAGE_ENTER 853 注） */
            WiFi.setSleep(false);
            snapWifi(NW_CONNECTED);
        }
        break;
    }

    case NCMD_PLAY_EXT:
    {
        /* ext 外源播放受理（方案 §5.3.2）：置会话位+挂 pending，WiFi/IP 就绪门由
         * wifiMachine 现成链路消费（对齐选台 IP 门 v2.5）——URL 由 doPlay 现读旁路槽 */
        LOG_PRINTLN("[netradio] cmd PLAY_EXT");
        s_extIntent.store(false); /* 会话已成立（互审三轮 P1-B） */
        s_stallStop = false; /* 受理=明确意图：退避停播位清除（对齐 netradio_cmd_play） */
        /* §7.8 刀1/刀2（互审 P1-2/P1-5 定点）：新会话受理=旧终态与新会话收集一并
         * 作废——SUPERSEDED 门闩不清会被 Dlna::tick 500ms 静默消费成 STOPPED（跨会话
         * 污染 DMR+诱发控制点重发 Play/Pause 拉锯）；收集请求不清则会话存活期
         * busy 恒真刷屏。作废点只能放 PLAY_EXT（放 EXT_ENTER 有队列满丢 PLAY_EXT
         * 漏洞=收集无兜底，破坏「任何停止最终都收到」；本会话终结路径会重新置位）。
         * v3.0：只清「本次入参 tag」的槽（他人槽的旧终态不属于本会话，不清） */
        s_extTag.store((uint8_t)c.arg0);
        s_extEnd[(uint8_t)c.arg0].store((int)EXT_END_NONE);
        s_collectReq.store(false);
        s_lastCtorTryMs = 0; /* 码审 P1-2：新会话立即可试构造，不等上轮失败残留间隔 */
        s_seekReqSec.store(NET_SEEK_NONE); /* 互审 P2-5：上一曲残留 seek 不得落本曲 */
        s_wdN = 0;
        s_d3N = 0; /* ext 新会话=用户意图：D.3 停摆专账清（互审 P2-6） */
        s_gateSkipN = 0;
        s_extMode.store(true);
        s_extSeekable.store(false); /* 新流未探测，先不可 seek（时长采样后翻真） */
        s_pendingPlay = true;
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        extId3ClearAll();
        xSemaphoreGive(s_statusMutex);
        snapPlay(NP_CONNECTING);
        break;
    }

    case NCMD_RESTORE_BG:
    {
        /* 2.26.2 订阅强制刷新后的页外恢复：want/bg 运行位是模块内单写者，
         * 只能由任务上下文置位（互审 P1-A：外部直写会留僵尸 want）。 */
        s_wifiWant = true;
        if (!s_pageActive.load())
            s_bgPlay = s_bgPref; /* 页外回置运行位；偏好关=用户刷新期间关了后台，不复活 */
        s_paused = false;
        s_stopIdle = false;
        s_stallStop = false;
        s_replayN = 0;
        s_replayAtMs = 0;
        LOG_PRINTF("[netradio] cmd RESTORE_BG (page=%d bgPref=%d)\n",
                      (int)s_pageActive.load(), (int)s_bgPref);
        break;
    }

    case NCMD_MUTE:
    {
        bool muted = (bool)c.arg0;
        uint8_t vol;
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        s_status.muted = muted;
        vol = s_status.volume;
        xSemaphoreGive(s_statusMutex);
        if (s_audio) s_audio->setVolume(muted ? 0 : volmap_to_net(vol));
        break;
    }

    case NCMD_FLUSH: /* 强制落盘（休眠屏障；无脏值时 nvsFlush 空转） */
        nvsFlush();
        break;

    case NCMD_SET_SRC: /* 播放源切换（方案 §3.2/§5：任务侧写 NVS + 快照，UI 乐观更新+快照确认） */
    {
        uint8_t ns = (uint8_t)c.arg0;
        if (!netSrcValid(ns))
            break;
        s_src = ns;
        if (s_prefsOpen)
            s_prefs.putUChar("src", s_src); /* 低频小键即时提交 */
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        s_status.src = s_src;
        xSemaphoreGive(s_statusMutex);
        LOG_PRINTF("[netradio] src=%u\n", (unsigned)s_src);
        break;
    }
    }
}

static void onAudioEvent(const Audio::msg_t &m); /* 事件处理定义在文件尾（回调区） */

extern "C" bool audioI2sChanAvailable(void); /* §7.32 M-B：Audio.cpp 停车通道在场查询（刀一共享接口） */

/* ===== Audio 懒装载（2026-09-28 内存守门） =====
 * I2S 驱动装载 + InBuffer(30K) + 解码器工作区(~29K) 都要大块内部 RAM；配网热点未
 * 释放/碎片严重时构造 Audio 会在库内/IDF 内空指针崩溃（真机 LoadProhibited 实测：
 * i2c_cmd_allocate malloc NULL 后被直接解引用）。水位不足不构造，报"内存不足"优雅
 * 降级，等收配网/他方释放后下圈自动装载。 */
static bool ensureAudio(void)
{
    if (s_audio)
        return true;
    uint32_t freeInt = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    uint32_t maxblk = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    /* §7.32 M-B：认领旁路——停车 I2S 通道在场时装载走认领（零新建=零大块 DMA
     * 需求），门降为 (8K,512B)（仅剩 ctor 小额内部开销）；无停车通道才按新建
     * 梯的 (28K,6K) 拦。真机 sweep 实证：门在 dmaLargest 690~980B 上无限打转
     * 挡死本可成功的认领装载（STALL 形态，页面静默无反馈）。 */
    bool adoptOk = audioI2sChanAvailable();
    uint32_t minBlk = adoptOk ? 512 : NET_AUDIO_MIN_BLOCK;
    /* 2.25.0：认领分支 minFree 8K→6K——首集播放后 I2S/DMA（~16K 内部）已在位，
     * 切下一集时 free 常态 7~7.6K（真机实锤），8K 门把本可成功的二次装载挡死，
     * 表现为同 URL 反复 doPlay/无 first-pcm。ctor 实测 sizeof=3112，6K 留 2K 余量；
     * 真正 OOM 仍走原失败收尾。 */
    uint32_t minFree = adoptOk ? 6144 : NET_AUDIO_MIN_FREE;
    if (maxblk < minBlk || freeInt < minFree)
    {
        static uint32_t s_holdWarnMs = 0;
        if (millis() - s_holdWarnMs > 2000)
        {
            s_holdWarnMs = millis();
            /* §7.8 刀3（码审 P1-1 落点修正）：补 DMA 维度——i2s_alloc_dma_desc
             * 失败在 DMA-cap 内部堆，INTERNAL 三值不覆盖（真机 9.5s 风暴归因据） */
            LOG_PRINTF("[netradio] audio hold%s: free=%u maxblk=%u < (%uK,%uK) dmaFree=%u dmaLargest=%u\n",
                          adoptOk ? "(adopt)" : "",
                          (unsigned)freeInt, (unsigned)maxblk,
                          (unsigned)(minFree / 1024),
                          (unsigned)(minBlk / 1024),
                          (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
                          (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));
            snapErr("内存不足");
        }
        return false;
    }
    /* §7.8 刀3（码审 P1-2 移位）：构造重试最小间隔放水位门后——门前节流会让内存
     * 充足的重试拍也被 doPlay 标「内存不足」（误导）；只节流昂贵的构造。
     * s_lastCtorTryMs 文件级（PLAY_EXT 受理复位=新会话立即可试，不等残留间隔） */
    {
        extern uint32_t s_lastCtorTryMs; /* 文件尾定义（NetRadio 静态区） */
        uint32_t now = millis();
        if (s_lastCtorTryMs != 0 && now - s_lastCtorTryMs < 100)
            return false;
        s_lastCtorTryMs = now;
    }
    /* §7.11 v2-24（互审 P1-3 定案）：网收会话内存模式——把「≤4096B 的 malloc 走内部
     * 堆」的运行期阈值降到 512B，Audio 对象（DWARF 实测 3088B）/sslclient_context
     * （2096B）/decoder 壳（64~944B）自动进 PSRAM（6.6MB 空闲），构造期内部堆消耗
     * 显著回落=进网收离开 abort 崩溃线。安全论证（码审修正口径）：IDF flash 写窗内
     * 关 cache 时外部 RAM 同区域一并不可访问——安全靠 flash API 自挂起双核，任务上下
     * 文经 flash API 即安全；显式 cap（I2S DMA=DMA|INTERNAL/FreeRTOS pvPortMalloc/
     * mbedTLS 内部分配）均不走阈值。**512 是下限**：LittleFS cache=512B/NVS 页块 512B
     * 贴线，阈值再低会把 flash 写源缓冲搬进 PSRAM=写窗内不可读。写者对本模块与
     * §17.21 轮盘创建窗（探针协作恢复 512，RadioUiWheel.cpp）；不变式：512 当且仅当
     * Audio 对象存在或装载在途（轮盘窗内临时 1，关闭即归还）；恢复点=collectExtTerminal
     * 卸载 + 装载失败就地恢复（码审 P1-1）。 */
    heap_caps_malloc_extmem_enable(512);
    LOG_PRINTLN("[heapwin] extmem 512 <- audio-load (netradio task)"); /* §7.13.5 取证：512 漂移归因锚 */
    {
        /* 码审 P2-2：失败重试 100ms 节流下本段最坏 20 行/秒——并入 2s 限频 */
        static uint32_t s_lastMemModeLogMs = 0;
        uint32_t nowMs2 = millis();
        if (s_lastMemModeLogMs == 0 || nowMs2 - s_lastMemModeLogMs >= 2000)
        {
            s_lastMemModeLogMs = nowMs2;
            LOG_PRINTF("[netradio] extmem 512 (int=%u/%u psram=%u) sizeof(Audio)=%u\n",
                          (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                          (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                          (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                          (unsigned)sizeof(Audio));
        }
    }
    s_audio = new Audio(); /* 构造只建互斥量 + InBuff；setPinout 装 I2S 并起音频任务 */
    s_audio->suppressAutoReconnect(true); /* v2-10：库内自愈事件化——重连收口本任务单写者（断流死机加固 §2.2） */
    /* 响度对齐（docs/网收响度对齐方案.md §4.3）：挂线必须在 setPinout 之前——
     * setPinout 出口即 startAudioTask，之后赋值 std::function 曲线与音频任务每 tick
     * 的 calculateVolumeLimits 读取并发，有撕裂读风险；此刻任务未创建，零副作用 */
    s_audio->setVolumeCurve([](float t) {
        return volmap_net_curve_db(t, volmap_net_trim_eff_db()); /* eff：独立模式 trim 旁路（分源方案 §3.2） */
    });
    if (!s_audio->setPinout(PIN_I2S_BCLK, PIN_I2S_LRC, PIN_I2S_DOUT))
    {
        /* I2S 通道创建失败（互审 P2-2）：就地析构，防后续 delete 踩半初始化对象。
         * §7.8 码审 P1-1：风暴现场在此（不在 cast 门点）——失败即打 DMA/内部双维
         * 水位（2s 限频），9.5s 装载风暴归因据 */
        static uint32_t s_lastI2sFailMs = 0;
        if (s_lastI2sFailMs == 0 || millis() - s_lastI2sFailMs >= 2000)
        {
            s_lastI2sFailMs = millis();
            LOG_PRINTF("[netradio] i2s init fail: intFree=%u maxblk=%u dmaFree=%u dmaLargest=%u\n",
                          (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                          (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                          (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
                          (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));
        }
        delete s_audio;
        s_audio = nullptr;
        /* 码审 P1-1：装载失败=会话内存模式终结——不恢复则全系统 ≥512B malloc 永久
         * 滞 PSRAM 直到重启（collect 的恢复行在 gone 分支内，s_audio=null 不达） */
        heap_caps_malloc_extmem_enable(APP_EXTMEM_THRESHOLD);
        LOG_PRINTLN("[heapwin] extmem 4096 <- i2s-fail");
        snapErr("i2s init fail");
        return false;
    }
    s_audio->setConnectionTimeout(3000, 6000);
    /* 3.4.7：setBufsize 已移除，InBuffer.init() 自动定尺寸（有 PSRAM 走 PSRAM，
     * HLS 段间余量由库内部水位管理）；事件回调为静态成员，装载后接一次即可 */
    Audio::audio_info_callback = onAudioEvent;
    s_audio->settings.SPECTRUM = true; /* v2-7：内置 FFT 频谱（播放页波形表用；CPU PIE ≪1%） */
    /* DMA 档位不再在此覆写（互审 P2-14：原 `settings.DMA_DESC_NUM=8` 是死赋值——
     * setPinout→i2s_config 已在上方跑完（降档梯读 settings 在 Audio.cpp:6157），
     * 此处写入只影响「日后重排顺序」的假行为）。档位唯一真源=Audio.h
     * audioSettings::DMA_DESC_NUM（当前 12=24K/69ms 用户试听档；降档梯
     * {12,8,4,2} 兜底碎片，见 PATCHES.md v2-35） */
    s_audio->setAudioTaskCore(1); /* v2-12（D.2 第二步，A/B 消融定向）：音频任务 core0→core1。
                                     实证：buf 有水(400~600K)仍 pcmDrops 频发（maxGap 2.5s），
                                     三嫌疑（按键/FPS/串口）消融全关后依旧 → core0 上 WiFi/lwip
                                     RX 风暴（prio23/18）饿死 prio2 音频任务。core1 仅 LVGL(prio1)，
                                     音频不再被 RX 风暴抢占。作者注释本就推荐与 ARDUINO 核异核 */
    s_audio->setVolumeSteps(21);
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    uint8_t vol = s_status.volume;
    bool muted = s_status.muted;
    xSemaphoreGive(s_statusMutex);
    s_audio->setVolume(muted ? 0 : volmap_to_net(vol)); /* 装载即带静音门（方案 §3.7） */
    /* 码审 P2-3：maxblk 用装载后现场值（入口捕获值是构造前快照=验收证据失真） */
    LOG_PRINTF("[netradio] audio up, heap=%u maxblk=%u inbuf=%uK psram=%u/%u\n",
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                  (unsigned)(s_audio->getInBufferSize() / 1024),
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    snapErr("");
    return true;
}

/* ===== 看门狗重连公共体（docs/网收可视化音量无关与解码停摆看门狗误杀修复方案.md
 * §7.2，互审 P1-6/P1-7：D.1/D.3 共用，定序=水位门 → 门账 → 风暴账（调用方）→ 重连）==== */
/* 水位门（§2.5，复用 NET_AUDIO_MIN_* 构造门判据）：不过门=门账 +1（≥5→「内存紧张」
 * 终态全收，含 collect 音频）；被门挡下不计风暴账/不开 netlogo 静默窗（「不算一次
 * 重连」，防门跳过循环 ~3 拍就撞风暴终态且错误文案错——互审 P1-6 抢占问题）。
 * 返回 true=门过可重连；false=被挡（保留触发语义：pendingPlay 不置，看门狗下轮再来） */
static bool netWdGateOk(void)
{
    uint32_t blk = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    uint32_t fre = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (blk >= 2 * 1024 && fre >= 6 * 1024)
    {
        s_gateSkipN = 0;
        return true;
    }
    if (++s_gateSkipN >= 5)
    {
        /* 终态全收：水位门停播也收音频（互审四轮 P0-1）；静息静音先行（断电噪声
         * 防护，2026-11-04 用户报内存不足大量噪声实锤）；附录 F：终态拉低 DAC */
        s_stallStop = true;
        snapErr("内存紧张，请重新选台");
        netStopIdleMuteHold();
        if (s_audio)
            s_audio->stopSong();
        requestCollectAudio();
        netDacPower(false);
        snapPlay(NP_IDLE);
        s_reconnFlag.store(false);
    }
    else
    {
        LOG_PRINTF("[netradio] reconnect gate skip #%d (blk=%u free=%u)\n",
                      s_gateSkipN, (unsigned)blk, (unsigned)fre);
    }
    return false;
}

/* 门过后的重连动作（D.1/D.3 共用；遥测账+netlogo 静默窗+stopSong+pendingPlay） */
static void netWdReconnectGo(void)
{
    if (s_podMode.load()) /* 2.25.0 播客：文件失败即终态，不重连（防低堆重试环） */
    {
        s_podMode.store(false);
        s_recnWd++;
        s_reconnFlag.store(true);
        if (s_audio) s_audio->stopSong();
        s_pcmArmed.store(false);
        snapPlay(NP_IDLE);
        snapErr("播放中断");
        netradio_cmd_stop();
        return;
    }
    s_recnWd++;
    s_reconnFlag.store(true); /* netlogo 静默窗开（§2.3） */
    if (s_audio)
        s_audio->stopSong();
    s_pcmArmed.store(false);
    s_noPcmAnchorMs = millis(); /* 失武装锚刷新：重连后同样吃 8s 未武装宽限 */
    s_feBfBase = s_audio ? s_audio->inBufferFilled() / 1024 : 0;
    s_pendingPlay = true; /* 主循环立即 doPlay 重连（v2-6 重试链路复用） */
    snapPlay(NP_RECONNECT);
}

/* ===== 任务主循环 ===== */
static void netRadioTask(void *)
{
    /* §7.16/#4 v3：newlib FILE 槽池全局共享——main.cpp 已建 32 个（本处复用同池
     * 幂等，再把池高水位推一档）；真机 abort 链 netRadioTask→configGetNetStationById
     * →FS::open→__sfp→lock malloc OOM（stress 三轮实锤）。
     * §7.30 BUG-2 补门：本块紧随 Audio 构造（装载窗地板），地板上 fopen 自身就是
     * abort 点（v2.23.187 回归实锤 lock_init_generic malloc NO_MEM）——largest<8K
     * 跳过（main 的 boot 期预建 32 槽仍在，推高水位等窗退后的下一会话）。
     * v2.23.188 回归二实锤：2K 门过检后 LVGL 页面创建并发吃穿地板仍 abort——
     * 提到 8K（非关键路径，纯池预建，跳过无功能损失）。 */
    if (heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) >= 8192)
    {
        FILE *keep[12];
        int n = 0;
        for (int i = 0; i < 12; i++)
        {
            char p[32];
            snprintf(p, sizeof(p), "/cfg/net/probe%02d.tmp", i);
            keep[i] = fopen(p, "r");
            if (keep[i])
                n++;
        }
        for (int i = 0; i < 12; i++)
            if (keep[i])
                fclose(keep[i]);
        LOG_PRINTF("[netradio] newlib FILE slots preinit: %d/12\n", n);
    }
    else
    {
        LOG_PRINTF("[netradio] FILE slots preinit skipped: cliff largest=%u\n",
                      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    }

    /* 内存批 1 B5：ext 旁路五槽 BSS→PSRAM 堆（一次 calloc 常驻；总 ~805B）。
     * 两级全败=槽禁用：cmdPlayExt 拒收（写侧 2525 防御）+读侧/ID3 跳过，禁 NULL 解引用。 */
    {
        if (!s_extReqUrl)
            s_extReqUrl = (char *)psCallocSafe(EXT_REQ_URL_CAP);
        if (!s_extReqTitle)
            s_extReqTitle = (char *)psCallocSafe(EXT_REQ_TITLE_CAP);
            /* v3.1：user/pwd 凭据改模块级静态（下），任务退栈不清——PSRAM 槽形态会
             * 随 STOP 退栈释放丢写（真机实证：set_auth 写→STOP→任务重建→读到空） */
        if (!s_extId3Title)
            s_extId3Title = (char *)psCallocSafe(EXT_ID3_CAP);
        if (!s_extId3Artist)
            s_extId3Artist = (char *)psCallocSafe(EXT_ID3_CAP);
        if (!s_extId3Album)
            s_extId3Album = (char *)psCallocSafe(EXT_ID3_CAP);
        if (!s_extReqUrl || !s_extReqTitle || !s_extId3Title || !s_extId3Artist || !s_extId3Album)
            LOG_PRINTLN("[netradio] ext bufs calloc FAIL (ext slots disabled)");
    }

    LOG_PRINTF("[netradio] task up, heap=%u\n",
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));

    for (;;)
    {
        /* 离页兜底（v3.1）：PAGE_LEAVE 命令可能在 connecttohost 阻塞期被满队丢弃，
         * 页面侧已在 netradio_cmd_page_leave() 先行置 pageActive=false——这里发现
         * "页面已走但会话仍在"就直接补一次收尾，功放/WiFi 不得泄漏。
         * §10 真机根修：ext 持有位豁免——定阅播放页 ext_enter 后浏览数分钟无
         * PLAY_EXT（extMode=false/pageActive=false/wifiWant=true 正中本条件），
         * 兜底自投 PAGE_LEAVE → 浏览期 WiFi 被拆（rc=-116/-110 实锤）。页面在场
         * =合法持网，收尾职责移交汇页的 ext_leave+stop 链 */
        if (!s_pageActive.load() && s_wifiWant && !s_bgPlay.load() &&
            !s_extMode.load() && !s_extHold.load())
            handleCmd(NetCmd{NCMD_PAGE_LEAVE, 0, 0, s_pageGen.load()});
        if (!s_pageActive.load() && s_stopWant.load()) /* v2.16 无损停止兜底（§18.6 P0-2） */
            handleCmd(NetCmd{NCMD_STOP, 0, 0, 0});

        /* IO3 硬件静音窗维护（暂停静音方案）：恢复过渡精准释放 + 一致性守卫。
         * 过渡=「先播后放」窗，释放条件=首 PCM 到达+ε 或 1.5s 锚点；过渡期再暂停
         * 则保窗只清戳（互审必改 1）。守卫条件含 !s_paused（互审必改 4），在
         * doPlay connecttohost 阻塞期不执行（同任务串行天然豁免，互审 B 已核） */
        if (s_hwMuteRelMs != 0)
        {
            uint32_t nowMs = millis();
            uint32_t pcmMs = s_hwMutePcmMs.load();
            bool due = (pcmMs != 0 && (uint32_t)(nowMs - pcmMs) >= NET_HW_MUTE_PCM_EPS_MS) ||
                       (uint32_t)(nowMs - s_hwMuteRelMs) >= NET_HW_MUTE_REL_MAX_MS;
            if (due)
            {
                if (s_paused)
                {
                    s_hwMuteRelMs = 0; /* 过渡期回到暂停态：状态窗保持，仅撤过渡 */
                    s_hwMutePcmMs.store(0);
                }
                else
                    netHwMuteRelease("resume");
            }
        }
        else if (s_hwMute && !s_paused && !s_stopIdle && !s_stallMuted)
        {
            /* 一致性守卫（方案 §2.2 收紧+静息豁免）：窗的合法态=「暂停位在挂」或
             * 「停播静息态」（页上无播=静音，直到起播/离页收口）；其余=漏枚举证据。
             * !s_stallMuted：断供静音闸在挂时豁免（播放态被闸=合法，恢复侧自放） */
            LOG_PRINTF("[netradio] hwMute LEAK page=%d paused=%d idle=%d -> release\n",
                          (int)s_pageActive.load(), (int)s_paused, (int)s_stopIdle);
            netHwMuteRelease("leak");
        }
        {
            /* 长暂停窗电平自愈（方案 §2.3，互审 P1-2 最小改动案）：IO3 两本账单向
             * （Radio 侧窗口关闭写 LOW 不查本侧账），暂停窗从数十秒扩到 ext/bg 分钟级
             * 后，任何 Radio 侧窗收口（cast force_clear/4s 自愈/hardcut）都会静默破窗。
             * 500ms 节流周期重断言（幂等：账 true 仅重写电平，无日志噪音）；旧注释
             * 「下一拍恢复」自愈实际不存在，本块补齐该防线 */
            static uint32_t s_reassertAt = 0;
            uint32_t nowMs = millis();
            if (s_hwMute && (uint32_t)(nowMs - s_reassertAt) >= 500)
            {
                s_reassertAt = nowMs;
                digitalWrite(PIN_SYS_MUTE, HIGH);
            }
        }

        rcTick(); /* 目录版本比对（门户修改自动失效重建） */
        NetCmd c;
        while (xQueueReceive(s_cmdQueue, &c, 0) == pdTRUE)
            handleCmd(c);

        /* 终态全收消费点（互审三轮 P0-A+四轮 P0-4）：命令排空后、退位判定前——
         * 无 Audio 成员帧（P0-A：栈内 delete=this UAF）；busy 守卫防误删同批
         * PLAY 的新会话（STOP+PLAY 同批：新会话在用对象则本次放弃，下次 STOP
         * 再收；页面 STOP 后页活不算 busy——音频对象 13K 就是要收的东西） */
        bool extIntentValid = s_extIntent.load() &&
                              millis() - s_extIntentMs.load() < 5000;
        if (s_collectReq.load())
        {
            bool busy = cast_collect_busy(
                s_audioUnloading.load(),
                s_audio && s_audio->isRunning(), s_paused,
                s_extMode.load(), s_pendingPlay,
                cast_play_cat(s_playReqPack.load()) != -2, extIntentValid);
            if (!busy && s_collectReq.exchange(false))
                collectExtTerminal(); /* 音频卸载+置退栈位（任务退否由下方退位判定） */
            else if (busy)
            {
                /* §7.8 刀2：限频——播放期 busy 恒真时 4ms 拍连续打 400+ 条（真机
                 * 2.23.168 拉锯实测），CPU/串口双重开销且污染取证 */
                static uint32_t s_lastDefLogMs = 0;
                if (s_lastDefLogMs == 0 || millis() - s_lastDefLogMs >= 5000)
                {
                    s_lastDefLogMs = millis();
                    LOG_PRINTLN("[netradio] collect deferred (session busy)");
                }
            }
            /* busy 不消费请求（互审四轮 P0-2）：保留到会话终结再收，保证「任何停止
             * 最终都收到」；会话在用期间它只是个置位无害 */
        }

        /* 终态全收退栈（§7.5）：命令清空后判定——新会话再入（EXT_ENTER 同批排队）
         * 则撤销退位继续服务，否则 14.3K 栈归还；退位清零先于 vTaskDelete，
         * ext_enter/page_enter 等清零再建（防双任务双循环）。
         * s_extIntent（互审三轮 P1-B）：EXT_ENTER 不置 extMode——分批到达的
         * [ENTER …(队列瞬时空)… PLAY_EXT] 窗口内退位会吞掉 PLAY_EXT；意图位
         * 5s 超时回收（SetURI-only 探测不逗留任务）。
         * !s_audio 前置（互审四轮 P0-4）：音频未收集（busy 延迟）不退栈——防
         * s_audio 13K 孤儿（任务死而对象在）。
         * §12 互审 B1 根修：extIntentValid 此处**现读重算**（勿用循环顶快照）——
         * WebDAV 连播链 [终态→collect 60ms→worker start_next→EXT_ENTER 入队]
         * 的 60ms 窗内，循环顶快照尚 false → 陈旧快照判退栈 → EXT_ENTER/PLAY_EXT
         * 双死信 → worker 自检失败 IDLE=连播死（每次换集 ~55% 概率）。 */
        if (s_taskExitReq.load())
        {
            bool intentNow = s_extIntent.load() &&
                             millis() - s_extIntentMs.load() < 5000;
            bool blocked = cast_task_exit_blocked(
                s_extMode.load(),
                s_pageActive.load() && !s_parkBypass, /* 窗口停车旁路页面门（M） */
                s_bgPlay.load(),
                s_audio != nullptr, intentNow);
            if (blocked)
            {
                s_taskExitReq.store(false);
                if (s_pageActive.load())
                    LOG_PRINTLN("[netradio] task retained (page active)");
                else
                    LOG_PRINTLN("[netradio] task exit aborted (session re-entered)");
            }
            else
            {
                s_taskExited = true; /* §7.13.7 P0-2 两阶段删除：先报退场，阻塞等 creator 同步 vTaskDelete（静态缓冲复用安全——idle 延迟收账窗口已排除） */
                s_taskRunning = false;
                s_taskExitReq.store(false);
                LOG_PRINTLN("[netradio] task exit (collected, parked)");
                xSemaphoreTake(s_exitSem, portMAX_DELAY); /* 永不返回：creator 删后缓冲复用 */
            }
        }

        /* 互斥周期重发（§11.2 互审 P0-2 归并）：进网收页=声明独占功放意图，不等首次
         * doPlay——WiFi 未连/播放失败时 doPlay 恒不跑，原互斥两行（doPlay :475-476）无人发，
         * 收音机后台播放（bg=开）的传统台声在网收页持续。500ms 周期覆盖轮盘 NET 直达路径
         * （radio 页 250ms 活跃窗内 !s_pageActive 守卫会丢弃首发请求，重发必落地）；
         * v2.23.211 修复：删「音频在跑=跳过」子句——doPlay 单发请求若恰被 radio 页活跃窗
         * 守卫吞掉，快连接（probe+connecttohost <500ms，局域网/CDN 常态）会在首个重发拍
         * 前置起 isRunning，重发自此永久停摆=SI4732 保持上电，模拟声混入网收（真机主诉）。
         * 改为网收页/推送会话存活期恒 500ms 重发：radio 侧 !s_poweredDown+latest-wins 全幂等
         * （已掉电=纯原子读写零 I2C），radio 页活跃守卫照常吸收（NET→FM 无声防护不回归） */
        {
            static uint32_t s_mutexAssertAt = 0;
            uint32_t nowMs = millis();
            /* v11（互审 R1 拆门）：radio_cmd_power(false)=FM 终结命令，**不受音频
             * 活性门约束**——内存不足/URL 失败早退时它是 FM 后台位（bg）在挂时唯一
             * 的终结者（v10.1 把整块拦掉=FM 永不停的直接回归）；幂等+页门双保险。
             * radio_cmd_amp_hold(true)=功放维持，**仅音频活时发**（互审 P0-5：无音频
             * 拉功放=「功放开+DAC 关」浮空态，随后 5102 上电在功放开=大爆音） */
            if ((s_pageActive.load() || s_extMode.load()) && !s_stopIdle &&
                !radio_page_active() &&
                (uint32_t)(nowMs - s_mutexAssertAt) >= 500)
            {
                s_mutexAssertAt = nowMs;
                radio_cmd_power(false);
                bool audioActive = s_audio && (s_audio->isRunning() || s_pendingPlay) && !s_paused;
                if (audioActive)
                    radio_cmd_amp_hold(true);
            }
        }

        wifiMachine();

        /* §17.15 延时关网窗消费已迁出任务（互审 P0-3）：终态全收退栈后任务侧
         * 无人跑 tick=owner 僵尸——改由 netradio_wifi_keep_tick() 在 netSvc
         * 主循环每拍消费（本任务 tick 已撤，单一消费点） */

        /* 播放请求槽执行（connecttohost 返回后立即响应最新请求）；pack==0=空 */
        uint64_t playReq = s_playReqPack.exchange(0);
        int32_t reqCat = cast_play_cat(playReq);
        if (reqCat != -2)
        {
            int32_t reqIdx = cast_play_idx(playReq);
            if (rcCatOk((int)reqCat)) /* 真实类或 QTFM 虚拟类（方案 §3.3 #1/#2） */
            {
                s_curCat = (int16_t)reqCat;
                nvsMarkDirty();
            }
            if (rcCatOk((int)reqCat) && reqIdx >= 0 && (int)reqIdx < rcCount((int)reqCat))
                s_curIdx = (int16_t)reqIdx;
            /* IP 就绪门（v2.5 健壮性 2026-09-30）：WL_CONNECTED 在 DHCP 完成前即触发，
             * 传统收音机切回（WiFi 刚 WIFI_OFF 重连）时无 IP 直接 doPlay → DNS 失败
             * → connect failed 卡"网络错误"不重试。无 IP 一律挂 pendingPlay 等待，
             * wifiMachine 在 DHCP 完成（localIP 就绪）的下个循环自动起播 */
            if (WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress(0, 0, 0, 0))
                doPlay();
            else
            {
                s_pendingPlay = true;
                snapPlay(NP_CONNECTING);
                /* 点播放=用户明确意图（v2.5 健壮性 2026-09-30）：WiFi 未连/失败/放弃态
                 * → 立即重触发连接（退避计数清零）；连接中则交给 wifiMachine 超时逻辑 */
                uint8_t wst = 0xFF;
                xSemaphoreTake(s_statusMutex, portMAX_DELAY);
                wst = s_status.wifiState;
                xSemaphoreGive(s_statusMutex);
                if (wst != NW_CONNECTING)
                {
                    LOG_PRINTF("[netradio] play req while wifi=%u -> retryCount reset\n",
                                  (unsigned)wst);
                    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
                    s_status.retryCount = 0; /* 清退避计数（含 give-up 态复活） */
                    xSemaphoreGive(s_statusMutex);
                    wifiBegin();
                }
            }
        }

        /* §7.9 刀D：ext seek latest-wins 消费（任务上下文=Audio 单写者纪律；DLNA
         * REL_TIME 拖动连发只执行最后一次。Audio v2-23 seekTo 不查运行位——暂停期
         * 写入由恢复后首拍 processWebFile 消费=「暂停 seek 排队」语义）。RelTime
         * 基准（s_playMs）随成功重同步，下一次轮询即反映新位置 */
        uint32_t seekSec = s_seekReqSec.exchange(NET_SEEK_NONE);
        if (seekSec != NET_SEEK_NONE)
        {
            /* 2026-11-18：ext 与普通文件播放（播客集/WebDAV）统一放行——
             * Audio::seekTo 内部再验时长/Range/流形态；成功后 s_playMs 重同步，
             * status playSeconds 即新位置 */
            bool fileOk = s_audio && s_audio->getAudioFileDuration() > 0 &&
                          s_audio->seekSupported();
            if (s_audio && (s_extMode.load() || fileOk))
            {
                uint32_t dur = s_audio->getAudioFileDuration();
                if (s_audio->seekTo(seekSec))
                {
                    s_playMs = seekSec * 1000u;
                    LOG_PRINTF("[netradio] seek -> %us ok (dur=%u ext=%d)\n",
                                  (unsigned)seekSec, (unsigned)dur, s_extMode.load() ? 1 : 0);
                }
                else
                    LOG_PRINTF("[netradio] seek %us rejected (dur=%u)\n",
                                  (unsigned)seekSec, (unsigned)dur);
            }
        }

        /* 取流任务自身停顿观测（D.2 遥测：口径同 [enc] drain worstGap——
         * connecttohost 重试/nvsFlush/串口阻塞都会在此现形） */
        {
            static uint32_t s_lastLoopMs = 0;
            uint32_t loopNow = millis();
            if (s_lastLoopMs)
            {
                uint32_t g = loopNow - s_lastLoopMs;
                if (g > s_loopMaxGap) s_loopMaxGap = g;
            }
            s_lastLoopMs = loopNow;
        }
        if (s_audio && s_audio->isRunning())
        {
            uint32_t t0 = millis();
            s_audio->loop(); /* 读流+ICY+解码+i2s_write，非阻塞状态机 */
            uint32_t dt = millis() - t0;
            if (dt > s_loopCallMax) s_loopCallMax = dt;
            /* 通用文件时长/可 seek 采样（2026-11-18 RC 进度条批）：ext 与普通文件播放
             * （播客集/WebDAV）共用，供 RC status 的 net.dur/net.seek 驱动进度条与拖动 */
            {
                uint32_t fdur = s_audio->getAudioFileDuration();
                bool fsk = fdur > 0 && s_audio->seekSupported();
                if (fdur != s_status_fileDur_cached || fsk != s_status_fileSeek_cached)
                {
                    s_status_fileDur_cached = fdur;
                    s_status_fileSeek_cached = fsk;
                    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
                    s_status.fileDurSec = fdur;
                    s_status.fileSeekable = fsk;
                    xSemaphoreGive(s_statusMutex);
                }
            }
        }
        /* 终态全收消费点已迁循环顶（命令排空后）：此处处于 loop() 之后的同帧，
         * 但 onAudioEvent→extStopFull 的收集请求可能在本拍 loop() 内产生——
         * 循环顶消费对其安全（下一拍 loop() 未开始） */

        /* §7.15 退避重播消费点：到期+页面活跃+非 ext+音频不在跑 → 重播上次台
         * （doPlay 起点自清 errInfo+NP_CONNECTING；到期不撤、未到期下拍再来；
         * 离页 PAGE_LEAVE 走 s_pendingPlay=false 同款清锚防跨页泄漏） */
        if (s_replayAtMs && millis() - s_replayAtMs < 0x80000000u)
        {
            if (s_pageActive.load() && !s_extMode.load() &&
                !(s_audio && s_audio->isRunning()))
            {
                s_replayAtMs = 0;
                LOG_PRINTLN("[netradio] replay backoff fired");
                doPlay();
            }
            else if (!s_pageActive.load() || s_extMode.load())
            {
                s_replayAtMs = 0; /* 离页/转 ext：锚作废（防跨会话泄漏） */
            }
        }

        /* §7.19 装载门看门狗（v2 修正，sol P0-7 吸收）：pendingPlay 卡死**不能一律
         * 归因碎片化**——WiFi/DNS/服务器长期失败同样会卡住 pendingPlay，原实现
         * 「卡 60s 即重启」=用户侧「莫名重启」实测（b1_run5 第 2/4 轮误重启）。
         * 新判据=**必须同时看到碎片化证据**才重启：free>20K（总量够）且
         * largest<2048（大块没了）持续 60s；网络类失败只打日志=退避重播继续
         * （WiFi 恢复后自然起播，不重启设备）。 */
        if (s_pendingPlay && !(s_audio && s_audio->isRunning()))
        {
            uint32_t pFree = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
            uint32_t pLarg = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
            bool frag = (pFree > 20000 && pLarg < 2048);
            if (!frag || s_wifiGaveUp)
            {
                /* 非碎片化，或已 give-up（2026-11-02 互审 P2-2：无网不再是「卡死」，
                 * 网恢复后仍可按 pendingPlay 续播）——不武装重启 */
                s_ppStuckMs = 0;
            }
            else if (s_ppStuckMs == 0)
            {
                s_ppStuckMs = millis();
            }
            else if (millis() - s_ppStuckMs > 60000)
            {
                LOG_PRINTF("[netradio] pendingPlay stuck 60s + fragmentation "
                              "(free=%u largest=%u) -> controlled restart\n",
                              (unsigned)pFree, (unsigned)pLarg);
                Serial.flush();
                esp_restart();
            }
        }
        else
        {
            s_ppStuckMs = 0;
        }

        /* pendingPlay 恢复重试唯一入口在 wifiMachine 的 3s 节流分支（2.26.1：
         * 原无节流=内存失败时 10ms 重入风暴；此处的独立退避块与它双引擎重复，
         * 已并入 wifiMachine 单点。任务退出态由 NetRadioUI heal 复活页面重进。） */

        /* ext 无 PCM 开局探针（方案 §12.8，2.23.141 互审修订）：加密内容（华为音乐
         * VIP/缓存官方加密）=流不断但零 PCM，旧防线全盲（decode-fail 只查 isRunning=
         * false；PCM 看门狗有 s_pcmArmed 前置=零 PCM 永不武装）。判据=!s_pcmArmed
         * （doPlay 复位/首 PCM 置位=本会话零 PCM 口径；勿用 s_lastPcmMs——其从不
         * 复位，第二次推送起探针永久失效——互审 P0-1）；连续保持窗 8s（互审 P0-2：
         * 一次性窗在暂停>5s 续播时必误杀——恢复分支复位 s_pcmArmed+PCM 异步投递） */
        if (s_extArmed && !s_paused && s_audio && s_audio->isRunning() &&
            !s_pcmArmed.load())
        {
            if (s_extNoPcmMs == 0)
                s_extNoPcmMs = millis();
            else if (millis() - s_extNoPcmMs > 8000)
            {
                LOG_PRINTF("[netradio] ext no-pcm 8s: buf=%uK -> content undecodable\n",
                              (unsigned)(s_audio->inBufferFilled() / 1024));
                extStopFull("no-pcm", EXT_END_DECODE_FAIL);
            }
        }
        else
            s_extNoPcmMs = 0;

        /* ext decode-fail 探针（方案 §5.3.5）：库内解码器初始化失败=内部 stopSong 且
         * 不发事件（m_f_running=false → loop() 与看门狗全停=静默挂死态）。快照在播、
         * 非暂停、流已不在跑持续 >800ms 判失败，完整收尾+门闩（手机端显式报错）。
         * 时长秒顺路刷新（getAudioFileDuration 秒口径，Audio.cpp:5788 码率换算反推） */
        if (s_extMode.load())
        {
            if (s_extArmed && !s_paused && !(s_audio && s_audio->isRunning()))
            {
                if (s_extSilentMs == 0)
                    s_extSilentMs = millis();
                else if (millis() - s_extSilentMs > 800)
                    extStopFull("decode-fail", EXT_END_DECODE_FAIL);
            }
            else
                s_extSilentMs = 0;
            if (s_audio && s_audio->isRunning())
            {
                uint32_t dur = s_audio->getAudioFileDuration();
                if (dur && dur != s_extDurLast)
                {
                    s_extDurLast = dur;
                    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
                    s_status.extDurSec = dur;
                    xSemaphoreGive(s_statusMutex);
                }
                /* §7.9 刀D：可 seek 位任务侧采样（时长>0 且流形态支持 Range/本地文件；
                 * DLNA SOAP 门 710 判据，Audio v2-23 seekSupported） */
                s_extSeekable.store(dur > 0 && s_audio->seekSupported());
            }
        }

        /* PCM 断流判定（D.2）：每次停摆计一次，停摆期间持续更新最大间隙。
         * 取序（2026-11-07 验收实证 pcmMaxGap=0xFFFFFFFE 下溢）：必须先 load 后取
         * millis——原序 millis()→load() 在两步之间被抢占时，音频任务插入更新的
         * s_lastPcmMs（领先采样值）→ gap 下溢成 0xFFFFFFFE → D.1 误判断供重连
         * +pcmMaxGap 遥测报废；load 在前则 last 恒 ≤ 采样 millis，gap 恒非负 */
        if (s_audio && s_audio->isRunning() && !s_paused && s_pcmArmed.load())
        {
            uint32_t lastPcmMs = s_lastPcmMs.load();
            uint32_t gap = millis() - lastPcmMs;
            if (gap > 80)
            {
                if (!s_pcmCounted.load())
                {
                    s_pcmDrops++;
                    s_pcmCounted.store(true);
                }
                if (gap > s_pcmMaxGap) s_pcmMaxGap = gap;
            }

            /* 断供静音闸（2026-11-05 用户报「播放中但只有噪声」）：断供即刻 DMA 循环
             * 重放旧描述符=刺耳噪声（非静音），直到 D.1 的 2s 重连/流恢复——gap 超
             * 阈值即 IO3 静音压噪；恢复侧走既有过渡锚（先 PCM 后放防 pop）；任何
             * 他路静音（暂停/停播/受理）在 netHwMuteHold 内自动清除本标志 */
            if (gap > NET_STALL_MUTE_MS && !s_stallMuted)
            {
                s_stallMuted = true;
                netHwMuteHold("stall");
            }
            else if (s_stallMuted && gap <= 80)
            {
                s_stallMuted = false;
                s_hwMuteRelMs = millis(); /* PCM 已恢复：过渡锚释放（首 PCM+ε / 1.5s 上限） */
                s_hwMutePcmMs.store(0);
            }

            /* 断供看门狗（v2-14 定参 2026-09-30 goldfm 现行取证）：9 分钟长采实测
             * 旱情模式=缓冲 459K→17K 暴跌（40s 零供流，连接存活 disc=0）→ 4s 触发
             * 重连恢复。参数收紧：gap>2s 且 buf<256K（余 10s 垫时）即换流，骑新连接
             * 突发窗口，把可闻损伤压到 1~2s；开播前 10s 不启用（建立期正常波动） */
            if (gap > 2000 && s_playMs > 10000 && s_audio->inBufferFilled() < 256 * 1024)
            {
                if (s_extMode.load())
                {
                    /* ext 文件流语义：坏了就停（方案 §5.3.4），不进重连退避状态机 */
                    LOG_PRINTF("[netradio] ext stall-watchdog: gap=%ums buf=%uK -> stop\n",
                                  (unsigned)gap, (unsigned)(s_audio->inBufferFilled() / 1024));
                    extStopFull("stall-watchdog", EXT_END_STALL);
                }
                else
                {
                    LOG_PRINTF("[netradio] stall-watchdog: gap=%ums buf=%uK -> reconnect\n",
                                  (unsigned)gap, (unsigned)(s_audio->inBufferFilled() / 1024));
                    /* 互审 P1-6 定序（方案 §7.2）：水位门前置——被内存挡下的尝试不算
                     * 一次重连（风暴账不因门跳过累积），内存终态（≥5）与风暴终态各归其位 */
                    if (netWdGateOk())
                    {
                        /* 退避状态机（断流死机加固方案 §2.4）：90s 内 ≥3 次 → 停播位。
                         * 窗口 bug 修（互审 P0-3）：s_wdMs[s_wdN%3] 在 s_wdN<3 时读未写槽
                         * =开机 90s 后恒清零死账 → 改读最老记录 s_wdMs[0]；「连接成功
                         * 清零」语义保留（本账=连接失败风暴） */
                        uint32_t now2 = millis();
                        if (s_wdN >= 1 && s_wdN < 3 && now2 - s_wdMs[0] > 90000)
                            s_wdN = 0;
                        if (s_wdN < 3)
                            s_wdMs[s_wdN++] = now2;
                        if (s_wdN >= 3)
                        {
                            if (!s_stallStop)
                            {
                                s_stallStop = true;
                                LOG_PRINTLN("[netradio] reconnect storm -> stall-stop");
                                if (s_audio)
                                    s_audio->stopSong();
                                s_pcmArmed.store(false);
                                snapErr("网络不稳定，请重新选台");
                                netDacPower(false); /* 附录 F：停播终态（页上停留/bg 开着也不占 DAC） */
                                snapPlay(NP_IDLE);
                                s_reconnFlag.store(false);
                            }
                        }
                        else
                        {
                            netWdReconnectGo();
                        }
                    }
                    /* 门挡下：保留触发语义（pendingPlay 不置），看门狗下轮 gap 仍超会再来 */
                } /* else（ext 分流）闭合 */
            }
        }

        /* D.2 遥测（10s 周期，绝对口径；仅串口已连接时有意义——打印经 setTxTimeoutMs(0) 非阻塞） */
        {
            static uint32_t s_lastTeleMs = 0;
            if (millis() - s_lastTeleMs > 10000)
            {
                s_lastTeleMs = millis();
                uint32_t bf = s_audio ? s_audio->inBufferFilled() / 1024 : 0;
                uint32_t bt = s_audio ? s_audio->getInBufferSize() / 1024 : 0;
                uint16_t kbps = 0;
                xSemaphoreTake(s_statusMutex, portMAX_DELAY);
                kbps = s_status.bitrateKbps;
                xSemaphoreGive(s_statusMutex);
                int32_t sec = kbps > 0 ? (int32_t)(bf * 8 / kbps) : 0;
                LOG_PRINTF("[netradio] tele buf=%uK/%uK(%ds) rssi=%d sleep=%d disc=%u conn=%u loopGap=%ums loopMax=%ums pcmDrops=%u pcmMaxGap=%ums recn(lib=%u wd=%u) hwMute=%d dmaDesc=%u i2sTO=%u aVol=%u\n",
                              (unsigned)bf, (unsigned)bt, (int)sec,
                              (int)(WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0),
                              (int)WiFi.getSleep(),
                              (unsigned)s_wifiDiscEv, (unsigned)s_wifiConnEv,
                              (unsigned)s_loopMaxGap, (unsigned)s_loopCallMax,
                              (unsigned)s_pcmDrops, (unsigned)s_pcmMaxGap,
                              (unsigned)s_recnLib, (unsigned)s_recnWd,
                              (int)s_hwMute, /* hwMute=暂停 IO3 状态窗（对账 Radio 侧 io3=） */
                              (unsigned)(s_audio ? s_audio->i2sDmaDescNum() : 0),
                              (unsigned)(s_audio ? s_audio->i2sWriteTimeoutN() : 0), /* §7.28：DMA 实档位+I2S 写超时累计（哒哒声定性：i2sTO 增=欠载坐实；dmaDesc<8=降档垫量小） */
                              (unsigned)(s_audio ? s_audio->getVolume() : 0)); /* 2026-11-08 无声取证：Audio 库实际音量档（volmap→to_net→setVolume 终点） */
                netMuteChainDump("tele"); /* 2.26.14：10s 周期全链对照（翻台无声案取证） */
                s_loopMaxGap = 0; /* 任务停顿指标观实时周期值；断流计数自上台累计不清 */
                s_loopCallMax = 0;
            }
        }

        /* D.3 解码停摆看门狗（2026-11-05 引入；2026-11-07 判据重建，方案 §2 F2/§7.2）：
         * 原判据=「bf>150K 持续 2 拍」纯缓冲堆积——HLS 台重连后服务器突发回灌
         * 2 段，稳态缓冲就悬在 150~170K（越门 ~10-30ms 即杀），用户日志
         * buf=151~162K 100% 误杀=「卡顿」根因。新判据：堆积只是必要条件，
         * 充分条件=PCM 无推进——
         *   已武装：pcmGap>2.5s 且 bf>150K（2.5s>D.1 的 2s，150~256K 重叠带
         *     由 D.1 先行，互审 P1-7；>256K 堆积归本狗=D.1 盲区）；
         *   未武装（连上/恢复后从未出声）：距失武装锚 >8s（与 ext no-pcm 探针
         *     同口径）且非 ext（ext 走既有探针，互审 P1-4）；锚点见 s_noPcmAnchorMs。
         * 【注意】i2sTO 不能作判据：健康稳态下 i2sTO 也恒增（+277/10s 实测）。
         * ext 会话触发走 extStopFull（坏流终态，不入 NET 风暴账，互审 P2-7）；
         * NET 触发走 D.3 专账（s_d3Ms，90s 内 3 次→stall-stop）+公共重连体。 */
        {
            static uint8_t s_stallBeat = 0;
            if (s_d3N > 0 && millis() - s_d3Ms[s_d3N - 1] > 300000)
                s_d3N = 0; /* 5min 无新停摆=健康清账（带 count 门防越界，互审 P1-5） */
            if (s_audio && s_audio->isRunning() && !s_paused)
            {
                uint32_t bfK = s_audio->inBufferFilled() / 1024;
                /* 取序同 D.2（先 load 后 millis，防下溢误判，见 D.2 处注释） */
                uint32_t lastPcm = s_lastPcmMs.load();
                bool pcmStalled;
                if (s_pcmArmed.load())
                    pcmStalled = (millis() - lastPcm > 2500) && bfK > 150;
                else
                {
                    /* 未武装 8s 窗 + bf 进展门（2026-11-15 慢源起播误杀修复）：
                     * 境外慢线路（RTT 343ms/丢包 66%）TLS 握手 2.9s+moov 慢拉可远超
                     * 8s——bf 有净增长（基线采样于锚置位）=数据在来，滚动不判死，
                     * 等 PCM 出（armed 自然接管）；bf 停涨 8s=真断流才判死。
                     * 60s 硬上限：防慢源无限「启动中」。ext 走既有探针（互审 P1-4）。 */
                    bool bfProgress = ((int32_t)bfK - (int32_t)s_feBfBase) > 0;
                    uint32_t feWin = millis() - s_noPcmAnchorMs;
                    pcmStalled = !s_extMode.load() && s_noPcmAnchorMs != 0 &&
                                 ((feWin > 8000 && !bfProgress) || feWin > 60000);
                }
                s_stallBeat = pcmStalled ? (uint8_t)(s_stallBeat + 1) : 0;
                if (s_stallBeat >= 2)
                {
                    s_stallBeat = 0;
                    uint32_t noPcmMs = s_pcmArmed.load() ? (millis() - lastPcm)
                                                         : (millis() - s_noPcmAnchorMs);
                    LOG_PRINTF("[netradio] stall watchdog: buf=%uK noPcm=%ums armed=%d decode stall\n",
                                  (unsigned)bfK, (unsigned)noPcmMs, (int)s_pcmArmed.load());
                    if (s_audio)
                        s_audio->stopSong();
                    s_pcmArmed.store(false);
                    if (s_extMode.load())
                    {
                        /* ext 契约=坏了就停（§5.3.4；互审 P1-5：与 D.1 ext 分支同码
                         * EXT_END_STALL，不再走 s_pendingPlay 重播 ext URL）；
                         * 分流在计账前——ext 停摆不入 NET 风暴账（互审 P2-7） */
                        extStopFull("decode-stall", EXT_END_STALL);
                    }
                    else if (netWdGateOk())
                    {
                        /* D.3 专账风暴计数（互审 P0-3/P1-5：先判后记，第 3 次当场停播） */
                        uint32_t now3 = millis();
                        if (s_d3N == 3 && s_d3Ms[0] != 0 && now3 - s_d3Ms[0] <= 90000)
                        {
                            s_stallStop = true;
                            LOG_PRINTLN("[netradio] decode-stall storm -> stall-stop");
                            s_pcmArmed.store(false);
                            snapErr("网络不稳定，请重新选台");
                            netDacPower(false);
                            snapPlay(NP_IDLE);
                            s_reconnFlag.store(false);
                            s_d3N = 0; /* 终态清账（互审 P2-6；用户重选另有清账点） */
                        }
                        else
                        {
                            if (s_d3N < 3)
                                s_d3Ms[s_d3N++] = now3;
                            else
                            {
                                s_d3Ms[0] = s_d3Ms[1];
                                s_d3Ms[1] = s_d3Ms[2];
                                s_d3Ms[2] = now3;
                            }
                            netWdReconnectGo();
                        }
                    }
                    /* 门挡下：保留触发语义（pendingPlay 不置），看门狗下轮仍会再来 */
                }
            }
            else
                s_stallBeat = 0;
        }

        if (s_audio && s_audio->isRunning() && !s_paused)
        {
            uint32_t now = millis();
            s_playMs += now - s_playLastMs;
        }
        s_playLastMs = millis();

        if (millis() - s_lastHeapMs > 500) /* heap 看护采样 + 播放时长快照 */
        {
            s_lastHeapMs = millis();
            { /* 栈水位面包屑（一次性，v3.1 取证）：任务自身 + 库 PeriodicTask */
                static bool s_wmDone = false;
                if (!s_wmDone && s_audio && millis() > 8000)
                {
                    s_wmDone = true;
                    LOG_PRINTF("[netradio] wm: netRadioTask=%uB audioTask=%uB\n",
                                  (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)),
                                  (unsigned)(s_audio->getHighWatermark() * sizeof(StackType_t))); /* v3.0 WebDAV 立项纠正：Xtensa portSTACK_TYPE=uint8_t，原 ×4 虚报 4 倍 */
                }
            }
            xSemaphoreTake(s_statusMutex, portMAX_DELAY);
            s_status.heapFree = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
            s_status.playSeconds = s_playMs / 1000;
            uint32_t bf = s_audio ? s_audio->inBufferFilled() : 0;
            uint32_t bt = s_audio ? s_audio->getInBufferSize() : 0;
            s_status.bufferKB = (uint16_t)(bf / 1024);
            s_status.bufferTotalKB = (uint16_t)(bt / 1024);
            s_status.bufferPct = bt ? (uint8_t)(bf * 100 / bt) : 0;
            /* 左右声道电平（库内置 VU：高字节 L / 低字节 R，0~127，~0.7s 更新） */
            uint16_t vu = s_audio ? s_audio->getVUlevel() : 0;
            /* 字节序更正（互审 P1-1）：getVUlevel 返回 (right<<8)|left——低字节=左、
             * 高字节=右。原实现写反（该字段无 UI 消费故未暴露），防后续再被抄 */
            s_status.vuLeft = (uint8_t)(vu & 0xFF);
            s_status.vuRight = (uint8_t)((vu >> 8) & 0xFF);
            /* 编解码格式（3.4.7：getCodec 直接取，替代旧 info 文本嗅探；
             * 枚举序 Audio.h: NONE/WAV/MP3/AAC/M4A/FLAC/OPUS/VORBIS/OGG） */
            {
                /* 互审 B-2：补 WMA（CODEC_WMA=9，原边界 c<9 把 WebDAV 的 wma 显示成空串） */
                static const char *const kCodecMap[10] = {"", "WAV", "MP3", "AAC", "M4A", "FLAC",
                                                          "OPUS", "OGG", "OGG", "WMA"};
                int c = s_audio ? s_audio->getCodec() : 0;
                const char *cn = (c > 0 && c < 10) ? kCodecMap[c] : "";
                snprintf(s_status.codec, sizeof(s_status.codec), "%s", cn);
            }
            xSemaphoreGive(s_statusMutex);
        }
        if (s_nvsDirty && millis() - s_nvsDirtyAtMs > 2000) /* 变更防抖落盘 */
            nvsFlush();

        vTaskDelay(pdMS_TO_TICKS(4)); /* 避免 ~1kHz 空转读 socket */
    }
}

/* ===== 对外接口（任意上下文；非阻塞投递） ===== */
static bool postCmd(const NetCmd &c)
{
    if (!s_cmdQueue) return false;
    if (xQueueSend(s_cmdQueue, &c, 0) == pdTRUE)
        return true;
    /* 满队（connecttohost 阻塞 3~6s 期间 8 深易满）：让出 10ms 待任务消费后再试一次。
     * 仍失败由调用方兜底（PAGE_LEAVE 有 pageActive 原子标志路径，不会泄漏） */
    vTaskDelay(pdMS_TO_TICKS(10));
    return xQueueSend(s_cmdQueue, &c, 0) == pdTRUE;
}

/* 出厂数据源（编译期表）：门户"恢复内置电台目录"经 ConfigStore 流式序列化（零解压链） */
static int rcSrcCatCount(void) { return NET_CAT_N; }
static const char *rcSrcCatName(int c)
{
    if (c < 0 || c >= NET_CAT_N) return "";
    return NET_CATS[c].name;
}
static int rcSrcCatCount2(int c)
{
    (void)c;
    return 0;
}
static int rcSrcStnCount(int c)
{
    return (c >= 0 && c < NET_CAT_N) ? NET_CATS[c].count : 0;
}
static bool rcSrcStation(int c, int i, NetStationRec *out)
{
    if (c < 0 || c >= NET_CAT_N || i < 0 || i >= NET_CATS[c].count || !out)
        return false;
    snprintf(out->name, sizeof(out->name), "%s", NET_CATS[c].stations[i].name);
    snprintf(out->url, sizeof(out->url), "%s", NET_CATS[c].stations[i].url);
    out->status = NET_CATS[c].stations[i].status;
    return true;
}
static ConfigNetSource s_rcSource = {rcSrcCatCount, rcSrcCatName, rcSrcStnCount, rcSrcStation};

void netradio_init(void)
{
    /* 批3-A #1：目录缓存单块 PSRAM calloc（6968B>4K 阈值本会自动落 PSRAM，
     * 显式 heap_caps 保持口径一致可读；失败不重试，reload 判空降级） */
    if (!s_rc)
    {
        s_rc = (RcCache *)heap_caps_calloc(1, sizeof(RcCache), MALLOC_CAP_SPIRAM);
        if (!s_rc)
            s_rc = (RcCache *)calloc(1, sizeof(RcCache));
        if (!s_rc)
            LOG_PRINTLN("[netradio] RcCache calloc FAIL (dir cache disabled)");
    }
    tlsReserveInit(); /* §7.29 保底块 2.0：开机持 4K（干净堆必成） */
    configStoreSetNetSource(&s_rcSource); /* reseed 出厂数据源注册（幂等；自愈 reseed 钩子） */
    if (s_cmdQueue) return;               /* 幂等：队列/互斥锁只建一次（原行被上行未闭合
                                             块注释吞掉，2026-09-29 修复） */
    /* QTFM 密钥应急覆盖位（独立 NVS 域；模块本体无 NVS 胶水，方案 §3.4/§5） */
    {
        Preferences p;
        if (p.begin("qtfm", true))
        {
            String k = p.getString("key", "");
            if (k.length())
                qtfm_set_key(k.c_str());
        }
    }
    LOG_PRINTF("[netradio] qtfm ver=%s stn=%d\n", QTFM_VER, QTFM_STN_N); /* 诊断（方案 §7：无比对逻辑） */
    s_statusMutex = xSemaphoreCreateMutex();
    s_taskCreateMutex = xSemaphoreCreateMutex(); /* 建任务互斥（互审 P1-2：page/ext 双入口并发防双任务） */
    s_exitSem = xSemaphoreCreateBinary(); /* §7.13.7 P0-2：永不 give——任务尾阻塞自停用 */
    s_rcMu = xSemaphoreCreateMutex(); /* 目录缓存锁（任务线程与 LVGL 线程并发访问） */
    s_cmdQueue = xQueueCreate(NET_CMD_QUEUE_LEN, sizeof(NetCmd));
    memset(&s_status, 0, sizeof(s_status));
    s_status.wifiState = NW_OFF;
    s_status.playState = NP_IDLE;
    s_status.catIdx = -1;
    s_status.stationIdx = -1;
    nvsLoad();
    /* v11 预热（2026-11-05 真机 T0 实锤 maxblk=4852<6K 碎片拒载）：开机此刻堆最干净
     * （无 WiFi/无页面），同步构造+setPinout+析构一次 Audio——~Audio 停车 I2S 通道
     * 留存（Audio.cpp:436-452），此后一切网收会话的 ensureAudio 走 adopt 认领路
     * （门降 8K/512B，碎片免疫）——修"重启进 FM→切网收必现内存不足"（首次会话
     * 无停车通道只能走严格门 28K/6K，重启后 WiFi 快连+页面碎片下 maxblk 恒 <6K）。
     * 不走 ensureAudio/collect 机制（任务未建 collect 挂着；节流/快照不适用）；
     * extmem 512 窗手动恢复（对齐 collect gone 分支的恢复行）。失败不阻塞：后续
     * 会话照旧严格门原语义 */
    if (heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) >= NET_AUDIO_MIN_BLOCK &&
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >= NET_AUDIO_MIN_FREE)
    {
        heap_caps_malloc_extmem_enable(512);
        Audio *warm = new Audio();
        bool parked = warm->setPinout(PIN_I2S_BCLK, PIN_I2S_LRC, PIN_I2S_DOUT);
        delete warm; /* 析构停车通道（parked=true 才真停车；失败则维持严格门原语义） */
        heap_caps_malloc_extmem_enable(APP_EXTMEM_THRESHOLD);
        LOG_PRINTF("[netradio] warmup: audio ctor+park=%d (adopt path armed)\n",
                      (int)parked);
    }
}

/* §7.13.5 刀4+§7.13.7：静态栈建/收公共 helper（page/ext 两入口防漂移）。
 * 返回 true=任务在位。互斥内调用。旧任务残留时等 exited（20ms×2s 上限，LVGL
 * 上下文非阻塞纪律——超时放弃本轮走 heal），eBlocked 后 vTaskDelete 同步收账，
 * 静态缓冲才可复用（idle 延迟收账窗口已排除）。 */
static bool netradioTaskCreateLocked(void)
{
    if (s_taskHandle)
    {
        uint32_t t0 = millis();
        while (!s_taskExited && millis() - t0 < 2000)
            vTaskDelay(pdMS_TO_TICKS(20));
        if (!s_taskExited)
        {
            snapErr("task exit timeout");
            return false;
        }
        vTaskDelete(s_taskHandle); /* 非运行态（eBlocked）删除：prvDeleteTCB 调用者上下文同步收账 */
        s_taskHandle = NULL;
        s_taskExitReq.store(false);
    }
    s_taskExited = false;
    s_taskHandle = xTaskCreateStaticPinnedToCore(netRadioTask, "netradio", NET_TASK_STACK,
                                                 NULL, NET_TASK_PRIO, s_taskStack, &s_taskTCB, 0);
    if (!s_taskHandle)
        return false; /* 静态创建仅入参断言可败（栈外供+TCB 内嵌，无内存路径） */
    s_taskRunning = true; /* 互斥内先置（码审 P2 序屏障；任务退出尾才写 false，无交叠） */
    return true;
}

uint32_t netradio_cmd_page_enter(void)
{
    if (!s_cmdQueue) netradio_init();
    /* §7.13 刀1+互审 P0-2：gen/pageActive 先置——take 提前后，kick 投出的
     * NCMD_STOP（如 DLNA stopStream→wasExt 退位链）被任务消费时页已活跃（退位
     * 判定不误退栈=原「take 置于 pageActive 之后」不变式换位保持）；FAIL 不回滚
     * take（进网收=意图明确，推送停播符合预期）；FAIL 也递增 gen（P2-3：防陈旧
     * PAGE_LEAVE(旧gen) 滞队被后起任务消费误拆 ext 会话）。自愈重试每 400ms 重入
     * =幂等递增 */
    uint32_t gen = s_pageGen.load() + 1;
    s_pageGen.store(gen);
    s_pageActive.store(true);
    /* §7.13 刀1 抢播前置（=§7.9.2 刀B2 原定稿位「置于任务创建之前」的实现漂移
     * 回归修复）：先踢双推送完整释放 30-45K（abortSession 同步毫秒级+drop_clients
     * 异步拆+DLNA stopStream；RTSP/mDNS/SSDP 侦听全保留=iPhone 重投即回），再建
     * 任务。旧序缺陷=任务创建失败 return 0 时 take 永不执行→「推送占内存→任务
     * 建不成→不抢播」互为死锁（真机 2.23.178：42.1s FAIL→54.7s AirPlay 仍播） */
    cast_arb_take(CAST_OWNER_NET);
    if (!s_taskRunning)
    {
        /* 建任务互斥+等退位（互审 P1-2：page/ext 双入口并发防双任务；退位清零→
         * vTaskDelete 仅隔两条语句，10ms 跨窗）。§7.13 互审 P0-3：互斥只包创建，
         * 不含任何等待（ext_enter 同锁预算 3000ms 不可被顶穿） */
        if (xSemaphoreTake(s_taskCreateMutex, pdMS_TO_TICKS(3000)) != pdTRUE)
        {
            snapErr("task create busy");
            return gen; /* §7.13：FAIL 也返回已递增 gen（UI 按 task_running 判自愈，不靠返回值） */
        }
        if (!s_taskRunning)
        {
            /* §7.13.5 刀4：静态栈创建——零堆分配零失败路径（碎片化 largest 12788B
             * 死路根治，真机二测 defer 无限循环实证）；defer 判据删除 */
            if (!netradioTaskCreateLocked())
            {
                xSemaphoreGive(s_taskCreateMutex);
                snapErr("task create fail");
                return gen; /* 不回滚 take/gen（UI 400ms 自愈重试兜） */
            }
            LOG_PRINTLN("[netradio] page_enter task up (static)");
        }
        xSemaphoreGive(s_taskCreateMutex);
    }
    NetCmd c{NCMD_PAGE_ENTER, 0, 0, gen};
    postCmd(c);
    return gen;
}

void netradio_cmd_page_leave(uint32_t expectedGen)
{
    if (!s_cmdQueue) return;
    /* 原子标志先行：即使 PAGE_LEAVE 命令在任务阻塞期被满队丢弃，任务主循环的
     * 离页兜底也会按 !pageActive && wifiWant 补一次收尾（v3.1） */
    s_pageActive.store(false);
    NetCmd c{NCMD_PAGE_LEAVE, 0, 0, expectedGen};
    postCmd(c); /* 代际不符由任务侧丢弃 */
}

void netradio_cmd_play(int cat, int idx)
{
    if (!s_cmdQueue) netradio_init();
    /* 2.26.1 诊断（v4 真机：AP accept 后出现意外 local takeover 拆新客户端——
     * 归因需调用参数：-1/-1=恢复账链，真实坐标=U/UI 路径） */
    LOG_PRINTF("[netradio] cmd_play cat=%d idx=%d page=%d task=%d\n",
                  cat, idx, (int)s_pageActive.load(), (int)netradio_task_running());
    /* §7.9 刀B1（互审 P0-4）：原前置 AirPlay::abortSession 删除——它先清
     * streaming/clientConnected 两标志，后续 cast_arb_take 的完整释放条件恒假
     * =AP 会话内存 30-45K 照旧滞留（问题②主诉）。完整释放（abort+drop_clients+
     * DLNA stopStream）统一收在 cast_arb_take 传统源分支 */
    cast_arb_take(CAST_OWNER_NET); /* owner 登记+完整释放双推送（CastSvc 内部收口，§8 互斥矩阵 NET 行；
                                    * 竞态窗由推送侧无条件停源兜底，互审 P0-4） */
    s_stallStop = false;  /* 用户选台=明确意图：退避停播位清除（§2.4，零延迟红线） */
    s_wdN = 0;
    s_d3N = 0; /* 用户选台=明确意图：D.3 停摆专账同步清（互审 P2-6；doPlay 成功不清） */
    s_gateSkipN = 0;
    s_stopWant.store(false); /* §7.9 刀C2：更新的播放意图作废在途停止兜底 */
    /* 六修 §2.A T3：显式换台意图作废自动复播与旧退避锚——防 evt_eof/stall 为旧台
     * 置的 pendingPlay 抢在新槽前复播旧流（串播 R3），防旧锚 3s 后多触发一次 doPlay */
    s_pendingPlay = false;
    s_replayAtMs = 0;
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_status.catIdx = (int16_t)cat;
    s_status.stationIdx = (int16_t)idx;
    /* 收藏回放跨源同步（物理按键与收藏方案 §9.3）：QTFM 虚拟类直判乐观置源，进页
     * s_srcLocal=netradio_get_src() 即对上视图。真实类 LOCAL/SUB 归属需订阅掩码，
     * v1 不推断（视图可能不同步，播放不受影响），注释留痕 */
    if (netSrcIsQtfmCat(cat))
        s_status.src = NSRC_QTFM;
    xSemaphoreGive(s_statusMutex);
    s_playReqPack.store(cast_play_pack(millis(), cat, idx)); /* latest-wins 槽（打包单 store，§7.9 刀C2）；任务主循环执行 */
}

/* 2.26.2：订阅强制刷新后的页外恢复（docs/播放中刷新订阅方案.md §4.2 步骤 8）。
 * 组合顺序（互审 P1-A 定稿）：建任务 → 投 NCMD_RESTORE_BG（任务内单写者置 want/bg）
 * → netradio_cmd_play(-1,-1) 全身（take/清账/写槽）。绝不外部写 s_wifiWant。 */
bool netradio_restore_session(void)
{
    if (!s_cmdQueue)
        netradio_init();
    bool offPage = !s_pageActive.load();
    if (offPage && !s_bgPref)
        return false; /* 页外恢复要求后台偏好为开（刷新期间用户关了后台=不复活） */
    /* 等旧任务收尾（stop 后可能仍在退栈；静态栈复用安全线） */
    uint32_t t0 = millis();
    while (s_taskRunning && s_taskExitReq.load() && millis() - t0 < 2500)
        vTaskDelay(pdMS_TO_TICKS(20));
    if (!s_taskRunning)
    {
        if (xSemaphoreTake(s_taskCreateMutex, pdMS_TO_TICKS(3000)) != pdTRUE)
            return false;
        bool ok = s_taskRunning || netradioTaskCreateLocked();
        xSemaphoreGive(s_taskCreateMutex);
        if (!ok)
            return false;
    }
    NetCmd c{NCMD_RESTORE_BG, 0, 0, 0};
    postCmd(c);
    netradio_cmd_play(-1, -1); /* 复用手/任务内消费：doPlay 起播（WiFi 未连由槽路径自愈） */
    LOG_PRINTF("[netradio] restore_session offPage=%d task=%d\n",
                  (int)offPage, (int)netradio_task_running());
    return true;
}

void netradio_cmd_playpause(void)
{
    if (!s_cmdQueue) return;
    NetCmd c{NCMD_PAUSE, 0, 0, 0};
    postCmd(c);
}

void netradio_cmd_stop(void)
{
    /* v2.16 无损停止（§18.6 P0-2）：原子标志先行——即使命令满队丢包，主循环 STOP 兜底按 stopWant 补完整收尾；bg 先清使后台会话立即终结 */
    s_stopWant.store(true);
    s_stopWantMs.store(millis()); /* §7.9 刀C2：停止意图时间戳（NCMD_STOP 清播放槽的新旧判据） */
    s_bgPlay.store(false);
    if (!s_cmdQueue)
        return;
    NetCmd c{NCMD_STOP, 0, 0, 0};
    postCmd(c);
}

/* M（2026-11-07）：窗口期停车退栈——推送哨兵/页面自动开窗需要内部 RAM，网收
 * 任务栈 8.6K+音频对象 ~13K 压堆致池切 4.4K 洞缺=自动开窗失败（真机 free=26116
 * largest=8692 slot2 4.2K 洞缺实证）。STOP+collect+任务退栈三连+creator 侧收账
 * 提前（两阶段协议：等 exited→vTaskDelete 归还 14.3K 栈）；页面活跃门旁路
 * （s_parkBypass——推送时用户多在网收页）。恢复走 netradio_cmd_play（建栈+播）。
 * ext 会话中不旁路（DLNA 推流不停车，cast_task_exit_blocked 原 extMode 门保留）。 */
void netradio_park_for_window(void)
{
    netlogo_shutdown(); /* 台标缓冲/任务一并回收（页退同款；网收停播后台标无意义） */
    netradio_cmd_stop();
    if (!s_cmdQueue)
        return; /* 队列未建（极早期）：无任务可停，旗亦不残留 */
    requestCollectAudio();
    s_parkBypass = true;
    s_taskExitReq.store(true);
    /* creator 侧收账提前：等 exited（2s 上限，任务非阻塞纪律）→ vTaskDelete
     * 归还栈（互斥同 netradioTaskCreateLocked）。castWinTask 上下文可 vTaskDelay。 */
    uint32_t t0 = millis();
    while (!s_taskExited && s_taskHandle && millis() - t0 < 2000)
        vTaskDelay(pdMS_TO_TICKS(20));
    if (xSemaphoreTake(s_taskCreateMutex, pdMS_TO_TICKS(3000)) != pdTRUE)
        return; /* 收账留给下次 create 的同步路径（s_taskExited 已置） */
    if (s_taskHandle)
    {
        if (s_taskExited)
        {
            vTaskDelete(s_taskHandle); /* eBlocked 删除：调用者上下文同步收账 */
            s_taskHandle = NULL;
            LOG_PRINTLN("[netradio] parked for window (stack returned)");
        }
        /* 未退成（blocked 撤销）：保留任务服务，旗由任务侧消费 */
    }
    else
    {
        s_taskExitReq.store(false); /* 任务本就不在：旗不残留（防新任务误退） */
    }
    s_parkBypass = false;
    xSemaphoreGive(s_taskCreateMutex);
}

void netradio_cmd_stop_stream(void)
{
    /* 六修 §2.A T0：轻量停流（切源/切类「先停旧」）——队列投递，任务侧只停流
     * 不收尾。满队丢包可容忍：后续 cmd_play 槽链经 doPlay 前置停旧兜底（双保险） */
    if (!s_cmdQueue)
        return;
    NetCmd c{NCMD_STOP_STREAM, 0, 0, 0};
    postCmd(c);
}

/* ===== ext 外源会话公共 API（DLNA 推送；docs/DLNA音频渲染器方案.md §5.3） ===== */
void netradio_cmd_ext_enter(void)
{
    if (!s_cmdQueue) netradio_init();
    s_extHold.store(true); /* §10：页面持有网会话开始（浏览期离页兜底豁免） */
    /* 懒启动（对齐 cmd_page_enter 的任务创建职责；防 --gc-sections 回收同理） */
    if (!s_taskRunning)
    {
        /* §7.13.5 刀4：同 page_enter 静态栈创建（同栈同 TCB 复用）。
         * §12 互审 B5：补 take/give 配对——原版 give 未持互斥=UB，且 page/ext 双入口
         * 并发可对同一 parked 任务双重 vTaskDelete（page_enter :2570 同款 take 形态） */
        if (xSemaphoreTake(s_taskCreateMutex, pdMS_TO_TICKS(3000)) != pdTRUE)
        {
            snapErr("task create busy");
            return;
        }
        if (!s_taskRunning)
        {
            if (!netradioTaskCreateLocked())
            {
                xSemaphoreGive(s_taskCreateMutex);
                snapErr("task create fail");
                return;
            }
            LOG_PRINTLN("[netradio] ext_enter task up (static)");
            xSemaphoreGive(s_taskCreateMutex);
        }
    }
    s_extIntent.store(true); /* 会话意图位（互审三轮 P1-B）：退位判定纳入，防吞后续 PLAY_EXT */
    s_extIntentMs.store(millis());
    NetCmd c{NCMD_EXT_ENTER, 0, 0, 0};
    postCmd(c);
}

void netradio_cmd_ext_leave(void)
{
    /* §10 真机根修配对：定阅播放页离页调用（davDeleteCb）——解除持有位后，
     * 页面自己的 netradio_cmd_stop() 全终结链（wifiWant=false/keep-window）照常走 */
    s_extHold.store(false);
}

void netradio_cmd_play_ext(const char *url, const char *title)
{
    netradio_cmd_play_ext_ex(url, title, NET_EXT_TAG_DLNA); /* v3.0：老签名=DLNA 归属，Dlna 调用点零改动 */
}

void netradio_cmd_play_ext_ex(const char *url, const char *title, uint8_t tag)
{
    if (!s_cmdQueue) netradio_init();
    if (!url || !url[0])
        return;
    if (tag != NET_EXT_TAG_DLNA && tag != NET_EXT_TAG_WEBDAV)
        tag = NET_EXT_TAG_DLNA; /* 防御：未知 tag 落 DLNA 槽（老语义兜底） */
    netradio_cmd_ext_enter(); /* 会话/WiFi ensure（幂等；方案 §5.3.1） */
    /* URL/标题 latest-wins 旁路槽（跨任务经 s_statusMutex 拷贝，互审 P1-1：
     * 不用堆指针防 UAF；512B 上限在 Dlna 层已校验，此处防御性截断）。
     * B5：槽未就绪（calloc 全败）=拒收，防 NULL 解引用。
     * 2026-10-25 冷态首推竞态收口（dlna_autoplay 真机三次实证）：ext_enter 懒启动
     * 的任务未及跑到入口 calloc（FILE preinit 在前）即查槽=必丢→假 PLAYING 无声。
     * 唯一调用方=dlna_srv（SOAP 处理线程，非 UI），可短暂阻塞：有限轮询等五槽
     * 就绪（实测竞态窗 ~100ms），2s 仍缺=真分配失败，拒收兜底语义不变 */
    if (!s_extReqUrl || !s_extReqTitle)
    {
        for (int i = 0; i < 40 && (!s_extReqUrl || !s_extReqTitle); i++)
            vTaskDelay(pdMS_TO_TICKS(50));
        if (!s_extReqUrl || !s_extReqTitle)
        {
            LOG_PRINTLN("[netradio] play_ext dropped (ext bufs unavailable after wait)");
            return;
        }
    }
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    snprintf(s_extReqUrl, EXT_REQ_URL_CAP, "%s", url);
    snprintf(s_extReqTitle, EXT_REQ_TITLE_CAP, "%s", title ? title : "");
    xSemaphoreGive(s_statusMutex);
    NetCmd c{NCMD_PLAY_EXT, (int32_t)tag, 0, 0}; /* v3.0：发起者 tag 随命令入队 */
    postCmd(c);
}

void netradio_ext_set_auth(const char *user, const char *pwd)
{
    snprintf(s_extAuthUser, sizeof(s_extAuthUser), "%s", user ? user : "");
    snprintf(s_extAuthPwd, sizeof(s_extAuthPwd), "%s", pwd ? pwd : "");
    LOG_PRINTF("[wdav] set_auth user='%s' pwd_len=%d\n", s_extAuthUser, (int)strlen(s_extAuthPwd)); /* 诊断 */
}

void netradio_cmd_pause_set(bool pause)
{
    if (!s_cmdQueue) netradio_init();
    NetCmd c{NCMD_PAUSE_SET, pause ? 1 : 0, 0, 0};
    postCmd(c);
}

/* §7.9 刀D：DLNA REL_TIME seek（latest-wins 槽，任务循环消费；快速连拖只执行
 * 最后一次）。不查当下状态——SOAP 门已做粗筛，运行期由任务侧 seekTo 再验 */
void netradio_cmd_seek_ext(uint32_t sec)
{
    if (!s_cmdQueue) netradio_init();
    s_seekReqSec.store(sec);
}

/* §7.9 刀D：ext 流可 seek（时长>0+流形态支持；任务侧采样镜像，SOAP 710 判据） */
bool netradio_ext_seekable(void)
{
    return s_extSeekable.load();
}

bool netradio_ext_ended_consume(int *reason)
{
    return netradio_ext_ended_consume_tag(NET_EXT_TAG_DLNA, reason); /* v3.0：老签名=DLNA 槽 */
}

bool netradio_ext_ended_consume_tag(uint8_t tag, int *reason)
{
    if (tag > NET_EXT_TAG_WEBDAV)
        tag = NET_EXT_TAG_DLNA;
    int r = s_extEnd[tag].exchange((int)EXT_END_NONE);
    if (r == (int)EXT_END_NONE)
        return false;
    if (reason)
        *reason = r;
    return true;
}

uint8_t netradio_ext_owner(void)
{
    return s_extTag.load(); /* v3.0：当前（或最近）ext 会话发起者；配 ext_active() 组合「我的会话」谓词 */
}

bool netradio_ext_active(void)
{
    return s_extMode.load();
}

bool netradio_ext_id3_get(char *title, size_t tcap, char *artist, size_t acap,
                          char *album, size_t bcap)
{
    if (!title || !artist || !album)
        return false;
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    bool has = s_extId3Title && s_extId3Title[0] != 0;
    snprintf(title, tcap, "%s", s_extId3Title ? s_extId3Title : "");
    snprintf(artist, acap, "%s", s_extId3Artist ? s_extId3Artist : "");
    snprintf(album, bcap, "%s", s_extId3Album ? s_extId3Album : "");
    xSemaphoreGive(s_statusMutex);
    return has;
}

/* ===== 延时关网（§17.15）：空闲窗口查询 + 立即释放请求（任意上下文；非阻塞） ===== */
bool netradio_wifi_idle(void)
{
    /* 页活动/播放会话/bg/ext 任一存在=真占用（窗口判 idle 的对偶；netSvc/门户转 own 前置查询） */
    return !s_pageActive.load() && !s_wifiWant && !s_bgPlay.load() && !s_extMode.load();
}

void netradio_wifi_keep_tick(void)
{
    /* §17.15 关网窗消费（互审 P0-3 迁移）：原在网收任务循环——终态全收退栈后
     * 无人消费=owner 僵尸（心跳/OTA/门户全卡 owner=NETRADIO）。netSvc 主循环
     * 每拍调用；任务在/不在都覆盖（任务内 tick 已撤，单一消费点）。非阻塞 */
    if (s_wifiKeep.armed)
    {
        WifiKeepConds kc = {s_wifiWant, wifiHoldActive(), ota_busy(),
                            g_wifiOwner == WIFI_OWNER_NETRADIO ||
                                g_wifiOwner == WIFI_OWNER_NONE};
        if (wifiKeepTick(s_wifiKeep, millis(), kc) == WKA_CLOSE)
            wifiIdleCloseNow("window expired");
    }
}

void netradio_wifi_release_request(void)
{
    /* 终态全收（互审三轮 P2）：任务已退时无消费者——就地执行释放。复制
     * NCMD_WIFI_FORCE_OFF 双门（防 OTA 下载期/借位中被直执断网） */
    if (!s_taskRunning)
    {
        if (s_wifiWant || s_pageActive.load() || s_bgPlay.load() || s_extMode.load() ||
            s_extIntent.load() || wifiHoldActive() || ota_busy() ||
            (g_wifiOwner != WIFI_OWNER_NETRADIO && g_wifiOwner != WIFI_OWNER_NONE))
            return;
        wifiIdleCloseNow("release (task gone)");
        return;
    }
    if (!s_cmdQueue)
        return;
    NetCmd c{NCMD_WIFI_FORCE_OFF, 0, 0, 0};
    postCmd(c); /* 忙时任务侧 no-op，请求方超时回落借用逻辑 */
}

void netradio_wifi_keep_rearm(void)
{
    /* 2.26.2 订阅强制刷新收尾：清 WIFI_HOLD_SUBSYNC 前重挂 120s keep 锚
     * （docs/播放中刷新订阅方案.md P2-a：恢复投递到任务占网之间防 1s tick 断网）。 */
    wifiKeepArm(s_wifiKeep, millis());
}

void netradio_cmd_volume(int v)
{
    if (v < 0) v = 0;
    if (v > 31) v = 31; /* 全局音量契约 0-31（对齐 radio_cmd_volume 提交侧） */
    NetCmd c{NCMD_VOLUME, v, 0, 0};
    postCmd(c);
}

void netradio_cmd_mute(bool mute)
{
    NetCmd c{NCMD_MUTE, mute ? 1 : 0, 0, 0};
    postCmd(c);
}

void netradio_cmd_flush(void)
{
    NetCmd c{NCMD_FLUSH, 0, 0, 0};
    postCmd(c);
}

void netradio_get_status(NetRadioStatus *out)
{
    if (!out) return;
    if (!s_statusMutex)
    {
        memset(out, 0, sizeof(*out));
        return;
    }
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    *out = s_status;
    xSemaphoreGive(s_statusMutex);
}

/* 有界等待版（2026-11-17 RC 卡死战役）：超时=false 且 *out 不变 */
bool netradio_get_status_t(NetRadioStatus *out, uint32_t timeoutMs)
{
    if (!out || !s_statusMutex) return false;
    if (xSemaphoreTake(s_statusMutex, pdMS_TO_TICKS(timeoutMs)) != pdTRUE) return false;
    *out = s_status;
    xSemaphoreGive(s_statusMutex);
    return true;
}

bool netradio_page_active(void) { return s_pageActive.load(); }

void netradio_cmd_bg_play(bool bg)
{
    s_bgPlay.store(bg); /* 原子直写：无损即时（PAGE_LEAVE/STOP 判定依赖） */
    s_bgPref = bg;      /* §30.2：偏好镜像+NVS 同步直写（不进 nvsFlush 脏键集，无并发交叉） */
    if (s_prefsOpen) s_prefs.putUChar("bg", bg ? 1 : 0);
    if (bg)
        s_stopWant.store(false);
}

bool netradio_bg_playing(void) { return s_bgPref; } /* §30.2：UI 值列显示偏好（非运行位） */

uint8_t netradio_spec_style(void) { return s_specStyle; }

bool netradio_reconnecting(void) { return s_reconnFlag.load(); } /* netlogo 静默窗判据（断流死机加固方案 §2.3） */

void netradio_cmd_spec_style(uint8_t st)
{
    st = netradioSpecStyleSanitize(st); /* 非法归 0（读写两路同净化） */
    if (st == s_specStyle)
        return;             /* 值不变不写：防连击重复 NVS 提交（互审 P2-5） */
    s_specStyle = st;
    if (s_prefsOpen)
        s_prefs.putUChar("specstyle", st); /* 低频直写不进脏键集（bg 先例） */
}

uint8_t netradio_ui_pref(void) { return s_uiPref; }

void netradio_cmd_ui_pref(uint8_t v)
{
    v = netradioUiPrefSanitize(v); /* 非法归 0（读写两路同净化） */
    if (v == s_uiPref)
        return;             /* 值不变不写：防连击重复 NVS 提交（specstyle 同款） */
    s_uiPref = v;
    if (s_prefsOpen)
        s_prefs.putUChar("uipref", v); /* 低频直写不进脏键集（specstyle 先例） */
}

bool netradio_audio_active(void)
{
    /* 流会话持有中（Radio PP_ENTER 出声护栏数据源）：暂停态 isRunning=false → 不拦出声（无声源） */
    return s_audio && !s_audioUnloading.load() && s_audio->isRunning();
}

bool netradio_bg_active(void)
{
    /* 标题栏方案 §C.5：主菜单「网收后台」标识判据。三条件组合放模块内一次算好
     * （UI 侧三连调有竞态窗）；ext 剔除=DLNA ext 会话期间网收必非自播，防与 DLNA 标识双亮 */
    return netradio_audio_active() && !netradio_page_active() && !netradio_ext_active();
}

uint32_t netradio_first_pcm_seq(void) { return s_firstPcmSeq.load(); }
bool netradio_audio_up(void)
{
    /* 音频管线已装载（懒装载完成即含空闲未播态；2.23.158 僵态复盘新增） */
    return s_audio != nullptr && !s_audioUnloading.load();
}

bool netradio_task_running(void)
{
    /* 任务在位（§7.6 v2 刀1：轻量门前提——任务不在时 DLNA Play 需先建 14.3K
     * 任务，12K 放行会受理后无声，互审 P1-4）。与 audio_up 语义近期重合
     * （audio_up⇒任务在），留作纵深防御：防未来绕过 !s_audio 守卫的路径 */
    return s_taskRunning;
}

bool netradio_collect_pending(void)
{
    /* 终态收集待办/在飞（§7.6 v2：轻量门排他——收集正在删 Audio 时放行新会话
     * 会撞 ensureAudio 25K<28K hold，互审四轮 P1-3） */
    return s_collectReq.load();
}

bool netradio_audio_gate_ok(void)
{
    /* 装载水位门现值（ensureAudio 同判据 28K/6K；抢占收敛等待早退用，互审二轮
     * P2-2：稳定带低于装载门时先等下游门过再放行，防 audio hold 循环） */
    return heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >= NET_AUDIO_MIN_FREE &&
           heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) >= NET_AUDIO_MIN_BLOCK;
}

void netradio_get_levels(uint8_t *l, uint8_t *r)
{
    if (l) *l = (uint8_t)s_lvlL.load();
    if (r) *r = (uint8_t)s_lvlR.load();
}

/* 24 段频谱快照（库 v2-7 getSpectrumBands 转发；无音频/未播放时全 0）。
 * LVGL 上下文读写；播放页 30ms 调用 */
void netradio_get_spectrum(uint8_t *out, uint8_t n)
{
    if (!out || !n) return;
    if (n > NET_SPECTRUM_BANDS) n = NET_SPECTRUM_BANDS;
    if (!s_audio || s_audioUnloading.load())
    {
        memset(out, 0, n);
        return;
    }
    const uint8_t *p = s_audio->getSpectrumBands();
    memcpy(out, p, n);
}

int netradio_cur_station(void) { return s_curIdx; }
int netradio_cur_cat(void) { return s_curCat; }

/* ===== 播放源视图（方案 §3.2；访问器层过滤，UI 唯一入口） ===== */
uint8_t netradio_get_src(void)
{
    NetRadioStatus st;
    netradio_get_status(&st);
    return netSrcValid(st.src) ? st.src : NSRC_RADIO;
}

void netradio_cmd_set_src(uint8_t src)
{
    if (!netSrcValid(src)) return;
    if (!s_cmdQueue) netradio_init();
    NetCmd c{NCMD_SET_SRC, (int32_t)src, 0, 0};
    postCmd(c);
}

/* 2.25.0 三源视图：RADIO=全部 ConfigStore 分类；PODCAST=PodSub 主题；QTFM=虚拟段。
 * （RbSync 订阅掩码退役，srcBuildSubMaskLocked/rb_sync_cat_id 删除） */
int netradio_src_cat_count(uint8_t src)
{
    if (!netSrcValid(src)) return 0;
    if (src == NSRC_PODCAST) return podsub_feed_count();
    if (src == NSRC_QTFM) return QTFM_CAT_N;
    rcTick();
    rcLock();
    int n = s_rcN;
    rcUnlock();
    return n;
}

int netradio_src_cat_at(uint8_t src, int viewIdx)
{
    if (!netSrcValid(src) || viewIdx < 0) return -1;
    if (src == NSRC_PODCAST)
        return (viewIdx < podsub_feed_count()) ? (int)NRC_POD_CAT + viewIdx : -1;
    if (src == NSRC_QTFM)
        return (viewIdx < QTFM_CAT_N) ? (int)NRC_QTFM_CAT + viewIdx : -1;
    rcTick();
    rcLock();
    int c = (viewIdx < s_rcN) ? viewIdx : -1;
    rcUnlock();
    return c;
}

/* 访问器可能在 LVGL 线程与任务并发触发缓存重建：统一走 rcMu（v3.1 加固） */
int netradio_cat_count(void)
{
    rcTick();
    rcLock();
    int n = s_rcN;
    rcUnlock();
    return n;
}
const char *netradio_cat_name(int cat)
{
    static char buf[49];
    if (rcCatIsQtfm(cat)) /* 虚拟分类段：分类表名（方案 §3.3 #11） */
    {
        int i = cat - (int)NRC_QTFM_CAT;
        return (i >= 0 && i < QTFM_CAT_N) ? QTFM_CATS[i].name : "";
    }
    if (rcCatIsPod(cat)) /* 播客虚拟分类段：主题名（PodSub 常驻 RAM，无撕裂） */
    {
        int i = cat - (int)NRC_POD_CAT;
        return (i >= 0 && i < NRC_POD_FEED_MAX) ? podsub_feed_name(i) : "";
    }
    rcTick();
    rcLock();
    snprintf(buf, sizeof(buf), "%s",
             (cat >= 0 && cat < s_rcN) ? s_rc->catName[cat] : "");
    rcUnlock();
    return buf;
}
int netradio_station_count(int cat)
{
    if (rcCatIsQtfm(cat)) /* 虚拟分类段：分类表台数（方案 §3.3 #5） */
    {
        int i = cat - (int)NRC_QTFM_CAT;
        return (i >= 0 && i < QTFM_CAT_N) ? (int)QTFM_CATS[i].cnt : 0;
    }
    if (rcCatIsPod(cat))
    {
        int i = cat - (int)NRC_POD_CAT;
        return (i >= 0 && i < NRC_POD_FEED_MAX) ? podsub_feed_ep_count(i) : 0;
    }
    rcTick();
    rcLock();
    int n = (cat == s_rcNamesCat) ? s_rcNameN : rcCount(cat);
    rcUnlock();
    return n;
}
const char *netradio_station_name(int cat, int idx)
{
    /* 返回值在锁内拷贝到静态缓冲再交出指针：调用方（LVGL 线程）随后读串期间
     * 任务侧可能重建缓存，直指 s_rc->names[] 有撕裂风险 */
    static char buf[49];
    if (rcCatIsQtfm(cat))
    {
        int i = cat - (int)NRC_QTFM_CAT;
        if (i >= 0 && i < QTFM_CAT_N && idx >= 0 && idx < (int)QTFM_CATS[i].cnt)
            return QTFM_STATIONS[QTFM_CATS[i].off + idx].name; /* const 常量，无撕裂 */
        return "";
    }
    if (rcCatIsPod(cat)) /* 播客：标题缓存（96B 行指针；快照侧仍 48B 截断） */
    {
        int i = cat - (int)NRC_POD_CAT;
        if (i < 0 || i >= NRC_POD_FEED_MAX) return "";
        podsub_preload_feed(i); /* 幂等：同 feed 已载直接返回 */
        return podsub_ep_name(i, idx);
    }
    rcLock();
    rcTickLocked();
    if (cat != s_rcNamesCat)
        rcReloadNamesLocked(cat);
    snprintf(buf, sizeof(buf), "%s",
             (cat >= 0 && idx >= 0 && idx < s_rcNameN) ? s_rc->names[idx] : "");
    rcUnlock();
    return buf;
}

uint32_t netradio_station_cid(int cat, int idx)
{
    if (rcCatIsQtfm(cat)) /* QTFM 虚拟分类段：查台表 cid（台标图方案 §3；重复 cid 指向同一路流，共图符合预期） */
    {
        int i = cat - (int)NRC_QTFM_CAT;
        if (i >= 0 && i < QTFM_CAT_N && idx >= 0 && idx < (int)QTFM_CATS[i].cnt)
            return QTFM_STATIONS[QTFM_CATS[i].off + idx].cid; /* const 常量，无撕裂 */
    }
    return 0; /* 订阅/本地台无 cid（P2 图集走 md5 键，另案） */
}

bool netradio_row_ids(int cat, int idx, uint16_t *catId, uint32_t *stnId)
{
    /* 收藏功能补全三轮优化（用户 2026-10-18 #3）：任意行稳定 id 对——列表行心形标
     * 逐行判定收藏态。netradio_cur_ids 的 (cat,idx) 参数化版（锁内同款纪律：
     * 不嵌套其他 netradio_* 访问器，非递归信号量会死锁） */
    if (!catId || !stnId) return false;
    rcLock();
    rcTickLocked();
    bool ok = false;
    if (rcCatOk(cat) && idx >= 0)
    {
        if (rcCatIsQtfm(cat))
        {
            int i = cat - (int)NRC_QTFM_CAT;
            if (i < QTFM_CAT_N && idx < (int)QTFM_CATS[i].cnt)
            {
                *catId = (uint16_t)cat;                             /* 虚拟类号 120..132 */
                *stnId = QTFM_STATIONS[QTFM_CATS[i].off + idx].cid; /* cid u32 */
                ok = true;
            }
        }
        else if (cat < s_rcN)
        {
            if (cat != s_rcNamesCat)
                rcReloadNamesLocked(cat); /* 确保 s_rcStnId 缓存对应本类（station_name 同款） */
            if (idx < s_rcNameN)
            {
                *catId = s_rc->catId[cat];
                *stnId = s_rc->stnId[idx]; /* u16 台 id 存 u32 槽 */
                ok = true;
            }
        }
    }
    rcUnlock();
    return ok;
}

bool netradio_cur_ids(uint16_t *catId, uint32_t *stnId)
{
    /* 收藏系统（物理按键与收藏方案 §9.2）：当前在播台稳定 id 对。锁内直接读表/缓存
     * （不嵌套调用其他 netradio_* 访问器——它们各自取锁，非递归信号量会死锁） */
    if (!catId || !stnId) return false;
    rcLock();
    rcTickLocked();
    int cat = s_curCat, idx = s_curIdx;
    bool ok = false;
    if (rcCatOk(cat) && idx >= 0)
    {
        if (rcCatIsQtfm(cat))
        {
            int i = cat - (int)NRC_QTFM_CAT;
            if (i < QTFM_CAT_N && idx < (int)QTFM_CATS[i].cnt)
            {
                *catId = (uint16_t)cat;                                  /* 虚拟类号 120..132 */
                *stnId = QTFM_STATIONS[QTFM_CATS[i].off + idx].cid;      /* cid u32 */
                ok = true;
            }
        }
        else if (cat < s_rcN)
        {
            if (cat != s_rcNamesCat)
                rcReloadNamesLocked(cat); /* 确保 s_rcStnId 缓存对应本类（station_name 同款） */
            if (idx < s_rcNameN)
            {
                *catId = s_rc->catId[cat];
                *stnId = s_rc->stnId[idx]; /* u16 台 id 存 u32 槽 */
                ok = true;
            }
        }
    }
    rcUnlock();
    return ok;
}

bool netradio_qtfm_lookup_cid(uint32_t cid, int *catOut, int *idxOut)
{
    /* 收藏回放存活校验（方案 §9.3）：cid→(虚拟类, 类内 idx)；表缩容后未命中=失效。
     * 纯常量表扫描（1034×4B 比较，微秒级），无锁（const 段不撕裂） */
    if (!catOut || !idxOut || cid == 0) return false;
    for (int i = 0; i < (int)QTFM_STN_N; i++)
        if (QTFM_STATIONS[i].cid == cid)
        {
            for (int c = 0; c < QTFM_CAT_N; c++)
            {
                if (i >= (int)QTFM_CATS[c].off && i < (int)QTFM_CATS[c].off + (int)QTFM_CATS[c].cnt)
                {
                    *catOut = (int)NRC_QTFM_CAT + c;
                    *idxOut = i - (int)QTFM_CATS[c].off;
                    return true;
                }
            }
            return false; /* 有台无类归属（表生成异常）：按失效 */
        }
    return false;
}

int netradio_wifi_ui_state(void)
{
    NetRadioStatus st;
    netradio_get_status(&st);
    return st.wifiState; /* 枚举值与 UI 映射约定一致：0=off 1=connecting 2=connected 3=failed */
}

int netradio_wifi_ui_level(void)
{
    if (!netradio_page_active() || WiFi.status() != WL_CONNECTED) return 0;
    int32_t rssi = WiFi.RSSI();
    if (rssi >= -60) return 3;
    if (rssi >= -70) return 2;
    return 1;
}

/* ===== Audio 3.4.7 事件接线（替代 3.0.12 弱函数覆盖；netRadioTask 上下文，不碰 LVGL） =====
 * 3.4.7 事件经静态 audio_info_callback 派发（Audio::loop 内），字段约定：
 * m.msg=载荷文本 m.s=事件名 m.arg1=载荷末尾数字。编解码格式改用 getCodecname()
 * 快照采样（500ms 看护块内），不再做 info 文本嗅探。 */
static void bitrateFeed(uint32_t bps)
{
    s_brEma = s_brEma ? (s_brEma * 3 + bps) / 4 : bps;
    uint16_t showK = (uint16_t)(((s_brEma + 500) / 1000 + 8) / 16 * 16);
    xSemaphoreTake(s_statusMutex, portMAX_DELAY);
    s_status.bitrateKbps = showK;
    xSemaphoreGive(s_statusMutex);
}

static void onAudioEvent(const Audio::msg_t &m)
{
    switch (m.e)
    {
    case Audio::evt_streamtitle:
    {
        xSemaphoreTake(s_statusMutex, portMAX_DELAY);
        snprintf(s_status.streamTitle, sizeof(s_status.streamTitle), "%s", m.msg ? m.msg : "");
        textSanitize(s_status.streamTitle);
        xSemaphoreGive(s_statusMutex);
        break;
    }
    case Audio::evt_bitrate:
        if (m.arg1 > 0)
            bitrateFeed((uint32_t)m.arg1); /* bps（extract_last_number 提取） */
        break;
    case Audio::evt_id3data: /* 2.23.147：推流 ID3 标签（"Title: x"/"Artist: x"/"Album: x"，库已 latin→UTF8） */
        if (s_extMode.load() && s_extId3Title && s_extId3Artist && s_extId3Album)
        {
            const char *val = m.msg ? m.msg : "";
            bool hit = false;
            xSemaphoreTake(s_statusMutex, portMAX_DELAY);
            if (!strncmp(val, "Title: ", 7)) { snprintf(s_extId3Title, EXT_ID3_CAP, "%s", val + 7); hit = true; }
            else if (!strncmp(val, "Artist: ", 8)) { snprintf(s_extId3Artist, EXT_ID3_CAP, "%s", val + 8); hit = true; }
            else if (!strncmp(val, "Album: ", 7)) { snprintf(s_extId3Album, EXT_ID3_CAP, "%s", val + 7); hit = true; }
            xSemaphoreGive(s_statusMutex);
            if (hit)
                LOG_PRINTF("[netradio] ext id3: %s\n", val);
        }
        break;
    case Audio::evt_stall: /* v2-10：库内断流报告（音频任务只发现不重连）→ 本任务统一重连（§2.2） */
        LOG_PRINTF("[audio] stall: %s\n", m.msg ? m.msg : "");
        s_recnLib++;
        if (s_podMode.load())
        {
            /* 播客文件语义：坏了就停，不自动重连（v1） */
            s_podMode.store(false);
            snapPlay(NP_IDLE);
            snapErr("播放中断");
            netradio_cmd_stop();
            break;
        }
        if (s_extMode.load())
        {
            /* ext 文件流语义：坏了就停（方案 §5.3.4），不重连 */
            extStopFull("lib-stall", EXT_END_STALL);
            break;
        }
        if ((s_pageActive.load() || s_bgPlay.load()) && s_wifiWant && !s_paused && !s_stallStop)
        {
            s_pendingPlay = true; /* 与 evt_eof 同形状幂等；停播位拦截（§2.4） */
            snapPlay(NP_RECONNECT);
        }
        break;
    case Audio::evt_eof:
        LOG_PRINTF("[audio] eof: %s\n", m.msg ? m.msg : "");
        if (s_podMode.load())
        {
            /* 2.26.39 播客连播（用户拍板方案 A：EOF→自动下一集，到尾停止，默认开启）。
             * ① stale EOF 防护（WebDAV 2.3.6 判据照搬）：换集瞬间旧流 EOF 迟到新曲
             *    起播后上报——EOF 携带 URL 与当前会话账不符即旧流残留，丢弃 */
            if (s_curPlayUrl[0] && m.msg && strcmp(m.msg, s_curPlayUrl) != 0)
            {
                LOG_PRINTF("[netradio] pod stale eof ignored (cur=%.60s)\n", s_curPlayUrl);
                break;
            }
            /* ② 连播：cast 仲裁在持（推送刚抢占）=放弃连播（章程：推送优先）；
             *    下一集有效（idx+1 < 本 feed 集数）→ latest-wins 槽投递——本分支跑在
             *    音频事件上下文，直置槽（原子单 store 跨任务安全）由 netradio 任务
             *    循环顶「播放请求槽执行」点消费；不经 cmd_play（其 cast_arb_take
             *    在推送刚接管窗有竞态，owner 此时已是 NET 无需再 take） */
            int fi = s_curCat - (int)NRC_POD_CAT;
            if (fi >= 0 && fi < NRC_POD_FEED_MAX && !cast_arb_active() && s_curIdx >= 0)
            {
                int cnt = podsub_feed_ep_count(fi);
                int next = s_curIdx + 1;
                if (next < cnt)
                {
                    LOG_PRINTF("[netradio] pod autoplay next: cat=%d idx=%d/%d\n",
                                  (int)s_curCat, next, cnt);
                    s_podMode.store(false); /* doPlay 受理段重新置位（防窗口期 stall 分支误入） */
                    snapErr("下一集"); /* 状态块 68px 宽（小字体单行上限），长文案会 CLIP 硬裁 */
                    snapPlay(NP_CONNECTING);
                    s_playReqPack.store(cast_play_pack(millis(), s_curCat, next));
                    break;
                }
            }
            /* ③ 到尾/仲裁在持：维持终态（用户拍板：到尾停止） */
            s_podMode.store(false);
            snapPlay(NP_IDLE);
            snapErr("播放完成");
            break;
        }
        if (s_extMode.load())
        {
            /* v3.6（2026-10-30 长稳实锤）：换集瞬间旧流的 EOF 会**迟到**到新曲起播
             * 之后才上报（真机现场：doPlay 004 → connecttohost OK → 此时才来
             * `[audio] eof: …/003…wma`），若不比对流身份就会把新会话直接判成
             * "播完"→ 连播死在第二集，页面退回列表、psram 回落。判据=EOF 携带的
             * URL 与当前 ext 请求 URL 不同 ⇒ 旧流残留，丢弃。 */
            bool stale = false;
            if (s_extReqUrl && m.msg)
            {
                xSemaphoreTake(s_statusMutex, portMAX_DELAY);
                stale = (strcmp(m.msg, s_extReqUrl) != 0);
                xSemaphoreGive(s_statusMutex);
            }
            if (stale)
            {
                LOG_PRINTF("[netradio] stale eof ignored (cur=%s)\n", s_extReqUrl ? s_extReqUrl : "");
                break;
            }
            /* ext 文件播完=终态（方案 §5.3.5/A6：不重播防死循环）；DLNA 层经门闩转 STOPPED */
            extStopFull("eof", EXT_END_EOF);
            break;
        }
        /* 断流：会话内自动重播当前台（掉线路径由 wifiMachine 兜底，两处幂等） */
        if ((s_pageActive.load() || s_bgPlay.load()) && s_wifiWant && !s_paused && !s_stallStop) /* 停播位拦截（§2.4） */
        {
            s_pendingPlay = true;
            snapPlay(NP_RECONNECT);
            snapErr("stream eof");
        }
        break;
    case Audio::evt_lasthost:
        LOG_PRINTF("[audio] lasthost: %s\n", m.msg ? m.msg : "");
        break;
    case Audio::evt_log:
        /* v2-15 取证接线：库内部日志（解码器报错/重同步洪流）原被静默丢弃——
         * asiafm 排障需看见真实报错（issue #1164/#1211 的"Bitstream value not
         * allowed"类洪流）。诊断期全量打印，定位后可收敛为计数 */
        LOG_PRINTF("[audio-log] %s\n", m.msg ? m.msg : "");
        break;
    default:
        break;
    }
}

/* PCM 输出回调（库 PeriodicTask 上下文，每解码批一次，I2S 写前）。
 * 3.4.7 起样本为 int32 交错双声道、PCM16 左移 16 位：
 * 交错 L/R 求峰值 → 平方根感知映射 0~100 → 快攻慢放电平表 */
void audio_process_i2s(int32_t *outBuff, int16_t validSamples, bool *continueI2S)
{
    *continueI2S = true;
    if (!outBuff || !validSamples) return;
    s_lastPcmMs.store(millis()); /* D.2 断流探测：真实 PCM 到达即刷新并武装 */
    if (!s_pcmArmed.load()) /* §7.19 验收基建：本会话首帧 PCM ACK（解静音判据证据） */
    {
        s_firstPcmSeq.fetch_add(1);
        LOG_PRINTF("[handoff] first-pcm src=%s seq=%u\n",
                      s_extMode.load() ? "DLNA" : "NET",
                      (unsigned)s_firstPcmSeq.load());
    }
    s_pcmArmed.store(true);
    s_pcmCounted.store(false);
    if (s_hwMuteRelMs != 0 && s_hwMutePcmMs.load() == 0)
        s_hwMutePcmMs.store(millis()); /* 恢复过渡：首 PCM 到达锚（主循环 +ε 后解除 IO3 静音） */
    /* 列表页 L/R 电平柱改预增益取样（docs/网收可视化音量无关与解码停摆看门狗
     * 误杀修复方案.md F1，2026-11-07 用户报「左右声道图表受音量控制」）：原实现
     * 在本钩子（Gain 之后）逐样本取 |PCM16|，只补偿 trim 不补偿主音量曲线
     * （vol=2 需补偿 ≈756×）→ 音量越低柱越塌。改读库内预增益峰值包络
     * getVUlevel()（calculateVUlevel 在 Gain 之前喂入，快攻/保持/慢放，0~255/
     * 声道）——与音量/静音/balance/trim 全无关，「只要有流量就显示」（静音态
     * 柱仍动=有意行为，用户字面拍板）。映射保留原平方根感知曲线
     * sqrt(vu×128)×0.5524（库内刻度 PCM16=vu×128；vu=255→100）。
     * 字节序：getVUlevel 返回 (right<<8)|left——低字节=L、高字节=R（互审 P1-1，
     * 既有 ：2649 消费点是反的已顺手修）。本钩子在音频任务内，getVUlevel 同任务
     * 写同任务读，无竞争。 */
    uint16_t vu = s_audio ? s_audio->getVUlevel() : 0;
    uint8_t vuL = (uint8_t)(vu & 0xFF);        /* 低字节=左 */
    uint8_t vuR = (uint8_t)((vu >> 8) & 0xFF); /* 高字节=右 */
    uint16_t tl = (uint16_t)(sqrtf((float)vuL * 128.0f) * 0.5524f + 0.5f);
    uint16_t tr = (uint16_t)(sqrtf((float)vuR * 128.0f) * 0.5524f + 0.5f);
    if (tl > 100) tl = 100;
    if (tr > 100) tr = 100;
    /* 一次性自证打印：电平首次非零即证明预增益链已被链接并调用（防再次静默
     * 失联——原「VU chain live」随逐样本循环删除，等价保留，§7.19 验收基建） */
    static bool s_vuLive = false;
    if (!s_vuLive && (tl > 1 || tr > 1))
    {
        s_vuLive = true;
        LOG_PRINTF("[netradio] VU chain live: pre-gain vu linked, L=%u R=%u\n", tl, tr);
    }
    /* 快攻慢放：上升立即跟随，衰减 ×0.8 */
    uint16_t ol = s_lvlL.load(), orr = s_lvlR.load();
    s_lvlL.store(tl > ol ? tl : (uint16_t)(ol * 4 / 5));
    s_lvlR.store(tr > orr ? tr : (uint16_t)(orr * 4 / 5));
}

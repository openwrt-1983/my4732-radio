/**
 * @file Dlna.cpp
 * @brief DLNA 渲染器门面实现（docs/DLNA音频渲染器方案.md §5.1~§5.5）
 *
 * 会话语义对齐 AirPlay：推送即接管（仲裁钩子停 AirPlay；FM 由 doPlay 闸门链兜）；
 * EOF/stall/失败经 NetRadio ext 门闩上浮转 STOPPED；60s 宽限关网链在 DlnaUI。
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "Dlna.h"
#include "DlnaLogic.h"
#include "dlna_xml.h"

#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include "NetRadio.h"
#include "AirPlay.h"
#include "OtaAgent.h" /* Seek 诊断心跳上报（2026-10-26 QQ音乐拖进度远程取证） */
#ifndef SIM_BUILD
#include <esp_heap_caps.h> /* C6' ctx 大缓冲 PSRAM 优先（§7.7.3） */
#endif

/* C6'（§7.7.3；互审 P0-1/P0-2 修订）：ctx 大缓冲 PSRAM 优先——DlnaHttp ~13.9K
 * 连续块（rxBuf 8192+req/resp 体）+DlnaSsdp ~1.5K 原占内部堆=服务常驻 ~28K，
 * tick 可见性门（20000）永拒。落 PSRAM 后常驻内部堆 ≈12.5K（栈 8192+scratch
 * 3800+壳）。控制面低频（SSDP/SOAP KB 级），PSRAM 时延无感；free 通用无需改
 * 焚毁路径；任务栈仍禁入 PSRAM（spiram_task.h 空壳教训）。 */
static void *dlnaPsramAlloc(size_t n)
{
#ifndef SIM_BUILD
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
    if (p)
        return p;
#endif
    return malloc(n); /* PSRAM 不满/无旗标回退内部（free 同一路径） */
}

/* 内存批 1 B3：calloc 语义版（BSS→堆迁移必须零初始化，互审 B-P0-1） */
static void *dlnaPsramCalloc(size_t n)
{
    void *p = dlnaPsramAlloc(n);
    if (p)
        memset(p, 0, n);
    return p;
}

/* ===== 静态成员 ===== */
bool Dlna::s_started = false;
uint32_t Dlna::s_playAcceptedMs = 0; /* §7.8 刀1b：已受理 Play 锚（命令消费延迟窗的幂等；跨任务单字宽读写无撕裂，与 s_dmrTransport 同口径） */
char *Dlna::s_uri = NULL;            /* 内存批 1 B3：BSS→PSRAM 堆（start 时 calloc） */
char *Dlna::s_prevUri = NULL;
char *Dlna::s_nextUri = NULL;
char Dlna::s_nextTitle[96] = "";
char Dlna::s_nextArtist[64] = "";
char Dlna::s_nextAlbum[64] = "";
uint32_t Dlna::s_nextDurSec = 0;
/* §7.25 设备端上一曲历史（单槽；手机队列不可反查） */
char Dlna::s_prevTitle[96] = "";
Dlna::TrackCb Dlna::s_trackCb = nullptr;
std::atomic<bool> Dlna::s_autoNextReq{false};
std::atomic<bool> Dlna::s_notifyTrackDirty{false};
std::atomic<uint32_t> Dlna::s_autoNextCheckMs{0};
volatile bool Dlna::s_stopFlag = false;
/* §7.19 验收基建：dlna_srv 任务心跳（task 死=停走） */
volatile uint32_t Dlna::s_taskHbMs = 0;
uint32_t Dlna::heartbeatMs(void) { return s_taskHbMs; }
void *Dlna::s_taskHandle = NULL;
/* §7.29 刀三：dlna_srv 栈静态化（每 start/stop 周期 8K 堆进出=内部堆碎裂引擎
 * 主件，§7.13.5 netradio 同款手法）。BSS +8192+TCB≈8.6K；栈梯取消——常驻满配
 * 8192，「降档 6144/5120 成功创建」的定时炸弹路径一并拆除 */
/* 2.25.14（用户定案“能放 PSRAM 的都放”）：dlna_srv 栈 8K 从 BSS 迁 PSRAM
 * （CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY=y）；TCB 仍留内部。DLNA 任务不写 flash。 */
static StackType_t *s_dlnaStack = nullptr;
static StaticTask_t s_dlnaTcb;
static StackType_t *dlnaStackPtr(void)
{
    if (!s_dlnaStack)
        s_dlnaStack = (StackType_t *)heap_caps_malloc(8192, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_dlnaStack)
        s_dlnaStack = (StackType_t *)heap_caps_malloc(8192, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    return s_dlnaStack;
}
char Dlna::s_name[64] = "My4732Radio";
char Dlna::s_udn[48] = "";
char Dlna::s_location[96] = "";
char Dlna::s_title[96] = "";
char Dlna::s_artist[64] = "";
char Dlna::s_album[64] = "";
uint32_t Dlna::s_didDurSec = 0;
char Dlna::s_didlTitle[96] = "";
char Dlna::s_didlArtist[64] = "";
char Dlna::s_didlAlbum[64] = "";
bool Dlna::s_id3Shown = false;
char Dlna::s_sid[48] = "";
bool Dlna::s_haveUri = false;
bool Dlna::s_enabled = true;
Dlna::AdmitFn Dlna::s_admitFn = nullptr;      /* 会话准入门（CastSvc 注入） */
uint32_t Dlna::s_stackHwmBytes = 0;            /* 栈高水位镜像（任务内 30s 采样） */
/* canary 破损 latch（文件级旗：canaryCheckOne 是文件级函数，类 private 成员不可及） */
static std::atomic<bool> s_fileCanaryBroken{false};
/* s_admitFn/s_canaryBroken/s_stackHwmBytes 类静态成员定义统一在文件头静态区 */
DlnaSsdp *Dlna::s_ssdp = NULL;
DlnaHttp *Dlna::s_http = NULL;
char *Dlna::s_scratch = NULL;    /* 用户区指针 */
char Dlna::s_cbPath[2][96] = {"", ""};
char Dlna::s_cbIp[2][16] = {"", ""};
uint16_t Dlna::s_cbPort[2] = {0, 0};
uint32_t Dlna::s_cbAt[2] = {0, 0};
std::atomic<bool> Dlna::s_notifyDirty{false};
uint32_t Dlna::s_notifySeq = 0;
uint8_t Dlna::s_notifyLastTransport = 0xFF;
char *Dlna::s_scratchRaw = NULL; /* malloc 原指针（含头尾 canary） */
std::atomic<bool> Dlna::s_taskExited{true};
std::atomic<bool> Dlna::s_ctxFreed{true};
std::atomic<bool> Dlna::s_zombie{false};
bool Dlna::s_stopping = false;
bool Dlna::s_stopRequested = false;
uint32_t Dlna::s_lastAliveMs = 0;
uint32_t Dlna::s_lastIp = 0;
uint8_t Dlna::s_dmrTransport = DMR_NO_MEDIA_PRESENT;
uint8_t Dlna::s_dmrStatus = DMR_STATUS_OK;
Dlna::ArbitrateFn Dlna::s_arbFn = NULL;
Dlna::StateCb Dlna::s_stateCb = NULL;
const char *Dlna::s_startErr = "";
const char *Dlna::s_startStage = "";

#define DLNA_ALIVE_PERIOD_MS (20UL * 1000UL) /* alive 周期重发：60s→20s（2026-10-22 深挖：M-SEARCH
    单播应答在 AP→控制点回程丢失（设备侧实证 msearch=5 到达、reply=3 发出、PC 0 收到——
    组播双向通单播回程丢，AP 层问题设备不可修），发现只能靠 NOTIFY 主动广播；20s=控制点
    打开 App 后 20s 内必见（开销 6 条×3/min 小 UDP 组播可忽略） */
#define DLNA_TASK_PRIO 3
/* 2.23.136 栈溢出修复：SOAP 大缓冲 scratch（handleSoap 用；start 期 malloc/stop 焚） */
#define DLNA_SCRATCH_META 0
#define DLNA_SCRATCH_META_CAP 2048
#define DLNA_SCRATCH_ESCURI 2048
#define DLNA_SCRATCH_ESCURI_CAP 600
#define DLNA_SCRATCH_ESCNEXT 2648 /* §7.9 刀D：GetMediaInfo 的 NextURI 转义区 */
#define DLNA_SCRATCH_ESCNEXT_CAP 600
#define DLNA_SCRATCH_ESCTITLE 3248
#define DLNA_SCRATCH_ESCTITLE_CAP 128
#define DLNA_SCRATCH_INNER 3376 /* §7.9 刀D：1024→1536（8 出参最坏 ~1100B，互审 P1-2） */
#define DLNA_SCRATCH_INNER_CAP 1536
#define DLNA_SCRATCH_SIZE 4912 /* 3800→4912（PSRAM 分配，C6' 口径） */
#define DLNA_CANARY 0x444C4E4132333138ULL /* "DLNA2318"（2.23.138 堆 canary） */
#define DLNA_CANARY_BYTES 8
#define DLNA_GENA_EXPIRE_MS (40UL * 60UL * 1000UL) /* 订阅 1800s 宣告+漂移余量 */

/* 堆 canary：三块头尾魔数校验（互审 P1-4 修正版——魔数放结构体内部预留字段/
 * scratch 头尾 wrapper，不碰 malloc 元数据；s_scratch 存用户区，raw 供焚毁） */
static void canaryFill(DlnaSsdp *ss, DlnaHttp *hp, char *raw)
{
    if (ss) { ss->magicHead = DLNA_CANARY; ss->magicTail = DLNA_CANARY; }
    if (hp) { hp->magicHead = DLNA_CANARY; hp->magicTail = DLNA_CANARY; }
    if (raw)
    {
        uint64_t v = DLNA_CANARY;
        memcpy(raw, &v, 8);
        memcpy(raw + 8 + DLNA_SCRATCH_SIZE, &v, 8);
    }
}

static void canaryCheckOne(const char *name, uint64_t h, uint64_t t)
{
    if (h != DLNA_CANARY || t != DLNA_CANARY)
    {
        s_fileCanaryBroken = true;
        LOG_PRINTF("[dlna] WARN canary broken: %s head=%016llx tail=%016llx\n",
                      name, (unsigned long long)h, (unsigned long long)t);
    }
}

/* 栈高水位只读口：返回任务内周期采样的镜像（任务不在=0）；不直查句柄——
 * 任务退出后句柄悬空，uxTaskGetStackHighWaterMark 对已删句柄未定义（§11 成规） */
uint32_t Dlna::stackHwmBytes() { return s_stackHwmBytes; }
bool Dlna::canaryBroken() { return s_fileCanaryBroken; }

/* §7.24 P0-1：栈退净判据——stop 已返回（!started&&!stopping）+ ctx 已焚
 * + srv 任务已退。zombie（焚毁超时）时 ctxFreed=false 恒不满足，切换状态机
 * 会停在 DRAIN/ERROR，绝不与另一协议双栈并存。 */
bool Dlna::drained()
{
    return !s_started && !s_stopping && s_ctxFreed.load() && s_taskExited.load();
}

/* ===== NVS 开关（enabled() 带缓存，对齐 AirPlay.cpp:114-138 惯例） ===== */

/* v3.0 WebDAV 立项（docs/WebDAV订阅播放方案.md §3.1-i 门5）：DLNA 视角的
 * 「ext 会话是我的」谓词——ext 终态/会话归属 tag 化后，DLNA 所有动作门/写回门/
 * 快照/seek 门必须只对 DLNA 发起的会话生效，否则 WebDAV 播放期：控制点看到假
 * PLAYING（:512 写回）、手机 Pause/Stop 误停 WebDAV（pause/stop 门）、ID3 快照
 * 串台、REL_TIME seek 打到 WebDAV 流上。DLNA 起播入口（playUriEx/playUri）不
 * 用本谓词——那里是「接管意图」，天然允许顶掉 WebDAV。 */
static bool dlnaExtMine(void)
{
    return netradio_ext_active() && netradio_ext_owner() == NET_EXT_TAG_DLNA;
}

bool Dlna::enabled()
{
    static bool s_loaded = false;
    if (!s_loaded)
    {
        Preferences p;
        if (p.begin("dlna", true))
        {
            s_enabled = p.getBool("en", true);
            p.end();
        }
        s_loaded = true;
    }
    return s_enabled;
}

void Dlna::setEnabled(bool en)
{
    /* 纯落盘+RAM（v1.2 互审 P0-1：与 AirPlay::setEnabled 对称）——不在此自停：
     * stop() 只收广播/控制面不碰 netradio ext 媒体面，自停会留下「广播死了、
     * 音乐还在放、owner 卡死」的半截态。停服务统一由 CastSvc tick 的 s_stopReqDl
     * 按「release→stopStream→stop」顺序收口（方案 §3.2/§6.4） */
    s_enabled = en;
    Preferences p;
    if (p.begin("dlna", false))
    {
        p.putBool("en", en);
        p.end();
    }
}

/* ===== 状态推导 ===== */
Dlna::State Dlna::state()
{
    if (!s_started)
        return State::IDLE;
    if (!dlnaExtMine()) /* v3.0：只认 DLNA 自己的会话（WebDAV 在播不驱动 DMR 状态推导） */
        return State::ADVERTISING;
    NetRadioStatus st;
    netradio_get_status(&st);
    switch (st.playState)
    {
    case NP_PLAYING:
        return State::PLAYING;
    case NP_PAUSED:
        return State::PAUSED;
    default:
        return State::CONNECTING; /* NP_CONNECTING/NP_RECONNECT 拉流期 */
    }
}

const char *Dlna::metaTitle() { return s_title; }
const char *Dlna::metaArtist() { return s_artist; }
const char *Dlna::metaAlbum() { return s_album; }
uint32_t Dlna::metaDurSec()
{
    if (s_didDurSec)
        return s_didDurSec;
    NetRadioStatus st;
    netradio_get_status(&st);
    return st.extDurSec; /* 编码探测兜底（FLAC/OGG；MP3 常为 0） */
}
bool Dlna::lastError() { return s_dmrStatus == DMR_STATUS_ERROR; }

bool Dlna::streaming()
{
    State s = state();
    return s == State::CONNECTING || s == State::PLAYING || s == State::PAUSED;
}

/* ===== 控制动作 ===== */
bool Dlna::playUri(const char *uri, const char *title)
{
    return playUriEx(uri, title, true);
}

bool Dlna::playUriEx(const char *uri, const char *title, bool trackHistory)
{
    if (!uri || !dlnaUriOk(uri))
        return false;
    s_stopRequested = false; /* 新播放意图：撤 STOP 锁存 */
    /* §7.25：换曲前记上一曲 + 触发切歌静音钩子（Srv 任务上下文；钩子内只置
     * CastSvc 静音窗，不阻塞） */
    if (trackHistory && s_haveUri && strcmp(uri, s_uri) != 0)
    {
        snprintf(s_prevUri, DLNA_URI_CAP, "%s", s_uri);
        snprintf(s_prevTitle, sizeof(s_prevTitle), "%s", s_title);
    }
    if (s_trackCb)
        s_trackCb();
    snprintf(s_uri, DLNA_URI_CAP, "%s", uri);
    if (title && title[0])
        snprintf(s_title, sizeof(s_title), "%s", title);
    else
        dlnaTitleFromUri(uri, s_title, sizeof(s_title));
    s_haveUri = true;
    s_notifyTrackDirty.store(true); /* §7.9 刀D3：曲目变更事件（transport 沿可能不变） */
    s_playAcceptedMs = 0; /* 码审 P2-3：playUri 也是新会话意图，同步清锚（现仅内部
                             复用，防未来接 UI/门户后忘清） */
    {
        DmrState st = {s_dmrTransport, s_dmrStatus};
        dlnaDmrApply(&st, DLNA_A_SET_URI, NULL);
        s_dmrTransport = st.transport;
        s_dmrStatus = st.status;
    }
    if (s_arbFn)
        s_arbFn(true); /* 音源接管仲裁（DlnaUI 注入；AirPlay abort 在钩子内） */
    netradio_cmd_play_ext(s_uri, s_title); /* 内含 ext_enter ensure（§5.3.1） */
    s_dmrTransport = DMR_PLAYING; /* 乐观置位；失败经门闩 tick 回写 ERROR/STOPPED */
    return true;
}

/* §7.25 设备端下一曲：用控制点 SetNextAVTransportURI 预装的槽 */
bool Dlna::nextTrack(void)
{
    if (!s_nextUri[0])
        return false;
    char nUri[513], nTitle[96];
    snprintf(nUri, sizeof(nUri), "%s", s_nextUri);
    snprintf(nTitle, sizeof(nTitle), "%s", s_nextTitle);
    s_nextUri[0] = 0; /* 单槽消费（控制点续装再下发） */
    s_nextTitle[0] = 0;
    LOG_PRINTF("[dlna] nextTrack -> %.60s\n", nUri);
    return playUriEx(nUri, nTitle, true);
}

/* §7.25 设备端上一曲：本地单槽历史；回切时把刚离开的曲目填入 next，可再往下一曲返回 */
bool Dlna::prevTrack(void)
{
    if (!s_prevUri[0])
        return false;
    char pUri[513], pTitle[96], cUri[513], cTitle[96];
    snprintf(pUri, sizeof(pUri), "%s", s_prevUri);
    snprintf(pTitle, sizeof(pTitle), "%s", s_prevTitle);
    snprintf(cUri, sizeof(cUri), "%s", s_uri);
    snprintf(cTitle, sizeof(cTitle), "%s", s_title);
    s_prevUri[0] = 0;
    s_prevTitle[0] = 0;
    LOG_PRINTF("[dlna] prevTrack -> %.60s\n", pUri);
    if (!playUriEx(pUri, pTitle, false))
    {
        /* 回滚历史，防失败后丢失上一曲 */
        snprintf(s_prevUri, DLNA_URI_CAP, "%s", pUri);
        snprintf(s_prevTitle, sizeof(s_prevTitle), "%s", pTitle);
        return false;
    }
    snprintf(s_nextUri, DLNA_URI_CAP, "%s", cUri);
    snprintf(s_nextTitle, sizeof(s_nextTitle), "%s", cTitle);
    return true;
}

/* §7.25 单击：播放中/暂停/连接中→STOP；已停→重播当前 URI */
void Dlna::togglePlayStop(void)
{
    State s = state();
    if (s == State::PLAYING || s == State::PAUSED || s == State::CONNECTING)
    {
        LOG_PRINTLN("[dlna] toggle -> stop");
        stopStream();
        return;
    }
    if (s_haveUri)
    {
        LOG_PRINTLN("[dlna] toggle -> play");
        playUri(s_uri, s_title);
    }
}

void Dlna::pause()
{
    LOG_PRINTF("[dlna] pause(): mine=%d ext=%d t=%d\n", (int)dlnaExtMine(),
                  (int)netradio_ext_active(),
                  (int)s_dmrTransport); /* 取证：单击暂停链（2026-10-26 DMR 恒 PLAYING 排查） */
    if (dlnaExtMine()) /* v3.0：WebDAV 会话在播时手机 Pause 不得误停它 */
    {
        DmrState st = {s_dmrTransport, s_dmrStatus};
        if (dlnaDmrApply(&st, DLNA_A_PAUSE, NULL))
        {
            s_dmrTransport = st.transport;
            netradio_cmd_pause_set(true); /* 幂等（§8-D5） */
            LOG_PRINTF("[dlna] pause applied -> t=%d\n", (int)s_dmrTransport);
        }
    }
}

void Dlna::play()
{
    State s = state();
    if (s == State::PAUSED)
    {
        DmrState st = {s_dmrTransport, s_dmrStatus};
        if (dlnaDmrApply(&st, DLNA_A_PLAY, NULL))
        {
            s_dmrTransport = st.transport;
            netradio_cmd_pause_set(false);
        }
    }
    else if ((s == State::ADVERTISING || s == State::CONNECTING) && s_haveUri)
        playUri(s_uri, s_title); /* STOPPED 后重播当前 URI（手机端 Play 语义） */
}

void Dlna::stopStream()
{
    s_stopRequested = true; /* §7.25：锁存 STOP，防 ext 异步收尾期 tick 把 DMR 刷回 PLAYING */
    s_nextUri[0] = 0; /* §7.9 刀D3：Stop=队列作废（转接旗一并撤） */
    s_autoNextReq.store(false);
    s_autoNextCheckMs.store(0);
    DmrState st = {s_dmrTransport, s_dmrStatus};
    if (!dlnaDmrApply(&st, DLNA_A_STOP, NULL))
        return;
    s_dmrTransport = st.transport;
    s_playAcceptedMs = 0; /* §7.8 刀1b：让位/抢占路径同步清锚 */
    if (dlnaExtMine()) /* v3.0：WebDAV 会话在播时 DLNA Stop 不得停它 */
        netradio_cmd_stop(); /* ext 完整收尾 + SUPERSEDED 门闩（§5.3.3） */
}

void Dlna::setVolume100(int v)
{
    netradio_cmd_volume(dlnaVolTo31(v));
}

int Dlna::volume100()
{
    NetRadioStatus st;
    netradio_get_status(&st);
    return dlnaVolTo100((int)st.volume);
}

/* ===== tick：引擎态同步（CastSvc 常驻保活 tick 驱动；页关监控语义随服务化迁入） ===== */
void Dlna::tick()
{
    if (!s_started)
        return;
    State before = state();
    canaryCheck("tick"); /* §12.3-1：踩踏取证网 */
    /* GENA 订阅过期清理（2.23.142 #5）：1800s 宣告+漂移余量=40min 无续订即清 */
    for (int i = 0; i < 2; i++)
    {
        if (s_cbIp[i][0] && millis() - s_cbAt[i] > DLNA_GENA_EXPIRE_MS)
        {
            LOG_PRINTF("[dlna] gena svc=%d expired\n", i);
            s_cbIp[i][0] = 0;
            s_cbPort[i] = 0;
            s_cbPath[i][0] = 0;
        }
    }
    if (s_dmrTransport != s_notifyLastTransport)
        s_notifyDirty = true; /* GENA 状态变更事件（§12.7 D1 兑现） */

    /* 显示元数据：ID3 优先（2.23.147：QQ音乐/网易云控制点 dc:title 只给 CDN
     * 文件名——从推流 ID3 解出真歌名，evt_id3data→netradio 快照）。
     * ID3 消失（新曲目受理清空）→ 回退 DIDL 元数据/文件名。 */
    {
        char t[64], a[64], b[64];
        /* 码审 P2-8：转接窗内跳过——ext ID3 快照要到 PLAY_EXT 消费才清，此刻读到
         * 的是上一曲残留（strcmp 差异成立=把新标题覆盖成旧曲名一拍） */
        if (s_autoNextCheckMs.load() != 0)
        {
            /* 转接在途：等 ext 起来+快照刷新 */
        }
        else if (dlnaExtMine() &&
                 netradio_ext_id3_get(t, sizeof(t), a, sizeof(a), b, sizeof(b))) /* v3.0：WebDAV 会话 ID3 不入 DMR 显示 */
        {
            if (strcmp(t, s_title) != 0)
                snprintf(s_title, sizeof(s_title), "%s", t);
            if (strcmp(a, s_artist) != 0)
                snprintf(s_artist, sizeof(s_artist), "%s", a);
            if (strcmp(b, s_album) != 0)
                snprintf(s_album, sizeof(s_album), "%s", b);
            s_id3Shown = true;
        }
        else if (s_id3Shown)
        {
            s_id3Shown = false;
            snprintf(s_title, sizeof(s_title), "%s", s_didlTitle);
            snprintf(s_artist, sizeof(s_artist), "%s", s_didlArtist);
            snprintf(s_album, sizeof(s_album), "%s", s_didlAlbum);
        }
    }

    int reason = 0;
    if (netradio_ext_ended_consume(&reason))
    {
        /* §7.8 码审 P0-1：extMode=true=更新的会话已在（extStopFull 置终态必清
         * extMode）——本条终态陈旧（PLAY_EXT 同拍竞态），忽略不写 STOPPED 不清锚；
         * extMode=false 才是真终结 */
        if (!netradio_ext_active())
        {
            /* 2026-10-25 连播修复：evt_eof 缺失下的播完等价判定（dlnaEndedAsEof 注释
             * 定案）——探针杀出的 DECODE_FAIL/STALL 若已播至曲目时长尾沿，重解释为
             * EOF：gapless 转接触发 + STOPPED(OK) 上报（QQ音乐重发模式依赖 OK 语义） */
            NetRadioStatus st;
            netradio_get_status(&st);
            bool endedEof = dlnaEndedAsEof(reason == EXT_END_EOF, s_didDurSec,
                                           st.extDurSec, st.playSeconds);
            if (reason != EXT_END_EOF && endedEof)
                LOG_PRINTF("[dlna] ended-as-eof: reason=%d dur=%u pos=%u (lib eof missing)\n",
                              reason,
                              (unsigned)(s_didDurSec > st.extDurSec ? s_didDurSec : st.extDurSec),
                              (unsigned)st.playSeconds);
            if (endedEof && s_nextUri[0])
            {
                /* §7.9 刀D3（互审 P1-3/P1-4/P2-8）：gapless 转接——EOF 且装有 next 不落
                 * STOPPED（transport 保持 PLAYING，每动作恰一条合并事件）；执行移
                 * taskTramp（本 tick 只置旗），下方记账段把 autoNextReq 视作流仍在
                 * （不触发 release 沿还功放仲裁）。QQ音乐不走此路（每曲 SetURI+Play
                 * 重发），BubbleUPnP/Audirvana/foobar 2.26+ 的 gapless 主路径 */
                s_autoNextReq.store(true);
                LOG_PRINTLN("[dlna] eof with next -> auto-next armed");
            }
            else
            {
            /* 码审 P1-2①：EOF 后又有终态（STOP/抢占置 SUPERSEDED）=转接作废 */
            s_autoNextReq.store(false);
            s_autoNextCheckMs.store(0);
            /* ext 终态（方案 §5.3.5）：文件播完/被让位/播完等价命中=OK；失败类=ERROR */
            s_dmrTransport = DMR_STOPPED;
            s_dmrStatus = (endedEof || reason == EXT_END_SUPERSEDED)
                              ? DMR_STATUS_OK
                              : DMR_STATUS_ERROR;
            s_stopRequested = false; /* ext 已终结：STOP 锁存完成使命 */
            s_playAcceptedMs = 0; /* P0-1：终态清锚——防失败后 3s 内恢复 Play 被锚
                                     吞成「假 PLAYING 无声」（新引入回归收口） */
            if (reason != EXT_END_SUPERSEDED)
                LOG_PRINTF("[dlna] ext ended reason=%d -> STOPPED(%s)\n", reason,
                              dlnaStatusStr(s_dmrStatus));
            else
            {
                /* 码审 P2-6：SUPERSEDED 消费留痕（此前静默=门闩时刻不可归因），5s 限频 */
                static uint32_t s_lastSupMs = 0;
                if (s_lastSupMs == 0 || millis() - s_lastSupMs >= 5000)
                {
                    s_lastSupMs = millis();
                    LOG_PRINTLN("[dlna] ext ended (superseded) -> STOPPED");
                }
            }
            } /* §7.9 刀D3：非转接终态（STOPPED 落账）分支闭合 */
        }
    }
    else if (dlnaExtMine() && !s_stopRequested) /* v3.0：只回写 DLNA 自己的会话（WebDAV 在播不刷假 PLAYING） */
    {
        /* 引擎权威回写（PLAYING/PAUSED/CONNECTING）；§7.25 STOP 锁存期不回写——
         * ext 收尾异步，刷回 PLAYING 会在 STOPPED 后又通知手机「仍在播」 */
        NetRadioStatus st;
        netradio_get_status(&st);
        if (st.playState == NP_PLAYING)
        {
            if (s_dmrTransport != DMR_PLAYING)
                LOG_PRINTF("[dlna] dmr writeback PLAYING (was %d ps=%d)\n",
                              (int)s_dmrTransport, (int)st.playState);
            s_dmrTransport = DMR_PLAYING;
        }
        else if (st.playState == NP_PAUSED)
        {
            if (s_dmrTransport != DMR_PAUSED_PLAYBACK)
                LOG_PRINTF("[dlna] dmr writeback PAUSED (was %d ps=%d)\n",
                              (int)s_dmrTransport, (int)st.playState);
            s_dmrTransport = DMR_PAUSED_PLAYBACK;
        }
        else if (st.playState != NP_IDLE)
        {
            if (s_dmrTransport != DMR_PLAYING)
                LOG_PRINTF("[dlna] dmr writeback RECON->PLAYING (was %d ps=%d)\n",
                              (int)s_dmrTransport, (int)st.playState);
            s_dmrTransport = DMR_PLAYING; /* RECONNECT 期对手机端仍呈 PLAYING */
        }
    }

    State after = state();
    if (after != before && s_stateCb)
        s_stateCb(after);
    /* 会话终结沿→仲裁归还（音频推送终极形态方案 §6.2 登记表 release 挂点；互审 P0-3）：
     * EOF/Stop/失败落 STOPPED 后通知 CastSvc 收 owner——否则 2s 兜底被常态误触
     * （暂停态 playing=false 即命中）且 owner 残留。streaming 口径=CONNECTING|
     * PLAYING|PAUSED，暂停不清 owner（会话仍在），只有终结沿才归还。 */
    {
        /* §7.9 刀D3（互审 P1-4+码审 P1-1）：转接在途不触发 release 沿——保护须覆盖
         * 「置旗→消费→playUri→ext 真起」全窗：autoNextReq 在 taskTramp 消费时先清，
         * 而 playUri 的 ext_enter 建任务等待可达 0.1~3s，故并入自检锚（转接成功 2s 后
         * 清；ext 起来后 streaming 已真，无副作用） */
        bool nowStreaming = streaming() || s_autoNextReq.load() ||
                            s_autoNextCheckMs.load() != 0;
        static bool s_prevStreaming = false;
        if (s_prevStreaming && !nowStreaming && s_arbFn)
            s_arbFn(false);
        s_prevStreaming = nowStreaming;
    }
}

/* ===== SOAP 分派（dlna_http 回调；协议任务上下文） ===== */
/* CALLBACK 头解析：<http://ip:port/path> → 三元组（port 缺省 80） */
static bool parseCallback(const char *cb, char *ipOut, size_t ipCap,
                          uint16_t *portOut, char *pathOut, size_t pathCap)
{
    if (!cb || !ipOut || !portOut || !pathOut)
        return false;
    const char *p = strchr(cb, '<');
    p = p ? p + 1 : cb;
    if (strncmp(p, "http://", 7) != 0)
        return false;
    p += 7;
    const char *end = strchr(p, '>');
    size_t len = end ? (size_t)(end - p) : strlen(p);
    if (len == 0 || len >= 160)
        return false;
    char buf[160];
    memcpy(buf, p, len);
    buf[len] = 0;
    char *slash = strchr(buf, '/');
    char *colon = strchr(buf, ':');
    if (colon && (!slash || colon < slash))
    {
        *colon = 0;
        *portOut = (uint16_t)atoi(colon + 1);
    }
    else
        *portOut = 80;
    snprintf(ipOut, ipCap, "%s", buf);
    snprintf(pathOut, pathCap, "%s", slash ? slash : "/");
    return ipOut[0] != 0;
}

void Dlna::soapHandler(DlnaHttpReq *req, DlnaHttpResp *resp)
{
    /* GENA 订阅（2.23.139 D1 兑现）：受理+记录回调地址+置脏→任务侧补发首条事件。
     * 控制点（尤其国产 App）等首条 NOTIFY 才开始推歌——v1 只回 200 不发事件=
     * App 永停复位段（真机实锤：Stop accepted×2 后无 SetURI） */
    if (req->isSubscribe)
    {
        int idx = strstr(req->path, "RenderingControl") ? 1 : 0;
        char ip[16], path[96];
        uint16_t port = 80;
        if (parseCallback(req->callback, ip, sizeof(ip), &port, path, sizeof(path)))
        {
            snprintf(s_cbIp[idx], sizeof(s_cbIp[idx]), "%s", ip);
            s_cbPort[idx] = port;
            snprintf(s_cbPath[idx], sizeof(s_cbPath[idx]), "%s", path);
            LOG_PRINTF("[dlna] subscribe svc=%d cb=%s:%u%s\n", idx, ip,
                          (unsigned)port, path);
        }
        resp->sid = s_sid;
        s_cbAt[idx] = millis(); /* 新订阅/续订统一刷新（互审 #5：订阅生命周期收口） */
        s_notifyDirty = true; /* 首条事件（含续订重发，幂等） */
        return;
    }
    if (req->isUnsubscribe)
    {
        int idx = strstr(req->path, "RenderingControl") ? 1 : 0;
        s_cbIp[idx][0] = 0;
        s_cbPort[idx] = 0;
        s_cbPath[idx][0] = 0;
        return; /* 200 空体 */
    }

    /* 描述/SCPD */
    if (req->isGet)
    {
        if (strcmp(req->path, "/description.xml") == 0)
        {
            dlnaXmlDescription(s_name, s_udn, s_location, resp->body, sizeof(resp->body));
            return;
        }
        /* §7.9 刀D4（码审 P0-1）：SCPD 走 bodyRef 直引（全参数 AVT 表 8.5K 超
         * DLNA_RESP_MAX=3072，塞 body 会被 dlnaXmlScpd 容量拒=空体应答，控制点
         * attach 阶段拉到空 SCPD=动作表不存在，严格端整设备不可用） */
        if (strcmp(req->path, "/scpd_avtransport.xml") == 0)
        {
            resp->bodyRef = dlnaXmlScpdRef(0);
            return;
        }
        if (strcmp(req->path, "/scpd_rendering.xml") == 0)
        {
            resp->bodyRef = dlnaXmlScpdRef(1);
            return;
        }
        if (strcmp(req->path, "/scpd_cm.xml") == 0)
        {
            resp->bodyRef = dlnaXmlScpdRef(2);
            return;
        }
        resp->status = 404;
        resp->isXml = false;
        snprintf(resp->body, sizeof(resp->body), "not found");
        return;
    }

    if (!req->isPost)
    {
        resp->status = 404;
        resp->isXml = false;
        snprintf(resp->body, sizeof(resp->body), "not found");
        return;
    }

    /* SOAP 控制分派 */
    DlnaService svc = DLNA_SVC_NONE;
    DlnaAction act = DLNA_A_NONE;
    if (!dlnaSoapActionParse(req->soapAction, &svc, &act))
    {
        /* 2026-10-26 T6 审计：未知动作=UPnP 规范 401 Invalid Action（原 402
         * Invalid Args 语义错位——402 是参数错，动作不存在是 401） */
        resp->status = 500;
        dlnaSoapFault(DLNA_ERR_INVALID_ACTION, "Invalid Action", resp->body, sizeof(resp->body));
        return;
    }
    handleSoap(req, resp, svc, act);
}

static void fault(DlnaHttpResp *resp, int code, const char *desc)
{
    resp->status = 500;
    dlnaSoapFault(code, desc, resp->body, sizeof(resp->body));
}

bool Dlna::handleSoap(DlnaHttpReq *req, DlnaHttpResp *resp, DlnaService svc, DlnaAction act)
{
    DmrState dmr = {s_dmrTransport, s_dmrStatus};
    int err = 0;
    char tmp[520]; /* URI ≤512+NUL（dlnaUriOk 口径）；256 截断=残缺 URI 拉流 404 */
    /* 大缓冲走堆 scratch（2.23.136 栈溢出修复：meta/escUri/escTitle/inner 曾全在
     * 栈上，dispatch→handleSoap 链 ~9K > 旧栈 6144=踩堆。布局见 DLNA_SCRATCH_*） */
    char *meta = s_scratch + DLNA_SCRATCH_META;
    char *escUri = s_scratch + DLNA_SCRATCH_ESCURI;
    char *escTitle = s_scratch + DLNA_SCRATCH_ESCTITLE;
    char *inner = s_scratch + DLNA_SCRATCH_INNER;

    switch (act)
    {
    case DLNA_A_SET_URI:
    {
        if (!dlnaXmlFindTag(req->body, "CurrentURI", tmp, sizeof(tmp)) || !dlnaUriOk(tmp))
        {
            fault(resp, DLNA_ERR_ILLEGAL_URI, "Unsupported URI scheme"); /* https/超长=714（§8-D4） */
            return true;
        }
        char title[96];
        title[0] = 0;
        s_artist[0] = 0;
        s_album[0] = 0;
        s_didDurSec = 0;
        s_stopRequested = false; /* §7.25：新 URI=新播放意图，撤 STOP 锁存 */
        s_nextUri[0] = 0; /* §7.9 刀D3：新 CurrentURI=旧 next 作废（AVT 语义，控制点续装再下发） */
        s_autoNextReq.store(false);
        s_autoNextCheckMs.store(0); /* 码审 P2-2：SetURI+Play 链路命令消费慢时防自检误杀 */
        if (dlnaXmlFindTag(req->body, "CurrentURIMetaData", meta, DLNA_SCRATCH_META_CAP))
            /* §7.9 刀D（互审 P1-7）：解析前先反转义——转义形态（&lt;DIDL-Lite&gt;）下
             * dlnaXmlFindTag 恒不命中，artist/album/duration 对规范控制点从未生效 */
            dlnaDidlParse(meta, DLNA_SCRATCH_META_CAP, title, sizeof(title),
                          s_artist, sizeof(s_artist), s_album, sizeof(s_album),
                          &s_didDurSec);
        /* URI 反转义（2.23.137：XML 属性/元素里 & 被转义为 &amp;，不还原=拉流 404） */
        dlnaXmlUnescape(tmp, tmp, sizeof(tmp));
        /* §7.25：手机换曲——先记上一曲并触发切歌静音窗（早于 DMR 状态/新流装载） */
        if (s_trackCb)
            s_trackCb();
        if (s_haveUri && strcmp(tmp, s_uri) != 0)
        {
            snprintf(s_prevUri, DLNA_URI_CAP, "%s", s_uri);
            snprintf(s_prevTitle, sizeof(s_prevTitle), "%s", s_title);
        }
        snprintf(s_uri, DLNA_URI_CAP, "%s", tmp);
        if (title[0])
            snprintf(s_title, sizeof(s_title), "%s", title);
        else
            dlnaTitleFromUri(s_uri, s_title, sizeof(s_title));
        snprintf(s_didlTitle, sizeof(s_didlTitle), "%s", s_title); /* DIDL 槽（ID3 消失回退源） */
        snprintf(s_didlArtist, sizeof(s_didlArtist), "%s", s_artist);
        snprintf(s_didlAlbum, sizeof(s_didlAlbum), "%s", s_album);
        s_id3Shown = false;
        s_haveUri = true;
        s_notifyTrackDirty.store(true); /* §7.9 刀D3：曲目变更（transport 不变也发合并事件） */
        s_playAcceptedMs = 0; /* §7.8 刀1b：新 URI=新意图清锚（换曲后旧锚不得幂等新 Play） */
        dlnaDmrApply(&dmr, DLNA_A_SET_URI, &err);
        s_dmrTransport = dmr.transport;
        s_dmrStatus = dmr.status;
        LOG_PRINTF("[dlna] SetURI title='%s' uri=%.60s\n", s_title, s_uri);
        dlnaSoapResponse(svc, "SetAVTransportURI", "", resp->body, sizeof(resp->body));
        return true;
    }
    case DLNA_A_PLAY:
    {
        /* §7.24 P0-2：协议已停用（含切换退场中）时，迟到 PLAY / 暂停续播 /
         * 重复 PLAY 一律拒绝——旧实现续播与 dup 分支绕过准入门，会把已让位的
         * 推送源重新拉起来（与另一协议/传统源抢播）。 */
        if (!s_enabled)
        {
            LOG_PRINTLN("[dlna] Play rejected: protocol disabled");
            fault(resp, 501, "Insufficient resources");
            return true;
        }
        bool wasPaused = (s_dmrTransport == DMR_PAUSED_PLAYBACK);
        if (!dlnaDmrApply(&dmr, DLNA_A_PLAY, &err))
        {
            fault(resp, err, "Transition not available");
            return true;
        }
        /* §7.8 刀1b：QQ 音乐双发 Play——第二条落在「第一条回 OK 后、netRadioTask
         * 消费 PLAY_EXT 前」的命令消费延迟窗（ext_active 尚 false，原 dupPlaying
         * 失效=三门误拒 Insufficient resources，真机 2.23.168 拉锯实锚）。补「已
         * 受理 Play」时间锚：3s 窗内的重复 Play 幂等回 OK（STOP/SETURI 清锚=新
         * 意图不受影响；旧态非 STOPPED——终态已被 tick 清锚，双保险 P0-1）。
         * 不放宽准入门（互审 P0-2：轻门 12K<ensureAudio 28K，真实新会话放行=假
         * OK 静默无声）。边界：netRadioTask 被前一会话 connecttohost 阻塞 3~6s
         * 时窗可能不够长（待实测，加长风险已由终态清锚兜住） */
        bool dupAccepted = (s_playAcceptedMs != 0 &&
                            s_dmrTransport != DMR_STOPPED &&
                            millis() - s_playAcceptedMs < 3000);
        bool dupPlaying = (dlnaExtMine() && s_dmrTransport == DMR_PLAYING) || /* v3.0：只认自己的会话 */
                          dupAccepted;
        if (!wasPaused && !dupPlaying && s_haveUri && s_admitFn && !s_admitFn())
        {
            /* 准入门先于 DMR 状态落账（2.23.156 互审 P2-2）：拒绝不残留 PLAYING
             * 态，控制点重发 Play 不会撞 Transition not available */
            LOG_PRINTLN("[dlna] Play rejected: admit gate"); /* 码审 P2-6：拒因
                中性化（C4 保护窗/闹铃/低内存共用本口，细分原因看 [cast] 侧日志） */
            /* §7.8 刀4（互审 P2-1）：dlnaDmrApply 合法 PLAY 上 err=0——errorCode=0
             * 控制点无法按资源不足处理，改 UPnP 501 Action Failed */
            fault(resp, 501, "Insufficient resources");
            return true;
        }
        s_dmrTransport = dmr.transport;
        s_dmrStatus = dmr.status;
        if (wasPaused && dlnaExtMine()) /* v3.0：续播只对自己的会话（WebDAV 在播+transport PAUSED 残留时不得误续播它） */
        {
            /* 暂停态 Play=续播（2.23.140：曾误走 play_ext 全量重连=从头放） */
            netradio_cmd_pause_set(false);
            LOG_PRINTLN("[dlna] Play -> resume");
        }
        else if (dupPlaying)
        {
            /* 播放中重复 Play=幂等空操作（DLNA 惯例）：回 OK，不重连不进门——
             * QQ音乐连发两次 Play，第二次被门误拒（2.23.157 真机日志实锤） */
            LOG_PRINTLN("[dlna] Play no-op (already playing)");
        }
        else if (s_haveUri)
        {
            /* 会话准入门已前置（DLNA_A_PLAY 入口处；2.23.156 互审 P2-2）——仅拦
             * 新建会话路径，续播（wasPaused 分支）不建会话不新增内存，豁免 */
            s_stopRequested = false; /* 新会话 Play：撤 STOP 锁存（过门后才算新意图） */
            if (s_arbFn)
                s_arbFn(true); /* 推送接管（AirPlay abort 在钩子内；FM 由 doPlay 闸门兜） */
            netradio_cmd_play_ext(s_uri, s_title); /* 乐观 PLAYING；失败经门闩回写 */
            s_dmrTransport = DMR_PLAYING;
            s_playAcceptedMs = millis(); /* §7.8 刀1b：受理锚（消费窗幂等） */
            LOG_PRINTLN("[dlna] Play accepted");
        }
        dlnaSoapResponse(svc, "Play", "", resp->body, sizeof(resp->body));
        return true;
    }
    case DLNA_A_PAUSE:
        if (!dlnaDmrApply(&dmr, DLNA_A_PAUSE, &err))
        {
            fault(resp, err, "Transition not available");
            return true;
        }
        s_dmrTransport = dmr.transport;
        /* 方案 §3（互审 P2-8）：ext 暂停统一挂 IO3 窗后，误暂停他人会话的代价从
         * 「UI 状态错」升级为「全系统静音」——对齐 pause()/Stop 的会话门 */
        if (dlnaExtMine())
            netradio_cmd_pause_set(true);
        dlnaSoapResponse(svc, "Pause", "", resp->body, sizeof(resp->body));
        return true;
    case DLNA_A_STOP:
        if (!dlnaDmrApply(&dmr, DLNA_A_STOP, &err))
        {
            fault(resp, err, "Transition not available");
            return true;
        }
        s_dmrTransport = dmr.transport;
        s_playAcceptedMs = 0; /* §7.8 刀1b：STOP=旧意图终结清锚 */
        s_nextUri[0] = 0; /* §7.9 刀D3：用户 Stop=队列作废 */
        s_autoNextReq.store(false);
        s_autoNextCheckMs.store(0);
        if (dlnaExtMine()) /* v3.0：WebDAV 在播时手机 Stop 不得停它 */
            netradio_cmd_stop(); /* ext 完整收尾（SUPERSEDED 门闩由 STOP 置） */
        LOG_PRINTLN("[dlna] Stop accepted");
        dlnaSoapResponse(svc, "Stop", "", resp->body, sizeof(resp->body));
        return true;
    case DLNA_A_GET_TRANSPORT_INFO:
    {
        char inner[256];
        snprintf(inner, sizeof(inner),
                 "<CurrentTransportState>%s</CurrentTransportState>"
                 "<CurrentTransportStatus>%s</CurrentTransportStatus>"
                 "<CurrentSpeed>1</CurrentSpeed>",
                 dlnaTransportStr(s_dmrTransport), dlnaStatusStr(s_dmrStatus));
        dlnaSoapResponse(svc, "GetTransportInfo", inner, resp->body, sizeof(resp->body));
        return true;
    }
    case DLNA_A_GET_POSITION_INFO:
    {
        /* §7.9 刀D2：时长口径=didDurSec 优先→编码探测（与设备 UI metaDurSec 同源；
         * 旧版只用 extDurSec=DIDL 时长被忽略，MP3 常为 0=App 端进度上限 0）。补满
         * 8 标准出参（AbsTime=NOT_IMPLEMENTED / RelCount/AbsCount=2147483647 是
         * gmrender 同款惯例；SCPD 声明与响应严格一致——Cling 系 App 逐参校验）。
         * 直播流时长未知仍回 0:00:00（控制点据此隐藏/禁拖，调研 §7.9.4） */
        NetRadioStatus st;
        netradio_get_status(&st);
        uint32_t durU = s_didDurSec ? s_didDurSec : st.extDurSec;
        char rel[24], dur[24];
        dlnaFormatRelTime((long)st.playSeconds, rel, sizeof(rel));
        dlnaFormatRelTime(durU ? (long)durU : -1, dur, sizeof(dur));
        dlnaXmlEscape(s_title, escTitle, DLNA_SCRATCH_ESCTITLE_CAP);
        dlnaXmlEscape(s_uri, escUri, DLNA_SCRATCH_ESCURI_CAP);
        snprintf(inner, DLNA_SCRATCH_INNER_CAP,
                 "<Track>%u</Track>"
                 "<TrackDuration>%s</TrackDuration>"
                 "<TrackMetaData>&lt;DIDL-Lite xmlns=\"urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/\"&gt;"
                 "&lt;item&gt;&lt;dc:title&gt;%s&lt;/dc:title&gt;&lt;/item&gt;&lt;/DIDL-Lite&gt;</TrackMetaData>"
                 "<TrackURI>%s</TrackURI>"
                 "<RelTime>%s</RelTime>"
                 "<AbsTime>NOT_IMPLEMENTED</AbsTime>"
                 "<RelCount>2147483647</RelCount>"
                 "<AbsCount>2147483647</AbsCount>",
                 s_haveUri ? 1u : 0u, dur, escTitle, escUri, rel);
        dlnaSoapResponse(svc, "GetPositionInfo", inner, resp->body, sizeof(resp->body));
        return true;
    }
    case DLNA_A_SEEK:
    {
        /* §7.9 刀D1：REL_TIME 进度拖动。门=dlnaSeekGate 纯函数（ext 不在→701/
         * 不可定位→710/越界→711）；放行后投 netradio_cmd_seek_ext（latest-wins 槽，
         * 任务上下文 seekTo——宁拒不误停，库内时长运行期再验）。不支持的模式/
         * 直播流回 710 是规范口径（gmrender 静默 200=进度条与实际脱节，勿学）。
         * 2026-10-26 QQ音乐拖进度兼容（调研 esp-adf #132：QQ DLNA=QPlay 兼容层
         * 非标实现，命令形态未知）——①Unit 全集收编：REL_TIME/ABS_TIME（H:MM:SS，
         * ABS 在单曲场景同值语义）+REL_COUNT/ABS_COUNT（非标控制点实务按秒解析），
         * 未知名义回 710；②每次 Seek 诊断随心跳 &sd= 上报（B354 无串口也可远程
         * 取证：OTA_SEEKDIAG code 1=unit拒 2=gate拒 3=受理 + seekable 位） */
        char unit[24], target[24];
        if (!dlnaXmlFindTag(req->body, "Unit", unit, sizeof(unit)) ||
            !dlnaXmlFindTag(req->body, "Target", target, sizeof(target)))
        {
            fault(resp, DLNA_ERR_INVALID_ARGS, "Unit/Target missing");
            return true;
        }
        bool isTime = (strcmp(unit, "REL_TIME") == 0 || strcmp(unit, "ABS_TIME") == 0);
        bool isCount = (strcmp(unit, "REL_COUNT") == 0 || strcmp(unit, "ABS_COUNT") == 0);
        if (!isTime && !isCount)
        {
            LOG_PRINTF("[dlna] Seek rejected: unit=%s unsupported\n", unit);
            ota_seekdiag_note(1, unit);
            fault(resp, DLNA_ERR_SEEK_MODE, "Seek mode not supported");
            return true;
        }
        long sec = isTime ? dlnaParseRelTime(target) : atol(target);
        NetRadioStatus st;
        netradio_get_status(&st);
        int gate = dlnaSeekGate(dlnaExtMine(), netradio_ext_seekable(), /* v3.0：REL_TIME 只对自己的会话 */
                                s_didDurSec, st.extDurSec, sec);
        if (gate != 0)
        {
            LOG_PRINTF("[dlna] Seek rejected: target=%s gate=%d (dur didl=%u ext=%u seekable=%d)\n",
                          target, gate, (unsigned)s_didDurSec, (unsigned)st.extDurSec,
                          (int)netradio_ext_seekable());
            /* code 细分：2=710 不可定位（seekable=0=音源无 Range，QQ 音源形态嫌疑）
             * 4=其他 gate（越界 711/ext 不在 701）——远程取证即可归类根因 */
            ota_seekdiag_note(gate == DLNA_ERR_SEEK_MODE ? 2 : 4, isTime ? unit : "C");
            fault(resp, gate, gate == DLNA_ERR_SEEK_TARGET ? "Illegal seek target"
                                                           : "Seek mode not supported");
            return true;
        }
        ota_seekdiag_note(3, isTime ? unit : "C");
        netradio_cmd_seek_ext((uint32_t)sec);
        LOG_PRINTF("[dlna] Seek accepted: %ld s\n", sec);
        dlnaSoapResponse(svc, "Seek", "", resp->body, sizeof(resp->body));
        return true;
    }
    case DLNA_A_SET_NEXT_URI:
    {
        /* §7.9 刀D3：gapless 预装（BubbleUPnP 同专辑连播/Audirvana/foobar 2.26+ 用；
         * QQ音乐不用=每曲 SetURI+Play 重发，两路都通）。单槽幂等；same-URI 重发
         * （Audirvana 怪癖）不重置槽防上一首重播 */
        char nxt[520];
        if (!dlnaXmlFindTag(req->body, "NextURI", nxt, sizeof(nxt)) || !dlnaUriOk(nxt))
        {
            fault(resp, DLNA_ERR_ILLEGAL_URI, "Unsupported URI scheme");
            return true;
        }
        dlnaXmlUnescape(nxt, nxt, sizeof(nxt));
        if (!s_nextUri[0] || strcmp(s_nextUri, nxt) != 0)
        {
            snprintf(s_nextUri, DLNA_URI_CAP, "%s", nxt);
            s_nextTitle[0] = 0;
            s_nextArtist[0] = 0;
            s_nextAlbum[0] = 0;
            s_nextDurSec = 0;
            if (dlnaXmlFindTag(req->body, "NextURIMetaData", meta, DLNA_SCRATCH_META_CAP))
                dlnaDidlParse(meta, DLNA_SCRATCH_META_CAP, s_nextTitle, sizeof(s_nextTitle),
                              s_nextArtist, sizeof(s_nextArtist),
                              s_nextAlbum, sizeof(s_nextAlbum), &s_nextDurSec);
            if (!s_nextTitle[0])
                dlnaTitleFromUri(s_nextUri, s_nextTitle, sizeof(s_nextTitle));
        }
        LOG_PRINTF("[dlna] SetNext title='%s' uri=%.60s\n", s_nextTitle, s_nextUri);
        dlnaSoapResponse(svc, "SetNextAVTransportURI", "", resp->body, sizeof(resp->body));
        return true;
    }
    case DLNA_A_GET_MEDIA_INFO:
    {
        /* §7.9 刀D2（互审 P1-10）：改标准 9 出参（MediaDuration 取代非标 TrackDuration
         * 出参名；补 CurrentURIMetaData/NextURI/NextURIMetaData 空占位），与 SCPD
         * 声明严格一致；时长与 GetPositionInfo 同源 */
        NetRadioStatus st;
        netradio_get_status(&st);
        uint32_t durU = s_didDurSec ? s_didDurSec : st.extDurSec;
        char dur[24];
        dlnaFormatRelTime(durU ? (long)durU : -1, dur, sizeof(dur));
        dlnaXmlEscape(s_uri, escUri, DLNA_SCRATCH_ESCURI_CAP);
        char *escNext = s_scratch + DLNA_SCRATCH_ESCNEXT;
        dlnaXmlEscape(s_nextUri, escNext, DLNA_SCRATCH_ESCNEXT_CAP);
        snprintf(inner, DLNA_SCRATCH_INNER_CAP,
                 "<NrTracks>%u</NrTracks>"
                 "<MediaDuration>%s</MediaDuration>"
                 "<CurrentURI>%s</CurrentURI>"
                 "<CurrentURIMetaData></CurrentURIMetaData>"
                 "<NextURI>%s</NextURI>"
                 "<NextURIMetaData></NextURIMetaData>"
                 "<PlayMedium>NETWORK</PlayMedium><RecordMedium>NOT_IMPLEMENTED</RecordMedium>"
                 "<WriteStatus>NOT_IMPLEMENTED</WriteStatus>",
                 s_haveUri ? 1u : 0u, dur, escUri, escNext);
        dlnaSoapResponse(svc, "GetMediaInfo", inner, resp->body, sizeof(resp->body));
        return true;
    }
    case DLNA_A_GET_VOLUME:
    {
        char inner[64];
        /* §7.9 刀D4：去 CurrentMute——SCPD 只声明 CurrentVolume 出参（多回一个参数
         * 被 Cling 系 App 整响应丢弃）；Mute 动作未实现不声明 */
        snprintf(inner, sizeof(inner), "<CurrentVolume>%d</CurrentVolume>", volume100());
        dlnaSoapResponse(svc, "GetVolume", inner, resp->body, sizeof(resp->body));
        return true;
    }
    case DLNA_A_SET_VOLUME:
    {
        if (dlnaXmlFindTag(req->body, "DesiredVolume", tmp, sizeof(tmp)))
        {
            int v = atoi(tmp);
            netradio_cmd_volume(dlnaVolTo31(v));
            LOG_PRINTF("[dlna] SetVolume %d -> %d\n", v, dlnaVolTo31(v));
        }
        else
        {
            fault(resp, DLNA_ERR_INVALID_ARGS, "DesiredVolume missing");
            return true;
        }
        dlnaSoapResponse(svc, "SetVolume", "", resp->body, sizeof(resp->body));
        return true;
    }
    case DLNA_A_GET_PROTOCOL_INFO:
    {
        /* Sink 格式矩阵（§8-D4：MP3/WAV/AAC/M4A/FLAC/OGG；http-only） */
        dlnaSoapResponse(svc, "GetProtocolInfo",
                         "<Source></Source>"
                         "<Sink>http-get:*:audio/mpeg:*,http-get:*:audio/x-wav:*,"
                         "http-get:*:audio/wav:*,http-get:*:audio/aac:*,http-get:*:audio/mp4:*,"
                         "http-get:*:audio/x-m4a:*,http-get:*:audio/flac:*,http-get:*:audio/ogg:*,"
                         "http-get:*:application/ogg:*,"
                         /* 2.23.142 D4 v2：https 放开（AudioI2S clientsecure，网收 https 台同路径） */
                         "https-get:*:audio/mpeg:*,https-get:*:audio/x-wav:*,"
                         "https-get:*:audio/wav:*,https-get:*:audio/aac:*,https-get:*:audio/mp4:*,"
                         "https-get:*:audio/x-m4a:*,https-get:*:audio/flac:*,https-get:*:audio/ogg:*,"
                         "https-get:*:application/ogg:*</Sink>",
                         resp->body, sizeof(resp->body));
        return true;
    }
    default:
        fault(resp, DLNA_ERR_INVALID_ARGS, "Unsupported action");
        return true;
    }
}

/* ===== 服务任务（poll 循环；栈梯 {6144,5120,4096}，131 成规） ===== */
void Dlna::taskTramp(void *)
{
    LOG_PRINTF("[dlna] task up, heap=%u\n",
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    while (!s_stopFlag)
    {
        s_taskHbMs = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
        uint32_t now = millis();
        if (refreshLocation()) /* IP 变化（含首连 DHCP 就绪）→ 立即重发 alive */
        {
            publishAlive(true);
            s_lastAliveMs = now;
        }
        if (s_lastAliveMs && now - s_lastAliveMs > DLNA_ALIVE_PERIOD_MS)
        {
            publishAlive(true); /* ~15min 周期重发（互审 P2-4） */
            s_lastAliveMs = now;
        }
        if (s_ssdp)
            dlnaSsdpPoll(s_ssdp, s_udn, s_location);
        if (s_http)
            dlnaHttpPoll(s_http, now);
        /* 码审 P2-4：两次独立 exchange——短路写法在 dirty 真时不消费 trackDirty，
         * 50ms 后再发一条重复 NOTIFY（Audirvana 进度条抖动家族） */
        bool nd = s_notifyDirty.exchange(false);
        bool td = s_notifyTrackDirty.exchange(false);
        if (nd || td)
            flushNotify(); /* 首条事件/状态变更/曲目变更补发（GENA 单写者=本任务） */
        if (s_autoNextReq.exchange(false))
        {
            /* 码审 P1-2②：与 Stop/抢源 TOCTOU 守卫——stopStream/STOP 会把 transport
             * 落 STOPPED；此处若见 STOPPED=旧意图已终结，放弃转接（防 PLAY_EXT 复活
             * 已停会话+arbFn(true) 把 owner 从 NET 抢回） */
            if (s_dmrTransport == DMR_STOPPED)
            {
                LOG_PRINTLN("[dlna] auto-next aborted: transport STOPPED");
                s_autoNextCheckMs.store(0);
            }
            else
            {
            /* §7.9 刀D3（互审 P2-8）：转接在 dlna_srv 任务执行——ext_enter 的建任务
             * 等待窗（最坏 2~3s）只拖慢本任务 SSDP/SOAP 拍，不冻 LVGL tick */
            char nUri[513], nTitle[96], nArtist[64], nAlbum[64];
            uint32_t nDur = s_nextDurSec;
            snprintf(nUri, sizeof(nUri), "%s", s_nextUri);
            snprintf(nTitle, sizeof(nTitle), "%s", s_nextTitle);
            snprintf(nArtist, sizeof(nArtist), "%s", s_nextArtist);
            snprintf(nAlbum, sizeof(nAlbum), "%s", s_nextAlbum);
            s_nextUri[0] = 0; /* 单槽：转接即清（控制点续装下一首再下发） */
            LOG_PRINTF("[dlna] auto-next: '%s'\n", nTitle);
            playUri(nUri, nTitle); /* DMR 迁移+仲裁接管+play_ext（trackDirty 在 playUri 置） */
            /* next 元数据整组落地（互审 P1-5：playUri 只写 uri/title，歌手/专辑/
             * 时长不落=换曲后元数据与 seek 门用旧曲值） */
            snprintf(s_artist, sizeof(s_artist), "%s", nArtist);
            snprintf(s_album, sizeof(s_album), "%s", nAlbum);
            s_didDurSec = nDur;
            snprintf(s_didlTitle, sizeof(s_didlTitle), "%s", nTitle);
            snprintf(s_didlArtist, sizeof(s_didlArtist), "%s", nArtist);
            snprintf(s_didlAlbum, sizeof(s_didlAlbum), "%s", nAlbum);
            s_id3Shown = false;
            s_notifyTrackDirty.store(true); /* 换曲事件（URI+新时长入 LastChange） */
            s_autoNextCheckMs.store(millis() + 2000); /* 自检锚（互审 P1-6③） */
            }
        }
        if (s_autoNextCheckMs.load() != 0 &&
            (int32_t)(millis() - s_autoNextCheckMs.load()) >= 0)
        {
            s_autoNextCheckMs.store(0);
            if (!dlnaExtMine()) /* v3.0：转接自检只认自己的会话（WebDAV 插队起播不算 DLNA 转接成功） */
            {
                /* 转接 PLAY_EXT 被将退任务吞掉（ext_enter 与任务退栈竞态，互审 P1-6
                 * 的丢命令形态）——收口 STOPPED(ERROR)+置脏，控制点据此重发恢复 */
                LOG_PRINTLN("[dlna] auto-next check: ext not up -> STOPPED(ERROR)");
                s_dmrTransport = DMR_STOPPED;
                s_dmrStatus = DMR_STATUS_ERROR;
                s_playAcceptedMs = 0;
                s_notifyDirty = true;
            }
        }
        {
            static uint32_t s_wmAt = 0; /* 栈高水位取证（131 成规）：30s 周期，<1024 字告警 */
            uint32_t wm = uxTaskGetStackHighWaterMark(NULL);
            s_stackHwmBytes = wm * sizeof(StackType_t); /* 只读诊断口镜像（§5.3） */
            if (now - s_wmAt > 30000)
            {
                s_wmAt = now;
                LOG_PRINTF("[dlna] stack hwm=%u bytes\n",
                              (unsigned)(wm * sizeof(StackType_t)));
            }
            if (wm * sizeof(StackType_t) < 1024)
                LOG_PRINTF("[dlna] WARN stack low hwm=%u\n", (unsigned)(wm * sizeof(StackType_t)));
        }
        vTaskDelay(pdMS_TO_TICKS(50)); /* 唯一等待点=本延时（§11.1 复核锚） */
    }
    /* 收尾链（§12.2 单写者）：byebye→关 sockets→摘 handler→焚毁（唯一 free 路径
     * 在本任务）→置 ctxFreed→自删。UI stop() 只等旗不 free（互审 P0-1 根治）。 */
    publishAlive(false);
    if (s_ssdp)
        dlnaSsdpClose(s_ssdp);
    if (s_http)
        dlnaHttpClose(s_http);
    dlnaHttpSetHandler(NULL);
    free_ctx();
    s_ctxFreed = true;
    s_taskExited = true;
    vTaskDelete(NULL);
}

bool Dlna::refreshLocation()
{
    uint32_t ip = (WiFi.status() == WL_CONNECTED) ? (uint32_t)WiFi.localIP() : 0;
    if (ip == 0 || ip == s_lastIp)
        return false;
    s_lastIp = ip;
    IPAddress a(ip);
    snprintf(s_location, sizeof(s_location),
             "http://%u.%u.%u.%u:%u/description.xml",
             a[0], a[1], a[2], a[3], (unsigned)DLNA_HTTP_PORT);
    LOG_PRINTF("[dlna] location %s\n", s_location);
    return true;
}

void Dlna::publishAlive(bool alive)
{
    if (!s_location[0] || !s_ssdp)
        return;
    dlnaSsdpNotifyAll(s_ssdp, alive, s_udn, s_location);
    LOG_PRINTF("[dlna] ssdp %s\n", alive ? "alive" : "byebye");
}

/* 上下文焚毁（全模块唯一 free 路径——2.23.138 互审 P0-1：stop()/start() 错误
 * 路径曾残留 135 初版裸 free 未置 NULL，free_ctx 二次 free 同一块=确定性
 * double-free=「点关闭必炸 CORRUPT HEAP」真凶。焚毁前 canary 校验钉踩踏面） */
void Dlna::free_ctx()
{
    canaryCheck("before-free");
    if (s_scratchRaw)
    {
        uint64_t v = DLNA_CANARY;
        if (memcmp(s_scratchRaw, &v, 8) != 0 ||
            memcmp(s_scratchRaw + 8 + DLNA_SCRATCH_SIZE, &v, 8) != 0)
            LOG_PRINTLN("[dlna] WARN canary broken: scratch");
    }
    free(s_ssdp);
    free(s_http);
    free(s_scratchRaw);
    s_ssdp = NULL;
    s_http = NULL;
    s_scratch = NULL;
    s_scratchRaw = NULL;
}

/* 三块 canary 周期校验（§12.3-1：把踩踏钉到 500ms 窗；合法写者永不触碰魔数） */
void Dlna::canaryCheck(const char *where)
{
    if (s_ssdp)
        canaryCheckOne("ssdp", s_ssdp->magicHead, s_ssdp->magicTail);
    if (s_http)
        canaryCheckOne("http", s_http->magicHead, s_http->magicTail);
    (void)where;
}

/* GENA 事件补发（srv 任务上下文；控制点不可达时 600ms 自灭不拖任务） */
void Dlna::flushNotify()
{
    for (int i = 0; i < 2; i++)
    {
        if (!s_cbIp[i][0])
            continue;
        char esc[1024];
        if (i == 0)
        {
            char uriEsc[1024];
            dlnaXmlEscape(s_uri, uriEsc, sizeof(uriEsc));
            /* §7.9 刀D4：时长与 GetPositionInfo 同源入事件（调研：时长只在轮询里
             * =部分 App 进度条上限 0）；seekable 时动作集带 Seek（App 据此亮拖动条） */
            NetRadioStatus st;
            netradio_get_status(&st);
            uint32_t durU = s_didDurSec ? s_didDurSec : st.extDurSec;
            const char *acts = (dlnaExtMine() && netradio_ext_seekable()) /* v3.0：Seek 动作展示只对自己的会话（WebDAV 期亮拖动条但 REL_TIME 被门拦=矛盾呈现） */
                                   ? "Play,Pause,Stop,Seek" : "Play,Pause,Stop";
            dlnaXmlLastChange(0, s_dmrTransport, uriEsc, 0, durU, acts, esc, sizeof(esc));
        }
        else
        {
            dlnaXmlLastChange(1, 0, NULL, volume100(), 0, NULL, esc, sizeof(esc));
        }
        bool ok = dlnaGenaNotify(s_cbIp[i], s_cbPort[i], s_cbPath[i], s_sid,
                                 ++s_notifySeq, esc);
        LOG_PRINTF("[dlna] gena notify svc=%d seq=%u %s\n", i,
                      (unsigned)s_notifySeq, ok ? "ok" : "fail");
    }
    s_notifyLastTransport = s_dmrTransport;
}

/* 内存对账打印（132 成规：stop/start 泄漏取证锚） */
static void memPrint(const char *tag, uint32_t i0, uint32_t p0)
{
    LOG_PRINTF("[dlna] %s memory: int %u->%u psram %u->%u\n", tag,
                  (unsigned)i0, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)p0, (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

bool Dlna::start(const char *deviceName)
{
    if (s_started)
        return true;
    s_startErr = "";
    s_startStage = "";
    if (!enabled())
    {
        s_startErr = "disabled";
        return false;
    }
    /* 内存批 1 B3：URI 三槽 BSS→PSRAM 堆（首次 start 一次性 calloc 常驻，跨 stop/start
     * 复用）。calloc 零初始化（互审 B-P0-1：堆垃圾进 strlen/prev 判空）；两级全败拒启
     * （互审 B-P1-4：禁 NULL 解引用）。既有跨任务访问面不变。 */
    if (!s_uri || !s_prevUri || !s_nextUri)
    {
        s_uri = (char *)dlnaPsramCalloc(DLNA_URI_CAP);
        s_prevUri = (char *)dlnaPsramCalloc(DLNA_URI_CAP);
        s_nextUri = (char *)dlnaPsramCalloc(DLNA_URI_CAP);
        if (!s_uri || !s_prevUri || !s_nextUri)
        {
            free(s_uri);
            free(s_prevUri);
            free(s_nextUri);
            s_uri = s_prevUri = s_nextUri = NULL;
            s_startErr = "no mem for uri bufs";
            s_startStage = "start";
            LOG_PRINTLN("[dlna] uri buf calloc FAIL");
            return false;
        }
        LOG_PRINTLN("[dlna] uri bufs calloc (psram-first, 3x513B)");
    }
    /* zombie 清扫（§12.2-2）：上次 stop 等焚毁超时的遗留 ctx——旧任务置旗超 3s
     * 额外再等 1s；仍不退=放弃本次 start（保守不清扫，杜绝任何 UAF；互审 P1-2） */
    if (s_zombie.load())
    {
        for (int i = 0; i < 10 && !s_taskExited.load(); i++)
            vTaskDelay(pdMS_TO_TICKS(100));
        if (s_taskExited.load())
        {
            free_ctx(); /* 旧任务确认已退（收尾链不 touch ctx 了），清扫遗留 */
            s_zombie = false;
            LOG_PRINTLN("[dlna] zombie ctx cleaned");
        }
        else
        {
            s_startErr = "zombie task alive";
            s_startStage = "start";
            return false;
        }
    }
    uint32_t i0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    uint32_t p0 = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);

    snprintf(s_name, sizeof(s_name), "%s", deviceName ? deviceName : "My4732Radio");
    /* D3 兑现（2.23.142）：NVS dlna/name 存在则覆盖（无 UI 入口，门户/未来设置项可写） */
    {
        Preferences pn;
        if (pn.begin("dlna", true))
        {
            String nm = pn.getString("name", "");
            if (nm.length())
                snprintf(s_name, sizeof(s_name), "%s", nm.c_str());
            pn.end();
        }
    }
    /* UDN：MAC 确定性推导（重启稳定，无 NVS） */
    {
        String mac = WiFi.macAddress(); /* "AA:BB:CC:DD:EE:FF"；关网态也可读（efuse） */
        uint8_t m[6];
        int mi = 0;
        for (size_t i = 0; i < mac.length() && mi < 6; i += 3)
        {
            m[mi++] = (uint8_t)strtoul(mac.substring(i, i + 2).c_str(), NULL, 16);
        }
        dlnaUdnFromMac(m, s_udn, sizeof(s_udn));
        snprintf(s_sid, sizeof(s_sid), "uuid:dlna-sid-%s", s_udn + 5); /* GENA 订阅 SID */
    }

    /* 上下文缓冲（C6' PSRAM 优先，srv 任务收尾焚——单写者；对账口径） */
    s_ssdp = (DlnaSsdp *)dlnaPsramAlloc(sizeof(DlnaSsdp));
    s_http = (DlnaHttp *)dlnaPsramAlloc(sizeof(DlnaHttp));
    if (!s_ssdp || !s_http)
    {
        free_ctx(); /* 唯一焚毁路径（互审 P1-1：禁裸 free 复刻 double-free） */
        s_startErr = "nomem";
        s_startStage = "ctx";
        return false;
    }
    memset(s_ssdp, 0, sizeof(*s_ssdp));
    memset(s_http, 0, sizeof(*s_http));

    if (!dlnaSsdpOpen(s_ssdp, &s_startStage))
    {
        s_startErr = "ssdp open fail";
        free_ctx();
        return false;
    }
    if (!dlnaHttpOpen(s_http, &s_startStage))
    {
        s_startErr = "http open fail";
        dlnaSsdpClose(s_ssdp);
        free_ctx();
        return false;
    }
    dlnaHttpSetHandler(&Dlna::soapHandler);

    /* 码审 P1-2：scratch 也 PSRAM 优先——start 内部只剩 dlna_srv 栈 8192 一笔
     * 大分配，可见门 largest≥8192 与之精确匹配（scratch 内部块切分 8192 连续块
     * =栈降档 6144/5120 的「成功创建定时炸弹」路径拆除） */
    s_scratchRaw = (char *)dlnaPsramAlloc(DLNA_SCRATCH_SIZE + DLNA_CANARY_BYTES * 2);
    s_scratch = s_scratchRaw ? s_scratchRaw + DLNA_CANARY_BYTES : NULL;
    if (!s_scratch)
    {
        s_startErr = "nomem";
        s_startStage = "scratch";
        dlnaSsdpClose(s_ssdp);
        dlnaHttpClose(s_http);
        free_ctx();
        return false;
    }
    canaryFill(s_ssdp, s_http, s_scratchRaw);

    s_stopFlag = false;
    s_taskExited = false;
    s_ctxFreed = false;
    s_lastIp = 0; /* 强制首拍刷新 location + alive */
    s_lastAliveMs = 0;
    /* §7.29 刀三：静态创建（原栈梯 {8192,6144,5120} 堆分配每周期 8K 进出=碎裂
     * 引擎主件）。SOAP 处理链实测栈深 >6K，常驻满配 8192 不再降档 */
    StackType_t *dlnaStk = dlnaStackPtr();
    if (!dlnaStk)
    {
        LOG_CPRINTF("[dlna] task stack alloc fail\n");
        return false;
    }
    s_taskHandle = xTaskCreateStatic(taskTramp, "dlna_srv", 8192 / sizeof(StackType_t),
                                     NULL, DLNA_TASK_PRIO, dlnaStk, &s_dlnaTcb);
    if (s_taskHandle == NULL)
    {
        LOG_PRINTF("[dlna] task create fail: free=%u largest=%u\n",
                      (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        dlnaSsdpClose(s_ssdp);
        dlnaHttpClose(s_http);
        free_ctx();
        s_startErr = "task create fail";
        s_startStage = "task";
        return false;
    }
    s_started = true;
    memPrint("start", i0, p0);
    LOG_PRINTF("[dlna] start ok udn=%s name=%s\n", s_udn, s_name);
    return true;
}

void Dlna::stop()
{
    /* 幂等哨兵（互审 P2-1：setEnabled(false)+外层 stop 双入口在 LVGL 单任务内
     * 串行，s_started 已短路；哨兵防未来新入口重入） */
    if (!s_started || s_stopping)
        return;
    s_stopping = true;
    uint32_t i0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    uint32_t p0 = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    s_stopFlag = true;
    /* 等焚毁完成（单写者=本 UI 任务只等不 free，互审 P0-1 根治；≤3s，50ms 拍
     * 缩 LVGL 冻结窗——互审 P2-3） */
    for (int i = 0; i < 60 && !s_ctxFreed.load(); i++)
        vTaskDelay(pdMS_TO_TICKS(50));
    if (!s_ctxFreed.load())
    {
        /* 超时不再 free（135 遗留裸 free+free_ctx 双焚=「点关闭必炸」真凶）：
         * 标记 zombie 留给下次 start 清扫（互审 P1-2：清扫前另行确认任务已退） */
        LOG_PRINTF("[dlna] WARN: ctx not freed in 3s -> zombie (int free=%u largest=%u)\n",
                      (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        s_zombie = true;
    }
    s_started = false;
    s_dmrTransport = DMR_NO_MEDIA_PRESENT;
    s_dmrStatus = DMR_STATUS_OK;
    s_nextUri[0] = 0; /* 码审 P2-3：停服务清转接槽/自检锚（防重启后播陈旧 next+假 ERROR） */
    s_prevUri[0] = 0; /* §7.25：服务停=本地上一曲历史作废 */
    s_prevTitle[0] = 0;
    s_stopRequested = false;
    s_autoNextReq.store(false);
    s_autoNextCheckMs.store(0);
    s_notifyTrackDirty.store(false);
    s_cbIp[0][0] = 0;
    s_cbIp[1][0] = 0;
    s_notifyLastTransport = 0xFF;
    memPrint("stop", i0, p0);
    LOG_PRINTLN("[dlna] stop");
    s_stopping = false;
}

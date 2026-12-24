/**
 * @file Dlna.h
 * @brief DLNA 音频渲染器门面（docs/DLNA音频渲染器方案.md §5.1）
 *
 * 形态对齐 lib/AirPlay（AirPlay.h）：全静态门面，协议库不反向依赖 UI/音源层；
 * 媒体面经 NetRadio ext 外源会话契约（NetRadio.h §ext）投递，EOF 经门闩上浮。
 * 非阻塞纪律（项目规范 §11.1）：SSDP/HTTP 全 O_NONBLOCK+短轮询，改网络代码先
 * grep 全部等待点。init/deinit 配对（§11 成规）：stop 链 byebye→关 sockets→
 * free 缓冲→任务收停，stop/start 内存对账打印。
 */
#pragma once
#include <stdint.h>
#include <atomic>
#include "DlnaLogic.h" /* DlnaService/DlnaAction（handleSoap 签名） */
#include "dlna_ssdp.h"
#include "dlna_http.h"

/* URI 槽容量（内存批 1 B3：s_uri/s_prevUri/s_nextUri 指针化后的具名常量；
 * 引用处禁 sizeof(指针)——互审 B-P1-1，grep 审计零残留） */
#define DLNA_URI_CAP 513

class Dlna
{
public:
    enum class State : uint8_t
    {
        IDLE = 0,      /* 未 start（或已 stop） */
        ADVERTISING,   /* 已广播待推送 */
        CONNECTING,    /* Play 受理、拉流连接进行中 */
        PLAYING,
        PAUSED
    };
    typedef void (*ArbitrateFn)(bool playing); /* 音源仲裁钩子（CastSvc 注入） */
    typedef void (*StateCb)(State st);
    typedef bool (*AdmitFn)(void); /* 会话准入门（音频推送终极形态方案 §7.1；CastSvc 注入，
                                    * Play 新建会话路径调用——false=拒「Insufficient resources」） */

    /* 生命周期：start=开 SSDP+控制服务器并广播；stop=byebye+收停+内存对账。
     * 失败记 lastStartErr/lastStartStage（对齐 AirPlay 诊断口径） */
    static bool start(const char *deviceName);
    static void stop();
    static bool started() { return s_started; }
    static State state();
    static bool streaming(); /* CONNECTING|PLAYING|PAUSED（hold/宽限判据口径） */
    static bool hasMedia() { return s_haveUri; } /* §7.25：已受理过 URI（STOP 后可重播） */
    /* 栈退净判据（§7.24 P0-1）：已停 + 非 stopping + ctx 焚毁完成 + srv 任务已退。
     * zombie（焚毁超时）时恒 false——协议切换不得在旧栈未退净时起新栈。 */
    static bool drained();

    /* 开关（NVS dlna/en，缺省开）；disable 即停广播（enabled() 带缓存防 NVS 风暴） */
    static bool enabled();
    static void setEnabled(bool en);

    /* 状态/元数据 */
    static const char *metaTitle(); /* 当前曲目（dc:title > URI 末段；门面/桩各定义） */
    static const char *metaArtist(); /* upnp:artist/dc:creator（2.23.143 播放页改版） */
    static const char *metaAlbum();  /* upnp:album */
    static uint32_t metaDurSec();    /* 曲目总时长秒（DIDL res@duration > 编码探测；0=未知） */
    static bool lastError();         /* 最近一次解码/连接失败未清除（手机端显式报错判定） */
    static const char *lastStartErr() { return s_startErr; }
    static const char *lastStartStage() { return s_startStage; }
    static void setArbitration(ArbitrateFn fn) { s_arbFn = fn; }
    static void setAdmission(AdmitFn fn) { s_admitFn = fn; }
    static void onState(StateCb cb) { s_stateCb = cb; }
    /* §7.25 曲目切换钩子（SetURI/playUri 前触发；CastSvc 注入切歌静音窗） */
    using TrackCb = void (*)(void);
    static void setTrackHook(TrackCb fn) { s_trackCb = fn; }
    static TrackCb s_trackCb;

    /* 只读诊断口（音频推送终极形态方案 §5.3；此前只有任务内 printf，门面无查询） */
    static uint32_t stackHwmBytes(); /* srv 任务栈高水位（任务不在=0）；门面周期采样镜像 */
    static bool canaryBroken(); /* 三块 canary 曾破损（latch 不清；文件级旗，类外实现） */
  /* §7.19 验收基建：dlna_srv 任务心跳时间戳（0=从未跑；停走=task 死） */
  static uint32_t heartbeatMs();
  static volatile uint32_t s_taskHbMs;

    /* 引擎态同步（CastSvc 常驻保活 tick 500ms 驱动）：消费 NetRadio ext 终态门闩
     * → DMR 状态迁移 → StateCb；终结沿另回调仲裁归还（s_arbFn(false)） */
    static void tick();

    /* 控制动作（SOAP 与页内拨轮共用；幂等语义） */
    static bool playUri(const char *uri, const char *title);
    static bool playUriEx(const char *uri, const char *title, bool trackHistory);
    static bool nextTrack(void);  /* §7.25：SetNext 槽有值→切下一曲；无=返回 false */
    static bool prevTrack(void);  /* §7.25：本地历史上一曲（含回切到下一曲） */
    static void togglePlayStop(void); /* §7.25：播放中/暂停→STOP；停止→重播当前 URI */
    static void pause();    /* 幂等置暂停 */
    static void play();     /* PAUSED→续播；STOPPED→重播当前 URI */
    static void stopStream();
    static void setVolume100(int v); /* 0~100 → 全局 0~31 */
    static int volume100();

private:
    static AdmitFn s_admitFn;
    static uint32_t s_stackHwmBytes; /* 栈高水位镜像（任务内 30s 采样） */
    static void soapHandler(DlnaHttpReq *req, DlnaHttpResp *resp);
    static bool handleSoap(DlnaHttpReq *req, DlnaHttpResp *resp, DlnaService svc, DlnaAction act);
    static void taskTramp(void *arg);      /* 服务任务（poll 循环） */
    static void free_ctx();                /* 上下文焚毁（双结构体异型，禁连锁赋值） */
    static bool refreshLocation();         /* IP 变化检测+location 重建；true=变化 */
    static void publishAlive(bool alive);  /* alive/byebye 批（location 就绪时才发） */

    static bool s_started;
    static volatile bool s_stopFlag;
    static void *s_taskHandle;
    /* GENA 订阅者（2.23.139 D1 兑现）：0=AVTransport 1=RenderingControl；
     * 控制点等首条事件才推歌——只回 200 不发事件=App 永停在复位段 */
    static char s_cbPath[2][96];
    static char s_cbIp[2][16];
    static uint16_t s_cbPort[2];
    static uint32_t s_cbAt[2]; /* 各服务订阅时间戳（过期清理，2.23.142） */
    static std::atomic<bool> s_notifyDirty;   /* 状态变更/新订阅→任务侧补发事件 */
    static uint32_t s_notifySeq;
    static uint8_t s_notifyLastTransport;     /* 上次已通知的 transport（变更检测） */
    static void flushNotify();                /* srv 任务上下文（socket 单写者） */
    static std::atomic<bool> s_taskExited;  /* srv 收尾链走完（自由后置位；138 atomic 统一口径） */
    static std::atomic<bool> s_ctxFreed;    /* 2.23.138 单写者焚毁完成（srv 任务侧唯一 free 者） */
    static std::atomic<bool> s_zombie;      /* stop 等焚毁超时=旧 ctx 未焚（start 前清扫） */
    static bool s_stopping;                 /* stop 幂等哨兵（LVGL 单任务内双入口防重入） */
    /* §7.25 显式 STOP 锁存：stopStream 后 ext 收尾是异步的，tick 的 ext-active
     * 回写若继续把 DMR 刷回 PLAYING，会在 STOPPED 之后又给控制点发 PLAYING
     * （手机端显示仍在播=用户报障）。锁存期间禁止回写，直到 ext 终结/新 Play。 */
    static bool s_stopRequested;
    static char s_name[64];
    static char s_udn[48];
    static char s_location[96];
    static char s_title[96];
    static char s_artist[64];
    static char s_album[64];
    static uint32_t s_didDurSec; /* DIDL res@duration 秒（优先于编码探测） */
    static char s_didlTitle[96];  /* DIDL 元数据槽（ID3 消失时的回退源，2.23.147） */
    static char s_didlArtist[64];
    static char s_didlAlbum[64];
    static bool s_id3Shown;       /* ID3 覆盖显示中 */
    /* 内存批 1 B3：URI 三槽 BSS→PSRAM 堆（start 时 dlnaPsramCalloc 一次性常驻；
     * 容量=DLNA_URI_CAP，引用处禁用 sizeof(数组)——已全量替换为常量，grep 审计） */
    static char *s_uri;
    /* §7.25 本地上一曲历史（设备端拨轮 prev；手机队列不可反查，故自存一槽） */
    static char *s_prevUri;
    static char s_prevTitle[96];
    /* §7.9 刀D3：SetNextAVTransportURI 槽（单槽=AVT 语义；EOF 自主转接用） */
    static char *s_nextUri;
    static char s_nextTitle[96];
    static char s_nextArtist[64];
    static char s_nextAlbum[64];
    static uint32_t s_nextDurSec;
    static std::atomic<bool> s_autoNextReq;     /* EOF 转接旗（tick 置/taskTramp 消费执行） */
    static std::atomic<bool> s_notifyTrackDirty; /* 曲目变更脏位（SetURI/playUri/转接置——transport 不变也要发合并事件） */
    static std::atomic<uint32_t> s_autoNextCheckMs; /* 转接后 2s 自检锚（将死任务丢命令兜底，互审 P1-6③） */
    static char s_sid[48];
    static bool s_haveUri;
    static uint32_t s_playAcceptedMs; /* §7.8 刀1b：已受理 Play 锚（命令消费延迟窗幂等；STOP/SETURI 清） */
    static bool s_enabled; /* NVS 镜像 */
    static DlnaSsdp *s_ssdp; /* malloc 上下文（start 建 stop 焚，内存对账口径） */
    static DlnaHttp *s_http;
    static char *s_scratch;    /* SOAP 大缓冲堆暂存用户区（2.23.136）；free 走 s_scratchRaw */
    static char *s_scratchRaw; /* malloc 原指针（含头尾 canary 8B，2.23.138） */
    static void canaryCheck(const char *where); /* 三块魔数校验（tick+焚毁前） */
    static uint32_t s_lastAliveMs;
    static uint32_t s_lastIp;
    static uint8_t s_dmrTransport; /* DmrTransport（DMR 报文口径，引擎权威经 tick 回写） */
    static uint8_t s_dmrStatus;    /* DmrStatus */
    static ArbitrateFn s_arbFn;
    static StateCb s_stateCb;
    static const char *s_startErr;
    static const char *s_startStage;
};

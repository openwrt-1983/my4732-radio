/**
 * @file RemoteCtl.cpp
 * @brief 局域网远程控制服务实现（docs/远程控制方案.md v1.2；端点契约见方案 §4）
 *
 * 线程模型：
 *   - rcTask（"rctl"，12288B prio1）：rcHttpTick 驱动 + handler 同步执行（直调命令 +
 *     状态快照组装）+ 意图入队。全静态缓冲，无逐请求堆分配。
 *   - LVGL（rcExecTick 200ms lv_timer）：WiFi ensure（wifiPrioKick 的 LVGL 契约落点）+
 *     执行器消费（复刻 UI 路径；门控/本地优先/3 拍确认/失败回滚）。
 *   - 生命周期：LVGL/设置页只写 desired；rcTask 自循环发现 off → 停监听+自删
 *     （互审 P0-4：严禁跨任务删任务/WebServer 形态对象）。OTA suspend 走同旗。
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "RemoteCtl.h"
#include "RcCmdLogic.h"
#include "RcTxtLogic.h" /* 2.26.49 kind=4 预解析清单纯逻辑（magic/空间门） */
#include "RcHttp.h"

#include <Arduino.h>
#include <WiFi.h>
#include <LittleFS.h>
#include <esp_heap_caps.h> /* PSRAM 按需缓冲（2026-11-03 内存修复） */
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <lvgl.h>

#include "VolumeMap.h"
#include "SleepTimer.h"
#include "Radio.h"
#include "RadioBands.h"
#include "StationNames.h" /* 内置 FM 台名表（stnName 台名链末级回退） */
#include "NetRadio.h"
#include "NetSrc.h"
#include "SubSync.h" /* 2.26.2 订阅强制刷新窗口：远程命令 busy（docs/播放中刷新订阅方案.md） */
#include "NetRadioUI.h" /* netRadioPage / netUiFocusPending */
#include "RadioUI.h"    /* radioPage */
#include "FavUI.h"      /* favUiPlay（本批公开化） */
#include "FavStore.h"
#include "CastService.h"
#include "Brightness.h"
#include "WifiCreds.h" /* WIFI_HOLD_RC / g_wifiHoldBits */
#include "WifiConn.h"  /* wifiPrioKick（LVGL 上下文契约） */
#include "WifiProv.h"  /* 执行器门户门 */
#include "AlarmClock.h"
#include "OtaAgent.h"
#include "PodSub.h"   /* 配置页一期：播客订阅 URL get/set（三屏重构 §5）+ podrefresh（二期） */
#include "RadioSub.h" /* IA 重构：电台订阅 URL/模式位/本地副本（配置页 IA 重构方案 §4.2） */
#include "Weather.h"  /* 配置页一期：天气城市码 NVS wx/rcity */
#include "WeatherCities.h" /* 配置页五项修复：城市名反查码表（与门户 hWeatherSearch 同源） */
#include "ConfigStore.h" /* 配置页二期：网收目录/FM 台名编辑（方案 §3/§4） */
#include "ConfigTypes.h"
#include "WebDavUI.h" /* 配置页二期：WebDAV 四字段配置 get/set */
#include "WebDavCfg.h" /* wd_cfg_clean 权威校验（单一真源，方案 §3） */
#include "RbSync.h"   /* 删类/重seed 卫生跟调（互审 P1-9 对齐门户） */
#include "BootAnim.h" /* bootPage（执行器开机门） */
#include "AppUI.h"
#include "FwVersion.h"

/* ===== 运行态 ===== */
static volatile bool s_desired = false; /* 设置开且未 OTA suspend */
static QueueHandle_t s_intentQ = NULL;
static TaskHandle_t s_task = NULL;
static lv_timer_t *s_execTimer = NULL;      /* LVGL 上下文专用 */
static uint32_t s_lastKickMs = 0;           /* WiFi ensure 退避（LVGL 上下文专用） */
static uint32_t s_lastWriteMs = 0;          /* 写接口全局限流 */
static char s_lastCmd[16] = "-";            /* 诊断回显（status.rc） */
static char s_lastErr[24] = "";

/* ===== 意图（rcTask 生产 → LVGL 消费；队列拷贝天然无撕裂） ===== */
enum RcIntentType : uint8_t
{
    RC_I_SRC_FM = 1,   /* a=0 */
    RC_I_SRC_NET,      /* a=0 */
    RC_I_NET_STATION,  /* a=视图号 v（-1=当前类） b=台 idx */
    RC_I_FAV,          /* a=FavStore 序号 */
    RC_I_FM_TUNE,      /* a=band b=khz（两段式） */
    RC_I_FM_SEEK,      /* a=up（两段式） */
    RC_I_FM_PRESET,    /* a=API 0 基 idx（两段式） */
    RC_I_FM_BAND,      /* a=band id（两段式；三屏重构 v2 批1） */
    RC_I_FM_CMD,       /* a=子命令码 b=值（两段式；收音机设置批：1=step khz 2=bw idx 3=den db 4=squelch db） */
    RC_I_WD_NAV,       /* a=-1 up/-2 root/-3 reload/≥0 进入第 idx 项（WebDAV 页签；单发不跳页） */
    RC_I_WD_PLAY,      /* a=idx b=gen（点播：页开=直播/页未开=挂待播+跳定阅播放页） */
};
struct RcIntent
{
    uint8_t type;
    int32_t a;
    int32_t b;
    int32_t c; /* NET_STATION 扩展：源（-1=当前源；v2 批1 跨源选台） */
};

/* 执行器在途状态（仅 LVGL 上下文触碰） */
struct ExecPending
{
    bool active;
    bool holding;    /* 本地输入保护窗内挂起（不计重试） */
    bool dispatched; /* 主命令已下发（holding 恢复拍经 execDispatch 补发，P1-1） */
    uint8_t type;
    int32_t a, b;
    int32_t c;  /* NET_STATION 源（-1=当前源） */
    int phase;  /* 0=切页段 1=落命令段 */
    int tries;
    int cat, idx; /* NET_STATION 回滚定位用 */
};
static ExecPending s_exec;
/* 批3 空闲自降级（2026-11-06）：无在途连接+执行器不活跃持续 RC_IDLE_EXIT_MS →
 * rcTask 走既有协作式自拆出口（回收 12K→8192 栈+ctl bufs）；重唤醒=rcExecTick
 * （LVGL 200ms 常驻 timer）发现 desired 开且任务不在 → rcTaskStart 重建。 */
static uint32_t s_idleSinceMs = 0;
#define RC_IDLE_EXIT_MS (5UL * 60UL * 1000UL) /* 空闲 5min 自拆 */

/* ===== 状态读取有界等待（2026-11-17 RC 卡死战役） =====
 * 现场：设备 ping 通、80/8123 TCP 握手成功，但请求 4s 零回包且无 FIN/RST = 连接堆在
 * accept 队列无人接；串口复位取证无 panic（rs=11=USB、hookRan=0）=纯应用层停摆。
 * 根因候选：buildStatus（status 请求与 SSE 250ms 帧每拍都跑）里 radio/net 状态读取
 * 用 portMAX_DELAY，一旦持锁任务停摆，rcTask 就永久钉死在 handler 里 → 永不再
 * accept → 遥控全哑。对策：RC 侧状态读取一律有界等待 + 上次好值缓存 + 节流告警
 * （下次复发日志直接指名哪把锁被卡）。UI 既有 portMAX_DELAY 路径不动。 */
static const uint32_t RC_STATUS_LOCK_MS = 25; /* 状态锁等待上限（LAN 响应预算内） */
static void rcLockWarn(const char *what)
{
    static uint32_t lastMs = 0;
    uint32_t now = millis();
    if (now - lastMs >= 10000)
    {
        lastMs = now;
        LOG_PRINTF("[RC] status lock TIMEOUT %s\n", what);
    }
}


/* ===== 声源判定（方案 §4.3 表：可听声源而非滞留 owner） ===== */
enum SrcKind : uint8_t
{
    SRC_NONE = 0,
    SRC_FM,
    SRC_NET,
    SRC_AIRPLAY,
    SRC_DLNA
};

static SrcKind rcJudgeSrc(bool *playing)
{
    if (cast_airplay_session_active())
    {
        if (playing) *playing = true;
        return SRC_AIRPLAY;
    }
    if (cast_dlna_session_active())
    {
        if (playing) *playing = true;
        return SRC_DLNA;
    }
    if (radio_powered() || radio_bg_running())
    {
        if (playing) *playing = true;
        return SRC_FM;
    }
    NetRadioStatus ns;
    if (!netradio_get_status_t(&ns, RC_STATUS_LOCK_MS)) memset(&ns, 0, sizeof(ns)); /* 锁超时=按无网收会话判 */
    /* v1.1（WebDAV 方案 §6.4）：暂停态也归 NET——修「网收/扩展会话暂停时音量被
     * 路由到收音机记忆槽」（vol 路由与 SRC 判定纠错；播放中标志仍按真实播放态） */
    if (ns.playState == NP_PLAYING || ns.playState == NP_PAUSED)
    {
        if (playing) *playing = (ns.playState == NP_PLAYING);
        return SRC_NET;
    }
    if (playing) *playing = false;
    return SRC_NONE;
}

static const char *srcName(SrcKind k)
{
    switch (k)
    {
    case SRC_FM: return "fm";
    case SRC_NET: return "net";
    case SRC_AIRPLAY: return "airplay";
    case SRC_DLNA: return "dlna";
    default: return "none";
    }
}

/* ===== 响应组装（PSRAM 按需缓冲 + 追加器；rcTask 上下文专用） =====
 * 2026-11-03 内存修复：原 BSS 常驻 ~9.5KB 与 rcHttp 侧 ~11KB 合计 ~20KB，即使开关
 * 关闭也从开机挤占内部 RAM→网收音频门（free≥28K）撞线=「内存不足」（用户实锤）。
 * 改为 rcTask 启动时 PSRAM 分配、任务退出释放——关=真零占用，开=内部 RAM 仅任务栈。 */
static char *s_resp = NULL;
static size_t s_respN;
/* 转义暂存（两条并行转义场景：station+title；rcTask 单线程顺序用，无共享问题） */
static char *s_esc1 = NULL;
static char *s_esc2 = NULL;
/* WebDAV 条目名转义（WDAV_NAME_CAP=128B；<0x20 最坏 128×6=768B，互审 P2-8） */
#define RC_ESC_WD_MAX 768
static char *s_escWd = NULL;
/* 入口页组装缓冲（PSRAM 按需，rcAllocCtlBufs 一并分配） */
#define RC_BOOTSTRAP_MAX 1600 /* 2.26.49：1024→1600——RC_NAS_BASE 注入 + 转义最坏
                               * （96B origin 全转义 576B）后仍需余量（PSRAM，+0.6KB） */
static char *s_bootstrap = NULL;
/* txt/export 分块缓冲（PSRAM 按需，2026-11-15 内存排查：原 BSS 常驻 4.6KB；
 * 使用点定义在 rcTxtExport 前，声明前置供 rcAllocCtlBufs 分配/释放） */
static uint8_t *s_expBuf = NULL;
static char *s_expB64 = NULL;

static bool rcAllocCtlBufs(void);
static void rcFreeCtlBufs(void);

static bool rcAllocCtlBufs(void)
{
    if (s_resp && s_bootstrap) return true;
    if (!s_resp)
    {
        s_resp = (char *)heap_caps_malloc(RC_RESP_MAX, MALLOC_CAP_SPIRAM);
        s_esc1 = (char *)heap_caps_malloc(RC_ESC1_MAX, MALLOC_CAP_SPIRAM);
        s_esc2 = (char *)heap_caps_malloc(RC_ESC2_MAX, MALLOC_CAP_SPIRAM);
        s_escWd = (char *)heap_caps_malloc(RC_ESC_WD_MAX, MALLOC_CAP_SPIRAM);
    }
    if (!s_bootstrap)
        s_bootstrap = (char *)heap_caps_malloc(RC_BOOTSTRAP_MAX, MALLOC_CAP_SPIRAM);
    if (!s_expBuf)
    {
        s_expBuf = (uint8_t *)heap_caps_malloc(RC_TXT_EXPORT_MAX, MALLOC_CAP_SPIRAM);
        s_expB64 = (char *)heap_caps_malloc(RC_TXT_EXPORT_MAX * 2, MALLOC_CAP_SPIRAM);
    }
    if (!s_resp || !s_esc1 || !s_esc2 || !s_escWd || !s_bootstrap || !s_expBuf || !s_expB64)
    {
        rcFreeCtlBufs();
        return false;
    }
    return true;
}

static void rcFreeCtlBufs(void)
{
    if (s_resp) { heap_caps_free(s_resp); s_resp = NULL; }
    s_respN = 0;
    if (s_esc1) { heap_caps_free(s_esc1); s_esc1 = NULL; }
    if (s_esc2) { heap_caps_free(s_esc2); s_esc2 = NULL; }
    if (s_escWd) { heap_caps_free(s_escWd); s_escWd = NULL; }
    if (s_bootstrap) { heap_caps_free(s_bootstrap); s_bootstrap = NULL; }
    if (s_expBuf) { heap_caps_free(s_expBuf); s_expBuf = NULL; }
    if (s_expB64) { heap_caps_free(s_expB64); s_expB64 = NULL; }
}

static void respBegin(void)
{
    s_respN = 0;
    s_resp[0] = '\0';
}
static void respApp(const char *s)
{
    size_t l = strlen(s);
    if (s_respN + l < RC_RESP_MAX)
    {
        memcpy(s_resp + s_respN, s, l);
        s_respN += l;
        s_resp[s_respN] = '\0';
    }
}
static void respAppInt(long v)
{
    char b[16];
    snprintf(b, sizeof(b), "%ld", v);
    respApp(b);
}
static void respAppEsc(const char *s, char *escBuf, size_t cap)
{
    rcJsonEscape(s, escBuf, cap);
    respApp(escBuf);
}
static void respFinish(const char *body, RcHttpResp *r, int code)
{
    r->code = code;
    r->body = body;
    r->bodyLen = strlen(body);
    r->noCors = 0;
}
static void respErr(RcHttpResp *r, int code, const char *err, const char *msg)
{
    /* 错误封套 {"ok":false,"err":"..","msg":".."}；msg 为仓内固定字面量，不经转义 */
    respBegin();
    respApp("{\"ok\":false,\"err\":\"");
    respApp(err);
    respApp("\",\"msg\":\"");
    respApp(msg);
    respApp("\"}");
    respFinish(s_resp, r, code);
}

/* ===== 状态端点 ===== */
static int rcFmBuiltinName(uint32_t khz, char *out, size_t cap); /* 定义在 buildFmPresets 前；buildStatus 台名链尾级 */

static void buildStatus(RcHttpResp *r)
{
    bool playing = false;
    SrcKind src = rcJudgeSrc(&playing);
    /* 状态读取有界等待 + 上次好值缓存（2026-11-17 卡死战役，见 rcLockWarn 注释）：
     * 持锁任务停摆时 rcTask 不得被钉死；超时用缓存值保页面可用 */
    static RadioStatus s_rsCache;
    static NetRadioStatus s_nsCache;
    RadioStatus rs;
    if (radio_get_status_t(&rs, RC_STATUS_LOCK_MS)) s_rsCache = rs;
    else { rs = s_rsCache; rcLockWarn("radio"); }
    NetRadioStatus ns;
    if (netradio_get_status_t(&ns, RC_STATUS_LOCK_MS)) s_nsCache = ns;
    else { ns = s_nsCache; rcLockWarn("net"); }

    respBegin();
    /* 设备名（发现/多设备卡片显示用；MyRadio-XXXX，与推送设备名同源——v1.1 移动端方案）。
     * 经本地变量中转：cast 500ms tick 与本任务并发首初始化时，直调内联可能读到
     * snprintf 半成品（真机曾见 "MyR" 前缀截断），先取指针再走互斥外的稳定值 */
    respApp("{\"ok\":true,\"name\":\"");
    const char *devNm = cast_dlna_device_name();
    respAppEsc(devNm, s_esc1, RC_ESC1_MAX);
    respApp("\",\"fw\":\"" FW_VERSION_STRING "\",\"ip\":\"");
    respApp(WiFi.localIP().toString().c_str());
    respApp("\",\"src\":\"");
    respApp(srcName(src));
    respApp("\",\"playing\":");
    respApp(playing ? "true" : "false");
    /* vol：按 src 的面板可见音量（airplay=协议 dB 域，首批不映射 → null） */
    if (src == SRC_AIRPLAY)
        respApp(",\"vol\":null");
    else
    {
        respApp(",\"vol\":");
        respAppInt((src == SRC_NET || src == SRC_DLNA) ? volmap_get_net() : volmap_get_radio());
    }
    respApp(",\"fm\":{\"band\":\"");
    respApp((rs.band < BAND_COUNT) ? RADIO_BANDS[rs.band].name : "?");
    respApp("\",\"bandId\":");
    respAppInt(rs.band);
    respApp(",\"khz\":");
    respAppInt((long)rs.freqKhz);
    respApp(",\"stereo\":");
    respApp(rs.stereo ? "true" : "false");
    respApp(",\"step\":");
    respAppInt(rs.stepKhz);
    respApp(",\"bw\":");
    respAppInt(rs.bwIdx);
    /* bwTxt：当前调制带宽表 label（FM AUTO/110K/84K/60K/40K；AM 6.0K~2.5K；SSB 4.0K~0.5K）
     * ——RC 页显示真实带宽而非档位号（RadioBwOption.label 真源，RadioLogic.h 带宽表） */
    {
        int bwN = 0;
        const RadioBwOption *bwT = radioBwTable(rs.mod, bwN);
        respApp(",\"bwTxt\":\"");
        respApp((rs.bwIdx < bwN) ? bwT[rs.bwIdx].label : "?");
        respApp("\",\"bwN\":");
        respAppInt(bwN); /* 当前调制带宽表长（FM5/AM7/SSB6）——RC 页循环点击回绕边界 */
    }
    respApp(",\"den\":");
    respAppInt(rs.denDb);
    respApp(",\"sq\":");
    respAppInt(rs.squelchDb);
    respApp(",\"rssi\":");
    respAppInt(rs.rssi);
    respApp(",\"snr\":");
    respAppInt(rs.snr);
    respApp(",\"rds\":\"");
    respAppEsc(rs.rdsName, s_esc1, RC_ESC1_MAX);
    respApp("\"");
    /* stnName：当前显示台名（用户定案「台名主体/频率弱化」；对齐 RadioUI §25.8 台名链：
     * 门户用户名>RDS 文本>RDS PS>内置文本表>内置网格表）——单一真源在固件，
     * RC 页只显示不自行解析（防两处逻辑漂移） */
    {
        char stn[96];
        stn[0] = '\0';
        char alias[96];
        bool hasAlias = radio_freq_alias_lookup_t(rs.freqKhz, alias, sizeof(alias), RC_STATUS_LOCK_MS);
        if (hasAlias)
            snprintf(stn, sizeof(stn), "%s", alias);
        /* 有界等待 + 上次好值（同波段才复用；持锁者停摆不得钉死 rcTask） */
        static uint32_t s_freqCache[RC_PRESET_N];
        static uint8_t s_freqBand = 0xFF;
        static bool s_freqOk = false;
        uint32_t freqs[RC_PRESET_N];
        if (radio_get_presets_t(rs.band, freqs, RC_STATUS_LOCK_MS))
        {
            memcpy(s_freqCache, freqs, sizeof(freqs));
            s_freqBand = rs.band;
            s_freqOk = true;
        }
        else if (s_freqOk && s_freqBand == rs.band)
        {
            memcpy(freqs, s_freqCache, sizeof(freqs));
            rcLockWarn("radio.presets");
        }
        else
        {
            memset(freqs, 0, sizeof(freqs));
            rcLockWarn("radio.presets");
        }
        for (int i = 0; i < RC_PRESET_N && !stn[0]; i++)
            if (freqs[i] != 0 && freqs[i] == rs.freqKhz)
            {
                const char *un = radio_get_preset_name(rs.band, i + 1); /* 1 基 */
                if (un && un[0]) snprintf(stn, sizeof(stn), "%s", un);
            }
        if (!stn[0] && rs.rdsText[0]) snprintf(stn, sizeof(stn), "%s", rs.rdsText);
        if (!stn[0] && rs.rdsValid && rs.rdsName[0]) snprintf(stn, sizeof(stn), "%s", rs.rdsName);
        if (!stn[0]) rcFmBuiltinName(rs.freqKhz, stn, sizeof(stn));
        respApp(",\"stnName\":\"");
        respAppEsc(stn, s_esc1, RC_ESC1_MAX);
        respApp("\",\"alias\":");
        respApp(hasAlias ? "true" : "false");
        respApp(",\"aliasRev\":");
        respAppInt((long)radio_freq_alias_rev_t(RC_STATUS_LOCK_MS));
        respApp(",\"aliasSession\":");
        respAppInt((long)radio_freq_alias_session_t(RC_STATUS_LOCK_MS));
    }
    respApp(",\"seeking\":");
    respApp(rs.seeking ? "true" : "false");
    respApp("},\"net\":{\"station\":\"");
    respAppEsc(ns.stationName, s_esc1, RC_ESC1_MAX);
    respApp("\",\"title\":\"");
    respAppEsc(ns.streamTitle, s_esc2, RC_ESC2_MAX);
    respApp("\",\"codec\":\"");
    respAppEsc(ns.codec, s_esc1, RC_ESC1_MAX);
    respApp("\",\"kbps\":");
    respAppInt(ns.bitrateKbps);
    /* 播放进度（2026-11-18 进度条批）：pos=已播秒、dur=文件总时长秒（0=直播）、
     * seek=可拖动。页面据此显示进度条并支持拖动定位（net/seek）。 */
    respApp(",\"pos\":");
    respAppInt((long)ns.playSeconds);
    respApp(",\"dur\":");
    respAppInt((long)ns.fileDurSec);
    respApp(",\"seek\":");
    respApp(ns.fileSeekable ? "true" : "false");
    respApp("},\"push\":{\"proto\":\"");
    CastPushProto pp = cast_push_proto_get();
    respApp(pp == CAST_PUSH_AIRPLAY ? "airplay" : pp == CAST_PUSH_DLNA ? "dlna" : "off");
    respApp("\",\"owner\":\"");
    switch (cast_arb_owner())
    {
    case CAST_OWNER_RADIO: respApp("radio"); break;
    case CAST_OWNER_NET: respApp("net"); break;
    case CAST_OWNER_AIRPLAY: respApp("airplay"); break;
    case CAST_OWNER_DLNA: respApp("dlna"); break;
    default: respApp("none"); break;
    }
    respApp("\"},\"sleep\":{\"remain\":");
    respAppInt((long)sleep_timer_remaining_sec());
    respApp(",\"min\":");
    respAppInt(sleep_timer_minutes());
    respApp("},\"wifi\":{\"rssi\":");
    respAppInt(WiFi.RSSI());
    /* wd：WebDAV 浏览/连播态（docs/远程控制WebDAV页签方案.md §5.4）。配置即恒输出
     * （互审 P1-2：gen/busy/fail 是页面刷新状态机唯一载体，不播放也要带）；
     * name 与 hero 同源=stationName（48B 截断口径一致，互审 P2-3） */
    respApp("},\"wd\":");
    if (webdavui_cfg_ready())
    {
        WdRcSnap ws;
        webdavui_rc_snapshot(&ws);
        respApp("{\"gen\":");
        respAppInt((long)ws.gen);
        respApp(",\"busy\":");
        respApp(ws.busy ? "true" : "false");
        respApp(",\"fail\":");
        respAppInt(ws.failRc);
        respApp(",\"cur\":");
        respAppInt(ws.cur);
        respApp(",\"st\":");
        respAppInt(ws.st);
        respApp(",\"name\":\"");
        if (ws.cur >= 0)
            respAppEsc(ns.stationName, s_escWd, RC_ESC_WD_MAX);
        respApp("\",\"dir\":\"");
        respAppEsc(ws.dirName, s_escWd, RC_ESC_WD_MAX);
        respApp("\"}");
    }
    else
        respApp("null");
    respApp(",\"rc\":{\"lastCmd\":\"");
    respApp(s_lastCmd);
    respApp("\",\"lastErr\":\"");
    respApp(s_lastErr);
    respApp("\"}}");
    respFinish(s_resp, r, 200);
}

/* ===== FM 预置列表（当前波段） ===== */
/* FM 台名尾级（内置文本表>内置网格表）——buildStatus stnName 与 buildFmPresets stn
 * 共用一份解析（单一真源防两处漂移）；恒 NUL 收尾，返回写入长度（0=未命中） */
static int rcFmBuiltinName(uint32_t khz, char *out, size_t cap)
{
    out[0] = '\0';
    if (radio_freq_alias_lookup_t(khz, out, cap, RC_STATUS_LOCK_MS) && out[0])
        return (int)strlen(out);
    radio_fmname_lookup_t(khz, out, cap, RC_STATUS_LOCK_MS); /* 失败已写空串 */
    if (!out[0])
    {
        const char *bn = radio_station_name((khz / 100) * 100); /* 100k 网格内置表 */
        if (bn && bn[0]) snprintf(out, cap, "%s", bn);
    }
    return (int)strlen(out);
}

static void buildFmPresets(RcHttpResp *r, const char *query)
{
    /* band 模式（docs/远程控制配置页五项修复方案.md §3.2）：配置页节目清单=20 波段
     * 已保存预置台（ConfigStore 单一真源，含当前波段——与无参路径的 savePend 罕见
     * 差异见方案 §8.7）。分页 24 条/页：60 槽单发 4.2~5.4KB 撞播放态 lwip pbuf
     * 饿死窗口（~2.3KB，RcCmdLogic.h RC_WD_PAGE_N 注释真机实锤）。 */
    long bandArg = 0;
    if (rcQueryInt(query, "band", &bandArg))
    {
        if (bandArg == BAND_ALL)
        {
            /* ALL 无 ConfigStore 文件（CFG_BAND_MAX=19）；用运行态预置分页，
             * 否则新页面 ALL 列表会 400。ALL 槽名可能来自上一波段缓存，不输出 stn，
             * 显示只走 disp（别名优先/内置表）。 */
            long off = 0;
            rcQueryInt(query, "off", &off);
            if (off < 0) off = 0;
            uint32_t freqs[RC_PRESET_N];
            if (!radio_get_presets_t(BAND_ALL, freqs, RC_STATUS_LOCK_MS))
            {
                rcLockWarn("radio.presets(all)");
                respErr(r, 503, "busy", "设备状态繁忙，请稍后重试");
                return;
            }
            int total = 0;
            for (int i = 0; i < RC_PRESET_N; i++)
                if (freqs[i] != 0) total++;
            if (off > total) off = total;
            int start = RC_PRESET_N, seen = 0;
            for (int i = 0; i < RC_PRESET_N; i++)
            {
                if (freqs[i] == 0) continue;
                if (seen == (int)off) { start = i; break; }
                seen++;
            }
            respBegin();
            respApp("{\"ok\":true,\"band\":\"ALL\",\"bandId\":");
            respAppInt(BAND_ALL);
            respApp(",\"total\":");
            respAppInt(total);
            respApp(",\"off\":");
            respAppInt(off);
            respApp(",\"presets\":[");
            int emitted = 0;
            bool roomOk = true;
            for (int i = start; i < RC_PRESET_N && emitted < RC_PRESETS_PAGE_N; i++)
            {
                if (freqs[i] == 0) continue;
                if (s_respN + 200 >= RC_RESP_MAX) { roomOk = false; break; }
                if (emitted) respApp(",");
                respApp("{\"index\":");
                respAppInt(i);
                respApp(",\"khz\":");
                respAppInt((long)freqs[i]);
                char disp[96];
                if (radio_freq_alias_lookup_t(freqs[i], disp, sizeof(disp), RC_STATUS_LOCK_MS) && disp[0])
                {
                }
                else
                    rcFmBuiltinName(freqs[i], disp, sizeof(disp));
                respApp(",\"stn\":\"\",\"disp\":\"");
                respAppEsc(disp, s_esc1, RC_ESC1_MAX);
                respApp("\"}");
                emitted++;
            }
            respApp("],\"eof\":");
            respApp((roomOk && off + emitted >= total) ? "true" : "false");
            respApp("}");
            respFinish(s_resp, r, 200);
            return;
        }
        if (bandArg < 0 || bandArg >= CFG_BAND_MAX)
        {
            respErr(r, 400, "bad_param", "band");
            return;
        }
        long off = 0;
        rcQueryInt(query, "off", &off);
        if (off < 0) off = 0;
        /* 60 槽 ≈3.4KB：rctl 栈 8192 禁栈数组（Radio.cpp:870 同型前科）——PSRAM 用后释放 */
        RadioPresetSlot *slots = (RadioPresetSlot *)heap_caps_malloc(
            sizeof(RadioPresetSlot) * CFG_SLOTS, MALLOC_CAP_SPIRAM);
        if (!slots)
        {
            respErr(r, 503, "no_mem", "psram");
            return;
        }
        uint32_t rev = 0;
        bool exists = false, broken = false;
        bool ok = configGetRadioBandEx((uint8_t)bandArg, slots, &rev, &exists, &broken);
        if (!ok && (exists || broken))
        {
            /* 文件在但读不回（CRC/JSON/长度坏）：绝不能伪装成 0 台——页面会把
             * 空表当真并全量保存，直接清空该波段（2026-11-20 VHF 17→0 复发根因）。 */
            heap_caps_free(slots);
            respErr(r, 503, "config", "预置文件读取失败");
            return;
        }
        if (!ok)
            memset(slots, 0, sizeof(RadioPresetSlot) * CFG_SLOTS); /* 无文件=空表（非错误） */
        int total = 0;
        for (int i = 0; i < CFG_SLOTS; i++)
            if (slots[i].freqKhz != 0) total++;
        if (off > total) off = total;
        /* off = 已跳过的非空台数（与无参路径「只列非空位」口径一致） */
        int start = CFG_SLOTS, seen = 0;
        for (int i = 0; i < CFG_SLOTS; i++)
        {
            if (slots[i].freqKhz == 0) continue;
            if (seen == (int)off) { start = i; break; }
            seen++;
        }
        respBegin();
        respApp("{\"ok\":true,\"band\":\"");
        respAppEsc(RADIO_BANDS[bandArg].name, s_esc1, RC_ESC1_MAX);
        respApp("\",\"bandId\":");
        respAppInt(bandArg);
        respApp(",\"total\":");
        respAppInt(total);
        respApp(",\"off\":");
        respAppInt(off);
        respApp(",\"presets\":[");
        int emitted = 0;
        int roomOk = 1;
        for (int i = start; i < CFG_SLOTS && emitted < RC_PRESETS_PAGE_N; i++)
        {
            if (slots[i].freqKhz == 0) continue;
            /* 写前余量守卫（respApp 超限静默丢段=残破 JSON；buildWdLs 先例）：
             * 单条最坏 48B 名转义 + 槽号/频率外壳 ≈40B，留 160B 余量 */
            if (s_respN + 160 >= RC_RESP_MAX) { roomOk = 0; break; }
            if (emitted) respApp(",");
            respApp("{\"index\":");
            respAppInt(i);
            respApp(",\"khz\":");
            respAppInt((long)slots[i].freqKhz);
            char stn[96];
            /* band 模式 stn=纯槽位名（2026-11-15 互审 P1-3）：不回落台名链解析名——
             * 本端点是节目清单纯文本编辑器的唯一装载源，解析名一旦混入，round-trip
             * 会把「空名走链显示」的预置物化成实名存储（数据被静默变更） */
            if (slots[i].name[0])
                snprintf(stn, sizeof(stn), "%s", slots[i].name);
            else
                stn[0] = '\0';
            respApp(",\"stn\":\"");
            respAppEsc(stn, s_esc1, RC_ESC1_MAX);
            respApp("\""); /* 关闭 stn 字符串（disp 在其后追加） */
            /* disp=播放页显示名（槽位名为空时走内置名链；只读，不参与 round-trip 写回）。
             * 2026-11-20：band 模式原 stn 只给槽位名 → 播放页在「实名/未知电台」间跳。 */
            char disp[96];
            if (radio_freq_alias_lookup_t(slots[i].freqKhz, disp, sizeof(disp), RC_STATUS_LOCK_MS) && disp[0])
            {
                /* 频率别名优先（用户改名压过预置槽名） */
            }
            else if (stn[0])
                snprintf(disp, sizeof(disp), "%s", stn);
            else
                rcFmBuiltinName(slots[i].freqKhz, disp, sizeof(disp));
            respApp(",\"disp\":\"");
            respAppEsc(disp, s_esc1, RC_ESC1_MAX);
            respApp("\"}");
            emitted++;
        }
        respApp("],\"eof\":");
        respApp((roomOk && off + emitted >= total) ? "true" : "false");
        respApp("}");
        respFinish(s_resp, r, 200);
        heap_caps_free(slots);
        return;
    }

    RadioStatus rs;
    if (!radio_get_status_t(&rs, RC_STATUS_LOCK_MS))
    {
        rcLockWarn("radio.presets(api)");
        respErr(r, 503, "busy", "设备状态繁忙，请稍后重试");
        return;
    }
    if (rs.band >= BAND_COUNT)
    {
        respErr(r, 503, "unavailable", "波段未就绪");
        return;
    }
    uint32_t freqs[RC_PRESET_N];
    if (!radio_get_presets_t(rs.band, freqs, RC_STATUS_LOCK_MS))
    {
        rcLockWarn("radio.presets(api)");
        respErr(r, 503, "busy", "设备状态繁忙，请稍后重试"); /* 有界等待：锁卡时快速失败，别把 rcTask 钉死 */
        return;
    }
    /* 无参接口容量预检（旧页面兼容；新页面走 band 分页）。60 槽长名 + name/stn
     * 双份可能超 RC_RESP_MAX，追加器超限会静默留残破 JSON；这里超限明确 503。 */
    {
        size_t need = 64;
        for (int i = 0; i < RC_PRESET_N; i++)
        {
            if (freqs[i] == 0)
                continue;
            const char *nm = radio_get_preset_name(rs.band, i + 1);
            char stn[96];
            if (radio_freq_alias_lookup_t(freqs[i], stn, sizeof(stn), RC_STATUS_LOCK_MS))
            {
            }
            else if (nm && nm[0])
                snprintf(stn, sizeof(stn), "%s", nm);
            else
                rcFmBuiltinName(freqs[i], stn, sizeof(stn));
            need += 80 + strlen(nm ? nm : "") * 2 + strlen(stn) * 2;
            if (need > RC_RESP_MAX)
            {
                respErr(r, 503, "too_large", "预置表名称过长，请使用按波段分页接口");
                return;
            }
        }
    }
    respBegin();
    respApp("{\"ok\":true,\"band\":\"");
    respApp(RADIO_BANDS[rs.band].name);
    respApp("\",\"presets\":[");
    int emitted = 0;
    for (int i = 0; i < RC_PRESET_N; i++)
    {
        if (freqs[i] == 0) continue; /* 1 基内部槽；0=空槽（API 只列非空位） */
        if (emitted) respApp(",");
        respApp("{\"index\":");
        respAppInt(i); /* API 0 基 = 内部槽号-1 对齐（回放端点同口径 +1 消费） */
        respApp(",\"khz\":");
        respAppInt((long)freqs[i]);
        const char *nm = radio_get_preset_name(rs.band, i + 1); /* 1 基 */
        respApp(",\"name\":\"");
        respAppEsc(nm ? nm : "", s_esc1, RC_ESC1_MAX);
        respApp("\"");
        /* stn：该预置解析台名（别名 > 预置名 > 内置表；RDS 仅对当前频点有意义不参与）——
         * 预置列表页显示「台名主体/频率弱化」用（用户定案 2026-11-14） */
        char stn[96];
        if (radio_freq_alias_lookup_t(freqs[i], stn, sizeof(stn), RC_STATUS_LOCK_MS))
        {
        }
        else if (nm && nm[0])
            snprintf(stn, sizeof(stn), "%s", nm);
        else
            rcFmBuiltinName(freqs[i], stn, sizeof(stn));
        respApp(",\"stn\":\"");
        respAppEsc(stn, s_esc1, RC_ESC1_MAX);
        respApp("\"}");
        emitted++;
    }
    respApp("]}");
    respFinish(s_resp, r, 200);
}

/* ===== 网收视图类别列表（当前播放源；v2 保留=旧页面兼容，跨源树走 netsrcs） ===== */
static void buildNetCats(RcHttpResp *r)
{
    uint8_t src = netradio_get_src();
    int n = netradio_src_cat_count(src);
    respBegin();
    respApp("{\"ok\":true,\"src\":\"");
    respApp(src == NSRC_QTFM ? "qtfm" : src == NSRC_PODCAST ? "sub" : "local");
    respApp("\",\"cats\":[");
    for (int v = 0; v < n; v++)
    {
        int cat = netradio_src_cat_at(src, v);
        if (cat < 0) continue;
        if (v) respApp(",");
        respApp("{\"v\":");
        respAppInt(v);
        respApp(",\"name\":\"");
        respAppEsc(netradio_cat_name(cat), s_esc1, RC_ESC1_MAX);
        respApp("\"}");
    }
    respApp("]}");
    respFinish(s_resp, r, 200);
}

/* ===== FM 频段表（三屏重构 v2 批1：主页收音机 Tab 左列）=====
 * 播放态分页（2026-11-15）：整表 ~2.2KB 正卡 pbuf 饿死窗口（网收出声时 6s 超时实测），
 * 10 条/页 ≈1.1KB 稳区，页面 2 页拉全。 */
static void buildFmBands(RcHttpResp *r, const char *query)
{
    long off = 0;
    rcQueryInt(query, "off", &off);
    if (off < 0) off = 0;
    if (off > BAND_COUNT) off = BAND_COUNT;
    long end = off + 10;
    if (end > BAND_COUNT) end = BAND_COUNT;
    respBegin();
    respApp("{\"ok\":true,\"total\":");
    respAppInt(BAND_COUNT);
    respApp(",\"off\":");
    respAppInt(off);
    respApp(",\"bands\":[");
    for (int i = off; i < end; i++)
    {
        if (i > off) respApp(",");
        const RadioBandInfo &b = RADIO_BANDS[i];
        respApp("{\"id\":");
        respAppInt(i);
        respApp(",\"name\":\"");
        respAppEsc(b.name, s_esc1, RC_ESC1_MAX);
        respApp("\",\"cn\":\"");
        respAppEsc(b.cn, s_esc1, RC_ESC1_MAX);
        respApp("\",\"family\":\"");
        respAppEsc(b.family, s_esc1, RC_ESC1_MAX);
        respApp("\",\"lo\":");
        respAppInt((long)b.loKhz);
        respApp(",\"hi\":");
        respAppInt((long)b.hiKhz);
        respApp(",\"step\":");
        respAppInt(b.stepKhz);
        respApp(",\"steps\":[");
        for (int k = 0; k < 4 && b.steps[k]; k++)
        {
            if (k) respApp(",");
            respAppInt(b.steps[k]);
        }
        respApp("]}");
    }
    respApp("],\"eof\":");
    respApp((end >= BAND_COUNT) ? "true" : "false");
    respApp("}");
    respFinish(s_resp, r, 200);
}

/* ===== 网收跨源分类树（三屏重构 v2：主页左列=订阅/播客/QTFM 三组）=====
 * 播客组走统一虚拟类模型（src_cat_at(PODCAST,v)=NRC_POD_CAT+v；cmd_play 任务侧
 * 解析 URL——NetRadio.cpp:638 先例），零新增 pod 端点。大小：2+4+13 类 ≈1KB。 */
static void buildNetSrcs(RcHttpResp *r)
{
    static const uint8_t kSrcs[3] = {NSRC_RADIO, NSRC_PODCAST, NSRC_QTFM};
    respBegin();
    respApp("{\"ok\":true,\"srcs\":[");
    for (int si = 0; si < 3; si++)
    {
        uint8_t src = kSrcs[si];
        int n = netradio_src_cat_count(src);
        if (si) respApp(",");
        respApp("{\"src\":");
        respAppInt(src);
        respApp(",\"name\":\"");
        respAppEsc(netSrcName(src), s_esc1, RC_ESC1_MAX);
        respApp("\",\"cats\":[");
        for (int v = 0; v < n; v++)
        {
            int cat = netradio_src_cat_at(src, v);
            if (cat < 0) continue;
            if (v) respApp(",");
            respApp("{\"v\":");
            respAppInt(v);
            respApp(",\"name\":\"");
            respAppEsc(netradio_cat_name(cat), s_esc1, RC_ESC1_MAX);
            respApp("\",\"count\":");
            respAppInt(netradio_station_count(cat));
            respApp("}");
        }
        respApp("]}");
    }
    respApp("]}");
    respFinish(s_resp, r, 200);
}

/* ===== 配置读/写（三屏重构配置页一期；设备只出 API，门户不动）=====
 * 一期面=门户「服务器配置段」三字段：OTA base_url（OtaUrl 校验真源在
 * ota_set_base_url 内）/ 播客订阅 URL（podsub_set_url 校验）/ 天气城市码
 * （weather_set_region NVS wx/rcity；空串=恢复默认城市，附录 O 语义）。 */
static void buildCfg(RcHttpResp *r)
{
    char urlBuf[OTA_URL_MAX + 1];
    char podBuf[PODSUB_URL_MAX + 1];
    char radioBuf[RADIO_SUB_URL_MAX + 1];
    char cityBuf[24];
    bool hasOta = ota_get_base_url(urlBuf, sizeof(urlBuf));
    bool hasPod = podsub_get_url(podBuf, sizeof(podBuf));
    bool hasRadio = radioSubGetUrl(radioBuf, sizeof(radioBuf));
    bool hasCity = weather_get_region(cityBuf, sizeof(cityBuf));
    /* 城市真实名称（五项修复 §3.4）：城市码 → 码表归一 label（省 市 区县）；
     * 未配置/未收录=空串，页面显示「未配置（默认城市）」 */
    char cityName[80] = {0};
    if (hasCity && cityBuf[0])
    {
        WxCityHit hit;
        if (wxcity_by_code((uint32_t)strtoul(cityBuf, NULL, 10), &hit))
            snprintf(cityName, sizeof(cityName), "%s", hit.label);
    }
    respBegin();
    /* 三个字符串值均需引号包裹（rcJsonEscape 只产转义体不产引号——真机实测抓出） */
    respApp("{\"ok\":true,\"otaUrl\":\"");
    if (hasOta && urlBuf[0])
        respAppEsc(urlBuf, s_esc1, RC_ESC1_MAX);
    respApp("\",\"podUrl\":\"");
    if (hasPod && podBuf[0])
        respAppEsc(podBuf, s_esc1, RC_ESC1_MAX);
    /* radiourl：电台订阅地址（IA 重构 P1-1——内容源组的数据源 URL 维护） */
    respApp("\",\"radiourl\":\"");
    if (hasRadio && radioBuf[0])
        respAppEsc(radioBuf, s_esc1, RC_ESC1_MAX);
    /* 模式位回显（IA 重构 §4.3：页面二选一单选初值；0=url 1=local） */
    respApp("\",\"radioMode\":");
    respAppInt(radioSubGetMode());
    respApp(",\"podMode\":");
    respAppInt(podsub_get_mode());
    /* mode 2 预解析清单状态组（B 方案 §5.4）：页面按 podMode==2 切换解析面板/
     * 退出按钮；podPrepared 文件存在性单独表达（mode2+缺失=「无数据」） */
    respApp(",\"podPrepared\":");
    respApp(LittleFS.exists(PODSUB_PREPARED_PATH) ? "true" : "false");
    respApp(",\"podGen\":");
    respAppInt((long)podsub_generation());
    {
        char pm[64] = {0};
        int pf = 0, pe = 0;
        bool pok = false;
        uint32_t pat = 0;
        podsub_info(pm, sizeof(pm), &pf, &pe, &pok, &pat);
        respApp(",\"podLastOk\":");
        respApp(pok ? "true" : "false");
        respApp(",\"podMsg\":\"");
        respAppEsc(pm, s_esc1, RC_ESC1_MAX);
        respApp("\",\"podFeeds\":");
        respAppInt(pf);
        respApp(",\"podEps\":");
        respAppInt(pe);
    }
    respApp(",\"city\":\"");
    if (hasCity && cityBuf[0])
        respAppEsc(cityBuf, s_esc1, RC_ESC1_MAX);
    respApp("\",\"cityName\":\"");
    respAppEsc(cityName, s_esc1, RC_ESC1_MAX);
    respApp("\"}");
    respFinish(s_resp, r, 200);
}

static void rcCfgApply(RcHttpResp *r, const char *body)
{
    char val[PODSUB_URL_MAX + 1];
    char errs[96];
    errs[0] = '\0';
    int applied = 0;
    /* 错误串追加（snprintf 拼接；strlcat 跨平台口径不一，就地实现） */
    #define RC_ERR_ADD(txt)                                                       \
        do                                                                        \
        {                                                                         \
            size_t el = strlen(errs);                                             \
            snprintf(errs + el, sizeof(errs) - el, "%s", txt);                    \
        } while (0)
    /* 三字段均可选——只应用体中出现的键（部分提交语义） */
    if (strstr(body, "\"otaUrl\"") != NULL)
    {
        if (!rcJsonStr(body, "otaUrl", val, sizeof(val)))
            RC_ERR_ADD("otaUrl:须为字符串;");
        else if (!ota_set_base_url(val))
            RC_ERR_ADD("otaUrl:格式非法(http(s)://前缀);");
        else
            applied++;
    }
    if (strstr(body, "\"podUrl\"") != NULL)
    {
        char pe[64] = "";
        if (!rcJsonStr(body, "podUrl", val, sizeof(val)))
            RC_ERR_ADD("podUrl:须为字符串;");
        else if (!podsub_set_url(val, pe, sizeof(pe)))
        {
            snprintf(val, sizeof(val), "podUrl:%s;", pe[0] ? pe : "非法");
            RC_ERR_ADD(val);
        }
        else
            applied++;
    }
    if (strstr(body, "\"city\"") != NULL)
    {
        if (!rcJsonStr(body, "city", val, sizeof(val)))
            RC_ERR_ADD("city:须为字符串;");
        else if (val[0] != '\0' && strspn(val, "0123456789") != strlen(val))
            RC_ERR_ADD("city:须为数字码或空串;");
        else if (!weather_set_region(val))
            RC_ERR_ADD("city:落盘失败;");
        else
            applied++;
    }
    if (strstr(body, "\"radiourl\"") != NULL)
    {
        char re[RADIO_SUB_URL_MAX + 8];
        if (!rcJsonStr(body, "radiourl", val, sizeof(val)))
            RC_ERR_ADD("radiourl:须为字符串;");
        else if (!radioSubSetUrl(val, re, sizeof(re)))
        {
            snprintf(val, sizeof(val), "radiourl:%s;", re[0] ? re : "非法");
            RC_ERR_ADD(val);
        }
        else
            applied++;
    }
    #undef RC_ERR_ADD
    if (errs[0])
    {
        respBegin();
        respApp("{\"ok\":false,\"err\":\"cfg\",\"applied\":");
        respAppInt(applied);
        respApp(",\"msg\":\"");
        respAppEsc(errs, s_esc1, RC_ESC1_MAX);
        respApp("\"}");
        respFinish(s_resp, r, 400);
        return;
    }
    snprintf(s_lastCmd, sizeof(s_lastCmd), "cfg");
    s_lastErr[0] = '\0';
    static const char ok[] = "{\"ok\":true}";
    respFinish(ok, r, 200);
}

/* POST /api/rc/city/search：天气城市名→码反查（docs/远程控制配置页五项修复方案.md §3.4；
 * 规则对齐门户 hWeatherSearch，WifiProv.cpp:925-972）。
 * 用 POST JSON 体而非 GET query：RC 查询串无 URL decode（RcCmdLogic.h rcQueryInt 实证），
 * UTF-8 中文只能走体；rcJsonStr 对 UTF-8 原样透传（仅粗吞转义，城市名无转义）。
 * 读语义，不挂 rcWriteGate（互审 P1-3：300ms 防抖连续搜索不能被 500ms 写门打成 429）。 */
static void rcCitySearch(RcHttpResp *r, const char *body)
{
    char q[64];
    if (!rcJsonStr(body, "q", q, sizeof(q)))
    {
        respErr(r, 400, "bad_param", "q");
        return;
    }
    int kind = rcCityQueryKind(q);
    if (kind == RC_CITY_Q_LONG)
    {
        respErr(r, 400, "bad_param", "q too long");
        return;
    }
    respBegin();
    respApp("{\"ok\":true,\"list\":[");
    int emitted = 0;
    bool truncated = false;
    if (kind == RC_CITY_Q_CODE)
    {
        WxCityHit hit;
        if (wxcity_by_code((uint32_t)strtoul(q, NULL, 10), &hit))
        {
            respApp("{\"code\":");
            respAppInt((long)hit.code);
            respApp(",\"label\":\"");
            respAppEsc(hit.label, s_esc1, RC_ESC1_MAX);
            respApp("\"}");
            emitted = 1;
        }
    }
    else if (kind == RC_CITY_Q_NAME)
    {
        const char *segs[4];
        char buf[40];
        int nSegs = wxcity_split_query(q, buf, sizeof(buf), segs, 4);
        WxCityHit hits[10]; /* 760B 栈（hWeatherSearch 同款，WifiProv.cpp:957） */
        int n = (nSegs > 0) ? wxcity_search(segs, nSegs, hits, 10, &truncated) : 0;
        for (int i = 0; i < n; i++)
        {
            if (emitted) respApp(",");
            respApp("{\"code\":");
            respAppInt((long)hits[i].code);
            respApp(",\"label\":\"");
            respAppEsc(hits[i].label, s_esc1, RC_ESC1_MAX);
            respApp("\"}");
            emitted++;
        }
    }
    /* kind=NONE：空/纯 ASCII → 空表（与门户一致，不报错） */
    respApp("],\"truncated\":");
    respApp(truncated ? "true" : "false");
    respApp("}");
    respFinish(s_resp, r, 200);
}

/* ===== WiFi 凭据仓 + 重启（2026-11-15 §13；密码永不回传，对齐门户 hWifiList）===== */
static uint32_t s_rebootAtMs = 0; /* reboot 端点置位；rcTask 循环首段消费（先发响应再重启） */

static void rcWifiGet(RcHttpResp *r)
{
    char ssid[33], pass[64];
    uint8_t n = wifiStoreCount();
    String curSsid = WiFi.SSID(); /* rcTask 上下文 RC 在持=WiFi 常驻连接，非空可靠 */
    respBegin();
    respApp("{\"ok\":true,\"ver\":");
    respAppInt((long)wifiStoreVer());
    respApp(",\"cur\":");
    int cur = -1;
    char esc[33 * 6];
    for (uint8_t i = 0; i < n; i++)
    {
        if (!wifiStoreGet(i, ssid, sizeof(ssid), pass, sizeof(pass)))
            break;
        if (cur < 0 && ssid[0] && curSsid == ssid)
            cur = (int)i;
    }
    respAppInt(cur);
    respApp(",\"list\":[");
    for (uint8_t i = 0; i < n; i++)
    {
        if (!wifiStoreGet(i, ssid, sizeof(ssid), pass, sizeof(pass)))
            break;
        if (i) respApp(",");
        respApp("{\"i\":");
        respAppInt((long)i);
        respApp(",\"s\":\"");
        respAppEsc(ssid, esc, sizeof(esc));
        respApp("\",\"hasP\":");
        respApp(pass[0] ? "true" : "false");
        respApp("}");
    }
    respApp("]}");
    respFinish(s_resp, r, 200);
}

/* POST /api/rc/wifi：缺省 act=添加；{"act":"del","i":N} 删；{"act":"top","i":N} 置顶 */
static void rcWifiOp(RcHttpResp *r, const char *body)
{
    char ssid[80], pass[80], actBuf[8];
    actBuf[0] = 0;
    long idx = -1;
    bool hasIdx = rcJsonInt(body, "i", &idx);
    rcJsonStr(body, "act", actBuf, sizeof(actBuf));
    const char *act = actBuf;
    if (strcmp(act, "del") == 0)
    {
        if (!hasIdx || idx < 0 || (uint32_t)idx >= wifiStoreCount())
        { respErr(r, 404, "cfg", "idx not found"); return; } /* int 先检防 uint8 回绕（门户同款） */
        if (!wifiStoreDel((uint8_t)idx))
        { respErr(r, 404, "cfg", "idx not found"); return; }
        static const char ok[] = "{\"ok\":true}";
        respFinish(ok, r, 200);
        return;
    }
    if (strcmp(act, "top") == 0)
    {
        if (!hasIdx || idx < 0 || (uint32_t)idx >= wifiStoreCount())
        { respErr(r, 404, "cfg", "idx not found"); return; }
        if (idx == 0)
        { static const char ok[] = "{\"ok\":true}"; respFinish(ok, r, 200); return; } /* 已在顶=幂等（互审 P2-1：门户此处 404 语义错乱） */
        if (!wifiStoreTop((uint8_t)idx))
        { respErr(r, 404, "cfg", "idx not found"); return; }
        static const char ok[] = "{\"ok\":true}";
        respFinish(ok, r, 200);
        return;
    }
    /* 添加/覆盖：校验对齐门户 hWifiSet（s 非空 ≤32B；p 空=开放 或 8..63B） */
    if (!rcJsonStr(body, "s", ssid, sizeof(ssid)) || !ssid[0] ||
        strlen(ssid) > WSTORE_SSID_MAX)
    { respErr(r, 422, "bad_param", "ssid invalid"); return; }
    if (!rcJsonStr(body, "p", pass, sizeof(pass)) ||
        strlen(pass) > WSTORE_PASS_MAX || (pass[0] && strlen(pass) < 8))
    { respErr(r, 422, "bad_param", "pass invalid"); return; }
    /* 满员淘汰预警（互审 P1-2：WSTORE_CAP=5，Put 静默淘汰末位——回执带 evicted） */
    char evicted[33 * 6];
    evicted[0] = 0;
    {
        uint8_t cnt = wifiStoreCount();
        if (cnt >= 5)
        {
            char sOld[33], pOld[64];
            bool dup = false;
            for (uint8_t i = 0; i < cnt; i++)
            {
                if (!wifiStoreGet(i, sOld, sizeof(sOld), pOld, sizeof(pOld))) break;
                if (strcmp(sOld, ssid) == 0) { dup = true; break; }
            }
            if (!dup && cnt > 0 &&
                wifiStoreGet(cnt - 1, sOld, sizeof(sOld), pOld, sizeof(pOld)) && sOld[0])
                rcJsonEscape(sOld, evicted, sizeof(evicted));
        }
    }
    wifiStorePut(ssid, pass); /* 同名去重+置顶；清 lastGood（下次连接优先试新网——页面提示透明化） */
    respBegin();
    respApp("{\"ok\":true");
    if (evicted[0])
    {
        respApp(",\"evicted\":\"");
        respApp(evicted);
        respApp("\"");
    }
    respApp("}");
    respFinish(s_resp, r, 200);
}

/* 视图号 → 真实类号（v=-1=当前类快照）；false=无法解析（400/409 语义由调用方定） */
static bool netResolveCat(uint8_t src, int v, int *catOut)
{
    if (v >= 0)
    {
        int cat = netradio_src_cat_at(src, v);
        if (cat < 0) return false;
        *catOut = cat;
        return true;
    }
    NetRadioStatus ns;
    if (!netradio_get_status_t(&ns, RC_STATUS_LOCK_MS)) return false; /* 锁超时=分类未知（有界等待，见 rcLockWarn 注释） */
    if (ns.catIdx < 0) return false;
    *catOut = ns.catIdx;
    return true;
}

static void buildNetStations(RcHttpResp *r, const char *query)
{
    long vq = 0, off = 0, sq = -1;
    if (!rcQueryInt(query, "v", &vq))
        vq = -1;
    rcQueryInt(query, "off", &off);
    rcQueryInt(query, "src", &sq); /* v2 批1：缺省 -1=当前源（旧页面零破坏） */
    if (off < 0) off = 0;
    uint8_t src = netradio_get_src();
    if (sq >= 0 && sq < NSRC_N && (uint8_t)sq != src)
        src = (uint8_t)sq;
    int cat;
    if (!netResolveCat(src, (int)vq, &cat))
    {
        respErr(r, 400, "bad_param", "视图类别不可用");
        return;
    }
    int total = netradio_station_count(cat);
    if (off > total) off = total;
    respBegin();
    respApp("{\"ok\":true,\"total\":");
    respAppInt(total);
    respApp(",\"off\":");
    respAppInt(off);
    respApp(",\"stations\":[");
    int end = (int)off + RC_NET_PAGE_N;
    if (end > total) end = total;
    for (int i = (int)off; i < end; i++)
    {
        if (i > (int)off) respApp(",");
        respApp("{\"idx\":");
        respAppInt(i);
        respApp(",\"name\":\"");
        /* 访问器返回 static buf：逐条拷贝组装（互审 P2-10），不存指针 */
        respAppEsc(netradio_station_name(cat, i), s_esc1, RC_ESC1_MAX);
        respApp("\"}");
    }
    respApp("]}");
    respFinish(s_resp, r, 200);
}

/* ===== 收藏列表 ===== */
static void buildFavs(RcHttpResp *r)
{
    int n = favStoreCount();
    if (n > RC_FAV_MAX) n = RC_FAV_MAX;
    respBegin();
    respApp("{\"ok\":true,\"favs\":[");
    for (int i = 0; i < n; i++)
    {
        const FavItem *it = favStoreGet(i);
        if (!it) continue;
        if (i) respApp(",");
        respApp("{\"index\":");
        respAppInt(i);
        if (it->type == 0)
        {
            respApp(",\"type\":\"radio\",\"band\":");
            respAppInt(it->radio.band);
            respApp(",\"khz\":");
            respAppInt((long)it->radio.freqKhz);
        }
        else
        {
            respApp(",\"type\":\"net\",\"src\":");
            respAppInt(it->net.src);
            respApp(",\"catId\":");
            respAppInt((long)it->net.catId);
            respApp(",\"stnId\":");
            respAppInt((long)it->net.stnId);
        }
        respApp(",\"name\":\"");
        respAppEsc(it->name, s_esc1, RC_ESC1_MAX);
        respApp("\"}");
    }
    respApp("]}");
    respFinish(s_resp, r, 200);
}

/* ===== 写限流（apiWriteGuard 同款；返回 false=429） =====
 * 2026-11-17 提速批分级：播放控制类 300ms（连点不报错）/ 其余写 500ms。
 * 分级旗 s_fastWritePath 由 rcHandle 入口按路径置（rcWriteGate 无 req 参数）。 */
static int s_writeDeny = 0;
static uint32_t s_armTryMs = 0; /* 建任务失败退避锚（3s/次，防 200ms 拍刷屏） */
static uint32_t s_armLogMs = 0; /* FAIL 日志节流锚（30s） */
static bool s_fastWritePath = false;

static bool rcWriteGate(void)
{
    uint32_t now = millis();
    uint32_t gap = s_fastWritePath ? RC_WRITE_GAP_FAST_MS : RC_WRITE_GAP_MS;
    if (now - s_lastWriteMs < gap)
    {
        s_writeDeny = 429;
        return false;
    }
    s_lastWriteMs = now;
    s_writeDeny = 0;
    return true;
}

/* 写门拒绝统一响应（2026-11-17 碎片态修复收口：仅保留 429；PSRAM 栈只读方案
 * 经真机 esp_task_stack_is_sane_cache_disabled 断言实锤不可行后整体移除——
 * PSRAM 栈任务存活期任何 flash 写（含第三方链路瞬态写）都会 panic，不可赌） */
static void rcWriteDenyBody(RcHttpResp *r)
{
    (void)s_writeDeny;
    respErr(r, 429, "rate_limited", "too fast");
}

static void respAsync(RcHttpResp *r) /* 202 受理（执行器命令；受理≠完成） */
{
    static const char body[] = "{\"ok\":true,\"async\":true}";
    r->code = 202;
    r->body = body;
    r->bodyLen = sizeof(body) - 1;
    r->noCors = 0;
}

static bool rcEnqueueIntent(const RcIntent &it)
{
    if (!s_intentQ) return false;
    return xQueueSend(s_intentQ, &it, 0) == pdTRUE; /* 零超时（限流后频率低，满=503 由调用方判） */
}

/* 执行器请求期预检（消费期复检在 LVGL 侧；两道同判据，互审 P1-1） */
static bool rcGateBusy(void)
{
    if (ota_busy() || alarm_ring_active()) return true;
    WifiProvSnap snap;
    wifiProvPoll(&snap);
    if (snap.phase != WPROV_IDLE) return true;
    const AppPage *cur = app_ui_current_page();
    if (cur == &bootPage) return true;
    return false;
}

/* ===== 设备入口页（方案 §3.4：浏览器裸 IP 直达的「连上设备」感知）=====
 * 几百字节壳：从 OTA base_url 推导 NAS 站点基址，加载 NAS 上的控制界面本体
 * （rc_app.js）——站点主体在 NAS、设备只出 API 的定案形态不破坏（壳=flash 常量，
 * 零运行期资源）。地址栏直达 → 无 X-RC/无 CORS 需求（顶层导航，静态无害）。
 * app.js 取 location.hostname 当设备 IP（页面源=设备源，天然知道连的是谁）。
 * 壳页组装缓冲 s_bootstrap / RC_BOOTSTRAP_MAX 声明见「响应组装」段（PSRAM 按需）。 */

static void serveBootstrap(RcHttpResp *r)
{
    char nas[OTA_URL_MAX + 1];
    char baseRaw[OTA_URL_MAX + 1];
    if (!s_bootstrap)
    {
        respErr(r, 503, "unavailable", "bootstrap");
        return;
    }
    if (!ota_get_base_url(baseRaw, sizeof(baseRaw)) || !rcNasBase(baseRaw, nas, sizeof(nas)))
    {
        /* OTA base_url 空/非法=站点无处可载 */
        static const char none[] =
            "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
            "<title>MyRadio</title></head><body style=\"background:#141210;color:#e8e2d5;"
            "font:15px system-ui;display:flex;height:100vh;align-items:center;"
            "justify-content:center;margin:0\">设备未配置远程控制站点（OTA 服务器地址为空）</body></html>";
        r->code = 200;
        r->body = none;
        r->bodyLen = sizeof(none) - 1;
        r->noCors = 0;
        r->ctype = "text/html";
        return;
    }
    /* NAS origin 注入（B 方案 P0-C）：页面解析接口 /podapi/parse 的基础地址——
     * 设备壳场景页面源=设备 IP，解析服务在 NAS（与 app.js 同源），必须显式告知。
     * JS 字符串转义防注入（OtaUrl 校验不拦引号，防御性处理 \ " < >） */
    char nasEsc[OTA_URL_MAX * 2 + 8];
    {
        const char *s = nas;
        size_t o = 0;
        nasEsc[0] = 0;
        for (; *s && o + 8 < sizeof(nasEsc); s++)
        {
            unsigned char c = (unsigned char)*s;
            if (c == '\\' || c == '"' || c == '<' || c == '>')
                o += (size_t)snprintf(nasEsc + o, sizeof(nasEsc) - o, "\\u%04X", c);
            else
                nasEsc[o++] = *s;
        }
        nasEsc[o] = 0;
    }
    int n = snprintf(s_bootstrap, RC_BOOTSTRAP_MAX,
                     "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
                     "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
                     "<title>MyRadio</title>"
                     "<style>html,body{height:100vh;margin:0}body{background:#141210;"
                     "color:#e8e2d5;font:15px system-ui,'Microsoft YaHei';display:flex;"
                     "align-items:center;justify-content:center;margin:0}</style></head>"
                     "<body><div id=\"rcroot\">正在连接设备…</div>"
                     "<script>window.RC_HOST_FROM=\"device\";window.RC_NAS_BASE=\"%s\";</script>"
                     /* app.js 引用带固件版本戳：发版即换缓存键，浏览器启发式缓存不会吃旧版
                      * （2026-11-14 实锤：无戳时设备壳页链路上的旧 app.js 强刷前不更新） */
                     "<script src=\"%s/rc/app.js?v=" FW_VERSION_STRING "\" onerror=\"var r=document.getElementById"
                     "('rcroot');r.textContent='控制站点加载失败：请确认 NAS 已部署 /rc/app.js'\"></script>"
                     "</body></html>",
                     nasEsc, nas);
    if (n <= 0 || (size_t)n >= RC_BOOTSTRAP_MAX)
    {
        respErr(r, 503, "unavailable", "bootstrap");
        return;
    }
    r->code = 200;
    r->body = s_bootstrap;
    r->bodyLen = (size_t)n;
    r->noCors = 0;
    r->ctype = "text/html";
}

/* ===== 配置页二期 builders/处理器（docs/远程控制配置页二期方案.md §4）===== */

/* 24 GET /api/rc/netidx：分类索引+版本（编辑器数据源；CAS 基准） */
static void buildNetIdx(RcHttpResp *r)
{
    NetCatEntry cats[CFG_CAT_MAX]; /* 8×56B≈450B 栈上安全 */
    int n = 0;
    ConfigVersion v = {};
    if (!configGetNetIndex(cats, &n, &v))
    {
        respErr(r, 503, "no_catalog", "storage");
        return;
    }
    respBegin();
    respApp("{\"ok\":true,\"epoch\":");
    respAppInt(v.epoch);
    respApp(",\"gen\":");
    respAppInt((long)v.gen);
    respApp(",\"cats\":[");
    for (int i = 0; i < n; i++)
    {
        if (i) respApp(",");
        respApp("{\"id\":");
        respAppInt(cats[i].id);
        respApp(",\"name\":\"");
        respAppEsc(cats[i].name, s_esc1, RC_ESC1_MAX);
        respApp("\",\"count\":");
        respAppInt(cats[i].count);
        respApp("}");
    }
    respApp("]}");
    respFinish(s_resp, r, 200);
}

/* 25 GET /api/rc/netstn?cat=&off=：台页 24 条（出参 PSRAM 5.2KB——rcTask 栈 8192B 放不下，
 * 互审 P0-2b；eof=n<页宽。URL 含引号极端存量会被 esc1=224 截断——新增写入已预检阻断，挂账） */
static void buildNetStnPage(RcHttpResp *r, const char *query)
{
    long cat = 0, off = 0;
    if (!rcQueryInt(query, "cat", &cat) || cat <= 0) { respErr(r, 400, "bad_param", "cat"); return; }
    rcQueryInt(query, "off", &off);
    if (off < 0) off = 0;
    NetStationRec *st = (NetStationRec *)heap_caps_malloc(sizeof(NetStationRec) * RC_NET_PAGE_N,
                                                          MALLOC_CAP_SPIRAM);
    if (!st) { respErr(r, 503, "no_mem", "psram"); return; }
    int n = 0;
    if (!configGetNetStationPage((int)cat, (int)off, st, RC_NET_PAGE_N, &n))
    {
        heap_caps_free(st);
        respErr(r, 404, "cat_not_found", "cat");
        return;
    }
    respBegin();
    respApp("{\"ok\":true,\"off\":");
    respAppInt((int)off);
    respApp(",\"eof\":");
    respApp(n < RC_NET_PAGE_N ? "true" : "false");
    respApp(",\"st\":[");
    for (int i = 0; i < n; i++)
    {
        if (i) respApp(",");
        respApp("{\"id\":");
        respAppInt(st[i].id);
        respApp(",\"name\":\"");
        respAppEsc(st[i].name, s_esc1, RC_ESC1_MAX);
        respApp("\",\"url\":\"");
        respAppEsc(st[i].url, s_esc1, RC_ESC1_MAX);
        respApp("\",\"status\":");
        respAppInt(st[i].status);
        respApp("}");
    }
    respApp("]}");
    respFinish(s_resp, r, 200);
    heap_caps_free(st);
}

/* 26 POST /api/rc/netstn：set(idx=-1=追加)/del/move；不直调 reload——NetRadio 任务
 * tick 版本比对自愈（互审 P1-5），门户显式调用语义不动 */
static void rcNetStnOp(RcHttpResp *r, const char *body)
{
    RcNetStnOp op;
    int pe = rcParseNetStnOp(body, &op);
    if (pe) { respErr(r, pe, "bad_param", "netstn"); return; }
    ConfigVersion base = {(uint16_t)op.epoch, (uint32_t)op.gen};
    ConfigResult rr;
    if (op.act == 0)
    {
        NetStationRec rec = {};
        snprintf(rec.name, sizeof(rec.name), "%s", op.name);
        snprintf(rec.url, sizeof(rec.url), "%s", op.url);
        rec.status = (uint8_t)op.status; /* 解析层已域校验 0..3+缺省 3 */
        rr = configSetNetStation((int)op.cat, (int)op.idx, &rec, base); /* id 由内部覆盖 */
    }
    else if (op.act == 1)
        rr = configDelNetStation((int)op.cat, (int)op.idx, base);
    else
        rr = configMoveNetStation((int)op.cat, (int)op.idx, (int)op.dir, base);
    if (!rr.ok) { respErr(r, rr.code, "cfg", rr.err); return; }
    static const char ok[] = "{\"ok\":true}";
    respFinish(ok, r, 200);
}

/* 27 POST /api/rc/netcat：add/rename/del（del 非空类需 confirm；跟调 rb_sync_forget） */
static void rcNetCatOp(RcHttpResp *r, const char *body)
{
    RcNetCatOp op;
    int pe = rcParseNetCatOp(body, &op);
    if (pe) { respErr(r, pe, "bad_param", "netcat"); return; }
    ConfigVersion base = {(uint16_t)op.epoch, (uint32_t)op.gen};
    ConfigResult rr;
    if (op.act == 0)
        rr = configAddNetCat(op.name, nullptr, base);
    else if (op.act == 1)
        rr = configSetNetCatName((int)op.id, op.name, base);
    else
    {
        rr = configDelNetCat((int)op.id, op.confirm != 0, base);
        if (rr.ok)
            rb_sync_forget((int)op.id); /* 卫生跟调（互审 P1-9 对齐门户） */
    }
    if (!rr.ok) { respErr(r, rr.code, "cfg", rr.err); return; }
    static const char ok[] = "{\"ok\":true}";
    respFinish(ok, r, 200);
}

/* 28 GET /api/rc/fmnames?off=：FM 台名有效表 24 条/页（RC_FM_PAGE_N——原 60 条
 * ~4.8KB 撞播放态 pbuf 饿死窗口，2026-11-15 配置页五项修复互审 P0-1）；
 * 无用户表/空表 → 内置表兜底并标 builtin=true（附录 T 语义，与门户导出同口径）。
 * 出参 PSRAM 6.4KB，互审 P0-2c） */
static void buildFmNames(RcHttpResp *r, const char *query)
{
    long off = 0;
    rcQueryInt(query, "off", &off);
    if (off < 0) off = 0;
    CtxFmName *fm = (CtxFmName *)heap_caps_malloc(sizeof(CtxFmName) * CTX_FM_MAX, MALLOC_CAP_SPIRAM);
    if (!fm) { respErr(r, 503, "no_mem", "psram"); return; }
    int n = 0;
    uint32_t rev = 0;
    bool builtin = false;
    /* 无文件=从未配置 → 内置表兜底（非错误；写侧才需要存储健康，门户同语义） */
    configGetFmNamesEffective(fm, CTX_FM_MAX, &n, &rev, &builtin);
    if (off > n) off = n;
    long end = off + RC_FM_PAGE_N;
    if (end > n) end = n;
    respBegin();
    respApp("{\"ok\":true,\"rev\":");
    respAppInt((long)rev);
    respApp(",\"builtin\":");
    respApp(builtin ? "true" : "false");
    respApp(",\"total\":");
    respAppInt(n);
    respApp(",\"off\":");
    respAppInt((int)off);
    respApp(",\"list\":[");
    for (long i = off; i < end; i++)
    {
        if (i != off) respApp(",");
        respApp("{\"khz\":");
        respAppInt((long)fm[i].freqKhz);
        respApp(",\"name\":\"");
        respAppEsc(fm[i].name, s_esc1, RC_ESC1_MAX);
        respApp("\"}");
    }
    respApp("]}");
    respFinish(s_resp, r, 200);
    heap_caps_free(fm);
}

/* 29 POST /api/rc/fmnamesop：设备端读改写整表（PSRAM 暂存）；add=同频覆盖否则升序插入
 * （ctxFmInsert 语义，radio_fmname_lookup 二分依赖升序——互审 P1-6b）；khz 域=FM 波段
 * 界内（互审 P1-6c）；set=删旧位+按 add 规则回插（改频即重排） */
static void rcFmNameOp(RcHttpResp *r, const char *body)
{
    RcFmNameOp op;
    int pe = rcParseFmNameOp(body, &op);
    if (pe) { respErr(r, pe, "bad_param", "fmname"); return; }
    /* khz 域校验：仅在 khz 实际出现时查（set 仅改名不带 khz——互审 P1-6c） */
    if (op.act != 2 && op.khz > 0)
    {
        bool inFm = false;
        for (int i = 0; i < BAND_COUNT && !inFm; i++)
            if (RADIO_BANDS[i].baseMod == MOD_FM && op.khz >= (long)RADIO_BANDS[i].loKhz &&
                op.khz <= (long)RADIO_BANDS[i].hiKhz)
                inFm = true;
        if (!inFm) { respErr(r, 422, "bad_param", "khz out of fm"); return; }
    }
    CtxFmName *fm = (CtxFmName *)heap_caps_malloc(sizeof(CtxFmName) * CTX_FM_MAX, MALLOC_CAP_SPIRAM);
    if (!fm) { respErr(r, 503, "no_mem", "psram"); return; }
    int n = 0;
    uint32_t rev = 0;
    /* 基线=有效表（内置态先把内置表整体物化为用户表再施加操作——页面索引与设备表
     * 一一对应；docs/远程控制配置页五项修复方案.md §3.3，互审 P1-6） */
    configGetFmNamesEffective(fm, CTX_FM_MAX, &n, &rev, NULL);
    /* add/set 共用：移除位后升序插入（同频覆盖）——命名 fnInsert */
    bool changed = false;
    if (op.act == 0 || (op.act == 1 && op.khz > 0))
    {
        long useIdx = op.idx;
        char keepName[RC_CFG_NAME_MAX + 1];
        if (op.act == 1) /* set 改频：取出旧名（未给新名时沿用） */
        {
            if (useIdx >= n) { heap_caps_free(fm); respErr(r, 404, "cfg", "idx not found"); return; }
            snprintf(keepName, sizeof(keepName), "%s", fm[useIdx].name);
            memmove(fm + useIdx, fm + useIdx + 1, sizeof(CtxFmName) * (size_t)(n - useIdx - 1));
            n--;
        }
        const char *nm = (op.act == 1 && op.name[0]) ? op.name : (op.act == 0 ? op.name : keepName);
        int pos = n;
        for (int i = 0; i < n; i++)
        {
            if (fm[i].freqKhz == (uint32_t)op.khz) { pos = i; break; } /* 同频覆盖位 */
            if (fm[i].freqKhz > (uint32_t)op.khz) { pos = i; break; }  /* 升序插入位 */
        }
        bool overwrite = (pos < n && fm[pos].freqKhz == (uint32_t)op.khz);
        if (!overwrite)
        {
            if (n >= CTX_FM_MAX)
            {
                heap_caps_free(fm);
                respErr(r, 422, "cfg", "fm full(120)");
                return;
            }
            memmove(fm + pos + 1, fm + pos, sizeof(CtxFmName) * (size_t)(n - pos));
            n++;
        }
        fm[pos].freqKhz = (uint32_t)op.khz;
        snprintf(fm[pos].name, sizeof(fm[pos].name), "%s", nm);
        changed = true;
    }
    else if (op.act == 1) /* set 仅改名 */
    {
        if (op.idx >= n) { heap_caps_free(fm); respErr(r, 404, "cfg", "idx not found"); return; }
        snprintf(fm[op.idx].name, sizeof(fm[op.idx].name), "%s", op.name);
        changed = true;
    }
    else /* del */
    {
        if (op.idx >= n) { heap_caps_free(fm); respErr(r, 404, "cfg", "idx not found"); return; }
        memmove(fm + op.idx, fm + op.idx + 1, sizeof(CtxFmName) * (size_t)(n - op.idx - 1));
        n--;
        changed = true;
    }
    if (changed)
    {
        ConfigResult rr = configSetFmNames(fm, n);
        if (!rr.ok)
        {
            heap_caps_free(fm);
            respErr(r, rr.code, "cfg", rr.err);
            return;
        }
        radio_cmd_fm_reload(); /* 命令队列投递（Radio.cpp，rcTask 调用安全） */
    }
    heap_caps_free(fm);
    static const char ok[] = "{\"ok\":true}";
    respFinish(ok, r, 200);
}

/* 30 POST /api/rc/freqalias：当前频率改名/清空（独立别名表；不碰预置槽）。
 * 页面用返回的 session+rev 等 Radio 缓存真正应用后再刷新列表。 */
static void rcFreqAliasSet(RcHttpResp *r, const char *body)
{
    RcFreqAliasReq op;
    int pe = rcParseFreqAlias(body, &op);
    if (pe)
    {
        respErr(r, pe, "bad_param",
                pe == 422 ? "名称或频率不合法（≤48字节，不含引号/反斜杠/换行）"
                          : "请求格式错误");
        return;
    }
    if (op.band < 0 || op.band >= BAND_COUNT ||
        op.khz < (long)RADIO_BANDS[op.band].loKhz ||
        op.khz > (long)RADIO_BANDS[op.band].hiKhz)
    {
        respErr(r, 422, "bad_param", "频率不在当前波段");
        return;
    }
    uint32_t rev = 0;
    bool changed = false;
    ConfigResult rr = configMutateFreqAlias((uint32_t)op.khz, op.name, &rev, &changed);
    if (!rr.ok)
    {
        respErr(r, rr.code == CFG_E_IO ? 503 : rr.code, "cfg", rr.err);
        return;
    }
    radio_freq_alias_request_reload();
    snprintf(s_lastCmd, sizeof(s_lastCmd), "freqalias");
    s_lastErr[0] = '\0';
    respBegin();
    respApp("{\"ok\":true,\"changed\":");
    respApp(changed ? "true" : "false");
    respApp(",\"alias\":");
    respApp(op.name[0] ? "true" : "false");
    respApp(",\"rev\":");
    respAppInt((long)rev);
    respApp(",\"session\":");
    respAppInt((long)configFreqAliasSession());
    respApp("}");
    respFinish(s_resp, r, 200);
}

/* 31 POST /api/rc/freqalias/clear：二次确认后清空全部别名（地区切换后释放满表）。 */
static void rcFreqAliasClear(RcHttpResp *r, const char *body)
{
    long confirm = 0;
    if (!rcJsonInt(body, "confirm", &confirm) || confirm != 1)
    {
        respErr(r, 422, "bad_param", "confirm required");
        return;
    }
    uint32_t rev = 0;
    ConfigResult rr = configClearFreqAliases(&rev);
    if (!rr.ok)
    {
        respErr(r, rr.code == CFG_E_IO ? 503 : rr.code, "cfg", rr.err);
        return;
    }
    radio_freq_alias_request_reload();
    snprintf(s_lastCmd, sizeof(s_lastCmd), "freqalias-clear");
    s_lastErr[0] = '\0';
    respBegin();
    respApp("{\"ok\":true,\"cleared\":true,\"rev\":");
    respAppInt((long)rev);
    respApp(",\"session\":");
    respAppInt((long)configFreqAliasSession());
    respApp("}");
    respFinish(s_resp, r, 200);
}

/* 30 GET /api/rc/webdav：永不回 pwd，只回 pwdSet（互审 P0-3——RC API 无鉴权） */
static void rcWdavGet(RcHttpResp *r)
{
    char url[WDAV_CFG_URL_CAP], user[WDAV_CFG_USER_CAP], dir[WDAV_CFG_DIR_CAP];
    bool pwdSet = false, has = false;
    webdavui_cfg_get(url, sizeof(url), user, sizeof(user), dir, sizeof(dir), &pwdSet, &has);
    respBegin();
    respApp("{\"ok\":true,\"has\":");
    respApp(has ? "true" : "false");
    respApp(",\"pwdSet\":");
    respApp(pwdSet ? "true" : "false");
    respApp(",\"url\":\"");
    respAppEsc(url, s_esc1, RC_ESC1_MAX);
    respApp("\",\"user\":\"");
    respAppEsc(user, s_esc1, RC_ESC1_MAX);
    respApp("\",\"dir\":\"");
    respAppEsc(dir, s_esc1, RC_ESC1_MAX);
    respApp("\"}");
    respFinish(s_resp, r, 200);
}

/* 31 POST /api/rc/webdav：门户七条契约（缺字段不动键/url 清空需 confirm/pwd 三态/
 * 永不回 pwd）；pwd 缺失→wd_cfg_clean 传 NULL→webdavui_cfg_set NULL=内部保留原密码
 * （互审 P1-4a，不摸 Preferences）；有新凭据跟调 netradio_ext_set_auth */
static void rcWdavSet(RcHttpResp *r, const char *body)
{
    const bool hasUrl = rcJsonHasStr(body, "url");
    const bool hasUser = rcJsonHasStr(body, "user");
    const bool hasPwd = rcJsonHasStr(body, "pwd");
    const bool hasDir = rcJsonHasStr(body, "dir");
    long clrL = 0, cfL = 0;
    rcJsonInt(body, "clrPwd", &clrL);
    rcJsonInt(body, "confirm", &cfL);
    const bool clrPwd = clrL != 0;
    if (!hasUrl && !hasUser && !hasPwd && !hasDir && !clrPwd)
    {
        respErr(r, 400, "no_field", "webdav");
        return;
    }
    char curUrl[WDAV_CFG_URL_CAP], curUser[WDAV_CFG_USER_CAP], curDir[WDAV_CFG_DIR_CAP];
    bool curPwdSet = false, curHas = false;
    webdavui_cfg_get(curUrl, sizeof(curUrl), curUser, sizeof(curUser),
                     curDir, sizeof(curDir), &curPwdSet, &curHas);
    char newUrl[WDAV_CFG_URL_CAP], newUser[WDAV_CFG_USER_CAP], newDir[WDAV_CFG_DIR_CAP];
    if (hasUrl) rcJsonStr(body, "url", newUrl, sizeof(newUrl));
    else snprintf(newUrl, sizeof(newUrl), "%s", curUrl);
    if (hasUser) rcJsonStr(body, "user", newUser, sizeof(newUser));
    else snprintf(newUser, sizeof(newUser), "%s", curUser);
    if (hasDir) rcJsonStr(body, "dir", newDir, sizeof(newDir));
    else snprintf(newDir, sizeof(newDir), "%s", curDir);
    /* 契约⑤：url 清空且曾配置 → 需 confirm（执行=四字段全清，wd_cfg_clean 语义） */
    if (hasUrl && newUrl[0] == 0 && curHas && !cfL)
    {
        respErr(r, 422, "cfg", "clear needs confirm");
        return;
    }
    /* 契约⑦：pwd 空串且无 clrPwd 且非 url 清空 → 422（语义二义拒收） */
    char finalPwd[WDAV_CFG_PWD_CAP];
    finalPwd[0] = 0;
    if (hasPwd)
    {
        rcJsonStr(body, "pwd", finalPwd, sizeof(finalPwd));
        if (finalPwd[0] == 0 && !clrPwd && !(hasUrl && newUrl[0] == 0))
        {
            respErr(r, 422, "cfg", "pwd empty");
            return;
        }
    }
    /* wd_cfg_clean：缺 pwd 传 NULL（不触发 PWD_EMPTY）；出参强制真缓冲（N-7） */
    WdCfgOut out;
    int wd = wd_cfg_clean(newUrl, newUser, (hasPwd || clrPwd) ? finalPwd : NULL,
                          newDir, clrPwd, &out);
    if (wd != WDCFG_OK) { respErr(r, 422, "cfg", "wd fields invalid"); return; }
    const char *pwdArg = (hasPwd || clrPwd) ? out.pwd : NULL; /* NULL=webdavui 内部保留 */
    webdavui_cfg_set(out.url, out.user, pwdArg, out.dir);
    if (pwdArg)
        netradio_ext_set_auth(out.user, out.pwd); /* 对齐门户（起播自设兜底仍在） */
    static const char ok[] = "{\"ok\":true}";
    respFinish(ok, r, 200);
}

/* 33 POST /api/rc/netreseed：恢复出厂目录（页面双确认；跟调 rb_sync_forget_all） */
static void rcNetReseedOp(RcHttpResp *r)
{
    ConfigResult rr = configNetReseed();
    if (!rr.ok) { respErr(r, rr.code, "cfg", rr.err); return; }
    rb_sync_forget_all();
    static const char ok[] = "{\"ok\":true}";
    respFinish(ok, r, 200);
}

/* ===== 大文本分块协议（docs/远程控制配置页IA重构方案.md §5；订阅/播客本地副本编辑）===== */
/* base64 编解码（标准字母表；自写 12 行，不依赖 vendor——Audio::b64 有容量预检坑前科） */
static const char RC_B64T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static size_t rcB64Encode(const uint8_t *in, size_t n, char *out, size_t cap)
{
    size_t o = 0;
    for (size_t i = 0; i < n && o + 5 < cap; i += 3)
    {
        uint32_t v = (uint32_t)in[i] << 16;
        int pad = 0;
        if (i + 1 < n) { v |= (uint32_t)in[i + 1] << 8; } else pad = 1;
        if (i + 2 < n) { v |= (uint32_t)in[i + 2]; } else pad = 2;
        out[o++] = RC_B64T[(v >> 18) & 63];
        out[o++] = RC_B64T[(v >> 12) & 63];
        out[o++] = pad >= 1 ? '=' : RC_B64T[(v >> 6) & 63];
        out[o++] = pad >= 2 ? '=' : RC_B64T[v & 63];
    }
    out[o] = 0;
    return o;
}

static size_t rcB64Decode(const char *in, size_t n, uint8_t *out, size_t cap)
{
    static int8_t rev[256];
    static bool init = false;
    if (!init)
    {
        memset(rev, -1, sizeof(rev));
        for (int i = 0; RC_B64T[i]; i++) rev[(uint8_t)RC_B64T[i]] = (int8_t)i;
        init = true;
    }
    size_t o = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < n && o < cap; i++)
    {
        int8_t v = rev[(uint8_t)in[i]];
        if (v < 0 || in[i] == '=') break;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8)
        {
            bits -= 8;
            out[o++] = (uint8_t)((acc >> bits) & 0xFF);
        }
    }
    return o;
}

/* 大文本上传会话（单飞；kind=0 电台 / 1 播客 / 2 FM 台名纯文本 / 3 预置全量 /
 * 4 预解析清单（2.26.49 B 方案：网站解析产出 → /pod/prepared.txt → mode 2 导入）） */
static uint32_t s_txtSid = 0;
static uint8_t s_txtKind = 0;
static int s_txtSeq = 0;
static size_t s_txtBytes = 0;
static bool s_txtActive = false;
static uint32_t s_txtChunkMs = 0;

static const char *rcTxtPath(uint8_t kind, bool tmp)
{
    if (kind == 0) return tmp ? RADIO_SUB_LOCAL_TMP : RADIO_SUB_LOCAL_PATH;
    if (kind == 1) return tmp ? "/pod/.subs.tmp" : PODSUB_LOCAL_PATH;
    if (kind == 2) return tmp ? "/radio/.fmnames.tmp" : "/radio/fmnames.txt";
    if (kind == 3) return tmp ? "/radio/.presets.tmp" : "/radio/presets.txt";
    return tmp ? "/pod/.prepared.tmp" : PODSUB_PREPARED_PATH;
}
static size_t rcTxtMaxBytes(uint8_t kind)
{
    if (kind == 0) return RADIO_SUB_TXT_MAX;
    if (kind == 2) return 16384; /* 120 条 × ~50B 上限 16KB（configTxtImport FM 段同门） */
    if (kind == 3) return 73728; /* 预置全量上限 19 波段 × 60 槽 × ~40B≈45KB + 头/空行/CRLF 余量（条数才是真语义门 1140） */
    if (kind == 4) return PODSUB_PREPARED_MAX; /* B 方案：512KB 字节门（用户拍板） */
    return (size_t)PODSUB_LOCAL_MAX;
}

/* GET /api/rc/txt/export?kind=&off=：分块读正式文件（≤RC_TXT_EXPORT_MAX/块；base64 下发）
 * 缓冲=rcAllocCtlBufs PSRAM 按需分配（2026-11-15 内存排查：原 BSS 常驻 4.6KB
 * 即使 RC 关闭也占内部 RAM；export 只做 LittleFS 读（cache 映射，无 flash 写窗口）
 * ——与 s_resp 同批安全。声明在 ctl 缓冲区，此处仅使用。 */
static void rcTxtExport(RcHttpResp *r, const char *query)
{
    if (!s_expBuf || !s_expB64)
    { /* 分配器未跑（task 停止边界）——503 而非空指针 */
        respErr(r, 503, "unavailable", "bufs");
        return;
    }
    long kind = 0, off = 0;
    rcQueryInt(query, "kind", &kind);
    rcQueryInt(query, "off", &off);
    if (kind != 0 && kind != 1) { respErr(r, 400, "bad_param", "kind"); return; }
    if (off < 0) off = 0;
    const char *path = rcTxtPath((uint8_t)kind, false);
    size_t total = 0;
    size_t got = 0;
    File f = LittleFS.open(path, "r");
    if (f)
    {
        total = f.size();
        if (off < (long)total)
        {
            f.seek((uint32_t)off);
            size_t want = (size_t)(total - off);
            if (want > RC_TXT_EXPORT_MAX) want = RC_TXT_EXPORT_MAX;
            got = f.read(s_expBuf, want);
        }
        f.close();
    }
    size_t bn = rcB64Encode(s_expBuf, got, s_expB64, RC_TXT_EXPORT_MAX * 2);
    respBegin();
    respApp("{\"ok\":true,\"total\":");
    respAppInt((long)total);
    respApp(",\"off\":");
    respAppInt(off);
    respApp(",\"eof\":");
    respApp((off + (long)got >= (long)total) ? "true" : "false");
    respApp(",\"b64\":\"");
    respApp(s_expB64);
    respApp("\"}");
    respFinish(s_resp, r, 200);
}

/* POST /api/rc/txt/{begin|chunk|commit|mode|snap}（sub=子动作；body=JSON 体） */
static void rcTxtHandle(const char *sub, const char *body, RcHttpResp *r)
{
    /* dataBuf 容量=b64 上限（1400B b64 + 余量）——**必须 ≥ b64 实长+1**：
     * rcJsonStr 按 cap 截断，容量不足=静默截短 b64→解码丢尾（真机 e2e 实锤
     * 300B 块只收 293B=391//4*3，正是 392B cap 截断 400B b64 的数学指纹） */
    /* 上传中转缓冲（2.26.49 扩容后 ~3.4KB BSS 内部 RAM：kind=4 单块 1050B 原文
     * →1400B b64+解码 1440B；chunk 路径把 decBuf 传进 LittleFS 写
     * （open("w"/"a")+write），flash 写窗口会短暂关闭 PSRAM cache——保持
     * BSS 内部 RAM 不迁 PSRAM（2026-11-15 内存排查定案口径不变）。 */
    static char dataBuf[RC_TXT_CHUNK_MAX * 4 / 3 + 16];
    static uint8_t decBuf[RC_TXT_CHUNK_MAX];

    if (strcmp(sub, "begin") == 0)
    {
        /* begin 走 rcWriteGate（rcHandle 分发层统一限流）；chunk 独立 50ms 节流；
         * mode/snap/commit 各自独立分支在后（互审轮 2 后修正：原版四分支共用
         * begin 体=commit/mode/snap 全部被 begin 逻辑吞掉——真机 e2e 实锤） */
        long kind = 0;
        if (!rcJsonInt(body, "kind", &kind) || kind < 0 || kind > 4) /* 2.26.49：+kind=4 */
        {
            respErr(r, 400, "bad_param", "kind");
            return;
        }
        /* kind=4 空间粗预检（方案 §5.1 P0-B）：文件 512KB + slot 最坏 1MB 余量；
         * 精确按需预检在 importPrepared 两遍法（此处只做上传前就拒） */
        uint32_t freeB = (uint32_t)(LittleFS.totalBytes() - LittleFS.usedBytes());
        if ((uint64_t)freeB < (uint64_t)rcTxtFreeMin((uint8_t)kind, PODSUB_PREPARED_MAX))
        {
            respErr(r, 507, "storage", "LittleFS 空间不足");
            return;
        }
        LittleFS.mkdir((kind == 1 || kind == 4) ? "/pod" : RADIO_SUB_LOCAL_DIR);
        LittleFS.remove(rcTxtPath((uint8_t)kind, true)); /* 新会话覆盖旧临时 */
        /* 先建空临时文件：空文本（0 条）提交也要有文件可读（FM 台名表清空=恢复内置表） */
        {
            File ef = LittleFS.open(rcTxtPath((uint8_t)kind, true), "w");
            if (ef) ef.close();
        }
        s_txtSid = (millis() | 1) ^ (uint32_t)kind;
        s_txtKind = (uint8_t)kind;
        s_txtSeq = 0;
        s_txtBytes = 0;
        s_txtActive = true;
        /* CAS 锚：正式文件当前大小（0=无）——commit 带回不符 409（互审 P1-9 轻量 CAS） */
        size_t sz = 0;
        if (LittleFS.exists(rcTxtPath((uint8_t)kind, false)))
        {
            File f = LittleFS.open(rcTxtPath((uint8_t)kind, false), "r");
            if (f) { sz = f.size(); f.close(); }
        }
        respBegin();
        respApp("{\"ok\":true,\"sid\":");
        respAppInt((long)s_txtSid);
        respApp(",\"size\":");
        respAppInt((long)sz);
        respApp("}");
        respFinish(s_resp, r, 200);
        return;
    }

    if (strcmp(sub, "chunk") == 0)
    {
        /* 独立 50ms 节流（互审 P1-4：协议化传输豁免 500ms 全局写门——
         * 否则 155KB≈520 块×500ms≈4 分钟不可用） */
        uint32_t now = millis();
        if (s_txtChunkMs && now - s_txtChunkMs < RC_TXT_CHUNK_GAP_MS)
        {
            respErr(r, 429, "rate_limited", "chunk");
            return;
        }
        s_txtChunkMs = now;
        long sid = 0, seq = 0;
        if (!rcJsonInt(body, "sid", &sid) || !rcJsonInt(body, "seq", &seq) ||
            !rcJsonStr(body, "data", dataBuf, sizeof(dataBuf)))
        {
            respErr(r, 400, "bad_param", "chunk");
            return;
        }
        if (!s_txtActive || (uint32_t)sid != s_txtSid)
        {
            respErr(r, 409, "no_session", "begin first");
            return;
        }
        if ((int)seq != s_txtSeq)
        {
            s_txtActive = false; /* 乱序/重复：终止会话（页面重 begin，互审 P1-1） */
            respErr(r, 409, "seq_mismatch", "chunk");
            return;
        }
        uint8_t *dec = decBuf; /* 2.26.49 扩容后 1440B 走静态 BSS（rctl 8K 栈放不下
                                * 栈数组——canary 前科；decBuf 原本就是死的静态位，
                                * 就地启用并删局部 dec[384]） */
        size_t dn = rcB64Decode(dataBuf, strlen(dataBuf), dec, sizeof(decBuf));
        if (dn == 0 || s_txtBytes + dn > rcTxtMaxBytes(s_txtKind))
        {
            s_txtActive = false; /* 超累计上限（互审 P1-7）：终止并拒收 */
            respErr(r, 413, "txt_limit", "chunk");
            return;
        }
        File f = LittleFS.open(rcTxtPath(s_txtKind, true), seq == 0 ? "w" : "a");
        if (!f)
        {
            s_txtActive = false;
            respErr(r, 500, "fs", "append");
            return;
        }
        /* 2.26.49 写失败校验（方案 P0-B）：LittleFS 满/坏块写半截=脏临时文件，
         * 必须回 507 终止会话并清临时（commit 靠 exists(tmp) 门兜不住半截文件） */
        size_t wr = f.write(dec, dn);
        f.close();
        if (wr != dn)
        {
            LittleFS.remove(rcTxtPath(s_txtKind, true));
            s_txtActive = false;
            respErr(r, 507, "storage", "LittleFS 写失败");
            return;
        }
        s_txtBytes += dn;
        s_txtSeq++;
        respBegin();
        respApp("{\"ok\":true,\"recv\":");
        respAppInt(s_txtSeq);
        respApp("}");
        respFinish(s_resp, r, 200);
        return;
    }

    if (strcmp(sub, "mode") == 0)
    {
        /* 模式切换（IA 重排 §4.3；2.26.49 B 方案 +prep）：{"kind":0|1,
         * "mode":"url"|"local"|"prep"}——显式模式位优先于 s_url 隐式判定（互审 P1-2） */
        long kind = 0;
        char mode[8];
        if (!rcJsonInt(body, "kind", &kind) || (kind != 0 && kind != 1) ||
            !rcJsonStr(body, "mode", mode, sizeof(mode)))
        {
            respErr(r, 400, "bad_param", "mode");
            return;
        }
        if (strcmp(mode, "local") == 0)
        {
            if (kind == 0)
            {
                if (!LittleFS.exists(RADIO_SUB_LOCAL_PATH))
                {
                    respErr(r, 422, "no_local", "存为本地副本后再切换");
                    return;
                }
                radioSubSetMode(RADIO_SUB_MODE_LOCAL);
            }
            else
            {
                if (!LittleFS.exists(PODSUB_LOCAL_PATH))
                {
                    respErr(r, 422, "no_local", "存为本地副本后再切换");
                    return;
                }
                podsub_set_mode(1);
            }
        }
        else if (strcmp(mode, "url") == 0)
        {
            if (kind == 0)
            {
                radioSubSetMode(RADIO_SUB_MODE_URL);
            }
            else
            {
                /* B 方案 §4.5 mode 2 退出：切回 url 并触发刷新——旧 slot 保留但
                 * 下次刷新（mode 0 RSS）会覆盖；不触发则再次进 prep 不会导入 */
                bool wasPrep = podsub_get_mode() == 2;
                podsub_set_mode(0);
                if (wasPrep)
                    podsub_request_refresh();
            }
        }
        else if (strcmp(mode, "prep") == 0)
        {
            /* B 方案 §5.3：kind=1 + "prep" → mode 2 + 立即导入（prepared.txt
             * 缺失显式 422——页面按钮只在已下发过时出现，防御直调） */
            if (kind != 1)
            {
                respErr(r, 400, "bad_param", "prep pod only");
                return;
            }
            if (!LittleFS.exists(PODSUB_PREPARED_PATH))
            {
                respErr(r, 422, "no_prepared", "尚未下发预解析清单");
                return;
            }
            podsub_set_mode(2);
            podsub_request_refresh();
        }
        else
        {
            respErr(r, 400, "bad_param", "mode");
            return;
        }
        static const char okm[] = "{\"ok\":true}";
        respFinish(okm, r, 200);
        return;
    }

    if (strcmp(sub, "snap") == 0)
    {
        /* 存为本地副本（IA 重排 §4.2 D1/D2）：设备端内部 URL 拉取落盘+切 local（异步） */
        long kind = 0;
        if (!rcJsonInt(body, "kind", &kind) || (kind != 0 && kind != 1))
        {
            respErr(r, 400, "bad_param", "kind");
            return;
        }
        if (kind == 0)
        {
            char u[RADIO_SUB_URL_MAX + 1];
            if (!radioSubGetUrl(u, sizeof(u))) { respErr(r, 422, "no_url", "先配置订阅地址"); return; }
            radioSubSaveUrlToLocal();
        }
        else
        {
            char u[PODSUB_URL_MAX + 1];
            if (!podsub_get_url(u, sizeof(u))) { respErr(r, 422, "no_url", "先配置订阅地址"); return; }
            podsub_save_url_local();
        }
        static const char oks[] = "{\"ok\":true,\"async\":true}";
        respFinish(oks, r, 200);
        return;
    }

    if (strcmp(sub, "commit") == 0)
    {
        long sid = 0;
        if (!rcJsonInt(body, "sid", &sid) || !s_txtActive || (uint32_t)sid != s_txtSid)
        {
            respErr(r, 409, "no_session", "commit");
            return;
        }
        s_txtActive = false;
        const char *tmp = rcTxtPath(s_txtKind, true);
        const char *dst = rcTxtPath(s_txtKind, false);
        if (!LittleFS.exists(tmp))
        {
            respErr(r, 409, "no_tmp", "commit");
            return;
        }
        if (s_txtKind == 3)
        {
            /* 节目清单纯文本（2026-11-15 用户定案）：全量替换语义——文本是预置表
             * 全集，出现的波段按文本写入，未出现的波段清空；空文本=全部清空。
             * 两阶段（互审 P1-1）：先零写入预检（归段/条数），再逐波段写；
             * CFG_E_CONFLICT 重读 rev 重试一次（全量替换=last-writer-wins）；
             * 其余失败即停并回执已写波段。收尾 radio_cmd_preset_reload_all()
             * 单命令全波段 forceAdopt（逐波段 19 连发撞 8 深队列，互审 P0-1）。 */
            File f = LittleFS.open(tmp, "r");
            if (!f)
            {
                respErr(r, 500, "fs", "open");
                return;
            }
            size_t len = f.size();
            if (len > rcTxtMaxBytes(3))
            {
                f.close();
                LittleFS.remove(tmp);
                respErr(r, 413, "too_large", "presets");
                return;
            }
            char *txt = (char *)heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM);
            RcPstEntry *ent = (RcPstEntry *)heap_caps_malloc(
                sizeof(RcPstEntry) * (CFG_BAND_MAX * CFG_SLOTS), MALLOC_CAP_SPIRAM);
            RadioPresetSlot *slots = (RadioPresetSlot *)heap_caps_malloc(
                sizeof(RadioPresetSlot) * CFG_SLOTS, MALLOC_CAP_SPIRAM);
            if (!txt || !ent || !slots)
            {
                if (txt) heap_caps_free(txt);
                if (ent) heap_caps_free(ent);
                if (slots) heap_caps_free(slots);
                f.close();
                LittleFS.remove(tmp);
                respErr(r, 503, "no_mem", "psram");
                return;
            }
            size_t got = f.read((uint8_t *)txt, len);
            txt[got] = 0;
            f.close();
            int n = 0, errLine = 0;
            char perr[64] = {0};
            int pr = rcPresetsParse(txt, ent, CFG_BAND_MAX * CFG_SLOTS, &n, &errLine, perr, sizeof(perr));
            heap_caps_free(txt);
            LittleFS.remove(tmp);
            if (pr)
            {
                heap_caps_free(ent);
                heap_caps_free(slots);
                char em[96];
                snprintf(em, sizeof(em), "第%d行：%s", errLine, perr);
                respErr(r, 422, "parse", em);
                return;
            }
            /* 归段表：运行态 RADIO_BANDS 前 CFG_BAND_MAX 项（与页面 fm/bands 同源同序） */
            uint32_t lo[CFG_BAND_MAX], hi[CFG_BAND_MAX];
            for (int b = 0; b < CFG_BAND_MAX; b++)
            {
                lo[b] = (uint32_t)RADIO_BANDS[b].loKhz;
                hi[b] = (uint32_t)RADIO_BANDS[b].hiKhz;
            }
            /* 阶段一零写入预检：归段命中 + 每波段 ≤CFG_SLOTS */
            int bandCnt[CFG_BAND_MAX] = {0};
            for (int i = 0; i < n; i++)
            {
                int b = rcPresetsAssignBand(ent[i].khz, lo, hi, CFG_BAND_MAX);
                if (b < 0)
                {
                    heap_caps_free(ent);
                    heap_caps_free(slots);
                    char em[96];
                    snprintf(em, sizeof(em), "第%u行：%lu kHz 不在任何波段",
                             (unsigned)ent[i].line, (unsigned long)ent[i].khz);
                    respErr(r, 422, "parse", em);
                    return;
                }
                if (++bandCnt[b] > CFG_SLOTS)
                {
                    heap_caps_free(ent);
                    heap_caps_free(slots);
                    char em[96];
                    snprintf(em, sizeof(em), "%s 波段超 %d 台上限（%d 台）",
                             RADIO_BANDS[b].name, CFG_SLOTS, bandCnt[b]);
                    respErr(r, 422, "parse", em);
                    return;
                }
            }
            /* 阶段二逐波段写（全量替换：无条目波段=清空）；CONFLICT 重读 rev 重试一次 */
            /* 阶段二逐波段写（全量替换：无条目波段=清空）；CONFLICT 重读 rev 重试一次
             * （全量替换=last-writer-wins，覆盖设备端并发存台属语义内行为）；
             * 收尾单条 radio_cmd_preset_reload_all()——逐波段 19 连发撞 8 深队列
             * 静默丢弃并被 savePend 补做回写污染（互审 P0-1） */
            RadioPresetSlot *cur = (RadioPresetSlot *)heap_caps_malloc(
                sizeof(RadioPresetSlot) * CFG_SLOTS, MALLOC_CAP_SPIRAM);
            if (!cur)
            {
                heap_caps_free(ent);
                heap_caps_free(slots);
                respErr(r, 503, "no_mem", "psram");
                return;
            }
            char written[80] = {0};
            int writtenN = 0;
            for (int b = 0; b < CFG_BAND_MAX; b++)
            {
                memset(slots, 0, sizeof(RadioPresetSlot) * CFG_SLOTS);
                int si = 0;
                for (int i = 0; i < n; i++)
                {
                    if (rcPresetsAssignBand(ent[i].khz, lo, hi, CFG_BAND_MAX) == b)
                    {
                        slots[si].freqKhz = ent[i].khz;
                        snprintf(slots[si].name, sizeof(slots[si].name), "%s", ent[i].name);
                        si++;
                    }
                }
                ConfigResult rr;
                uint32_t rev = 0;
                for (int attempt = 0; attempt < 2; attempt++)
                {
                    bool ex = false, brk = false;
                    configGetRadioBandEx((uint8_t)b, cur, &rev, &ex, &brk); /* 独立读缓冲取 rev（exists/broken 必须非空，否则直接 false 不填 rev） */
                    rr = configSetRadioBand((uint8_t)b, slots, rev);
                    if (rr.ok || rr.code != CFG_E_CONFLICT)
                        break;
                }
                if (!rr.ok)
                {
                    heap_caps_free(cur);
                    heap_caps_free(ent);
                    heap_caps_free(slots);
                    char em[96];
                    snprintf(em, sizeof(em), "%s 波段写入失败：%s（已写 %s）",
                             RADIO_BANDS[b].name, rr.err, writtenN ? written : "none");
                    respErr(r, rr.code, "cfg", em);
                    return;
                }
                char num[8];
                snprintf(num, sizeof(num), "%s%d", writtenN ? "," : "", b);
                strcat(written, num);
                writtenN++;
            }
            heap_caps_free(cur);
            heap_caps_free(ent);
            heap_caps_free(slots);
            radio_cmd_preset_reload_all();
            respBegin();
            respApp("{\"ok\":true,\"n\":");
            respAppInt(n);
            respApp("}");
            respFinish(s_resp, r, 200);
            return;
        }
        if (s_txtKind == 2)
        {
            /* FM 台名纯文本（2026-11-15 用户定案）：读临时文件→纯逻辑解析→
             * 整表 configSetFmNames（0 条=清空用户表→读侧回落内置表）→
             * radio_cmd_fm_reload。解析器在 RcCmdLogic.h（native 可测），
             * 缓冲全 PSRAM（120×56B ≈6.7KB，rctl 8K 栈禁栈数组）。 */
            File f = LittleFS.open(tmp, "r");
            if (!f)
            {
                respErr(r, 500, "fs", "open");
                return;
            }
            size_t len = f.size();
            if (len > 16384)
            {
                f.close();
                LittleFS.remove(tmp);
                respErr(r, 413, "too_large", "fmnames");
                return;
            }
            char *txt = (char *)heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM);
            RcFmNameEntry *ent = (RcFmNameEntry *)heap_caps_malloc(
                sizeof(RcFmNameEntry) * CTX_FM_MAX, MALLOC_CAP_SPIRAM);
            CtxFmName *fm = (CtxFmName *)heap_caps_malloc(
                sizeof(CtxFmName) * CTX_FM_MAX, MALLOC_CAP_SPIRAM);
            if (!txt || !ent || !fm)
            {
                if (txt) heap_caps_free(txt);
                if (ent) heap_caps_free(ent);
                if (fm) heap_caps_free(fm);
                f.close();
                LittleFS.remove(tmp);
                respErr(r, 503, "no_mem", "psram");
                return;
            }
            size_t got = f.read((uint8_t *)txt, len);
            txt[got] = 0;
            f.close();
            int n = 0, errLine = 0;
            char perr[64] = {0};
            int pr = rcFmNamesParse(txt, ent, CTX_FM_MAX, &n, &errLine, perr, sizeof(perr));
            heap_caps_free(txt);
            LittleFS.remove(tmp);
            if (pr)
            {
                heap_caps_free(ent);
                heap_caps_free(fm);
                char em[96];
                snprintf(em, sizeof(em), "第%d行：%s", errLine, perr);
                respErr(r, 422, "parse", em);
                return;
            }
            /* 频率域只做正数/上限（解析器已校验）；不再限制 FM 波段——台名表在
             * 设备显示链（RadioUI/FavUI）按频率全局查，AM/SW 条目同样可用
             * （用户定案格式示例 `5000,授时台` 即 kHz 无单位）。 */
            for (int i = 0; i < n; i++)
            {
                fm[i].freqKhz = ent[i].khz;
                snprintf(fm[i].name, sizeof(fm[i].name), "%s", ent[i].name);
            }
            heap_caps_free(ent);
            ConfigResult rr = configSetFmNames(fm, n);
            heap_caps_free(fm);
            if (!rr.ok)
            {
                respErr(r, rr.code, "cfg", rr.err);
                return;
            }
            radio_cmd_fm_reload();
            respBegin();
            respApp("{\"ok\":true,\"n\":");
            respAppInt(n);
            respApp("}");
            respFinish(s_resp, r, 200);
            return;
        }
        if (s_txtKind == 4)
        {
            /* 预解析清单（B 方案 §5.1）：协议代头校验（拒任意文本误导入）→
             * bak 式替换 → set_mode(2)+request_refresh（导入在 netSvc 任务跑，
             * 结果经 podsub_info.msg 回显——上传回执只代表接收成功） */
            {
                char head[24] = {0};
                File hf = LittleFS.open(tmp, "r");
                if (!hf)
                {
                    respErr(r, 500, "fs", "open");
                    return;
                }
                size_t hn = hf.read((uint8_t *)head, sizeof(head) - 1);
                hf.close();
                if (!rcPreparedMagicOk(head, hn))
                {
                    LittleFS.remove(tmp);
                    respErr(r, 422, "format", "须为 #PODPREP 1 协议清单");
                    return;
                }
            }
            if (LittleFS.exists(PODSUB_PREPARED_PATH))
            {
                LittleFS.remove("/pod/prepared.bak");
                LittleFS.rename(PODSUB_PREPARED_PATH, "/pod/prepared.bak");
            }
            if (!LittleFS.rename(tmp, PODSUB_PREPARED_PATH))
            {
                respErr(r, 500, "fs", "rename");
                return;
            }
            podsub_set_mode(2);
            podsub_request_refresh();
        }
        else if (s_txtKind == 0)
        {
            /* 电台：rename 正式→radioSubRequestImportLocal() 置标志——
             * 导入链在竞技场下拍跑（互审 P0-2：configTxtImport 试解析不可在
             * rctl 8K 栈内联，main.cpp:1650 canary 前科），失败经
             * radioSubInfo.msg 回显（configTxtImport 事务失败旧目录保留） */
            LittleFS.remove(dst);
            if (!LittleFS.rename(tmp, dst))
            {
                respErr(r, 500, "fs", "rename");
                return;
            }
            radioSubSetMode(RADIO_SUB_MODE_LOCAL);
            radioSubRequestImportLocal();
        }
        else
        {
            /* 播客：bak 式替换（互审 P1-4：对齐 ConfigStore 先例，回避 remove 窗口）
             * →podsub_set_mode(local)+request_refresh 联动（互审 P1-5） */
            if (LittleFS.exists(PODSUB_LOCAL_PATH))
            {
                LittleFS.remove("/pod/subs.bak");
                LittleFS.rename(PODSUB_LOCAL_PATH, "/pod/subs.bak");
            }
            if (!LittleFS.rename(tmp, PODSUB_LOCAL_PATH))
            {
                respErr(r, 500, "fs", "rename");
                return;
            }
            podsub_set_mode(1);
            podsub_request_refresh();
        }
        static const char ok[] = "{\"ok\":true}";
        respFinish(ok, r, 200);
        return;
    }

    respErr(r, 404, "no_route", "txt");
}

/* ===== WebDAV 页签（docs/远程控制WebDAV页签方案.md §5/§6.4；2026-11-14）===== */


/* 32 GET /api/rc/wd/ls?off=N：浏览态快照+条目分页（24 条/页；组装写前余量守卫——
 * respApp 超限静默丢段=残破 JSON，互审 P0-1） */
static void buildWdLs(RcHttpResp *r, const char *query)
{
    long off = 0;
    rcQueryInt(query, "off", &off);
    if (off < 0) off = 0;
    if (!webdavui_cfg_ready())
    {
        respBegin();
        respApp("{\"ok\":true,\"cfg\":false}");
        respFinish(s_resp, r, 200);
        return;
    }
    WdRcSnap ws;
    webdavui_rc_snapshot(&ws);
    respBegin();
    respApp("{\"ok\":true,\"cfg\":true,\"gen\":");
    respAppInt((long)ws.gen);
    respApp(",\"busy\":");
    respApp(ws.busy ? "true" : "false");
    respApp(",\"fail\":");
    respAppInt(ws.failRc);
    respApp(",\"dirName\":\"");
    respAppEsc(ws.dirName, s_escWd, RC_ESC_WD_MAX);
    respApp("\",\"total\":");
    respAppInt(ws.total);
    if (ws.busy)
    {
        /* 条目正被 worker 重建：busy 态不给 list（页面 gen 轮询自愈） */
        respApp(",\"off\":0,\"list\":[],\"eof\":true}");
        respFinish(s_resp, r, 200);
        return;
    }
    if (off > ws.total) off = ws.total; /* buildNetStations 先例 */
    respApp(",\"off\":");
    respAppInt(off);
    WdRcEntry *es = (WdRcEntry *)heap_caps_malloc(sizeof(WdRcEntry) * RC_WD_PAGE_N,
                                                  MALLOC_CAP_SPIRAM);
    if (!es) { respErr(r, 503, "no_mem", "psram"); return; }
    int n = webdavui_rc_entries_copy((int)off, RC_WD_PAGE_N, es);
    int emitted = 0;
    bool truncated = false;
    respApp(",\"list\":[");
    for (int i = 0; i < n; i++)
    {
        if (RC_RESP_MAX - s_respN < 384) { truncated = true; break; } /* P0-1 写前守卫 */
        if (emitted) respApp(",");
        respApp("{\"i\":");
        respAppInt(off + i);
        respApp(",\"n\":\"");
        respAppEsc(es[i].name, s_escWd, RC_ESC_WD_MAX);
        respApp("\",\"d\":");
        respAppInt(es[i].isDir);
        respApp(",\"s\":");
        respAppInt((long)es[i].size);
        respApp("}");
        emitted++;
    }
    respApp("],\"eof\":");
    respApp(!truncated && n < RC_WD_PAGE_N ? "true" : "false");
    respApp("}");
    respFinish(s_resp, r, 200);
    heap_caps_free(es);
}

/* 34 POST /api/rc/wd/nav：浏览导航（执行器单发不跳页；busy 期 up/root/reload
 * 照常排队=设备覆盖式导航语义，方案 §8） */
static void rcWdNav(RcHttpResp *r, const char *body)
{
    RcWdNavOp op;
    int pe = rcParseWdNav(body, &op);
    if (pe) { respErr(r, pe, "bad_param", "wdnav"); return; }
    if (!webdavui_cfg_ready()) { respErr(r, 422, "not_configured", "webdav"); return; }
    if (rcGateBusy()) { respErr(r, 503, "busy", "device busy"); return; }
    RcIntent it;
    it.type = RC_I_WD_NAV;
    it.a = op.hasIdx ? (int)op.idx : (-op.act); /* 0=idx 形态 a=idx；1/2/3 → -1/-2/-3 */
    it.b = 0;
    it.c = 0;
    if (!rcEnqueueIntent(it)) { respErr(r, 503, "busy", "queue full"); return; }
    snprintf(s_lastCmd, sizeof(s_lastCmd), "wdnav");
    s_lastErr[0] = '\0';
    respAsync(r);
}

/* 35 POST /api/rc/wd/play：点播（执行器两段式：页开=直播/页未开=挂待播+跳定阅播放页） */
static void rcWdPlay(RcHttpResp *r, const char *body)
{
    RcWdPlayOp op;
    int pe = rcParseWdPlay(body, &op);
    if (pe) { respErr(r, pe, "bad_param", "wdplay"); return; }
    if (!webdavui_cfg_ready()) { respErr(r, 422, "not_configured", "webdav"); return; }
    /* HTTP 层即刻回显类预检（执行期 gen/busy/越界复检在 WebDavUI 桥——两道同判据） */
    WdRcSnap ws;
    webdavui_rc_snapshot(&ws);
    if (op.hasGen && (long)ws.gen != op.gen) { respErr(r, 409, "stale", "gen"); return; }
    if (ws.busy) { respErr(r, 409, "busy", "loading"); return; }
    if (op.idx >= ws.total) { respErr(r, 400, "bad_param", "idx range"); return; }
    {
        WdRcEntry e1;
        if (webdavui_rc_entries_copy((int)op.idx, 1, &e1) == 1 && e1.isDir)
        {
            respErr(r, 422, "bad_param", "not a file");
            return;
        }
    }
    if (rcGateBusy()) { respErr(r, 503, "busy", "device busy"); return; }
    RcIntent it;
    it.type = RC_I_WD_PLAY;
    it.a = (int)op.idx;
    it.b = (int32_t)(op.hasGen ? op.gen : (long)ws.gen); /* uint32 gen 经 int32（P2-5） */
    it.c = 0;
    if (!rcEnqueueIntent(it)) { respErr(r, 503, "busy", "queue full"); return; }
    snprintf(s_lastCmd, sizeof(s_lastCmd), "wdplay");
    s_lastErr[0] = '\0';
    respAsync(r);
}

/* ===== HTTP handler（rcTask 上下文同步调用；禁止阻塞等待） ===== */
static void rcHandle(const RcHttpReq *req, const char *body, size_t bodyLen, RcHttpResp *r)
{
    r->code = 404;
    r->body = NULL;
    r->bodyLen = 0;
    r->noCors = 0;
    r->ctype = NULL;

    /* ---- 设备入口页（最前；非 /api 路径一律壳页，X-RC/CORS 豁免）----
     * 浏览器地址栏 http://设备IP/ 直达：GET / 与任意未知非 API 路径（favicon 等）
     * 都给壳页——「输 IP 见网站」的用户感知；/api/* 走下方契约端点 */
    if (strncmp(req->path, "/api/", 5) != 0)
    {
        serveBootstrap(r);
        return;
    }

    /* Origin 白名单（预检与实际请求同判；拒=403 且无任何 CORS 头）。
     * nasOrigin=rcNasBase(otaUrl)——RC 页面宿主站点随 OTA 配置动变（2.26.34：
     * 公网域名页面跨源选台/扫描被旧私网白名单全拒，用户公网页面实锤） */
    char otaRaw[OTA_URL_MAX + 1], nasOrigin[OTA_URL_MAX + 1];
    bool hasNas = ota_get_base_url(otaRaw, sizeof(otaRaw)) &&
                  rcNasBase(otaRaw, nasOrigin, sizeof(nasOrigin)) == 1;
    if (!rcOriginAllowed(req->origin, hasNas ? nasOrigin : NULL))
    {
        respErr(r, 403, "forbidden", "origin");
        r->noCors = 1;
        return;
    }
    if (req->method == RC_M_OPTIONS)
    {
        r->code = 204; /* 预检：CORS 五头集由 RcHttp code==204 分支组装（X-RC 豁免，
                        * 互审二轮 P1-7）。**code 必须显式置 204**——handler 入口默认
                        * 404，漏置=预检恒 404 浏览器跨源全灭（完成度审查 P0-1 实锤） */
        return;
    }
    /* 查询串 xrc=1 等价 X-RC 头（2026-11-15）：页面跨源 GET/POST 改走"简单请求"
     * （无自定义头→浏览器免 CORS 预检）——每个列表 URL 一次 OPTIONS 预检在播放态
     * ~200ms，19 波段装载 21 请求直接翻倍。安全位等价（均可伪造的浏览器标记）。 */
    long xrcQ = 0;
    bool xrcOk = req->hasXrc || (rcQueryInt(req->query, "xrc", &xrcQ) && xrcQ == 1);
    if (!xrcOk)
    {
        respErr(r, 403, "forbidden", "x-rc");
        return;
    }

    /* 写限流分级（2026-11-17 提速批）：播放控制类 300ms / 其余写 500ms。
     * rcWriteGate 无 req 参数 → 入口按路径置旗（零 call site 改动） */
    s_fastWritePath = (strcmp(req->path, "/api/rc/vol") == 0 ||
                       strcmp(req->path, "/api/rc/source") == 0 ||
                       strcmp(req->path, "/api/rc/net/playpause") == 0 ||
                       strcmp(req->path, "/api/rc/net/seek") == 0 ||
                       strcmp(req->path, "/api/rc/net/station") == 0 ||
                       strcmp(req->path, "/api/rc/fav/recall") == 0 ||
                       (strncmp(req->path, "/api/rc/fm/", 11) == 0));

    /* ---- SSE 事件流（2026-11-17 提速批；独立 fd 不占主槽）----
     * 页面 EventSource 不能带自定义头 → 走 ?xrc=1 简单请求口径（上面门已过）。
     * 只读通道（Origin/X-RC 门照走）；已有事件流在持→503，页面回退轮询。 */
    if (strcmp(req->path, "/api/rc/events") == 0)
    {
        if (req->method != RC_M_GET) { respErr(r, 405, "method", "GET only"); return; }
        if (rcEvAttach(rcHttpClientFd()))
        {
            r->detached = 1; /* 连接移交事件槽：RcHttp 不组装响应、不 close */
            return;
        }
        respErr(r, 503, "unavailable", "events busy");
        return;
    }

    static const char *const kStatus = "/api/rc/status";
    if (strcmp(req->path, kStatus) == 0)
    {
        if (req->method != RC_M_GET) { respErr(r, 405, "method", "GET only"); return; }
        buildStatus(r);
        return;
    }
    if (strcmp(req->path, "/api/rc/fm/presets") == 0)
    {
        if (req->method != RC_M_GET) { respErr(r, 405, "method", "GET only"); return; }
        buildFmPresets(r, req->query);
        return;
    }
    if (strcmp(req->path, "/api/rc/fm/bands") == 0)
    {
        /* 三屏重构 v2 批1：主页收音机 Tab 左列频段清单（RadioBands 运行态直出）；
         * 2026-11-15 起分页 10 条/页（播放态整表 ~2.2KB 卡 pbuf 饿死窗口） */
        if (req->method != RC_M_GET) { respErr(r, 405, "method", "GET only"); return; }
        buildFmBands(r, req->query);
        return;
    }
    if (strcmp(req->path, "/api/rc/netsrcs") == 0)
    {
        /* 三屏重构 v2：主页网收 Tab 左列跨源分类树（订阅/播客/QTFM 三组） */
        if (req->method != RC_M_GET) { respErr(r, 405, "method", "GET only"); return; }
        buildNetSrcs(r);
        return;
    }
    if (strcmp(req->path, "/api/rc/cfg") == 0)
    {
        /* 三屏重构配置页一期：三字段读（GET）/部分提交（POST）——设备只出 API */
        if (req->method == RC_M_GET) { buildCfg(r); return; }
        if (req->method != RC_M_POST) { respErr(r, 405, "method", "GET/POST only"); return; }
        if (bodyLen == 0) { respErr(r, 400, "bad_param", "empty body"); return; }
        if (!rcWriteGate()) { rcWriteDenyBody(r); return; }
        rcCfgApply(r, body);
        return;
    }
    if (strcmp(req->path, "/api/rc/netcats") == 0)
    {
        if (req->method != RC_M_GET) { respErr(r, 405, "method", "GET only"); return; }
        buildNetCats(r);
        return;
    }
    if (strcmp(req->path, "/api/rc/city/search") == 0)
    {
        /* 天气城市名反查（五项修复 §3.4）：POST JSON 体（UTF-8 载体）；读语义不挂写门 */
        if (req->method != RC_M_POST) { respErr(r, 405, "method", "POST only"); return; }
        if (bodyLen == 0) { respErr(r, 400, "bad_param", "empty body"); return; }
        rcCitySearch(r, body);
        return;
    }
    if (strcmp(req->path, "/api/rc/netstations") == 0)
    {
        if (req->method != RC_M_GET) { respErr(r, 405, "method", "GET only"); return; }
        buildNetStations(r, req->query);
        return;
    }
    if (strcmp(req->path, "/api/rc/favs") == 0)
    {
        if (req->method != RC_M_GET) { respErr(r, 405, "method", "GET only"); return; }
        buildFavs(r);
        return;
    }

    /* ---- 未知路径先于方法判断（完成度审查 P2-5：未知 GET 应 404 而非 405） ----
     * 路径表与方案 §4.2 契约端点一一对应（RC_ENDPOINT_N 编译期护栏——本表漏项=
     * 端点整条 404，三轮审查 P0 回归根因，增删端点必须同步表+计数） */
    {
        static const char *const kKnown[] = {
            "/api/rc/status", "/api/rc/vol", "/api/rc/source", "/api/rc/fm/tune",
            "/api/rc/fm/seek", "/api/rc/fm/presets", "/api/rc/fm/preset",
            "/api/rc/fm/bands", "/api/rc/fm/band", "/api/rc/netsrcs", "/api/rc/cfg",
            "/api/rc/fm/autoscan", "/api/rc/fm/step", "/api/rc/fm/bw",
            "/api/rc/fm/den", "/api/rc/fm/squelch",
            "/api/rc/netcats", "/api/rc/netstations", "/api/rc/net/station",
            "/api/rc/net/playpause", "/api/rc/net/seek",
            "/api/rc/favs", "/api/rc/fav/recall", "/api/rc/sleep",
            "/api/rc/netidx", "/api/rc/netstn", "/api/rc/netcat", "/api/rc/fmnames",
            "/api/rc/fmnamesop", "/api/rc/freqalias", "/api/rc/freqalias/clear",
            "/api/rc/webdav", "/api/rc/podrefresh", "/api/rc/netreseed",
            "/api/rc/txt/begin", "/api/rc/txt/chunk", "/api/rc/txt/commit", "/api/rc/txt/export",
            "/api/rc/txt/mode", "/api/rc/txt/snap",
            "/api/rc/city/search",
            "/api/rc/wifi", "/api/rc/reboot",
            "/api/rc/wd/ls", "/api/rc/wd/nav", "/api/rc/wd/play",
            "/api/rc/events"};
        static_assert(sizeof(kKnown) / sizeof(kKnown[0]) == RC_ENDPOINT_N,
                      "kKnown 表与契约端点数（RcCmdLogic.h RC_ENDPOINT_N）失配——漏项=该端点恒 404");
        bool known = false;
        for (size_t i = 0; i < sizeof(kKnown) / sizeof(kKnown[0]); i++)
            if (strcmp(req->path, kKnown[i]) == 0)
            {
                known = true;
                break;
            }
        if (!known)
        {
            respErr(r, 404, "no_route", "unknown");
            return;
        }
    }

    /* ---- playpause 特例（v1.1 移动端迷你播放条 ⏸）：体可省略，先于通用写检查 ---- */
    if (strcmp(req->path, "/api/rc/net/playpause") == 0)
    {
        if (req->method != RC_M_POST) { respErr(r, 405, "method", "POST only"); return; }
        if (!rcWriteGate()) { rcWriteDenyBody(r); return; }
        snprintf(s_lastCmd, sizeof(s_lastCmd), "playpause");
        s_lastErr[0] = '\0';
        netradio_cmd_playpause(); /* 播放/暂停切换（单击语义，NetRadio 既有命令） */
        static const char ok[] = "{\"ok\":true}";
        respFinish(ok, r, 200);
        return;
    }

    /* ---- 播放进度定位（2026-11-18 进度条批）：POST {"sec":N}，ext 与文件播放通用；
     * latest-wins 槽，连拖只执行最后一次；可 seek 判据由 NetRadio 任务侧再验 ---- */
    if (strcmp(req->path, "/api/rc/net/seek") == 0)
    {
        if (req->method != RC_M_POST) { respErr(r, 405, "method", "POST only"); return; }
        if (bodyLen == 0) { respErr(r, 400, "bad_param", "empty body"); return; }
        if (!rcWriteGate()) { rcWriteDenyBody(r); return; }
        long sec = 0;
        if (!rcJsonInt(body, "sec", &sec) || sec < 0) { respErr(r, 400, "bad_param", "sec"); return; }
        snprintf(s_lastCmd, sizeof(s_lastCmd), "seek");
        s_lastErr[0] = '\0';
        netradio_cmd_seek_ext((uint32_t)sec);
        static const char ok[] = "{\"ok\":true}";
        respFinish(ok, r, 200);
        return;
    }

    /* ---- 收音机增强批（三屏 v2 收音机界面设置；step/bw/den/squelch 共用
     * RC_I_FM_CMD 两段式——cmd 入口有 pageActive 类校验，非页活跃走执行器）----
     * 语义：autoscan=自动搜索存台；step=步进 khz；bw=带宽表 idx；den=降噪 dB；
     * squelch=静噪 dB。值域由 Radio 公共命令内部钳制。 */
    if (strncmp(req->path, "/api/rc/fm/", 11) == 0)
    {
        const char *sub = req->path + 11;
        int cmdCode = 0; /* 子命令码（与执行器 phase1 落命令 switch 同套）：1=step 2=bw 3=den 4=squelch 5=autoscan */
        if (strcmp(sub, "step") == 0) cmdCode = 1;
        else if (strcmp(sub, "bw") == 0) cmdCode = 2;
        else if (strcmp(sub, "den") == 0) cmdCode = 3;
        else if (strcmp(sub, "squelch") == 0) cmdCode = 4;
        else if (strcmp(sub, "autoscan") == 0) cmdCode = 5;

        if (cmdCode != 0)
        {
            if (req->method != RC_M_POST) { respErr(r, 405, "method", "POST only"); return; }
            if (cmdCode != 5 && bodyLen == 0) { respErr(r, 400, "bad_param", "empty body"); return; }
            if (!rcWriteGate()) { rcWriteDenyBody(r); return; }
            RadioStatus rsC;
            if (!radio_get_status_t(&rsC, RC_STATUS_LOCK_MS)) { rcLockWarn("radio.fmcmd"); respErr(r, 503, "busy", "设备状态繁忙"); return; }
            if (rsC.band >= BAND_COUNT) { respErr(r, 503, "unavailable", "radio"); return; }
            if (rsC.seeking) { respErr(r, 409, "conflict", "seeking"); return; }
            long v = 0;
            if (cmdCode == 1 && !rcJsonInt(body, "khz", &v))
                { respErr(r, 400, "bad_param", "khz"); return; }
            if (cmdCode == 2 && !rcJsonInt(body, "idx", &v))
                { respErr(r, 400, "bad_param", "idx"); return; }
            if ((cmdCode == 3 || cmdCode == 4) && !rcJsonInt(body, "db", &v))
                { respErr(r, 400, "bad_param", "db"); return; }
            if (cmdCode == 3 && (v < 0 || v > 31)) { respErr(r, 400, "bad_param", "den 0-31"); return; }
            if (cmdCode == 4 && (v < 0 || v > 63)) { respErr(r, 400, "bad_param", "squelch 0-63"); return; }
            snprintf(s_lastCmd, sizeof(s_lastCmd),
                     cmdCode == 1 ? "step" : cmdCode == 2 ? "bw" : cmdCode == 3 ? "den" : cmdCode == 4 ? "sq" : "autoscan");
            s_lastErr[0] = '\0';
            if (radio_page_active() && radio_powered())
            {
                if (cmdCode == 1) radio_cmd_step((uint16_t)v);
                else if (cmdCode == 2) radio_cmd_bw((uint8_t)v);
                else if (cmdCode == 3) radio_cmd_den((uint8_t)v);
                else if (cmdCode == 4) radio_cmd_squelch((uint8_t)v);
                else radio_cmd_autoscan();
                static const char ok[] = "{\"ok\":true}";
                respFinish(ok, r, 200);
            }
            else
            {
                RcIntent it;
                it.type = RC_I_FM_CMD;
                it.a = cmdCode;
                it.b = v;
                it.c = 0;
                if (!rcEnqueueIntent(it)) { respErr(r, 503, "busy", "queue full"); return; }
                respAsync(r);
            }
            return;
        }
    }

    /* ===== 配置页二期（docs/远程控制配置页二期方案.md §4；目录/FM 名/WebDAV 编辑）=====
     * 位置铁律：必须在「通用写端点兜底」之前——否则 GET 被兜底 405 "POST only"
     * 拦截（真机实锤 netidx 405；兜底只服务 vol/source/preset/band 等旧写端点） */
    static_assert(RC_CFG_NAME_MAX == CFG_NAME_MAX && RC_CFG_URL_MAX == CFG_URL_MAX,
                  "RC 镜像上限与 ConfigTypes.h 失配——改一侧必须同步（互审 P0-2 防线）");
    if (strcmp(req->path, "/api/rc/netidx") == 0)
    {
        if (req->method != RC_M_GET) { respErr(r, 405, "method", "GET only"); return; }
        buildNetIdx(r);
        return;
    }
    if (strcmp(req->path, "/api/rc/netstn") == 0)
    {
        if (req->method == RC_M_GET) { buildNetStnPage(r, req->query); return; }
        if (req->method != RC_M_POST) { respErr(r, 405, "method", "GET/POST only"); return; }
        if (bodyLen == 0) { respErr(r, 400, "bad_param", "empty body"); return; }
        if (!rcWriteGate()) { rcWriteDenyBody(r); return; }
        rcNetStnOp(r, body);
        return;
    }
    if (strcmp(req->path, "/api/rc/netcat") == 0)
    {
        if (req->method != RC_M_POST) { respErr(r, 405, "method", "POST only"); return; }
        if (bodyLen == 0) { respErr(r, 400, "bad_param", "empty body"); return; }
        if (!rcWriteGate()) { rcWriteDenyBody(r); return; }
        rcNetCatOp(r, body);
        return;
    }
    if (strcmp(req->path, "/api/rc/fmnames") == 0)
    {
        if (req->method != RC_M_GET) { respErr(r, 405, "method", "GET only"); return; }
        buildFmNames(r, req->query);
        return;
    }
    if (strcmp(req->path, "/api/rc/fmnamesop") == 0)
    {
        if (req->method != RC_M_POST) { respErr(r, 405, "method", "POST only"); return; }
        if (bodyLen == 0) { respErr(r, 400, "bad_param", "empty body"); return; }
        if (!rcWriteGate()) { rcWriteDenyBody(r); return; }
        rcFmNameOp(r, body);
        return;
    }
    if (strcmp(req->path, "/api/rc/freqalias") == 0)
    {
        if (req->method != RC_M_POST) { respErr(r, 405, "method", "POST only"); return; }
        if (bodyLen == 0) { respErr(r, 400, "bad_param", "empty body"); return; }
        if (!rcWriteGate()) { rcWriteDenyBody(r); return; }
        rcFreqAliasSet(r, body);
        return;
    }
    if (strcmp(req->path, "/api/rc/freqalias/clear") == 0)
    {
        if (req->method != RC_M_POST) { respErr(r, 405, "method", "POST only"); return; }
        if (bodyLen == 0) { respErr(r, 400, "bad_param", "empty body"); return; }
        if (!rcWriteGate()) { rcWriteDenyBody(r); return; }
        rcFreqAliasClear(r, body);
        return;
    }
    if (strcmp(req->path, "/api/rc/webdav") == 0)
    {
        if (req->method == RC_M_GET) { rcWdavGet(r); return; }
        if (req->method != RC_M_POST) { respErr(r, 405, "method", "GET/POST only"); return; }
        if (bodyLen == 0) { respErr(r, 400, "bad_param", "empty body"); return; }
        if (!rcWriteGate()) { rcWriteDenyBody(r); return; }
        rcWdavSet(r, body);
        return;
    }
    if (strcmp(req->path, "/api/rc/podrefresh") == 0)
    {
        if (req->method != RC_M_POST) { respErr(r, 405, "method", "POST only"); return; }
        if (!rcWriteGate()) { rcWriteDenyBody(r); return; }
        podsub_request_refresh(); /* 跨任务安全（PodSub pending+netSvcWake，门户同构） */
        snprintf(s_lastCmd, sizeof(s_lastCmd), "podrefresh");
        s_lastErr[0] = '\0';
        static const char ok[] = "{\"ok\":true}";
        respFinish(ok, r, 200);
        return;
    }
    /* WiFi 凭据仓（2026-11-15 §13）：GET 列表在 kKnown 检查前的已知端点区分发
     * （netidx 位置铁律先例）；POST 写挂 rcWriteGate（add/del/top）。 */
    if (strcmp(req->path, "/api/rc/wifi") == 0)
    {
        if (req->method == RC_M_GET) { rcWifiGet(r); return; }
        if (req->method != RC_M_POST) { respErr(r, 405, "method", "GET/POST only"); return; }
        if (bodyLen == 0) { respErr(r, 400, "bad_param", "empty body"); return; }
        if (!rcWriteGate()) { rcWriteDenyBody(r); return; }
        rcWifiOp(r, body);
        return;
    }
    /* 重启（§13 D5）：无体 POST（分发在通用写兜底之前，podrefresh 先例）；
     * 响应先发（rcRespondNow 已切 RESP 态），800ms 后 rcTask 首段消费重启；
     * 闹铃/OTA busy 拒绝（静默打断先例豁免）。 */
    if (strcmp(req->path, "/api/rc/reboot") == 0)
    {
        if (req->method != RC_M_POST) { respErr(r, 405, "method", "POST only"); return; }
        if (!rcWriteGate()) { rcWriteDenyBody(r); return; }
        if (alarm_ring_active())
        { respErr(r, 409, "busy", "alarm ringing"); return; }
        if (ota_busy())
        { respErr(r, 409, "busy", "ota in progress"); return; }
        s_rebootAtMs = millis() + 800; /* rcTask 循环首段消费（抑制分支之前） */
        static const char ok[] = "{\"ok\":true,\"reboot\":\"pending\"}";
        respFinish(ok, r, 200);
        return;
    }
    if (strcmp(req->path, "/api/rc/netreseed") == 0)
    {
        if (req->method != RC_M_POST) { respErr(r, 405, "method", "POST only"); return; }
        if (!rcWriteGate()) { rcWriteDenyBody(r); return; }
        rcNetReseedOp(r);
        return;
    }
    if (strncmp(req->path, "/api/rc/txt/", 12) == 0)
    {
        /* 大文本分块协议（配置页 IA 重构 §5）：begin/chunk/commit=POST、export=GET */
        const char *sub = req->path + 12; /* 跳过 "/api/rc/txt/" */
        if (strcmp(sub, "export") == 0)
        {
            if (req->method != RC_M_GET) { respErr(r, 405, "method", "GET only"); return; }
            rcTxtExport(r, req->query);
            return;
        }
        if (strcmp(sub, "begin") == 0 || strcmp(sub, "chunk") == 0 || strcmp(sub, "commit") == 0 ||
            strcmp(sub, "mode") == 0 || strcmp(sub, "snap") == 0)
        {
            if (req->method != RC_M_POST) { respErr(r, 405, "method", "POST only"); return; }
            if (bodyLen == 0) { respErr(r, 400, "bad_param", "empty body"); return; }
            /* 协议化传输豁免 500ms 全局写门：chunk 自带 50ms 节流；commit 必须豁免
             * （真机 2026-11-15 实锤：小文本 1 块上传后 60ms 内 commit 必 429
             * rate_limited，台名表/短清单保存全失败）。begin 仍走门（一会话一次）。 */
            if (strcmp(sub, "chunk") != 0 && strcmp(sub, "commit") != 0)
            {
                if (!rcWriteGate())
                {
                    rcWriteDenyBody(r);
                    return;
                }
            }
            rcTxtHandle(sub, body, r);
            return;
        }
        respErr(r, 404, "no_route", "txt");
        return;
    }
    if (strcmp(req->path, "/api/rc/wd/ls") == 0)
    {
        /* WebDAV 页签（方案 §5.1）：GET only——位置铁律：先于通用写兜底 */
        if (req->method != RC_M_GET) { respErr(r, 405, "method", "GET only"); return; }
        buildWdLs(r, req->query);
        return;
    }
    if (strcmp(req->path, "/api/rc/wd/nav") == 0)
    {
        if (req->method != RC_M_POST) { respErr(r, 405, "method", "POST only"); return; }
        if (bodyLen == 0) { respErr(r, 400, "bad_param", "empty body"); return; }
        if (!rcWriteGate()) { rcWriteDenyBody(r); return; }
        rcWdNav(r, body);
        return;
    }
    if (strcmp(req->path, "/api/rc/wd/play") == 0)
    {
        if (req->method != RC_M_POST) { respErr(r, 405, "method", "POST only"); return; }
        if (bodyLen == 0) { respErr(r, 400, "bad_param", "empty body"); return; }
        if (!rcWriteGate()) { rcWriteDenyBody(r); return; }
        rcWdPlay(r, body);
        return;
    }

    /* ---- 写端点：限流 + 体存在性 ---- */
    if (req->method != RC_M_POST)
    {
        respErr(r, 405, "method", "POST only");
        return;
    }
    if (bodyLen == 0)
    {
        respErr(r, 400, "bad_param", "empty body");
        return;
    }
    if (!rcWriteGate())
    {
        rcWriteDenyBody(r);
        return;
    }

    if (strcmp(req->path, "/api/rc/vol") == 0)
    {
        /* 音量按当前声源路由（方案 §4.4；volmap 直写只改记忆不改声——互审 P0-1） */
        bool playing = false;
        SrcKind src = rcJudgeSrc(&playing);
        int cur = (src == SRC_NET || src == SRC_DLNA) ? volmap_get_net() : volmap_get_radio();
        int v = 0;
        int pr = rcParseVol(body, cur, &v);
        if (pr != 0) { respErr(r, 400, "bad_param", "vol"); return; }
        snprintf(s_lastCmd, sizeof(s_lastCmd), "vol");
        s_lastErr[0] = '\0';
        switch (src)
        {
        case SRC_FM:
            radio_cmd_volume(v); /* RCMD_VOLUME 落芯片+解 userMuted（Radio.cpp 2908-2931） */
            break;
        case SRC_NET:
        case SRC_DLNA:
            netradio_cmd_volume(v); /* NCMD_VOLUME 落 AudioI2S（DLNA SetVolume 同槽） */
            break;
        case SRC_AIRPLAY:
            respErr(r, 409, "unsupported_src", "airplay");
            return;
        case SRC_NONE:
        default:
            volmap_notify_radio((uint8_t)v); /* 无声源=仅记忆（下次进收音机页生效） */
            break;
        }
        static const char ok[] = "{\"ok\":true}";
        respFinish(ok, r, 200);
        return;
    }

    if (strcmp(req->path, "/api/rc/source") == 0)
    {
        uint8_t to = 0;
        if (rcParseSource(body, &to) != 0) { respErr(r, 400, "bad_param", "source"); return; }
        if (rcGateBusy()) { respErr(r, 503, "busy", "device busy"); return; }
        RcIntent it;
        it.type = (to == 0) ? RC_I_SRC_FM : RC_I_SRC_NET;
        it.a = 0;
        it.b = 0;
        if (!rcEnqueueIntent(it)) { respErr(r, 503, "busy", "queue full"); return; }
        snprintf(s_lastCmd, sizeof(s_lastCmd), "source");
        s_lastErr[0] = '\0';
        respAsync(r);
        return;
    }

    if (strcmp(req->path, "/api/rc/fm/tune") == 0)
    {
        long khz = 0;
        if (rcParseKhz(body, &khz) != 0) { respErr(r, 400, "bad_param", "khz"); return; }
        RadioStatus rs;
        if (!radio_get_status_t(&rs, RC_STATUS_LOCK_MS)) { rcLockWarn("radio.tune"); respErr(r, 503, "busy", "设备状态繁忙"); return; }
        if (rs.band >= BAND_COUNT) { respErr(r, 503, "unavailable", "radio"); return; }
        if (!radioBandFreqIn(rs.band, (uint32_t)khz)) { respErr(r, 400, "bad_param", "out of band"); return; }
        if (rs.seeking) { respErr(r, 409, "conflict", "seeking"); return; }
        snprintf(s_lastCmd, sizeof(s_lastCmd), "tune");
        s_lastErr[0] = '\0';
        if (radio_page_active())
        {
            radio_cmd_tune(rs.band, (uint32_t)khz); /* 页活跃直调（pageActive 硬门） */
            static const char ok[] = "{\"ok\":true}";
            respFinish(ok, r, 200);
        }
        else
        {
            RcIntent it;
            it.type = RC_I_FM_TUNE;
            it.a = rs.band; /* 执行器以快照 band 入参（槽校验 s_slot.band 防静默丢弃） */
            it.b = khz;
            if (!rcEnqueueIntent(it)) { respErr(r, 503, "busy", "queue full"); return; }
            respAsync(r);
        }
        return;
    }

    if (strcmp(req->path, "/api/rc/fm/seek") == 0)
    {
        int up = 0;
        if (rcParseDir(body, &up) != 0) { respErr(r, 400, "bad_param", "dir"); return; }
        RadioStatus rs;
        if (!radio_get_status_t(&rs, RC_STATUS_LOCK_MS)) { rcLockWarn("radio.seek"); respErr(r, 503, "busy", "设备状态繁忙"); return; }
        if (rs.seeking) { respErr(r, 409, "conflict", "seeking"); return; }
        snprintf(s_lastCmd, sizeof(s_lastCmd), "seek");
        s_lastErr[0] = '\0';
        if (radio_page_active())
        {
            radio_cmd_seek(up != 0);
            static const char ok[] = "{\"ok\":true}";
            respFinish(ok, r, 200);
        }
        else
        {
            RcIntent it;
            it.type = RC_I_FM_SEEK;
            it.a = up;
            it.b = 0;
            if (!rcEnqueueIntent(it)) { respErr(r, 503, "busy", "queue full"); return; }
            respAsync(r);
        }
        return;
    }

    if (strcmp(req->path, "/api/rc/fm/preset") == 0)
    {
        int idx = 0;
        if (rcParseIndex(body, RC_PRESET_N, &idx) != 0) { respErr(r, 400, "bad_param", "index"); return; }
        snprintf(s_lastCmd, sizeof(s_lastCmd), "preset");
        s_lastErr[0] = '\0';
        if (radio_page_active() && radio_powered())
        {
            radio_cmd_preset_load(idx + 1); /* 内部 1 基 */
            static const char ok[] = "{\"ok\":true}";
            respFinish(ok, r, 200);
        }
        else
        {
            RcIntent it;
            it.type = RC_I_FM_PRESET; /* 上电位门在执行器两段式里同样收口 */
            it.a = idx;
            it.b = 0;
            if (!rcEnqueueIntent(it)) { respErr(r, 503, "busy", "queue full"); return; }
            respAsync(r);
        }
        return;
    }

    if (strcmp(req->path, "/api/rc/fm/band") == 0)
    {
        /* 三屏重构 v2 批1：切波段（radio_cmd_band 消费侧带 pageGen 校验——页活跃直调
         * 代际必匹配；非活跃走执行器两段式，与 tune/seek 同构） */
        int band = 0;
        if (rcParseBand(body, &band) != 0) { respErr(r, 400, "bad_param", "band"); return; }
        static_assert(RC_BAND_MAX + 1 == BAND_COUNT, "RC_BAND_MAX 与 RadioBands BAND_COUNT 失配");
        RadioStatus rsB;
        if (!radio_get_status_t(&rsB, RC_STATUS_LOCK_MS)) { rcLockWarn("radio.band"); respErr(r, 503, "busy", "设备状态繁忙"); return; }
        if (rsB.seeking) { respErr(r, 409, "conflict", "seeking"); return; }
        snprintf(s_lastCmd, sizeof(s_lastCmd), "band");
        s_lastErr[0] = '\0';
        if (radio_page_active() && radio_powered())
        {
            radio_cmd_band((uint8_t)band);
            static const char ok[] = "{\"ok\":true}";
            respFinish(ok, r, 200);
        }
        else
        {
            RcIntent it;
            it.type = RC_I_FM_BAND;
            it.a = band;
            it.b = 0;
            if (!rcEnqueueIntent(it)) { respErr(r, 503, "busy", "queue full"); return; }
            respAsync(r);
        }
        return;
    }

    if (strcmp(req->path, "/api/rc/net/station") == 0)
    {
        int v = 0, idx = 0;
        long sq = -1;
        if (rcParseNetStation(body, &v, &idx) != 0) { respErr(r, 400, "bad_param", "v/idx"); return; }
        rcJsonInt(body, "src", &sq); /* 可选：跨源选台（-1/缺省=当前源；v2 批1） */
        if (sq < -1 || sq >= NSRC_N) { respErr(r, 400, "bad_param", "src"); return; }
        if (rcGateBusy()) { respErr(r, 503, "busy", "device busy"); return; }
        RcIntent it;
        it.type = RC_I_NET_STATION;
        it.a = v;
        it.b = idx;
        it.c = (int32_t)sq;
        if (!rcEnqueueIntent(it)) { respErr(r, 503, "busy", "queue full"); return; }
        snprintf(s_lastCmd, sizeof(s_lastCmd), "station");
        s_lastErr[0] = '\0';
        respAsync(r);
        return;
    }

    if (strcmp(req->path, "/api/rc/fav/recall") == 0)
    {
        int idx = 0;
        if (rcParseIndex(body, favStoreCount() > RC_FAV_MAX ? RC_FAV_MAX : favStoreCount(), &idx) != 0)
        {
            respErr(r, 400, "bad_param", "index");
            return;
        }
        if (rcGateBusy()) { respErr(r, 503, "busy", "device busy"); return; }
        RcIntent it;
        it.type = RC_I_FAV;
        it.a = idx;
        it.b = 0;
        if (!rcEnqueueIntent(it)) { respErr(r, 503, "busy", "queue full"); return; }
        snprintf(s_lastCmd, sizeof(s_lastCmd), "fav");
        s_lastErr[0] = '\0';
        respAsync(r);
        return;
    }

    if (strcmp(req->path, "/api/rc/sleep") == 0)
    {
        int m = 0;
        if (rcParseSleepMin(body, &m) != 0) { respErr(r, 400, "bad_param", "min"); return; }
        snprintf(s_lastCmd, sizeof(s_lastCmd), "sleep");
        s_lastErr[0] = '\0';
        sleep_timer_set_minutes((uint16_t)m); /* 0=取消（模块内临界段，rcTask 并发安全） */
        static const char ok[] = "{\"ok\":true}";
        respFinish(ok, r, 200);
        return;
    }

    respErr(r, 404, "no_route", "unknown");
}

/* ===== rcTask ===== */
/* 任务句柄生命周期锁（完成度审查 P2-7）：rcTaskStart 判空建任务 与 rcTask 自拆清句柄
 * 之间的毫秒级窗口（旧任务 break→清句柄之间被重开=哑死）；临界段+「只清自己」+重开续跑收口 */
static portMUX_TYPE s_taskMu = portMUX_INITIALIZER_UNLOCKED;

static volatile bool s_suppress = false; /* 窗口期抑制（v1.3 M1：rcSuppress API；
 * rcTask 循环首判消费=协作自拆，rcExecTick 抑制期不 re-arm） */

/* 循环心跳/相位（2026-11-17 卡死战役诊断）：rcExecTick（LVGL 200ms）据此判任务是否
 * 停摆并打印相位——下次「监听口在但永不 accept」复发时可直接定位卡在哪一段。 */
static volatile uint32_t s_loopMs = 0;   /* 循环最近一次爬到顶的时刻 */
static volatile uint8_t s_loopPhase = 0; /* 0=循环顶 1=ctl buf 就绪 2=SSE 段后 3=监听 ensure 后 4=即将 tick 5=tick 返回 */

static void rcTask(void *)
{
    for (;;)
    {
        s_loopMs = millis();
        s_loopPhase = 0;
        /* 重启到点检测（2026-11-15 §13 D5）：必须先于抑制/旗关自拆分支——否则 800ms
         * 窗口内被 rcSuppress/desired 关吞掉=已回 200 却永不重启（互审 P2-3）。
         * 用户重启意图优先于任何抑制。 */
        if (s_rebootAtMs && (int32_t)(millis() - s_rebootAtMs) >= 0)
        {
            LOG_PRINTLN("[RC] reboot now (user request)");
            rcHttpStop(); /* 先关双口/释缓冲，再复位 */
            delay(50);
            esp_restart();
        }
        bool serving;
        portENTER_CRITICAL(&s_taskMu);
        serving = s_desired;
        portEXIT_CRITICAL(&s_taskMu);
        if (!serving || s_suppress)
        {
            /* 旗关（设置/OTA suspend/窗口抑制）→ 协作式自拆（互审 P0-4：严禁他任务删本任务）。
             * 抑制期真退（v1.3 M1 真机修正：rearm 含 !s_suppress——原式 s_desired
             * 让任务在抑制期陷入「伪拆」死循环：http stop+re-arm 刷屏、任务不退、
             * 8.2K 收不回）；关窗 rcSuppress(false) 后 execTick 恢复 re-arm。 */
            rcHttpStop();
            bool rearm;
            portENTER_CRITICAL(&s_taskMu);
            if (s_task == xTaskGetCurrentTaskHandle())
                s_task = NULL; /* 只清自己（防覆盖 rcTaskStart 刚建的新句柄） */
            rearm = s_desired && !s_suppress; /* 拆除瞬间被重开：同一任务继续服务（P2-7 收口） */
            portEXIT_CRITICAL(&s_taskMu);
            if (rearm)
            {
                LOG_PRINTLN("[RC] task re-arm");
                continue;
            }
            rcFreeCtlBufs(); /* 关=真零占用：组装缓冲随任务退出释放 */
            LOG_PRINTF("[RC] task exit hwm=%u\n", (unsigned)uxTaskGetStackHighWaterMark(NULL));
            vTaskDelete(NULL); /* 自删（wprov 停泊自灭同款） */
        }
        /* 批3 空闲自降级（2026-11-06）：无在途连接+执行器不活跃持续 RC_IDLE_EXIT_MS
         * → 走下方协作式自拆出口（回收 8192 栈+ctl bufs ≈8.6K，让位 AirPlay 会话/
         * 网收起播的内部堆峰值）；重唤醒=rcExecTick（LVGL 200ms 常驻）发现 desired
         * 开且任务不在 → rcTaskStart 重建（几秒窗口，浏览器重连即可）。 */
        bool busy = rcHttpClientConnected() || s_exec.active || rcEvActive(); /* 事件流在持=有人用（页面挂着 SSE 时不得自拆） */
        uint32_t nowIdle = millis();
        if (busy)
            s_idleSinceMs = 0;
        else if (s_idleSinceMs == 0)
            s_idleSinceMs = nowIdle;
        if (s_idleSinceMs != 0 && nowIdle - s_idleSinceMs >= RC_IDLE_EXIT_MS)
        {
            /* 2026-11-06（批3 终版）：去掉「WiFi 断」前置——WiFi 在时 RC 8.2K
             * 常驻恰是 AirPlay 会话 36K 门前的最大缺口（批4 探针实证 accept
             * 29.8K<36K）。自拆后浏览器重连经 execTick 自动重唤醒（几秒窗口，
             * 用户已拍板轻量化+接受重连窗口）。 */
            LOG_PRINTLN("[RC] idle 5min -> task exit (re-arm via execTick)");
            s_idleSinceMs = 0;
            rcHttpStop();
            rcFreeCtlBufs();
            portENTER_CRITICAL(&s_taskMu);
            if (s_task == xTaskGetCurrentTaskHandle())
                s_task = NULL;
            portEXIT_CRITICAL(&s_taskMu);
            vTaskDelete(NULL); /* 自删（协作式出口；重唤醒由 execTick ensure） */
        }

        if (!rcAllocCtlBufs())
        {
            /* PSRAM 分配失败（实际不可达）：本轮跳过服务，下拍重试 */
            LOG_PRINTLN("[RC] ctl buf alloc FAIL");
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        s_loopPhase = 1;
        /* SSE 事件推送（2026-11-17 提速批）：250ms 一拍生成全量状态帧，djb2 去重后
         * 发（无变化零流量）。与请求处理同任务串行——s_resp 复用无竞态 */
        if (rcEvActive())
        {
            static uint32_t s_evGenMs = 0;
            uint32_t evNow = millis();
            if (evNow - s_evGenMs >= 250)
            {
                s_evGenMs = evNow;
                RcHttpResp evr;
                memset(&evr, 0, sizeof(evr));
                buildStatus(&evr);
                if (evr.code == 200 && evr.body && evr.bodyLen)
                    rcEvPushFrame(evr.body, evr.bodyLen);
            }
        }
        s_loopPhase = 2;
        if (WiFi.status() == WL_CONNECTED)
        {
            uint32_t ip = WiFi.localIP();
            rcHttpStart(ip); /* 幂等；IP 变自动重启监听 */
            s_loopPhase = 3;
            if (rcHttpRunning())
            {
                s_loopPhase = 4;
                rcHttpTick(rcHandle);
                s_loopPhase = 5;
            }
        }
        else if (rcHttpRunning())
        {
            rcHttpStop(); /* 断连即停监听回待机（重连由执行器 ensure 路径踢回） */
        }
        vTaskDelay(pdMS_TO_TICKS(10)); /* 2026-11-17 提速批 20→10ms（收包/响应节拍减半；单拍无阻塞 syscall） */
    }
}

static void rcTaskStart(void)
{
    bool exists;
    portENTER_CRITICAL(&s_taskMu);
    exists = (s_task != NULL);
    portEXIT_CRITICAL(&s_taskMu);
    if (exists) return;
    /* 失败退避（2026-11-17 碎片态修复）：真机实锤「双开待机+播放态
     * free=17620/largest=1652——8K 连续内部块拿不到 → xTaskCreate 必败」，
     * 原实现每 200ms 拍重试+打印=刷屏风暴。现 3s/次尝试、FAIL 日志 30s 节流；
     * 内存回落后自动重建成功（不再依赖 PSRAM 栈——真机
     * esp_task_stack_is_sane_cache_disabled 断言实锤 PSRAM 栈任务碰 flash 即 panic）。 */
    uint32_t now = millis();
    if (s_armTryMs && now - s_armTryMs < 3000) return;
    TaskHandle_t h = NULL;
    if (xTaskCreate(rcTask, "rctl", 8192, NULL, 1, &h) != pdPASS)
    {
        s_armTryMs = now;
        if (!s_armLogMs || now - s_armLogMs >= 30000)
        {
            s_armLogMs = now;
            LOG_PRINTF("[RC] task create FAIL (int free=%u largest=%u) — retry backoff 3s\n",
                       (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                       (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        }
        return;
    }
    portENTER_CRITICAL(&s_taskMu);
    s_task = h; /* 新任务 prio1 < 调用方（LVGL prio2），落存前不会先跑（setup 期等概率窗由句柄自核对兜底） */
    portEXIT_CRITICAL(&s_taskMu);
    s_armTryMs = 0;
    LOG_PRINTLN("[RC] task start");
}

/* ===== 执行器（LVGL 上下文） ===== */

/* 两段式/确认目标页达成判定 */
static bool execTargetReached(uint8_t type)
{
    switch (type)
    {
    case RC_I_SRC_FM:
    case RC_I_FM_TUNE:
    case RC_I_FM_SEEK:
    case RC_I_FM_PRESET:
    case RC_I_FM_BAND:
    case RC_I_FM_CMD:
        return app_ui_current_page() == &radioPage && radio_page_active();
    case RC_I_SRC_NET:
    case RC_I_NET_STATION:
        return app_ui_current_page() == &netRadioPage;
    case RC_I_WD_PLAY:
        return app_ui_current_page() == &webdavPage; /* 点播跳定阅播放页（方案 §5.3） */
    default:
        return true; /* FAV/WD_NAV 单发无确认 */
    }
}

static void execFail(const char *err)
{
    snprintf(s_lastErr, sizeof(s_lastErr), "%s", err);
    if (s_exec.type == RC_I_WD_PLAY)
        webdavui_rc_clear_autoplay(); /* 挂槽未消费即失败：作废（互审 P1-1 同族） */
    if (s_exec.type == RC_I_NET_STATION && s_exec.cat >= 0)
    {
        /* 部分执行回滚（互审二轮 §b-2）：页面没切到，撤起播防「后台播+页面没切」 */
        netradio_cmd_stop();
    }
    s_exec.active = false;
    LOG_PRINTF("[RC] exec fail: %s\n", err);
}

/* 主命令下发（LVGL 上下文；在途推进的 !dispatched 拍与正常取新拍共用——holding
 * 恢复拍同样经过这里，FAV/NET_STATION 主命令不再丢。完成度审查 P1-1） */
static void execDispatch(void)
{
    if (subSyncForceActive())
    {
        /* 2.26.2：订阅强制刷新窗口=设备级忙态——远程播放/导航全部拒绝（文案可读）。
         * 不走 execFail 的 NET_STATION 回滚（会 netradio_cmd_stop，干扰刷新后恢复）。 */
        snprintf(s_lastErr, sizeof(s_lastErr), "%s", "设备刷新中");
        s_exec.active = false;
        LOG_PRINTLN("[RC] exec reject: subsync active");
        return;
    }
    if (rcGateBusy())
    {
        /* holding 等待期状态可能已变（用户起了 OTA/配网/闹钟）：复检拒绝 */
        execFail("busy");
        return;
    }
    brightness_activity_ping(); /* 远程动作唤醒屏幕（熄屏=远程控制主场景；P1-2） */
    switch (s_exec.type)
    {
    case RC_I_SRC_FM:
        app_ui_go(&radioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); /* 页进入序列自会 take RADIO+停网收 */
        break;
    case RC_I_SRC_NET:
        app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); /* 页进入自会起播上次台 */
        break;
    case RC_I_NET_STATION:
    {
        int cat = 0;
        uint8_t rsrc = (s_exec.c >= 0 && s_exec.c < NSRC_N) ? (uint8_t)s_exec.c : netradio_get_src();
        if (!netResolveCat(rsrc, (int)s_exec.a, &cat))
        {
            execFail("cat_unavail");
            return;
        }
        if (s_exec.b >= netradio_station_count(cat))
        {
            execFail("idx_range");
            return;
        }
        /* FavUI.cpp:238-246 严格同序：先 pack 播放槽 → 挂焦点 → 切页（防 PAGE_ENTER
         * 清槽+挂自动播上次台的竞态，§7.34） */
        netradio_cmd_play(cat, (int)s_exec.b);
        netUiFocusPending(cat, (int)s_exec.b);
        app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        s_exec.cat = cat;
        s_exec.idx = (int)s_exec.b;
        break;
    }
    case RC_I_FAV:
        favUiPlay((int)s_exec.a); /* 公开化后的 FavUI 回放（LVGL 上下文，内部自导航） */
        s_exec.active = false;    /* 单发无确认 */
        s_lastErr[0] = '\0';
        break;
    case RC_I_WD_NAV:
        /* 浏览导航：单发不跳页（方案 §5.2——浏览不动设备屏，播放才跳页）；
         * stale/越界=静默拒回 lastErr（页面 gen 轮询自愈） */
        if (!webdavui_rc_nav_apply((int)s_exec.a))
            execFail("wd_nav");
        else
        {
            s_exec.active = false;
            s_lastErr[0] = '\0';
        }
        break;
    case RC_I_WD_PLAY:
        if (!webdavui_rc_dispatch_play((int)s_exec.a, (uint32_t)s_exec.b))
        {
            execFail("wd_stale"); /* gen 不匹配/越界/未配置：待播槽未挂，无需回滚 */
            break;
        }
        if (app_ui_current_page() != &webdavPage)
            app_ui_go(&webdavPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); /* 页未开：跳页（待播槽已挂，davCreate/tick 消费） */
        else
        {
            s_exec.active = false; /* 页已开：dispatch 内已就地 play_from */
            s_lastErr[0] = '\0';
        }
        break;
    case RC_I_FM_TUNE:
    case RC_I_FM_SEEK:
    case RC_I_FM_PRESET:
    case RC_I_FM_BAND:
    case RC_I_FM_CMD:
        app_ui_go(&radioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); /* 两段式第一步 */
        break;
    default:
        s_exec.active = false;
        break;
    }
}

void rcSuppress(bool on)
{
    s_suppress = on;
    LOG_PRINTF("[RC] suppress=%d (AirPush window)\n", (int)on);
    /* 置旗后任务在下一拍（≤20ms）走协作式自拆出口（rcTask 循环首判）；
     * rcExecTick 在抑制期不 re-arm。等待任务退净由调用方（开窗序列）做。 */
}

static void rcExecTick(lv_timer_t *)
{
    /* 自门控（互审二轮 P0-4）：desired 刚关（OTA suspend 未删 timer 场景）直接清态 */
    if (!s_desired)
    {
        s_exec.active = false;
        return;
    }

    /* 窗口期抑制（v1.3 M1：不 re-arm——开窗序列已收回的 8.2K 必须保持到关窗） */
    if (s_suppress)
    {
        return;
    }

    /* 批3 空闲自降级的重唤醒（互审批3 设计）：任务不在+功能开 → 重建
     * （空闲自拆回收 8.2K 后，浏览器/执行器任一来动即自动回岗）。 */
    {
        TaskHandle_t cur = NULL;
        portENTER_CRITICAL(&s_taskMu);
        cur = s_task;
        portEXIT_CRITICAL(&s_taskMu);
        if (cur == NULL)
        {
            /* 日志节流（2026-11-17）：碎片态重试期每拍打印=刷屏；30s 一条 */
            static uint32_t lastRearmLog = 0;
            uint32_t nowMs = millis();
            if (!lastRearmLog || nowMs - lastRearmLog >= 30000)
            {
                lastRearmLog = nowMs;
                LOG_PRINTLN("[RC] execTick re-arm (task was idle-exited)");
            }
            rcTaskStart();
        }
        else
        {
            /* 停摆诊断（2026-11-17 卡死战役）：任务在但循环心跳停滞 >5s → 30s 一条
             * 现场（相位/在途连接/事件流/栈水位），用于定位「监听口在但永不 accept」。
             * 只诊断不杀戮：卡住的持锁者是谁由 [RC] status lock TIMEOUT 行指名。 */
            uint32_t last = s_loopMs;
            uint32_t nowMs = millis();
            if (last && nowMs - last > 5000)
            {
                static uint32_t lastStallLog = 0;
                if (!lastStallLog || nowMs - lastStallLog >= 30000)
                {
                    lastStallLog = nowMs;
                    LOG_PRINTF("[RC] task STALL %ums phase=%u cli=%d ev=%d hwm=%u\n",
                               (unsigned)(nowMs - last), (unsigned)s_loopPhase,
                               rcHttpClientConnected() ? 1 : 0, rcEvActive() ? 1 : 0,
                               (unsigned)uxTaskGetStackHighWaterMark(cur));
                }
            }
        }
    }

    /* ---- WiFi ensure（复用 wifiPrioKick 的 LVGL 契约；FAIL 5s 退避重踢） ---- */
    if (WiFi.status() != WL_CONNECTED)
    {
        uint32_t now = millis();
        if (s_lastKickMs == 0 || now - s_lastKickMs >= 5000)
        {
            s_lastKickMs = now;
            wifiPrioKick(); /* 占用门/在途合并内部处理；拒收=网络被他方持有，5s 后再试 */
        }
    }
    else
    {
        s_lastKickMs = 0;
    }

    /* ---- 在途意图推进 ---- */
    if (s_exec.active)
    {
        if (s_exec.holding)
        {
            /* 本地优先：500ms 内有本地输入则继续挂起（不计重试） */
            if (millis() - app_ui_last_input_ms() < RC_LOCAL_INPUT_MS) return;
            s_exec.holding = false;
        }
        if (!s_exec.dispatched)
        {
            execDispatch(); /* 主命令下发（holding 恢复拍同路，P1-1 收口） */
            s_exec.dispatched = true;
            if (!s_exec.active) return; /* FAV 单发 / 校验失败已收口 */
        }
        s_exec.tries++;
        if (execTargetReached(s_exec.type))
        {
            if (s_exec.phase == 0 && (s_exec.type == RC_I_FM_TUNE || s_exec.type == RC_I_FM_SEEK ||
                                      s_exec.type == RC_I_FM_PRESET || s_exec.type == RC_I_FM_BAND))
            {
                /* 两段式：页面已到，落命令 */
                switch (s_exec.type)
                {
                case RC_I_FM_TUNE:
                    radio_cmd_tune((uint8_t)s_exec.a, (uint32_t)s_exec.b);
                    break;
                case RC_I_FM_SEEK:
                    radio_cmd_seek(s_exec.a != 0);
                    break;
                case RC_I_FM_PRESET:
                    radio_cmd_preset_load((int)s_exec.a + 1); /* 内部 1 基 */
                    break;
                case RC_I_FM_BAND:
                    radio_cmd_band((uint8_t)s_exec.a);
                    break;
                case RC_I_FM_CMD: /* 收音机设置批（子命令码与 rcHandle 同套）：1=step 2=bw 3=den 4=squelch 5=autoscan */
                    if (s_exec.a == 1) radio_cmd_step((uint16_t)s_exec.b);
                    else if (s_exec.a == 2) radio_cmd_bw((uint8_t)s_exec.b);
                    else if (s_exec.a == 3) radio_cmd_den((uint8_t)s_exec.b);
                    else if (s_exec.a == 4) radio_cmd_squelch((uint8_t)s_exec.b);
                    else if (s_exec.a == 5) radio_cmd_autoscan();
                    break;
                }
                s_exec.phase = 2; /* 命令已落（队列投递即完成语义） */
                s_exec.active = false;
                return;
            }
            s_exec.active = false; /* 确认达成 */
            s_lastErr[0] = '\0';
            return;
        }
        if (s_exec.tries > RC_EXEC_MAX_RETRY)
        {
            execFail("nav_timeout");
            return;
        }
        /* 未达：再踢一次目标页（app_ui_go 节流丢弃的下拍重试，castConsumeTakeover 同款） */
        if (s_exec.type == RC_I_SRC_FM || s_exec.type == RC_I_FM_TUNE ||
            s_exec.type == RC_I_FM_SEEK || s_exec.type == RC_I_FM_PRESET ||
            s_exec.type == RC_I_FM_BAND)
            app_ui_go(&radioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (s_exec.type == RC_I_SRC_NET || s_exec.type == RC_I_NET_STATION)
            app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        else if (s_exec.type == RC_I_WD_PLAY)
            app_ui_go(&webdavPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        return;
    }

    /* ---- 取新意图 ---- */
    RcIntent it;
    if (!s_intentQ || xQueueReceive(s_intentQ, &it, 0) != pdTRUE) return;
    if (rcGateBusy())
    {
        snprintf(s_lastCmd, sizeof(s_lastCmd), "-");
        snprintf(s_lastErr, sizeof(s_lastErr), "busy");
        return; /* OTA/配网/闹钟/开机页：绝不拽页（互审 P1-1） */
    }
    memset(&s_exec, 0, sizeof(s_exec));
    s_exec.active = true;
    s_exec.type = it.type;
    s_exec.a = it.a;
    s_exec.b = it.b;
    s_exec.c = it.c;
    s_exec.cat = -1;
    s_exec.dispatched = false;
    /* 本地优先：起手先过保护窗（挂起拍不增 tries；恢复拍经 execDispatch 下发主命令） */
    if (millis() - app_ui_last_input_ms() < RC_LOCAL_INPUT_MS)
    {
        s_exec.holding = true;
        return;
    }
    execDispatch();
    s_exec.dispatched = true;
}

/* ===== 生命周期 ===== */
static void rcSetDesired(bool en, bool persist)
{
    if (persist) disp_set_rc(en ? 1 : 0);
    s_desired = en;
    if (en)
    {
        g_wifiHoldBits |= WIFI_HOLD_RC; /* rc 开启=WiFi 常驻（hold 位纪律：位持有方负责释放） */
        /* RC 开启=退出 modem sleep（2026-11-15 加载慢根修）：DTIM 省电节奏把 RC
         * 响应拖到秒级（keep 窗省电臂已加 RC 在持守卫，双保险）；设备市电/USB
         * 供电，省电无意义。 */
        if (WiFi.status() == WL_CONNECTED)
            WiFi.setSleep(false);
        webdavui_rc_init(); /* RC 桥静态互斥预热（幂等；WebDAV 页签方案 §6.5） */
        rcTaskStart();
        if (!s_execTimer) /* LVGL 上下文才可建（调用方保证） */
            s_execTimer = lv_timer_create(rcExecTick, RC_EXEC_TICK_MS, NULL);
    }
    else
    {
        g_wifiHoldBits &= (uint8_t)~WIFI_HOLD_RC; /* 释放收尾交给既有空闲关网机制 */
        if (s_execTimer)
        {
            lv_timer_del(s_execTimer);
            s_execTimer = NULL;
        }
        s_exec.active = false;
        /* rcTask 自循环发现 off 自拆（此处不删任务——互审 P0-4） */
    }
}

void rc_ui_init(void)
{
    if (!s_intentQ)
        s_intentQ = xQueueCreate(4, sizeof(RcIntent));
    if (disp_rc() != 0)
        rcSetDesired(true, false); /* NVS 已是开值，不重写 */
    LOG_PRINTF("[RC] init desired=%d\n", (int)s_desired);
}

void rc_apply_enabled(bool en)
{
    rcSetDesired(en, true);
    LOG_PRINTF("[RC] apply %d\n", (int)en);
}

bool rc_desired(void) { return s_desired; }
bool rc_server_running(void) { return rcHttpRunning(); }

void rc_ota_suspend(void)
{
    /* netSvc 上下文安全：只落旗+清 hold（幂等；rc 关闭态=空操作） */
    if (!s_desired) return;
    s_desired = false;
    g_wifiHoldBits &= (uint8_t)~WIFI_HOLD_RC;
    LOG_PRINTLN("[RC] ota suspend");
}

bool rc_ota_idle(void) { return !rcHttpRunning(); }

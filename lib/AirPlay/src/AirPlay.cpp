/**
 * @file AirPlay.cpp
 * @brief 门面实现：上游 main.c 启动序列的库化 + 三音源会话仲裁（P2）
 *
 * 仲裁（RTSP 事件回调，PLAYING/DISCONNECTED 驱动；docs/AirPlay接收方案.md §6.3）：
 *   PLAYING：先调上层仲裁钩子（停网收/停 FM/功放 amp_hold/DAC 电源 IO14——真入口
 *            radio_cmd_amp_hold/radio_cmd_power/netradio_cmd_stop，由 AirPlayUI 实现，
 *            协议库不反向依赖音源层）→ audio_output_start（案 c 自建 I2S 通道）→
 *            STREAMING；
 *   DISCONNECTED：audio_output_stop → 仲裁钩子(false) 还功放/DAC → ADVERTISING。
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "AirPlay.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include <stdio.h>
#include <string.h>
#include <Preferences.h> /* NVS airplay/name 设备名读取（start 生效序解析） */

/* 上游 C 头无 __cplusplus 守卫：C++ 侧必须整体 extern "C"（防 name mangling 失配） */
extern "C" {
#include "ap_settings.h"
#include "ap_dac.h"
#include "ap_wifi.h"
#include "mdns_airplay.h"
#include "ptp_clock.h"
#include "rtsp_server.h"
#include "rtsp_events.h"
#include "audio_output.h"
#include "audio_receiver.h"
#include "hap.h"
#include "playback_control.h" /* DACP 反控初始化（107 崩溃修复：漏调=dacp s_mutex NULL→连接必崩） */
#include "dacp_client.h"      /* dacp_deinit（2.23.132 全停归还） */
#include "mdns.h"          /* mdns_free（mdns_airplay_deinit 兜底注销用） */
#include "nvs.h"           /* 接收开关 airplay/en */
void mdns_airplay_deinit(void); /* 上游缺省，本库补（文件尾 weak 定义） */
}
#include "rtsp_meta_merge.h" /* §7.7.2 C3 元数据合并语义（本项目纯头，C++ 侧直引） */

AirPlayState AirPlay::s_state = AirPlayState::IDLE;
AirPlay::StateCb AirPlay::s_cb = nullptr;
AirPlay::ArbitrateFn AirPlay::s_arbitrate = nullptr;
AirPlay::TrackCb AirPlay::s_trackCb = nullptr;
bool AirPlay::s_clientConnected = false; /* 发送端 TCP 在途（跨任务，bool 原子级） */
static char s_metaTitle[64] = ""; /* METADATA 事件缓存（RTSP 任务写/UI 读，撕裂无害级） */
static char s_metaArtist[64] = ""; /* 2.23.143 播放页改版：独立字段暴露 */
static char s_metaAlbum[64] = "";
static uint32_t s_metaDurSec = 0;
static uint32_t s_metaPosSec = 0;
static void apMetaClear(void); /* C4 清残留（定义在事件回调段；sink/abort 前置引用） */
static char s_devName[64] = "MyRadio"; /* start 时生效的设备名（页面对照显示；deviceName()） */

const char *AirPlay::deviceName() { return s_devName; }

/* ===== RTSP 事件 → 三源仲裁（音源/功放/DAC 细节在上层钩子） ===== */
void AirPlay::rtspEventSink(int evInt)
{
    switch ((rtsp_event_t)evInt)
    {
    case RTSP_EVENT_PLAYING:
        ESP_LOGI("AirPlay", "PLAYING：三源仲裁接管");
        /* §7.24 P0-2：协议已停用（含切换退场中）收到迟到 PLAY——不得启动输出/
         * 置 STREAMING；异步拆会话（drop 只置旗+shutdown，client 任务自清）。 */
        if (!enabled())
        {
            ESP_LOGW("AirPlay", "PLAYING rejected: protocol disabled");
            rtsp_server_drop_clients();
            s_clientConnected = false;
            break;
        }
        /* 互审 P0-2：仲裁钩子可拒绝（策略=当前唯一启用协议+非切换窗）。拒绝时
         * 同样不得出声/置态，拆会话让发送端重新发现设备。 */
        if (s_arbitrate && !s_arbitrate(true))
        {
            ESP_LOGW("AirPlay", "PLAYING rejected by arbiter policy");
            rtsp_server_drop_clients();
            s_clientConnected = false;
            setState(AirPlayState::ADVERTISING);
            break;
        }
        /* §7.30：输出级建立失败（I2S 通道/任务起不来）必须拒绝会话——无头会话
         * 会让 audio_buffer 溢出驱逐路径每包执行（历史野指针 panic 形态），
         * 拆会话让发送端重试优于静音挂死。 */
        if (!audio_output_start())
        {
            ESP_LOGE("AirPlay", "PLAYING rejected: audio output unavailable");
            rtsp_server_drop_clients();
            s_clientConnected = false;
            if (s_arbitrate) s_arbitrate(false); /* 归还功放/DAC（ arb 已放行须收回） */
            setState(AirPlayState::ADVERTISING);
            break;
        }
        /* PTP 懒挂点已下沉 C 层（互审 P0-4：rtsp_handlers.c SETUP 尾按
         * protocol_version != 1 判据 init，失败降级不拒会话）——事件层不再
         * 重复 init（幂等无害但语义单一）。 */
        setState(AirPlayState::STREAMING);
        break;
    case RTSP_EVENT_DISCONNECTED:
        ESP_LOGI("AirPlay", "DISCONNECTED：归还音源");
        s_clientConnected = false;
        apMetaClear(); /* §7.7.2 C4：会话真断开清标题残留（暂停=PAUSED 不走此路） */
        audio_output_stop();
        if (s_arbitrate) s_arbitrate(false); /* 还功放/DAC（上层实现） */
        /* 会话期资源收口（轻量化批1，互审 P1-4）：PTP+DACP 随会话结束归还
         * （4.4K+4.6K）；下次 PLAYING/会话懒初始化重建。 */
        ptp_clock_stop();
        dacp_deinit();
        setState(AirPlayState::ADVERTISING);
        break;
    case RTSP_EVENT_CLIENT_CONNECTED:
        ESP_LOGI("AirPlay", "client connected");
        LOG_CPRINTF("[AirPlay] client-connected event (flag=1)\n"); /* 2.26.1 诊断 */
        s_clientConnected = true;
        break;
    case RTSP_EVENT_PAUSED:
        ESP_LOGI("AirPlay", "paused");
        break;
    default:
        break;
    }
}

void AirPlay::abortSession()
{
    if (s_state != AirPlayState::STREAMING) return;
    ESP_LOGI("AirPlay", "abortSession：音源让位");
    s_clientConnected = false; /* 会话已拆，后台宽限可收尾 */
    /* 码审 P2-1：此处不清元数据——abort 只停输出面，RTSP client 仍在线（发送端
     * 不一定重发 itemName，清了=回 AirPlay 标题空白到下一首）；真断开由
     * DISCONNECTED 路径清（C4 主挂点） */
    audio_output_stop();
    if (s_arbitrate) s_arbitrate(false);
    /* 轻量化批1（L-A11/L-A15 硬判据）：被抢占也是会话终结（RTSP client 可能仍
     * 在线，但输出面已停、音频会话已让位）——会话期资源同步收口；RTSP 重连/
     * PLAYING 会懒重建。P0-2 删除复活点后此处 stop 不会被覆盖。 */
    ptp_clock_stop();
    dacp_deinit();
    setState(AirPlayState::ADVERTISING); /* mDNS 广播保持，下次投流直接来 */
}

const char *AirPlay::metaTitle() { return s_metaTitle; }
const char *AirPlay::metaArtist() { return s_metaArtist; }
const char *AirPlay::metaAlbum() { return s_metaAlbum; }
uint32_t AirPlay::metaDurSec() { return s_metaDurSec; }
uint32_t AirPlay::metaPosSec() { return s_metaPosSec; }

/* ===== §7.25 设备端反向控制（DACP）=====
 * 握手期 RTSP 头里的 DACP-ID + Active-Remote 由 rtsp_server 存入 dacp_client；
 * 无有效会话（非 iPhone/未握手）直接返回 false，UI 提示。 */
bool AirPlay::remotePlayPause(void)
{
    if (!dacp_control_ready())
        return false;
    dacp_send_playpause();
    LOG_CPRINTF("[AirPlay] dacp playpause\n");
    return true;
}

bool AirPlay::remoteNext(void)
{
    if (!dacp_control_ready())
        return false;
    dacp_send_next();
    LOG_CPRINTF("[AirPlay] dacp next\n");
    return true;
}

bool AirPlay::remotePrev(void)
{
    if (!dacp_control_ready())
        return false;
    dacp_send_prev();
    LOG_CPRINTF("[AirPlay] dacp prev\n");
    return true;
}

void AirPlay::debugSetDacpPort(uint16_t port)
{
    dacp_debug_set_port(port);
}

void AirPlay::streamStats(uint32_t *recv, uint32_t *decoded, uint32_t *drop,
                          uint32_t *underrun)
{
    audio_stats_t st = {};
    audio_receiver_get_stats(&st);
    if (recv) *recv = st.packets_received;
    if (decoded) *decoded = st.packets_decoded;
    if (drop) *drop = st.packets_dropped;
    if (underrun) *underrun = st.buffer_underruns;
}

/* 2.23.117 停滞灯塔（定义在 audio_stream_realtime.c，接收任务写） */
extern volatile int g_apRecvStage;
extern volatile int64_t g_apRecvStageUs;
int AirPlay::recvStage() { return g_apRecvStage; }
long long AirPlay::recvStageUs() { return (long long)g_apRecvStageUs; }

/* §13.6 真播位（timing 引擎；RTSP PAUSE 翻假——state 不随暂停迁移） */
bool AirPlay::timingPlaying() { return audio_receiver_stream_playing(); }
/* §7.19 验收基建：listener 存活判据（心跳 3s 内 + 门面态非 IDLE） */
bool AirPlay::listenerRunning() { return rtsp_server_listening(); }
/* §7.20：listener 被动恢复——仅重启 accept 任务。
 * 严禁走 AirPlay::stop()/start()：那会注销/重播 mDNS，iPhone 见设备重连即触发
 * 抢播（2026-10-22 灾难机制）。mDNS 注册与已建立会话不受影响。 */
bool AirPlay::restartListener()
{
    esp_err_t e = rtsp_server_start(); /* 仅建 accept 任务（非阻塞）；下拍 health 复验 */
    LOG_PRINTF("[cast] heal ap: rtsp accept rebuild rc=%d\n", (int)e);
    return e == ESP_OK;
}
bool AirPlay::listenerAlive()
{
    uint32_t hb = rtsp_server_heartbeat_ms();
    if (hb == 0 || !rtsp_server_listening())
        return false;
    uint32_t now = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
    return (now - hb) < 3000;
}

/* 启动失败取证（2026-10-16 真机「接收已关闭」无法打开：状态行只见 IDLE 不见死因，
 * 上屏 err+阶段让用户免串口报障——NVS 满写密钥/RTSP 任务/流 OOM 等均在此暴露） */
static int s_startErr = 0; /* esp_err_t 码值，0=成功或未试过 */
static const char *s_startErrStage = "";

int AirPlay::lastStartErr() { return s_startErr; }
const char *AirPlay::lastStartStage() { return s_startErrStage; }

/* 2.23.127：enabled 的 RAM 镜像（-1=未初始化）——UI tick 500ms 读一次，避免
 * 每拍 nvs open/get 白耗；写路径 setEnabled 同步维护（跨任务手改 NVS 非支持场景） */
static int s_enabledCache = -1;
static void enabledCacheWrite(bool en) { s_enabledCache = en ? 1 : 0; }

/* ===== 窗口模型（v1.3 M1）：侦听意愿（默认 false=mDNS-only）——置前声明，
 * start() 在 rtsp_server_start() 前按此分流；窗口期由 CastSvc openListener 补 RTSP ===== */
static bool s_listenWanted = false;

bool AirPlay::enabled()
{
    if (s_enabledCache < 0)
    {
        nvs_handle_t h;
        uint8_t v = 1; /* 默认开（用户目标=可用；关=显式动作） */
        if (nvs_open("airplay", NVS_READONLY, &h) == ESP_OK)
        {
            nvs_get_u8(h, "en", &v);
            nvs_close(h);
        }
        s_enabledCache = v != 0 ? 1 : 0;
    }
    return s_enabledCache != 0;
}

void AirPlay::setEnabled(bool en)
{
    nvs_handle_t h;
    if (nvs_open("airplay", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "en", en ? 1 : 0);
    nvs_commit(h);
    nvs_close(h);
    enabledCacheWrite(en); /* 2.23.127：同步 RAM 缓存（enabled() 镜像） */
}

static void apMetaClear(void)
{
    /* §7.7.2 C4：会话终结/让位/服务收停清残留（含 pos/dur，互审 P2-1）——
     * 暂停=PAUSED 事件连接保持不走此路径，标题保留 */
    s_metaTitle[0] = '\0';
    s_metaArtist[0] = '\0';
    s_metaAlbum[0] = '\0';
    s_metaDurSec = 0;
    s_metaPosSec = 0;
}

static void apOnRtspEvent(rtsp_event_t ev, const rtsp_event_data_t *data, void *user)
{
    (void)user;
    if (ev == RTSP_EVENT_METADATA)
    {
        /* 歌名/歌手缓存（会话页显示；撕裂无害级）。§7.7.2 C3：按事件来源标志合并
         * 而非无条件覆盖——iPhone 周期 progress 事件文本恒空，覆盖=标题被冲空
         * （真机「节目名称空白、进度条在」根因；初版 a91d916 即存在，iOS 26 起
         * 周期 bplist 只带 elapsed 后显形） */
        const rtsp_metadata_t *m = &data->metadata;
        /* §7.25：文本事件=换歌（progress 事件文本恒空）。先于合并触发静音钩子，
         * 给 CastSvc 一个切歌硬件静音窗；同题重复文本不重复触发。 */
        if (m->has_text && m->title[0] && strcmp(m->title, s_metaTitle) != 0 &&
            AirPlay::s_trackCb)
            AirPlay::s_trackCb();
        cast_meta_merge(s_metaTitle, s_metaArtist, s_metaAlbum,
                        &s_metaPosSec, &s_metaDurSec, m);
        if (m->has_text || m->has_progress)
        {
            /* C5：限频取证（下次「没标题」报障有归因据：文本/进度哪路没来） */
            static uint32_t s_lastMetaLogMs = 0;
            uint32_t now = millis();
            if (s_lastMetaLogMs == 0 || now - s_lastMetaLogMs >= 5000)
            {
                s_lastMetaLogMs = now;
                LOG_CPRINTF("[AirPlay] meta: text=%d prog=%d titleLen=%u pos=%lu dur=%lu\n",
                       (int)m->has_text, (int)m->has_progress,
                       (unsigned)strlen(m->title),
                       (unsigned long)s_metaPosSec, (unsigned long)s_metaDurSec);
            }
        }
        return;
    }
    AirPlay::rtspEventSink((int)ev);
}

void AirPlay::setState(AirPlayState st)
{
    if (s_state == st) return;
    s_state = st;
    ESP_LOGI("AirPlay", "state -> %d", (int)st);
    if (st == AirPlayState::STREAMING)
        LOG_CPRINTF("[AirPlay] streaming memory: int %lu largest %lu\n",
               (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
               (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)); /* 段二插桩（互审 P0-1）：会话成本回填 */
    if (s_cb) s_cb(st);
}

float AirPlay::protoVolumeDb() { return ap_compat_get_volume_db(); }

/* 起栈失败的事务化回收（2026-11-05 互审 P0-3）：AirPlay::start 各阶段失败直接
 * return false，此前已 init 的 ptp/hap/receiver/dacp/mdns/rtsp 全不回收——stop()
 * 又只在非 IDLE 态走清理（381 行首行守卫）→ 半启动内存永久滞留；低内存带 3s
 * 重试反复撞失败=泄漏发动机（互审 FAIL 主据）。本函数=失败路径的幂等回收，仅
 * 在 IDLE 态执行（ADVERTISING/STREAMING 归 stop() 管）；各 stop 接口本身幂等 */
static void apStartCleanupPartial(void)
{
    if (AirPlay::state() != AirPlayState::IDLE) return;
    rtsp_server_stop();
    rtsp_events_unregister(apOnRtspEvent);
    apMetaClear();
    mdns_airplay_deinit();
    audio_receiver_stop();
    ptp_clock_stop();
    dacp_deinit();
    LOG_CPRINTF("[AirPlay] partial-start cleaned (int %lu)\n",
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}

bool AirPlay::start(const char *deviceName)
{
    if (s_state != AirPlayState::IDLE) return true;
    if (!wifi_is_connected())
    {
        ESP_LOGW("AirPlay", "WiFi 未连，跳过启动");
        s_startErr = 0x102; /* ESP_ERR_INVALID_STATE 码值 */
        s_startErrStage = "wifi";
        return false;
    }
    s_startErr = 0;
    s_startErrStage = "";
    LOG_CPRINTF("[AirPlay] start memory baseline: int %lu psram %lu\n",
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    /* 2.23.110 取证：AirPlay 相关 TAG 提 INFO（固件默认 ERROR 把握手全链滤掉）。
     * 2.26.13 日志门（docs/全局日志门方案.md §2.3）：TAG 提级须经门——注册
     * refresher 即按当前门态应用一次（gate 开=INFO / 关=ERROR 保留错误级取证
     * 底线），此后运行期（设置页/~log）切门自动跟随，无需重启。 */
    logGateSetTagRefresher([](int lvl) {
        static const char *tags[] = {"rtsp_handlers", "rtsp_server", "audio_rt",
                                     "ntp_clock",     "mdns_airplay", "hap",
                                     "dacp",          "playback_ctrl", "AirPlay",
                                     "ap_output",     "ap_settings", "audio_time",
                                     "audio_dec",     "audio_buf"};
        for (size_t i = 0; i < sizeof(tags) / sizeof(tags[0]); i++)
            esp_log_level_set(tags[i], (esp_log_level_t)lvl);
    });
    /* §7.7.1 C1（真机「信号名不带 MAC 后缀」根因）：settings_init 必须先于名字
     * 解析——它从 NVS 读 name（读不到 strcpy "MyRadio"）无条件覆盖 compat RAM
     * 名，原时序（先 set_device_info 后 settings_init）把传入名覆盖回裸名，
     * mDNS 广播恒裸 "MyRadio"（160 版「统一后缀」广播侧从未生效）。settings_init
     * 幂等（纯 NVS 读+RAM 写；vol_mb 无顺序依赖） */
    esp_err_t err = settings_init();
    if (err != ESP_OK) { ESP_LOGE("AirPlay", "settings_init %d", err); s_startErr = err; s_startErrStage = "set"; return false; }
    /* 设备名生效序：传入名 > NVS airplay/name（compat 层持久化名）> MyRadio；
     * 解析出最终名记入 s_devName（待连接页对照显示）并下传 compat 层 */
    {
        if (deviceName && deviceName[0])
            snprintf(s_devName, sizeof(s_devName), "%s", deviceName);
        else
        {
            Preferences pn;
            pn.begin("airplay", true);
            String nm = pn.getString("name", "");
            pn.end();
            if (nm.length())
                snprintf(s_devName, sizeof(s_devName), "%s", nm.c_str());
            else
                snprintf(s_devName, sizeof(s_devName), "MyRadio");
        }
        ap_compat_set_device_info(s_devName, nullptr, nullptr); /* WiFi 凭据非 AirPlay 所需（配对走 HAP） */
    }

    /* 轻量化批1（2026-11-06，互审 P0-3/P1-4 修法）：PTP/DACP 从侦听栈移除——
     * PTP 挂 PLAYING（失败降级）、DACP 懒初始化（set_session/set_client_ip 双入口，
     * 均在 mutex 之前）。原两阶段失败目录（"ptp"/"pb"）随移除废止。
     * 历史注记：2.23.106 的「一连接必死机」根因=dacp_set_session 对 NULL 互斥量
     * take——懒初始化后 set_session 进口先 ensure（内建互斥量），同型崩溃不会再现。 */
    err = hap_init(); /* HAP 配对基建（上游 main.c 同款；pair-setup 前置） */
    if (err != ESP_OK) { ESP_LOGE("AirPlay", "hap_init %d", err); s_startErr = err; s_startErrStage = "hap"; apStartCleanupPartial(); return false; }
    /* 会话面 init（output/receiver——receiver 含 1.45MB PSRAM 环+元数据）仅在侦听
     * 意愿时做：mDNS-only 态（v1.3 窗口方案）=可见不服务，切 DLNA 后 stop 归还的
     * 堆形状不含会话面残留（批4 时代完整栈 stop 归还 RTSP 4K 洞=DLNA 可见门
     * largest 8.2K 依赖；mDNS-only 常驻时代该洞由会话面 init 移除保住）——
     * 窗口 openListener 路径补做（下方）。 */
    if (s_listenWanted)
    {
        err = audio_output_init();
        if (err != ESP_OK) { ESP_LOGE("AirPlay", "audio_output_init %d", err); s_startErr = err; s_startErrStage = "out"; apStartCleanupPartial(); return false; }
        err = audio_receiver_init();
        if (err != ESP_OK) { ESP_LOGE("AirPlay", "audio_receiver_init %d", err); s_startErr = err; s_startErrStage = "recv"; apStartCleanupPartial(); return false; }
    }
    err = mdns_airplay_init(); /* 2026-11-05 事务化：mdns_init 不再 ESP_ERROR_CHECK（NO_MEM
                                * abort）、service_add 判重防重试重复注册（互审 P0-3） */
    if (err != ESP_OK) { ESP_LOGE("AirPlay", "mdns_airplay_init %d", err); s_startErr = err; s_startErrStage = "mdns"; apStartCleanupPartial(); return false; }
    rtsp_events_register(apOnRtspEvent, nullptr); /* 会话事件→仲裁（钩子须已在 start 前 set） */
    /* 窗口模型（v1.3）：侦听意愿 false=mDNS-only start（手机可见、连接被拒——
     * 互审 P1-10 mDNS 常驻禁令；窗口期 openListener() 补 RTSP） */
    if (s_listenWanted)
    {
        err = rtsp_server_start();
        if (err != ESP_OK) { ESP_LOGE("AirPlay", "rtsp_server_start %d", err); s_startErr = err; s_startErrStage = "rtsp"; apStartCleanupPartial(); return false; }
    }

    setState(AirPlayState::ADVERTISING);
    return true;
}

void AirPlay::setListenWanted(bool wanted) { s_listenWanted = wanted; }

bool AirPlay::openListener()
{
    if (!wifi_is_connected())
        return false;
    if (rtsp_server_listening())
        return true; /* 幂等 */
    /* 会话面 init 补做（mDNS-only start 跳过的；幂等——receiver 环有 pool 守卫） */
    if (audio_output_init() != ESP_OK)
        return false;
    if (audio_receiver_init() != ESP_OK)
        return false;
    esp_err_t err = rtsp_server_start();
    if (err != ESP_OK)
    {
        ESP_LOGE("AirPlay", "openListener rtsp_server_start %d", err);
        return false;
    }
    LOG_CPRINTF("[AirPlay] listener opened (window)\n");
    return true;
}

void AirPlay::closeListener()
{
    s_listenWanted = false;
    if (rtsp_server_listening())
    {
        rtsp_server_stop();
        LOG_CPRINTF("[AirPlay] listener closed (window)\n");
    }
}

bool AirPlay::listenerUp() { return rtsp_server_listening(); }

/* 会话面收（窗口关窗序列用；不动 mDNS/RTSP listener——stop() 的会话面子集） */
void AirPlay::sessionTeardown()
{
    apMetaClear();
    if (s_state == AirPlayState::STREAMING)
    {
        audio_output_stop();
        if (s_arbitrate) s_arbitrate(false);
        setState(AirPlayState::ADVERTISING); /* mDNS 还在：回广播态非 IDLE */
    }
    audio_receiver_stop();
    ptp_clock_stop();
    dacp_deinit();
}

void AirPlay::stop()
{
    if (s_state == AirPlayState::IDLE) return; /* 未起过：mDNS/RTSP 句柄无效，防 free 未 init 崩 */
    s_clientConnected = false;
    s_listenWanted = false; /* 窗口模型：整栈停=侦听意愿复位（下次 start 按 castSvc 语义重置） */
    /* 2.23.132 归还对账基线（start 前打 baseline，此处对差值=泄漏取证） */
    size_t intBefore = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t psrBefore = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    rtsp_server_stop();
    rtsp_events_unregister(apOnRtspEvent);
    apMetaClear(); /* §7.7.2 C4：服务收停清残留（置于注销后防 RTSP 任务回写） */
    if (s_state == AirPlayState::STREAMING)
    {
        audio_output_stop();
        if (s_arbitrate) s_arbitrate(false);
    }
    mdns_airplay_deinit();
    audio_receiver_stop();
    ptp_clock_stop(); /* 2.23.132：PTP 任务/socket 此前 stop 后常驻（接口现成未接线） */
    dacp_deinit();    /* 2.23.132：DACP worker/队列/互斥量归还（新增 deinit） */
    setState(AirPlayState::IDLE);
    LOG_CPRINTF("[AirPlay] stop memory: int %lu->%lu psram %lu->%lu\n",
           (unsigned long)intBefore,
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned long)psrBefore,
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

/* §7.24 P0-1：栈退净判据——IDLE（stop 已跑完）+ 无在途 client 声明 + RTSP
 * client 任务槽全空（closure 完成）。协议切换状态机只认这个口，不认 stop 返回。 */
bool AirPlay::drained()
{
    return s_state == AirPlayState::IDLE && !s_clientConnected &&
           rtsp_server_client_count() == 0;
}

/* mdns_airplay_deinit：上游缺省，本库补一个（mdns_free 兜底注销） */
extern "C" __attribute__((weak)) void mdns_airplay_deinit(void)
{
    mdns_free();
}

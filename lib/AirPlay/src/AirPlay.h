/**
 * @file AirPlay.h
 * @brief AirPlay 接收门面（lib/AirPlay）：上游 airplay-esp32 协议核心的启动/停止
 *
 * 移植自 rbouteiller/airplay-esp32（Non-commercial license，UPSTREAM_LICENSE），
 * 裁剪面与适配层见 docs/AirPlay接收方案.md §6.1/§6.2。
 * 会话事件回调抛给 UI/音频仲裁（AirPlayUI 会话页、AudioI2S 交接）。
 */
#pragma once
#include <stdint.h>
#include <functional>

enum class AirPlayState
{
    IDLE = 0,      /* 未启动（mDNS 不广播） */
    ADVERTISING,   /* 广播中，等待发送端连接 */
    STREAMING,     /* RTSP 会话建立、音频流中 */
};

class AirPlay
{
public:
    using StateCb = void (*)(AirPlayState st);
    /* 会话仲裁钩子（PLAYING=true 接管：停音源+功放 amp_hold+DAC 电源 IO14；
     * false=归还。由上层（AirPlayUI）注入——协议库不反向依赖音源层。
     * 返回值（§7.24 互审 P0-2）：true=允许本次接管；false=策略拒绝（协议已停用/
     * 正在切换）——调用方不得启动输出/置 STREAMING，并异步拆会话。 */
    using ArbitrateFn = bool (*)(bool playing);
    static void setArbitration(ArbitrateFn fn) { s_arbitrate = fn; }
    /* 栈退净判据（§7.24 P0-1）：IDLE + 无在途 client + client 任务槽全空。
     * 协议切换必须等它 true 才能起另一协议（防双栈短暂并存）。 */
    static bool drained();
    /* 启动（WiFi 已连后调）：注入设备名→settings/ptp/output/mDNS/RTSP 全链起 */
    static bool start(const char *deviceName);
    static void stop();
    static AirPlayState state() { return s_state; }
    static bool streaming() { return s_state == AirPlayState::STREAMING; } /* 音源互拦查询（网收/FM 让位接此口） */
    /* timing 引擎真播位（§13.6：RTSP PAUSE 翻假/PLAY 翻真——state 不随暂停迁移，
     * 光盘动画等「真在放」判据用此口而非 streaming()） */
    static bool timingPlaying();
    /* §7.19 验收基建：listener 存活（心跳新鲜<3s 且 running/socket 在） */
    static bool listenerAlive();
    static bool listenerRunning();
    /* §7.20 八步③：只重建 RTSP accept 链（任务）——保留 mDNS 注册，禁整栈启停 */
    static bool restartListener();
    /* ===== 窗口模型（v1.3，docs/AirPlay会话式按需开启方案.md §2/§3）===== */
    /* 侦听意愿：协议已选期 false=start 只挂 mDNS（mDNS-only 态，state=ADVERTISING
     * 但无 RTSP listener）；窗口期 true=start 含 RTSP。默认 false。 */
    static void setListenWanted(bool wanted);
    /* 窗口开启：起 RTSP listener（幂等；start 未跑过则须先 start——调用方保证） */
    static bool openListener();
    /* 窗口关闭：停 RTSP listener+复位侦听意愿（**不动 mDNS**——互审 P1-10 禁令）；
     * 会话面由调用方先走 sessionTeardown() */
    static void closeListener();
    static bool listenerUp(); /* RTSP listener 在（rtsp_server_listening 包装） */
    /* 会话面收（输出/接收任务/PTP/DACP/元数据），不动 mDNS 与 RTSP listener——
     * 关窗序列用（TEARDOWN 后状态回 ADVERTISING=mDNS-only，非 IDLE） */
    static void sessionTeardown();
    /* 发送端 TCP 连接在途（RTSP CLIENT_CONNECTED..DISCONNECTED 间）：
     * 后台宽限收尾凭它让位（握手中/暂停中的会话不可杀） */
    static bool clientConnected() { return s_clientConnected; }
    /* 会话音频统计（2.23.109 无声取证；114 加 decoded：收涨解不涨=解码/解密层拦，
     * 收解涨断涨=输出侧断供，收解涨断零仍无声=I2S/DAC 尾段） */
    static void streamStats(uint32_t *recv, uint32_t *decoded, uint32_t *drop,
                            uint32_t *underrun);
    /* 接收任务停滞灯塔（2.23.117）：stage 0=循环 1=收包 2=重传 3=解密 4=解码；
     * stageUs 为进入该阶段的 esp_timer 时刻——陈旧=卡死在该调用内 */
    static int recvStage();
    static long long recvStageUs();
    /* 只拆当前投流会话（用户改听网收/FM 时让位），mDNS 广播保持 */
    static void abortSession();
    /* §7.25 曲目变更钩子（iPhone 换歌/下一首时由 METADATA 文本事件触发；用于
     * 设备端切歌硬件静音窗——协议库不反向依赖静音层，由 CastSvc 注入） */
    using TrackCb = void (*)(void);
    static void setTrackChangeHook(TrackCb fn) { s_trackCb = fn; }
    static TrackCb s_trackCb;
    /* §7.25 设备端反向控制（DACP）：返回 false=当前会话无 DACP 控制通道
     * （非 iPhone/未握手/已断开），UI 据此提示「手机不支持遥控」 */
    static bool remotePlayPause(void);
    static bool remoteNext(void);
    static bool remotePrev(void);
    static void debugSetDacpPort(uint16_t port); /* 测试专用：跳过 mDNS 指定端口 */
    /* 接收开关（NVS airplay/en，默认开=1；sim 桩内存态） */
    static bool enabled();
    static void setEnabled(bool en);
    /* 最近一次 start 失败的 err 码（esp_err_t 码值，int 承载防 IDF 头进 sim 链）
     * 与阶段短标（wifi/set/ptp/hap/out/recv/rtsp；上屏诊断用，ESP_OK=成功或未试过） */
    static int lastStartErr();
    static const char *lastStartStage();
    /* 当前设备名（start 时生效名：传入名>NVS airplay/name>MyRadio；待连接页对照显示） */
    static const char *deviceName();
    /* 当前歌名（RTSP METADATA 事件缓存；跨任务撕裂无害级，对齐项目成规；空串=无） */
    static const char *metaTitle();
    static const char *metaArtist(); /* DMAP asar（2.23.143 播放页改版暴露） */
    static const char *metaAlbum();  /* DMAP asal */
    static uint32_t metaDurSec();    /* 曲目总时长秒（元数据携带时；0=未知） */
    static uint32_t metaPosSec();    /* 播放位置秒（元数据携带时；0=未知） */
    static void onState(StateCb cb) { s_cb = cb; }
#ifdef SIM_BUILD
    static void simSetState(AirPlayState st) { s_state = st; } /* sim 场景注态专用（真机不编） */
#endif
    static void rtspEventSink(int ev); /* RTSP 事件统一入口（回调经此进私有态机） */
    /* 协议层音量（dB -30..0，RTSP SET_PARAMETER 下发），仲裁桥接读 */
    static float protoVolumeDb();

private:
    static AirPlayState s_state;
    static StateCb s_cb;
    static ArbitrateFn s_arbitrate;
    static bool s_clientConnected;
    static void setState(AirPlayState st);
};

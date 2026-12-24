/**
 * @file NetRadio.h
 * @brief 网络收音机任务层（ESP32-audioI2S vendor 库 + WiFi；docs/网络收音机方案.md v1.1 + 配置文件支持 v2.1）
 *
 * 架构对齐 lib/Radio：netRadioTask 独占 Audio/WiFi（core 0），UI 只经命令队列投递、
 * 经 netradio_get_status() 读快照，绝不直接碰硬件；本模块不含 LVGL（UI 在 lib/NetRadioUI）。
 * 生命周期（懒启动）：首次 page_enter 建任务并连 WiFi；page_leave 停流断 WiFi 回收
 * 内存，任务保留待重用。与 SI4732 互斥：进页/播放前 radio_cmd_power(false) +
 * radio_cmd_amp_hold(true) 接管功放（静音闸门；进页侧由任务循环 500ms 周期重发兜底，
 * §11.2），离页 amp_hold(false) 交还，SI4732 复电由 Radio 既有 PP_ENTER 路径负责。
 *
 * v2.1 电台数据：分类表（NetConfigData.h 生成，2 类 107 行）+ 分类/每类台位 NVS 记忆。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

/* WiFi 候选凭证与会话归属已迁 lib/WifiCreds（NetRadio/Weather 共享，
 * docs/日历天气方案.md §3.3）：APP_WIFI_CREDS / g_wifiOwner */
#include "WifiCreds.h"

/* ===== 状态快照（UI 唯一数据源；netradio_get_status 线程安全） ===== */
enum NetWifiState : uint8_t
{
    NW_OFF = 0,    /* 会话外/已关闭 */
    NW_CONNECTING, /* 连接中 */
    NW_CONNECTED,  /* 已连接 */
    NW_FAILED      /* 连接失败（重试中） */
};
enum NetPlayState : uint8_t
{
    NP_IDLE = 0,      /* 未播放 */
    NP_CONNECTING,    /* 连台/缓冲中 */
    NP_PLAYING,       /* 播放中 */
    NP_RECONNECT,     /* 断流重连中 */
    NP_PAUSED         /* 暂停（单击切换） */
};

struct NetRadioStatus
{
    uint8_t wifiState;   /* NetWifiState */
    uint8_t playState;   /* NetPlayState */
    int16_t catIdx;      /* 当前分类 idx（-1=未选；可为 QTFM 虚拟段 120..151；ext 会话恒 -1） */
    int16_t stationIdx;  /* 分类内台 idx（-1=未选；台表扩容后 >127，v2 int16；ext 会话恒 -1） */
    char stationName[48];
    char streamTitle[96]; /* ICY StreamTitle，已 ASCII 降级（方案 3.1） */
    char codec[8];        /* mp3/aac（audio_info 捕获，可能为空） */
    uint16_t bitrateKbps;
    uint32_t playSeconds; /* 当前台累计播放秒数（暂停不计） */
    uint32_t extDurSec;   /* ext 外源会话曲目总时长秒（0=未知；getAudioFileDuration，DLNA 进度条用） */
    uint32_t fileDurSec;  /* 当前音频文件总时长秒（ext/播客/WebDAV 文件通用；0=直播/未知；RC 进度条用） */
    bool fileSeekable;    /* 当前文件可定位（时长>0 且流形态支持 Range；RC seek 端点判据） */
    uint16_t bufferKB;    /* 输入缓冲已填充 KB（底栏缓冲池条） */
    uint16_t bufferTotalKB;
    uint8_t bufferPct;    /* 0~100 */
    uint8_t vuLeft;       /* 左声道电平 0~127（库内置 VU 采样器） */
    uint8_t vuRight;      /* 右声道电平 0~127 */
    uint8_t volume;  /* 0~31 音量（VolumeMap 网收槽：统一=gvol/独立=voln；芯片侧经映射落 AudioI2S 0~21，分源方案） */
    bool muted;
    uint8_t retryCount; /* WiFi 重试次数（本次会话） */
    char errInfo[48];
    uint32_t heapFree; /* 内部 RAM（采样值） */
    uint8_t src;       /* 播放源（NetSrc 枚举；NetRadioUI.h 前向可见，方案 §3.2/§5） */
};

/* ===== 生命周期 ===== */
void netradio_init(void);          /* 建队列/快照/NVS（幂等；main.cpp setup 调用） */
uint32_t netradio_cmd_page_enter(void);  /* 懒启动任务+连 WiFi；返回会话代际（UI 保存） */
void netradio_cmd_page_leave(uint32_t expectedGen); /* 停流+断 WiFi；代际不符丢弃 */

/* ===== 业务命令（全部非阻塞投递） ===== */
void netradio_cmd_play(int cat, int idx); /* 选中并播放；cat<0 = 上次分类，idx<0 = 上次台
                                             （进页自动播放路径；WiFi 未连时挂 pending） */
void netradio_cmd_stop(void);
/* 2.26.2 订阅强制刷新后的页外恢复：任务死则重建（静态栈）+ 任务内回置 want/bg 运行位
 * + netradio_cmd_play(-1,-1) 全身。false=页外且后台偏好为关/建任务失败。
 * 仅在「刷新前网收在播且页面不活跃」时由 main 调用（docs/播放中刷新订阅方案.md §4.2）。 */
bool netradio_restore_session(void);
/* 2.26.2 订阅强制刷新收尾：重挂 120s keep 锚（清 WIFI_HOLD_SUBSYNC 前调用） */
void netradio_wifi_keep_rearm(void);
void netradio_park_for_window(void); /* M：窗口期停车退栈（STOP+collect+任务退栈+栈回收；
                                        页面活跃门旁路；恢复走 netradio_cmd_play） */
void netradio_cmd_stop_stream(void); /* 六修 §2.A T0：轻量停流（切源/切类先停旧；不动 bg/WiFi/任务） */
void netradio_cmd_playpause(void); /* 播放/暂停切换（单击） */
void netradio_cmd_volume(int v);   /* 0~31 音量（VolumeMap 网收槽；芯片侧映射 0~21，分源方案） */
void netradio_cmd_mute(bool mute);
void netradio_cmd_flush(void);     /* 强制落盘台位记忆（休眠屏障用；无脏值空操作） */

/* ===== 后台播放（v2.16：离页保留播放与 WiFi；§30.2 记忆化） ===== */
void netradio_cmd_bg_play(bool bg); /* 开关后台标志（偏好写 NVS netradio/bg；UI 离页时据此豁免停流/断网） */
bool netradio_bg_playing(void);     /* 后台偏好当前值（菜单值列；=偏好镜像非运行位，§30.2） */
bool netradio_audio_active(void);   /* 流会话持有中（isRunning；Radio PP_ENTER 出声护栏用） */
bool netradio_bg_active(void);      /* 主菜单「网收后台」判据（标题栏方案 §C.5：自播+离页+非 ext 三组合） */
bool netradio_audio_up(void);
/* §7.19 验收基建：会话内首帧 PCM 累计计数（0=尚无真实出声证据） */
uint32_t netradio_first_pcm_seq(void);      /* 音频管线已装载（s_audio 非空；含空闲未播态，§7.1 轻量门/抢占谓词用） */
bool netradio_task_running(void);  /* 网收任务在位（§7.6 v2 刀1：轻量门「任务在位」前提） */
bool netradio_collect_pending(void); /* 终态收集待办/在飞（§7.6 v2：轻量门排他判据） */
bool netradio_audio_gate_ok(void); /* 装载水位门现值（free≥28K 且 largest≥6K；抢占收敛等待早退用） */

/* ===== DAC 电源占用旗（2.23.121；amp_hold 同款全局语义） =====
 * AirPlay 仲裁持有 PCM5102 期间置 1：网收各停播终态的 netDacPower(false) 被门控
 * （防异步停播链把 AirPlay 在用的 DAC 拉断电）。volatile uint8 跨任务单字节原子。 */
extern volatile uint8_t g_dacHold;
void netradio_dac_acquire(void); /* 占用+上电（镜像去重幂等，低→高自带 100ms 稳定窗） */
void netradio_dac_release(void); /* 归还+拉低（清旗后网收时序与无 AirPlay 一致） */
void netradio_debug_mute_dump(void); /* 2.26.14 静音链全量取证转储（'~m' 串口钩子；翻台无声案） */

/* ===== ext 外源会话（DLNA 推送；docs/DLNA音频渲染器方案.md §5.3） =====
 * 语义：ext 会话=无页活动（不置 pageActive）+s_wifiWant 持网+URL 旁路槽播放；
 * 终态（EOF/stall/连接失败/解码失败/被让位/STOP）一律完整收尾（停流+交还功放+
 * DAC 拉低+延时关网窗）并置门闩，DLNA 层经 netradio_ext_ended_consume 轮询得知。
 * 清理写点全表见方案 §5.3.3：选台/PAGE_ENTER/STOP/看门狗停播任一明确意图
 * 即置 EXT_END_SUPERSEDED，防僵尸 URL 重播。 */
enum NetExtEnd : uint8_t
{
    EXT_END_NONE = 0,
    EXT_END_EOF,           /* 文件播完（带 Content-Length 的 web 文件路径） */
    EXT_END_STALL,         /* 断流/看门狗停（文件流语义：坏了就停，不重连） */
    EXT_END_CONNECT_FAIL,  /* connecttohost 3 次失败 */
    EXT_END_DECODE_FAIL,   /* 解码器初始化失败（库内静默 stopSong 的探针兜底） */
    EXT_END_SUPERSEDED     /* 被用户/他源意图让位（选台/进页/STOP/OTA/睡眠） */
};

/* v3.0 WebDAV 立项（docs/WebDAV订阅播放方案.md §3.1-i）：ext 终态按发起者分槽。
 * 双槽各写各读=无竞态（否决 peek+ack：Dlna::tick 500ms 与 WebDav worker 双消费者
 * 对同一原子有 TOCTOU）。DLNA 发起的会话写/读 DLNA 槽，WebDAV 写/读 WEBDAV 槽，
 * 消费者永远只看到自己的终态——修复「Dlna::tick 抢消费 WebDAV 终态致连播随机
 * 失效（仅 DLNA 开启时复现）」与「WebDAV 播放期 DLNA 控制点看到假 PLAYING/手机
 * Pause 误停 WebDAV」两类串台。 */
#define NET_EXT_TAG_DLNA   0
#define NET_EXT_TAG_WEBDAV 1

void netradio_cmd_ext_enter(void); /* 会话 ensure：建任务+WiFi 意图先行（不置 pageActive）+置持有位（§10） */
void netradio_cmd_ext_leave(void); /* §10：持有页离页调用——解除持有位（离页兜底恢复对 wifiWant 的守护）；收尾仍走页面自身的 stop 链 */
void netradio_cmd_play_ext(const char *url, const char *title); /* 外源 URL 播放（latest-wins 槽；=play_ext_ex(tag=DLNA)，Dlna 调用点零改动） */
void netradio_cmd_play_ext_ex(const char *url, const char *title, uint8_t tag); /* v3.0：带发起者 tag（NET_EXT_TAG_*），终态落对应槽 */
void netradio_cmd_pause_set(bool pause); /* 幂等暂停置位（DMR Pause/Play 独立动作，连发不反转） */
void netradio_cmd_seek_ext(uint32_t sec); /* §7.9 刀D：DLNA REL_TIME seek（latest-wins 槽，任务消费；暂停期写入恢复后生效） */
bool netradio_ext_seekable(void); /* §7.9 刀D：ext 流可 seek（任务侧采样：时长>0+Audio seekSupported） */
bool netradio_ext_ended_consume(int *reason); /* 门闩读清（DLNA 槽；老签名=tag DLNA）；false=无终态 */
bool netradio_ext_ended_consume_tag(uint8_t tag, int *reason); /* v3.0：按发起者槽读清（WebDAV worker 用） */
uint8_t netradio_ext_owner(void); /* v3.0：当前（或最近）ext 会话发起者 tag；配合 netradio_ext_active() 组合出「我的会话在跑」谓词 */
void netradio_ext_set_auth(const char *user, const char *pwd); /* v3.1：ext 会话 HTTP Basic 凭据（WebDAV 用；DLNA 不调用=行为不变；doPlay connecttohost 消费） */
/* ext 会话 ID3 快照（2.23.147：控制点不发歌名时从推流 ID3 解出；互斥拷贝。
 * title 非空=有；artist/album 可独立为空。Dlna 播放页显示元数据源） */
bool netradio_ext_id3_get(char *title, size_t tcap, char *artist, size_t acap,
                          char *album, size_t bcap);
bool netradio_ext_active(void); /* ext 会话进行中（含 CONNECTING/PAUSED，STOPPED 收尾后为 false） */

/* ===== 播放页频谱风格（docs/网络收音机频谱风格方案.md §2.2：NVS netradio/specstyle） ===== */
static inline uint8_t netradioSpecStyleSanitize(uint8_t v) { return v > 1 ? 0 : v; } /* 0=柱状 1=山脊线；读写两路共用净化 */
bool netradio_reconnecting(void);   /* 重连窗中（断流自愈加固 §2.3；netlogo 静默窗判据） */
uint8_t netradio_spec_style(void);        /* 当前风格（RAM 镜像权威；NVS 尽力，bg 先例） */
void netradio_cmd_spec_style(uint8_t st); /* 切换+记忆（净化+值不变不写，防连击重复提交） */

/* ===== 界面偏好（docs/网络收音机界面与双击改绑方案.md §2.2：NVS netradio/uipref） ===== */
static inline uint8_t netradioUiPrefSanitize(uint8_t v) { return v > 1 ? 0 : v; } /* 0=列表 1=播放页；读写两路共用净化 */
uint8_t netradio_ui_pref(void);        /* 进页落地界面偏好（RAM 镜像权威；NVS 尽力，specstyle 先例） */
void netradio_cmd_ui_pref(uint8_t v);  /* 切换+记忆（净化+值不变不写，防连击重复提交） */

/* ===== 电台表访问器（只读；数据在 NetConfigData.h，仅本模块可见） ===== */
void netradio_catalog_reload(void); /* 门户目录修改后触发重建（版本比对自动失效） */
int netradio_cat_count(void);
const char *netradio_cat_name(int cat);
int netradio_station_count(int cat);
const char *netradio_station_name(int cat, int idx);
uint32_t netradio_station_cid(int cat, int idx); /* QTFM 台 cid（台标图键；订阅/本地=0，台标图方案 §3：UI 禁自算） */
int netradio_cur_cat(void);            /* 任务侧当前分类（-1=未选；可为 NRC_QTFM_CAT=120） */
int netradio_cur_station(void);        /* 任务侧当前台 idx（-1=未选） */
/* 收藏系统（docs/物理按键与收藏方案.md §9.2）：当前在播台的稳定 id 对
 * （QTFM：catId=虚拟类号 120..132 / stnId=cid u32；本地订阅：ConfigStore 类 id+台 id）。
 * false=无在播台或缓存不可用（调用方按无收藏对象处理） */
bool netradio_cur_ids(uint16_t *catId, uint32_t *stnId);
bool netradio_row_ids(int cat, int idx, uint16_t *catId, uint32_t *stnId); /* 任意行稳定 id 对（收藏列表行心形标，收藏功能补全三轮优化） */
/* QTFM cid 反查（收藏回放存活校验）：命中的台→(虚拟类 cat, 类内 idx)；表外=返回 false
 * （QtfmStations 表数据仅本模块可见口径——防第 4 份拷贝，互审 P1-7） */
bool netradio_qtfm_lookup_cid(uint32_t cid, int *catOut, int *idxOut);

/* ===== 播放源视图（docs/网络收音机播放源与QTFM方案.md §3.2） =====
 * 过滤在任务层做：LOCAL=真实类−订阅类；SUB=订阅类；QTFM=虚拟类（src_cat_at 返回
 * NRC_QTFM_CAT）。UI 列表/恢复反查只走本组 API，不碰 ConfigStore/RbSync 细节。 */
uint8_t netradio_get_src(void);            /* 当前源（快照读；UI 乐观更新+快照确认） */
void netradio_cmd_set_src(uint8_t src);    /* 切源（队列投递；任务侧写 NVS "src"） */
int netradio_src_cat_count(uint8_t src);   /* 视图内分类数 */
int netradio_src_cat_at(uint8_t src, int viewIdx); /* 视图idx→真实cat idx / NRC_QTFM_CAT / -1 */

/* ===== 状态查询 ===== */
void netradio_get_status(NetRadioStatus *out);
/* 有界等待版（2026-11-17 RC 卡死战役）：持锁者停摆时不再永久阻塞 RC 任务；
 * 超时返回 false 且 *out 不变（调用方用缓存值兜底）。 */
bool netradio_get_status_t(NetRadioStatus *out, uint32_t timeoutMs);
void netradio_get_levels(uint8_t *l, uint8_t *r); /* 实时 L/R 电平 0~100（PCM 回调，~40Hz 更新，UI 快速定时器用） */
#define NET_SPECTRUM_BANDS 24                     /* 库 v2-7 内置 FFT 段数（50Hz~16kHz 对数分频） */
void netradio_get_spectrum(uint8_t *out, uint8_t n); /* 24 段频谱快照 0~255（库 FFT，25Hz 更新；无音频全 0） */
bool netradio_page_active(void);       /* 网络收音机会话进行中 */
/* ===== 延时关网（§17.15：退页保关联 WIFI_IDLE_KEEP_MS 再真关；docs/半圆波段轮盘方案.md）===== */
bool netradio_wifi_idle(void);            /* 空闲窗口态（页不活动/无流/非 bg；netSvc/门户转 own 前置查询） */
void netradio_wifi_keep_tick(void);       /* 关网窗消费（终态全收后自 netSvc 主循环每拍调，互审 P0-3） */
void netradio_wifi_release_request(void); /* 请求立即释放空闲窗口（投队列；真占用 no-op；任务已退就地执行） */
int netradio_wifi_ui_state(void);      /* 供 RadioUiHw 顶栏：0=off 1=connecting 2=connected 3=failed */
int netradio_wifi_ui_level(void);      /* 已连接强度档 1~3（RSSI 映射）；未连 0 */

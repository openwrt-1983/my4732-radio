/**
 * @file CastService.h
 * @brief 音频推送服务管理器+中央音频仲裁器（lib/CastSvc；音频推送终极形态方案.md）
 *
 * 职责（方案 §2/§3/§6/§7）：
 *  - 服务生命周期：boot 按两协议 NVS 开关拉起 AirPlay/DLNA 常驻后台服务（与 UI 页
 *    解耦——不进页手机也能搜到）；500ms 保活 tick（WiFi 保障/持网位/Dlna::tick 驱动/
 *    3s 启动重试/抢页消费/交接超时兜底/静音窗释放）。
 *  - 中央仲裁器：owner 单槽（RADIO/NET/AIRPLAY/DLNA），推送接管=IO3 静音窗+DAC 先占
 *    +停传统源（无条件幂等兜底，owner 分流只作遥测）；2s 超时兜底网住一切漏 release。
 *  - 会话准入门：AirPlay RTSP accept/DLNA Play 新建会话前三水位判据，不过门拒绝。
 *  - 抢页：仲裁回调（协议任务）只置旗，tick（LVGL 上下文）例外判定+app_ui_go，
 *    被节流丢弃则旗下拍重试；例外态挂起自愈补跳。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

enum CastOwner : uint8_t
{
    CAST_OWNER_NONE = 0,
    CAST_OWNER_RADIO,  /* 收音机页（FM/AM/SSB） */
    CAST_OWNER_NET,    /* 网络收音机（含 DLNA ext 之外的普通会话） */
    CAST_OWNER_AIRPLAY,
    CAST_OWNER_DLNA,
};

/* ===== §7.24 推送协议单选（2026-10-23 三声源终极目标） =====
 * 设备任意时刻最多启用一种推送协议（另一协议 NVS=0、服务不常驻、不持网）。
 * 枚举仍保留 BOTH 作为「值域占位」：设置页选中它=明确拒绝（资源不足），
 * 永不落盘；未来换硬件恢复双开时只改门面实现。 */
enum CastPushProto : uint8_t
{
    CAST_PUSH_OFF = 0,
    CAST_PUSH_AIRPLAY = 1,
    CAST_PUSH_DLNA = 2,
};
#define CAST_PUSH_BOTH 3 /* 仅 UI 值域占位，cast_set_push_proto 拒绝 */

/* 当前启用协议。旧固件双开遗留（airplay/en 与 dlna/en 同时=1）在此一次性迁移：
 * 保留 AirPlay、关闭 DLNA（用户主力 iPhone），日志 [cast] push proto migrate。 */
CastPushProto cast_push_proto_get(void);
/* 原子切换：先关非目标协议（tick 消费 stop 旗），再开目标协议；BOTH/非法值返回
 * false 且不改任何状态。返回 true 只代表请求已受理，服务起停由 tick 完成。 */
bool cast_set_push_proto(CastPushProto p);

/* 诊断钩子（'~g<n>'，批4 v6 探针专用）：运行期覆盖 AP accept 门（KB；0=恢复默认）。
 * 不落 NVS，重启即默认 36K——发版行为零影响。 */
void cast_debug_ap_gate(uint32_t kb);

/* 启动链挂点：main.cpp setup 尾（LVGL 就绪后）调一次；幂等 */
void cast_svc_init(void);

/* 服务层「想跑/在跑」判据（netSvc own 解耦用，方案 §3.2）：任一协议开关开 */
bool cast_svc_serving(void);

/* 协议开关（设置页/推送页共用；即时生效——关=收会话+stop 由 tick 旗驱动） */
bool cast_airplay_enabled(void);
void cast_set_airplay_enabled(bool en);
bool cast_dlna_enabled(void);
void cast_set_dlna_enabled(bool en);
bool cast_airplay_session_active(void); /* 会话在播（设置页关开关预告 toast 用；
                                         * 包装门面 streaming，UI 层不直依赖协议头） */
bool cast_dlna_session_active(void);
bool cast_wifi_ready(void); /* WiFi 已连（UI「等待网络」态判据；sim 恒 false） */
bool cast_airplay_session_live(void); /* AirPlay 会话存活（accept 到断开；网收 UI
                                         自愈门用——会话存活期网收不得复活抢堆） */
bool cast_airplay_owning(void); /* AirPlay 持有期（take 序列起置 owner，release 清；
                                   含 accept 前的 preempt 期——heal 复活竞态封口：
                                   2.24.11 真机取证 park→heal 复活→释放门超时
                                   =accept 阻塞 2.7s+网收响一声又停） */
bool cast_push_window_active(void); /* 2.26.8：推送窗口（take 起点→真会话结束 release
                                       全程，含 preempt 交还后的 SETUP 窗）——所有
                                       页面复活路径（网收页自愈等）以此闭嘴。取证 R1：
                                       heal 在此窗复活网收→吃掉推送内存=推流失声。 */

/* ===== 订阅强制刷新窗口的推送让路（2.26.2，docs/播放中刷新订阅方案.md §4.8）=====
 * suspend=tier2.5：停 AirPlay 整栈（侦听+会话面）与 DLNA 服务，释放内部堆给同步任务；
 * resume=清旗，由 cast tick 按既有可见性门自动重开侦听面（协议选择/NVS 不动）。
 * 期间 castAdmitAp/Dl 一律拒绝新会话（手机端「设备刷新中」）。 */
void cast_suspend_listeners(void);
void cast_resume_listeners(void);

/* ===== AirPush（章程模型 M，2026-11-07 架构回归）=====
 * 协议选 AirPlay = RTSP 侦听常驻（mDNS+RTSP 同启）——手机随时推，一次连上。
 * 会话准入（castAdmitAp）时网收自动停车退栈（netradio_park_for_window），
 * 会话结束自动恢复网收（若推送前在播）。无窗口/无倒计时/无页面绑定。
 * （2.24.4-2.24.10 的按需开窗模型退役：按需抠内存的边界问题修不完，
 * 停车退栈补齐内存账后常驻模型成立。） */
/* 中央仲裁器（唯一裁决源；传统源停源动作不依赖它的实时性——无条件兜底优先） */
CastOwner cast_arb_owner(void);
void cast_arb_take(CastOwner who);   /* 推送=协议任务交接序列；传统源=登记+踢推送 */
void cast_arb_release(CastOwner who); /* owner==who 才清（防他人覆盖） */
bool cast_arb_active(void);          /* 任一推送会话持有=真（诊断/未来查询口；现行让位
                                      * 走显式命令——netradio_cmd_play 内 abort+take，
                                      * cast_arb_take(NET) 内部踢双推送） */

/* 会话准入门真身（注入两门面 AdmitFn；native 不可测——heap_caps 直读） */
bool cast_mem_admit(const char *tag); /* tag=调用点标签（initial-ap/dl、preempt-poll/final、tick——日志归因用） */

/* 诊断计数（诊断视图；互审 P1-10/§5.3） */
uint32_t cast_reject_airplay(void);
uint32_t cast_reject_dlna(void);
uint32_t cast_arb_timeouts(void);

/* 抢页请求注入（CastService.cpp 内部仲裁链调用；导出仅供 native 桩/测试观测） */
void cast_test_hooks(uint8_t *takeoverReq, uint32_t *takeMs);
#ifdef SIM_BUILD
void cast_sim_takeover(CastOwner who); /* sim 场景注态：走完整 take 序列（SIM 下实体动作全裁，
                                        * 只写 owner/takeMs/抢页旗）——cast_ap/cast_dlna 场景用 */
void cast_sim_set_start_blocked(bool b); /* sim 场景注态（cast_blocked 出图：资源不足，无法启用） */
void cast_sim_push_reject(void);         /* sim 场景注态（cast_reject 出图：拒推 toast） */
#endif

/* §7.25 切歌静音窗：设备端/手机端换曲时先挂 IO3，首 PCM 后释放（超时兜底）。
 * owner=CAST_OWNER_AIRPLAY/DLNA；重复调用只保留首个窗口（幂等）。 */
void cast_track_mute_begin(uint8_t owner);

/* 2.26.6：退推送页终止手机连接（RTSP/数据/事件通道全拆；mDNS 侦听保留，
 * 重推即回）。abortSession 只拆输出面——AirPlay2 手机端会呈现「仍连接」。 */
void cast_push_drop_clients(void);

/* ===== 推送页反馈（2026-10-20 三需求；§7.6 v2）===== */
bool cast_push_reject_consume(void); /* 推流受理被拒沿（读后清；页面轻提示「资源不足，无法播放」） */
bool cast_start_blocked(void);       /* 协议已启用但起不来（水位门拒；页面「资源不足，无法启用」替代引导/信号名；聚合=ap||dl） */
bool cast_start_blocked_ap(void);    /* 码审 P1-1：分协议位——页面按 idle 视图选位，防误伤已起协议的信号名 */
bool cast_start_blocked_dl(void);

/* ===== OTA 升级暂挂（docs/OTA与心跳上报方案.md 附录 T，2026-10-26） =====
 * 升级前把推送栈整体退净腾内存：begin 由 netSvc 置单字节旗（零竞态），LVGL 500ms
 * tick 下一拍在 LVGL 上下文应用——RAM 压 s_pushDesired=OFF（NVS 单键偏好不动，
 * 重启后 castPushInit 按偏好自恢复）+ 关 enabled 镜像 + 运行栈转 CPP_DRAIN。
 * 用户定案失败零恢复：无 end() 接口，暂挂只由重启解除。 */
void cast_ota_suspend_begin(void);    /* netSvc 上下文安全：只写旗 */
bool cast_ota_suspend_drained(void);  /* 暂挂已生效且运行栈退净（netSvc 只读轮询判据） */

/* DLNA 设备信号名（MyRadio-MAC后四位；DlnaUI dlnaDeviceName 迁入——start 广播与
 * CastUI 待连接页显示共用同一份；sim=演示名） */
const char *cast_dlna_device_name(void);

/* AirPlay 设备信号名（§13.4：NVS airplay/name 自定义名优先，否则与 DLNA 同款
 * MyRadio-MAC后四位；首次调用静态缓存——airplay/name 现无写者，无失效风险） */
const char *cast_ap_device_name(void);

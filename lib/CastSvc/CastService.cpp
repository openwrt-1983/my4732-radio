/**
 * @file CastService.cpp
 * @brief 音频推送服务管理器+中央音频仲裁器实现（音频推送终极形态方案.md §3/§4/§6/§7）
 *
 * 生命周期（v1.1 互审修订后口径）：
 *  - 服务从「页面附属」升格「系统后台服务」：boot 按 NVS 开关拉起，页退不停；
 *  - WiFi 保障族（自动连/持网位/60s 宽限关网/掉线拆残局）从两旧 UI 整体迁入，
 *    持网位语义=「开关开即置位」（服务级），与 netSvc own 会话解耦（§3.2，rb_sync 存活）；
 *  - 仲裁两条路径不合一（AirPlay 独立接管型带 DAC 占用 / DLNA ext 旁路型），
 *    收拢于同一入口；停源=无条件幂等三命令（互审 P0-4：表滞后不产生双声源窗口）；
 *  - IO3 静音窗（radio_extmute_*）包住交接，「不管成败都关」由 2s 超时兜底网住（§6.3）。
 * 非阻塞纪律（项目规范 §11.1）：tick 单拍无长等待；焚毁等待只发生在开关停服务路径
 * （§3.4 D8 已接受 ≤3s LVGL 冻结，toast 预告）。
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "CastService.h"
#include "CastServiceLogic.h"
#include "AirPlay.h"
#include "Dlna.h"
#include "WifiCreds.h"
#include "AppUI.h"
#include <string.h>
#include <stdio.h>
#ifndef SIM_BUILD
#include "Radio.h"
#include "NetRadio.h"
#include "OtaAgent.h"
#include "AlarmClock.h"
#include "Brightness.h"
#include "SubSync.h" /* 2.26.2 订阅强制刷新窗口：侦听面暂停/推送准入（docs/播放中刷新订阅方案.md） */
#include "Weather.h" /* weather_wifi_idle（宽限关网四条件复查） */
/* 上游 C 头无 __cplusplus 守卫：C++ 侧必须整体 extern "C"（AirPlay.cpp:18 同款，防 mangling 失配） */
extern "C" {
#include "rtsp/rtsp_server.h" /* AirPlay 会话准入注入（§7.1） */
#include "ap_pool.h"         /* 窗口池凭证门/回收（v1.3 M2/M3；头自带守卫） */
}
#include "RemoteCtl.h" /* rcSuppress（窗口腾堆序列，v1.3 M1）——C++ 头，禁入 extern "C"
                        * （本 .cpp 以 C++ 编译=mangled 符号，包 C linkage=链接失败实测） */
/* audioI2sChanAvailable（开窗前置检查）：extern 声明直连——Audio.h 的 extern "C"
 * 块包 C++ 头（Arduino.h），include 它 = template with C linkage 编译崩 */
extern "C" bool audioI2sChanAvailable(void);
/* netSvc 窗口抑制（main.cpp 实现；第三洞来源——方案 §3.3） */
extern void netSvcSuppress(bool on);
extern void netSvcEnsure(void);
extern bool netSvcGone(void);
#include <WiFi.h>
#include "nvs.h" /* cast_ap_device_name 读 airplay/name（§13.4） */
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_heap_caps.h>
#include <lwip/sockets.h> /* §7.16 服务面自愈探测：socket/connect/SO_LINGER */
#include <fcntl.h>        /* O_NONBLOCK（§11.1 非阻塞纪律） */
#else
#include <stdlib.h>
#endif

/* 跨模块页指针（extern 前置声明防 LDF 环，AppUI.cpp 同款先例） */
extern const AppPage castPage;      /* lib/CastUI */
extern const AppPage menuPage;      /* lib/MainMenu（2.26.8：推送结束回主菜单） */
extern const AppPage wifiProvPage;  /* lib/WifiProvUI */
extern const AppPage bootPage;      /* lib/BootAnim */

#define CAST_GREEN 0x4CD964

/* ================= 运行态 ================= */
static volatile uint8_t s_owner = CAST_OWNER_NONE; /* 单槽后写覆盖（uint8 原子；停源不依赖它） */
static volatile uint8_t s_takeoverReq = CAST_OWNER_NONE; /* 抢页请求旗（协议任务写/tick 消费） */
static volatile bool s_mutePending = false;   /* cast 静音窗待释放（交接时序完成由 tick 收） */
static volatile uint8_t s_muteWho = CAST_OWNER_NONE;
static volatile uint32_t s_takeMs = 0;        /* 交接序列起点（超时兜底/静音释放判据） */
/* §7.21 八步④ handoff 门：take 时记旧源释放是否确认 + 首 PCM 基线（解静音判据） */
static volatile bool s_handoffOldReleased = false;
static volatile uint32_t s_handoffPcmBase = 0;
static volatile uint32_t s_handoffApDecBase = 0; /* AP 解码包基线（P0-4：累计值不可直接判首帧） */
/* §7.25 切歌静音窗（设备端/手机端换曲；首 PCM 后释放，超时兜底） */
static volatile bool s_trackMute = false;
static volatile uint8_t s_trackWho = CAST_OWNER_NONE;
static volatile uint32_t s_trackMs = 0;
static volatile uint32_t s_trackPcmBase = 0;
static volatile uint32_t s_trackApBase = 0;
static volatile uint32_t s_handoffRelWaitMs = 0;
static volatile bool s_stopReqAp = false;     /* 开关关收会话旗（tick 消费→stop，§3.4） */
static volatile bool s_stopReqDl = false;
static uint32_t s_rejectAp = 0;               /* 准入拒绝计数（§7.1） */
static volatile bool s_rejectFlag = false;    /* 拒推沿（页面轻提示「资源不足，无法播放」消费） */
static volatile uint32_t s_rejectFlagMs = 0;  /* P2-4：置位戳——消费时 >5s 陈旧拒不弹（用户早离开推送页） */
static uint32_t s_rejectDl = 0;
static uint32_t s_timeouts = 0;               /* 交接超时兜底计数（§6.3） */
static uint32_t s_apLastTryMs = 0;            /* AirPlay 启动重试节流锚（§3.2 3s） */
static uint32_t s_dlLastTryMs = 0;            /* DLNA 启动重试节流锚（行为增强：现状无周期重试） */
static volatile uint32_t s_apAdmitGateFree = CAST_ADMIT_INT_FREE_MIN; /* 2.25.31：与会话门统一（24K，原写死 36K 漏改） */ /* AP accept 门（内部堆 free，字节）。
 * 诊断钩子 '~g<n>'（KB）可运行期覆盖（批4 v6 探针账闭合用），发版恒默认值。 */

/* ===== AirPush 窗口（v1.3 M1）状态（定义置前：castAdmitAp/heal/tick 前部使用） ===== */
/* 2.26.8：恢复账（s_netWasUpAtPush/s_radioWasUpAtPush）已随「推送结束回主菜单」
 * 用户定案整体退役，变量与全部读写点删除。 */
/* ===== 推送结束自动回页（2.26.8 用户定案改版：一律回主菜单）=====
 * 时间戳宽限窗模型（非旗+下拍）：3s 宽限防「回页反杀重连」（主菜单外页面 create
 * 走 cast_arb_take 拆新会话+布防 5s 拒推=P0-1）；跨上下文分域：协议任务只读写
 * uint32 原子。v1.2：s_preTakeoverPage/Valid 退役——目标恒=主菜单，导航条件
 * =用户仍在推送页（castConsumeReturnPage 判）。 */
static volatile uint32_t s_returnPageDueMs = 0; /* 回页到期时刻（0=无窗；release 写/tick 读） */
static bool cast_push_session_live(void); /* 前置：release 序列先于定义（tick 区） */

/* 2.26.8 P0（取证 R1 实锤）：推送窗口谓词——从 take 序列起点（IO3 静音/停源）
 * 到真会话结束 release 全程为真。覆盖 preempt 内部 release（owner 被交还成
 * NONE、cast_airplay_owning()=false）与 PLAYING 前的 SETUP 窗——此窗内网收页
 * 自愈（NetRadioUI heal）会把刚全停的网收复活（heal retry→page_enter→doPlay
 * →audio up），吃掉推送会话内存=「Failed to create event port task」推流失声
 * （用户实证「退出页面就能出声」的同源形态）。所有页面复活路径以此闭嘴。 */
static volatile bool s_pushWindow = false;

/* §13.8 镜像功放账：推送会话对功放闸的持有主张（tick 单写者+take/release 同步回写）。
 * 归属规则：take 置位（AP 路径直发 true；DL 路径靠 doPlay/下降沿）；release 的 AP
 * 分支清位（false 已直发）；DL 分支不清——tick 下降沿补发（覆盖「从未进 PLAYING 的
 * 快失败」漏发，互审代码轮 P1-1）；传统源接管（take NET/RADIO）后 want 恒 false 且
 * 账已被 release 清→不会把网收回传的 true 顶掉（互审代码轮 P0-2）。 */
static bool s_ampAssert = false;
static volatile bool s_preempting = false;    /* 抢占拆解窗（互审 P1-2：tick 2s 兜底避窗；
                                               * 兼 accept/SOAP 双上下文互斥 P2-1） */
/* 需求③：协议启用但水位门拒（页面「资源不足，无法启用」）。P2-5 拆两协议位——
 * 原单位在 AP 已起来时被粘滞清沿同拍清掉 DL 侧的 blocked=上屏丢失 */
static volatile bool s_blockedAp = false;
static volatile bool s_blockedDl = false;
/* §7.9 刀C4：本地接管保护窗锚——进 FM/网收踢掉推送后的 5s 窗内新推送准入一律拒：
 * ①drop 只置旗+shutdown，在途 PLAY handler 不查 should_stop 仍 emit PLAYING=反抢
 * owner+拆本地（互审 P1-8）；②手机 App 对 STOPPED 的自动重推会抢占拆掉用户刚点开
 * 的本地会话（§7.9.3 路径B）。仅在实际释放过会话时布防（无会话=无在途反抢可能，
 * 防误拒正常推送） */
static volatile uint32_t s_localTakeoverMs = 0;
static bool s_inited = false;
uint32_t g_castTickN = 0; /* 2.26.1 诊断：cast tick 存活计数（health t= 字段） */
/* 2.26.2 订阅强制刷新：侦听面暂停（tier2.5）。停 AirPlay 整栈/DLNA 服务释放内部堆，
 * 窗口结束由 tick 按既有门自动重开；期间禁止起栈、禁止新推送会话。 */
static volatile bool s_listenSuspend = false;

/* ===== §7.24 推送协议生命周期（互审 P0-1/P0-3） =====
 * 唯一真源=NVS castcfg/proto（单键原子提交）；airplay/en、dlna/en 降为兼容镜像。
 * 状态机严格串行（desired/running/phase）：
 *   IDLE  = running==desired（或 desired=OFF 且无栈）
 *   DRAIN = 旧栈停用中，等 drained()（协议层退净判据），期间绝不起新栈
 *   START = 旧栈已退净，目标 enabled 已置，等既有启动状态机过门起栈
 *   ERROR = 旧栈 8s 仍未退净 → 目标不启动、desired 落 OFF（绝不允许双栈并存） */
enum : uint8_t
{
    CPP_IDLE = 0,
    CPP_DRAIN,
    CPP_START,
    CPP_ERROR,
};
static volatile uint8_t s_pushDesired = CAST_PUSH_OFF;
static volatile uint8_t s_pushRunning = CAST_PUSH_OFF;
static volatile uint8_t s_pushPhase = CPP_IDLE;
static uint32_t s_pushPhaseMs = 0;
static bool s_pushForceStop = false;
static bool s_pushInited = false;
static void castPushInit(void); /* 定义见 tick 段前（协议状态机块） */
static volatile bool s_dlProbeStarted = false; /* §7.24 P1-1：探活任务随 DLNA 生命周期 */
/* OTA 升级暂挂（附录 T）：s_otaSuspend=netSvc 单写旗（单字节免锁）；s_otaApplied=
 * tick 应用完成位（LVGL 单写，drained 判据前置——初始态 running=OFF+IDLE 与
 * 「已退净」不可区分，互审 P1-5）。无 end()：失败零恢复，只由重启解除。 */
static volatile bool s_otaSuspend = false;
static volatile bool s_otaApplied = false;
static void castPushTick(void); /* 前置（500ms tick 顶端驱动） */

/* 当前协议是否允许出声/接管（供仲裁/准入/入口检查；P0-2）：
 * 只有 desired=proto 且相位未在退场（DRAIN/ERROR）时允许。 */
static bool castPushOutputAllowed(uint8_t proto)
{
    if (!s_pushInited)
        cast_push_proto_get(); /* 幂等初始化（含旧双开迁移） */
    return s_pushDesired == proto &&
           (s_pushPhase == CPP_IDLE || s_pushPhase == CPP_START);
}

#ifndef SIM_BUILD
/* WiFi 保障族（AirPlayUI apWifiEnsure/apWifiRelease/ap_wifi_evt_cb/s_apWifiDown 同款迁移） */
static uint32_t s_wifiTryMs = 0;
static uint8_t s_wifiIdx = 0;      /* 候选凭据（2026-11-02：不再恒用 [0]） */
static uint8_t s_wifiVer = 0;      /* 凭据仓版本快照（变更即重取 lastGood） */
static bool s_wifiIdxInit = false; /* 首次调用取共享「上次成功」下标 */
static uint8_t s_begunIdx = 0xFF;  /* 最近一次 begin 用的下标（0xFF=未发起） */
static bool s_upPrev = false;      /* 上拍是否已连（连上沿写 lastGood） */
static volatile bool s_wifiDown = false;
static uint32_t s_wifiDownMs = 0;
static bool s_wifiEvtReg = false;
/* 服务级宽限关网（60s 后无他方持网则 WIFI_OFF 还窗；AirPlayUI 释放收尾同款） */
static lv_timer_t *s_wifiReleaseTmr = NULL;
/* ===== 在场过滤择优（docs/WiFi择优连接方案.md v1.1 §2.2；2026-11-08 用户拍板
 * 「在场过滤+优先序」）=====
 * 互审 P0-1 时序反转：首试 lastGood 快路径不动，**首个终态失败后**才扫描（盲试
 * 一次失败≈一次全信道扫描，扫描前置=最高频场景净回归 2.5s）。扫描用途=**在场
 * 过滤**（剔除不在场项，连接序=用户优先序仓序；用户拍板，尊重「设为优先」）。
 * 互审 P0-2：库扫描超时恒 60s 且 STA 自连循环会打断——自建 6s 看门狗+scanDelete
 * 清位+扫描窗 setAutoReconnect(false)；P0-3 择优一次性（在场列表轮换，列表耗尽
 * →负缓存 60s 回落全仓盲轮）；P1-4 ver 快照（SCANNING 中删 AP=丢弃重扫）；
 * P1-5 扫描单 owner busy 位（门户 softAP 扫描互斥）。 */
static uint8_t s_wifiScanState = 0;    /* 0=IDLE 1=SCANNING */
static uint32_t s_wifiScanStartMs = 0; /* 看门狗锚 */
static uint32_t s_wifiScanVer = 0;     /* 发起时仓版本快照（P1-4） */
static uint32_t s_wifiNegCacheMs = 0;  /* 负缓存起点（0=无；60s 内不重扫） */
static uint32_t s_wifiScanLastMs = 0;  /* 上次扫描完成时刻（15s 发起节流） */
static uint8_t s_wifiPresentN = 0;     /* 在场列表长度（0=无有效列表） */
static uint8_t s_wifiPresentPos = 0;   /* 在场列表游标（rotate 在列表内走） */
static uint8_t s_wifiPresent[WSTORE_CAP]; /* 在场凭据下标（仓序） */
static bool s_wifiScanBusyTaken = false;   /* 本模块持有的全局扫描 busy 位 */
extern volatile bool g_wifiScanBusy; /* 全局扫描单点（WifiCreds.cpp 定义；P1-5） */
static void castWifiScanAbort(void); /* 前置：看门狗/harvest 失败回 IDLE */
#endif

static bool castWifiConnected(void)
{
#ifndef SIM_BUILD
    return WiFi.status() == WL_CONNECTED;
#else
    return false; /* sim 无网络栈：服务恒走 RETRY 态（状态行「WiFi 未连接」出图分支） */
#endif
}

/* 设备信号名（DlnaUI dlnaDeviceName 迁入；SIM 可见区——CastUI 待连接页显示与
 * try_start 广播共用同一份；NVS dlna/name 自定义名在 Dlna::start 内部仍优先） */
const char *cast_dlna_device_name(void)
{
    static char name[20] = "";
    if (!name[0])
    {
#ifdef SIM_BUILD
        snprintf(name, sizeof(name), "MyRadio-D4E8"); /* sim 演示名 */
#else
        String mac = WiFi.macAddress(); /* 关网态也可读（efuse） */
        uint8_t m[6];
        int mi = 0;
        for (size_t i = 0; i < mac.length() && mi < 6; i += 3)
            m[mi++] = (uint8_t)strtoul(mac.substring(i, i + 2).c_str(), NULL, 16);
        snprintf(name, sizeof(name), "MyRadio-%02X%02X", m[4], m[5]);
#endif
    }
    return name;
}

/* AirPlay 设备信号名（§13.4）：NVS airplay/name 自定义名优先，否则与 DLNA 同款
 * MyRadio-MAC 后四位——修「裸 MyRadio 无后缀」。首次调用即缓存（UI 500ms 周期
 * 取值；airplay/name 现无写者，缓存无失效风险——NVS 风暴先例防御）。 */
const char *cast_ap_device_name(void)
{
    static char name[64] = "";
    if (!name[0])
    {
#ifdef SIM_BUILD
        snprintf(name, sizeof(name), "%s", cast_dlna_device_name()); /* sim 演示名与 DLNA 同款 */
#else
        bool got = false;
        char nvsVal[64] = "";
        nvs_handle_t h;
        /* 裸 NVS 读（与 AirPlay.cpp 同款；不引 Preferences 到 sim 链） */
        if (nvs_open("airplay", NVS_READONLY, &h) == ESP_OK)
        {
            size_t len = sizeof(nvsVal);
            if (nvs_get_str(h, "name", nvsVal, &len) == ESP_OK && nvsVal[0])
                got = true;
            nvs_close(h);
        }
        /* §7.7.1 C2：解析走纯函数（NVS 存量 "MyRadio"=默认名视同无自定义，
         * 防历史写入钉死裸名；native 用例覆盖） */
        cast_ap_resolve_name(name, sizeof(name), got, nvsVal,
                             cast_dlna_device_name());
#endif
    }
    return name;
}

/* ================= 仲裁：两条接管路径（§6.2；协议任务上下文） ================= */

/* take 交接序列：IO3 静音先上→（AirPlay：DAC 先占+功放闸+无条件停两源；DLNA：互拆
 * AirPlay，DAC/静音由 ext 闸门链自管）→登记 owner→置抢页旗。静音释放=进入播放态
 * ≥400ms（tick）或 2s 超时兜底——「不管成败都关静音」两道闸。 */
static void castArbTakeSequence(uint8_t who)
{
#ifndef SIM_BUILD
    /* 双 take 交错收口（互审 P1-3）：上一交接的静音窗还挂着（如 AirPlay 在途被 DLNA
     * 抢）——残留计数一次清，随后新窗立即挂上（电平不回落，无爆音窗）；旧 takeMs
     * 一并作废（其超时兜底对新交接无意义） */
    if (s_mutePending)
    {
        radio_extmute_force_clear("castTakeover");
        s_mutePending = false;
        s_takeMs = 0;
    }
#endif
    s_pushWindow = true; /* 2.26.8：推送窗口开（覆盖 preempt 内部 release→SETUP 全程，
                          * 页面复活路径闭嘴；真会话结束 release 才关） */
    s_owner = who;
    s_takeMs = lv_tick_get(); /* uint32 全局读原子，协议任务安全（SIM/真机同源） */
    s_muteWho = who;
    s_mutePending = true;
#ifndef SIM_BUILD
    radio_extmute_hold(who == CAST_OWNER_AIRPLAY ? "castAp" : "castDl");
    LOG_PRINTF("[handoff] mute-on who=%u\n", (unsigned)who); /* §7.19 验收基建 */
    if (who == CAST_OWNER_AIRPLAY)
    {
        /* DAC 先占必须先于停源（互审 P0-3）：acquire 内部 g_dacHold=1 门控网收停播链
         * 的拉低；否则等待窗内 IO14 被拉低=DAC 断电再重上电=2.23.121 爆音形态 */
        netradio_dac_acquire();
        radio_cmd_amp_hold(true); /* 功放保活闸（防停源链拉低功放，86 战役 F1） */
        /* M：推送前网收在播 → 会话结束自动恢复的账（release 序列消费）。
         * 置位挂 take（PLAYING 事件）——admit 已不停车（2.24.11：accept 即停
         * =OPTIONS 阻塞 4s 超时+探针误停，真机取证）。 */
        /* 2.26.8 恢复账退役（用户定案：推送结束回主菜单、不恢复原播放）——
         * 原互斥置位块删除；复活路径统一由 s_pushWindow 窗口闭嘴。 */
        netradio_park_for_window(); /* 停网收流+collect+任务退栈+台标回收（M：池切
                                       需任务栈外内存归洞，纯 STOP 页面态留任务
                                       =4.4K 洞缺真机实证） */
        /* §7.21 八步④ 释放门（sol：ACK 必须是门不是快照）：
         * ① 等网收真正停（net_act=0，上限 1500ms；真机 old-stop 曾快照到 net_act=1）
         * ② 再等大块恢复（largest≥8K，上限 600ms）——新源要装要内存 */
        {
            uint32_t t0 = millis();
            while (netradio_audio_active() && millis() - t0 < 1500)
                vTaskDelay(pdMS_TO_TICKS(20));
            /* §7.21b（真机 FM→AP 实证 radio_pwr=1）：FM 断电也纳入释放门——
             * 先停 FM 再等上电位落，才允许"旧源已释放"成立 */
            radio_cmd_power(false);
            uint32_t tp = millis();
            while (radio_powered() && millis() - tp < 600)
                vTaskDelay(pdMS_TO_TICKS(20));
            uint32_t t1 = millis();
            uint32_t lg = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
            while (lg < 8192 && millis() - t1 < 600)
            {
                vTaskDelay(pdMS_TO_TICKS(20));
                lg = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
            }
            s_handoffOldReleased = !netradio_audio_active() && !radio_powered();
            s_handoffRelWaitMs = millis() - t0;
            LOG_PRINTF("[handoff] gate old-release ok=%d wait=%ums net_act=%d "
                          "net_up=%d radio_pwr=%d largest=%u largest_ok=%d\n",
                          (int)s_handoffOldReleased, (unsigned)s_handoffRelWaitMs,
                          (int)netradio_audio_active(), (int)netradio_audio_up(),
                          (int)radio_powered(), (unsigned)lg, (int)(lg >= 8192));
        }
        if (Dlna::streaming())
            Dlna::stopStream(); /* 另一推送协议互拆（§6.2 差异表；互审 P1-1：stopStream=
                                   DMR 迁移+异步收尾，控制点得终态） */
    }
    else
    {
        /* DLNA 路径：ext 闸门链自管 DAC/停源（NetRadio doPlay 链既有）；互拆 AirPlay。
         * §7.9 刀B3：abortSession 只停输出面（会话内存滞留）——补 drop_clients 全拆
         * 对齐「四个播放任务互为停止并释放」（preempt dl>ap 路径的原重复 drop 已删） */
        /* 2.26.8 恢复账退役（对称删除 take DL 置位块） */
        if (AirPlay::streaming() || AirPlay::clientConnected())
        {
            AirPlay::abortSession();
            rtsp_server_drop_clients();
            uint32_t t0 = millis();
            while (AirPlay::streaming() && millis() - t0 < 800)
                vTaskDelay(pdMS_TO_TICKS(20));
            s_handoffOldReleased = !AirPlay::streaming();
            s_handoffRelWaitMs = millis() - t0;
            LOG_PRINTF("[handoff] gate old-release ok=%d wait=%ums ap_stream=%d "
                          "largest=%u\n",
                          (int)s_handoffOldReleased, (unsigned)s_handoffRelWaitMs,
                          (int)AirPlay::streaming(),
                          (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        }
        else
        {
            s_handoffOldReleased = true;
            s_handoffRelWaitMs = 0;
        }
    }
#endif
#ifndef SIM_BUILD
    /* §7.19 验收基建：旧源释放 ACK——四源运行位 + 堆双维一次性取证（12 边交接判据） */
    LOG_PRINTF("[handoff] old-stop who=%u net_up=%d net_act=%d radio_pwr=%d "
                  "ap_stream=%d ap_client=%d dl_stream=%d free=%u largest=%u\n",
                  (unsigned)who, (int)netradio_audio_up(), (int)netradio_audio_active(),
                  (int)radio_powered(), (int)AirPlay::streaming(),
                  (int)AirPlay::clientConnected(), (int)Dlna::streaming(),
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
#endif
#ifndef SIM_BUILD
    s_handoffPcmBase = netradio_first_pcm_seq(); /* §7.21：解静音要求首帧递增 */
#else
    s_handoffPcmBase = 0; /* sim 无 PCM 计数实体 */
#endif
    {
        /* P0-4：AP 首帧判据必须用「接管时刻基线」——packets_decoded 是累计值，
         * 上一会话的计数会让新会话未出声就误判 pcmOk。 */
        uint32_t rxp = 0, base = 0, dr = 0, un = 0;
        AirPlay::streamStats(&rxp, &base, &dr, &un);
        s_handoffApDecBase = base;
    }
    s_takeoverReq = who; /* 抢页请求（协议任务写；tick LVGL 上下文消费，§4.2） */
    s_ampAssert = true;  /* §13.8 功放账随 take 置位（互审代码轮 P0-2/P1-1 归属） */
}

/* release 序列：静音必释+（AirPlay 路径）DAC/功放归还。
 * owner 守卫（互审 P1-2）：DAC/功放归还只在「仍是本协议持有」时执行——否则 2s 兜底
 * 会在用户已切网收（owner=NET）后把 DAC/功放拉低=「有数据无声」卡态；静音窗无条件
 * 收（自己挂的，别人可能还挂着→走取或电平不回落） */
static void castArbReleaseSequence(uint8_t who)
{
    bool mine = (s_owner == who);
    if (mine)
        s_owner = CAST_OWNER_NONE;
#ifndef SIM_BUILD
    radio_extmute_release(who == CAST_OWNER_AIRPLAY ? "castAp" : "castDl");
    if (mine && who == CAST_OWNER_AIRPLAY)
    {
        netradio_dac_release();    /* DAC 归还：清占用旗+拉低 */
        radio_cmd_amp_hold(false); /* 还功放给 Radio 仲裁 */
        s_ampAssert = false;       /* §13.8 账随直发 false 清（DL 分支不清：tick 下降沿
                                      补发覆盖快失败，互审代码轮 P1-1） */
    }
    /* 2.26.8 恢复账退役（用户定案：推送结束回主菜单、不恢复原播放）——原
     * FM/网收恢复账消费块（三守卫）整体删除；复活路径统一由 s_pushWindow
     * 窗口闭嘴（NetRadioUI heal 等）。互拆抢播仍由 take 序列全拆保证。 */
#endif
    s_mutePending = false;
    s_takeMs = 0; /* 超时兜底与抢页旗均以此为准（交接不在途） */
    /* §7.19 验收基建：release ACK（谁还的 + 归还后堆双维） */
#ifndef SIM_BUILD
    LOG_PRINTF("[handoff] released who=%u mine=%d free=%u largest=%u\n",
                  (unsigned)who, (int)mine,
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
#endif
    /* 2.26.8 推送结束回主菜单（用户定案）：此处只置 want 意图，判定延迟到 tick
     * （到点时恢复链 take(NET) 已结算；导航条件=用户仍在推送页，见
     * castConsumeReturnPage）。preempt 内部 release（账务交还）不置 want。 */
    if (!s_preempting && (who == CAST_OWNER_AIRPLAY || who == CAST_OWNER_DLNA))
    {
        s_returnPageDueMs = (uint32_t)lv_tick_get();
        LOG_CPRINTF("[cast] return-page want (grace %ums)\n", CAST_RETURN_GRACE_MS);
    }
    /* 窗口旗：真会话结束（非 preempt 交还）才关——preempt 内部 release 期间
     * s_preempting=true，窗口延续到新会话（互拆场景） */
    if ((who == CAST_OWNER_AIRPLAY || who == CAST_OWNER_DLNA) && !s_preempting)
        s_pushWindow = false;
    /* 既有缺陷顺手修（互审附加观察6）：会话已终，积压抢页旗作废——熄屏/门户期
     * 挂起的请求醒来会把人拽进「待连接」死页（会话都没了）。 */
    if (s_takeoverReq == (uint8_t)who)
        s_takeoverReq = CAST_OWNER_NONE;
}

/* 门面仲裁钩子（AirPlay::setArbitration / Dlna::setArbitration 注入）
 * §7.24 P0-2：返回 false=策略拒绝——AirPlay 据此不启动输出/不置 STREAMING，
 * 并异步拆会话，防止已停用协议的迟到 PLAY 复活抢播。 */
static bool castArbitrateAp(bool playing)
{
    if (playing)
    {
        if (!castPushOutputAllowed(CAST_PUSH_AIRPLAY))
        {
            LOG_CPRINTF("[cast] arbitrate ap(true) rejected: proto not active\n");
            return false;
        }
        /* §7.9 刀C4（码审 P1-4）：drop 只置旗+shutdown，在途 PLAY handler 不查
         * should_stop 仍会 emit PLAYING 到这里=反抢 owner+拆本地。本地接管 5s 窗内
         * 的接管事件一律拒绝（旧实现在此仅 return，AirPlay 仍会 audio_output_start
         * =「拒了却出声」；现改为返回 false 由协议层拆会话）。 */
        if ((s_owner == CAST_OWNER_NET || s_owner == CAST_OWNER_RADIO) &&
            s_localTakeoverMs != 0 && lv_tick_get() - s_localTakeoverMs < 5000)
        {
            LOG_CPRINTF("[cast] arbitrate ap(true) ignored: local takeover grace\n");
            return false;
        }
        castArbTakeSequence(CAST_OWNER_AIRPLAY);
    }
    else
        /* DISCONNECTED 归还不挑 mine（2.24.11）：preempt 交还账后 owner=NONE，
         * PLAYING 未到即断开时也须走 release（DAC/功放账归接管者；2.26.8 恢复账
         * 已退役，release 尾只收静音/回页 want）。 */
        castArbReleaseSequence(CAST_OWNER_AIRPLAY);
    return true;
}

static void castArbitrateDl(bool playing)
{
    if (playing)
        castArbTakeSequence(CAST_OWNER_DLNA);
    else if (s_owner == CAST_OWNER_DLNA)
        castArbReleaseSequence(CAST_OWNER_DLNA);
}

/* §7.25 协议层换曲钩子 → 切歌静音窗（手机端换歌/设备端 DACP/next 都覆盖） */
static void castTrackApCb(void) { cast_track_mute_begin(CAST_OWNER_AIRPLAY); }
static void castTrackDlCb(void) { cast_track_mute_begin(CAST_OWNER_DLNA); }

/* 会话准入门真身（§7.1 三水位；协议任务上下文 heap_caps 直读）。
 * tag=调用点标签（§7.6 第 0 步：initial-ap/initial-dl/preempt-poll/tick——
 * 无标签实测不可归因，互审四轮 P0-2 教训） */
bool cast_mem_admit(const char *tag)
{
#ifdef SIM_BUILD
    (void)tag;
    return true; /* sim 无 heap_caps 口径，直通（水位场景靠 native 单测覆盖判据） */
#else
    uint32_t intFree = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    uint32_t intLargest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    uint32_t psramFree = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (!cast_mem_admit_calc(intFree, intLargest, psramFree))
    {
        /* 拒绝必留三值+调用点（门失准只能靠日志归因——2.23.156 恒拒无数字，
         * 2.23.159 的 3316 无门点标签归因错层）；5s 限频防 tick 刷屏 */
        static uint32_t s_lastRejMs = 0;
        uint32_t now = millis();
        if (s_lastRejMs == 0 || now - s_lastRejMs >= 5000)
        {
            s_lastRejMs = now;
            /* §7.8 刀3：补 DMA 维度——i2s_alloc_dma_desc 失败在 DMA-cap 内部堆，
             * INTERNAL 三值不覆盖（互审 P1-7：真机 9.5s 装载风暴无归因据） */
            LOG_CPRINTF("[cast] gate[%s] reject: intFree=%lu intLargest=%lu psram=%lu dmaFree=%lu dmaLargest=%lu\n",
                   tag ? tag : "?", (unsigned long)intFree,
                   (unsigned long)intLargest, (unsigned long)psramFree,
                   (unsigned long)heap_caps_get_free_size(MALLOC_CAP_DMA),
                   (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));
        }
        return false;
    }
    return true;
#endif
}

/* AP 方向抢占-收敛门（2.26.1，判据推导见 CastServiceLogic.h 同名注释）。
 * 只用于 castPreemptFor 的 AIRPLAY 方向：拆完本地会话后以 2816 连续块放行，
 * 其余场景仍走 cast_mem_admit 通用门。 */
#ifndef SIM_BUILD
static bool cast_mem_admit_ap_settled(const char *tag)
{
    uint32_t intFree = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    uint32_t intLargest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    uint32_t psramFree = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    bool ok = cast_mem_admit_calc_ap_settled(intFree, intLargest, psramFree);
    /* 通过/拒绝都打（限频）：门值实测回填证据（2026-11-11 v4：3188 拒 → 2816 放行） */
    static uint32_t s_lastApSetLogMs = 0;
    uint32_t now = millis();
    if (s_lastApSetLogMs == 0 || now - s_lastApSetLogMs >= 5000)
    {
        s_lastApSetLogMs = now;
        LOG_CPRINTF("[cast] gate[%s] %s: intFree=%lu intLargest=%lu psram=%lu\n",
               tag ? tag : "?", ok ? "pass" : "reject",
               (unsigned long)intFree, (unsigned long)intLargest,
               (unsigned long)psramFree);
    }
    return ok;
}

/* 无日志判据快查（收敛轮询用——限频日志会吞中间值；与上面同判据） */
static bool cast_mem_admit_now(uint8_t who)
{
    uint32_t intFree = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    uint32_t intLargest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    uint32_t psramFree = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (who == CAST_OWNER_AIRPLAY)
        return cast_mem_admit_calc_ap_settled(intFree, intLargest, psramFree);
    return cast_mem_admit_calc(intFree, intLargest, psramFree);
}
#endif

/* 2.26.8：cast_mem_admit_light 已随 DLNA 轻门复用退役（用户定案全停让位）。
 * cast_mem_admit_calc_light 留在 CastServiceLogic.h（native 用例仍在）。 */

/* 服务可见性门真身（§7.7.3 C6）：仅 tick DLNA start 挂——SSDP 广播=控制点可见
 * 性，是会话/抢占的前置；门阈与依据见 CastServiceLogic.h。互审 P1-1：拒时三值
 * 必打（下轮真机报障的归因据）。 */
#ifndef SIM_BUILD
static bool cast_mem_admit_visible(const char *tag)
{
    uint32_t intFree = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    uint32_t intLargest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    uint32_t psramFree = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    bool ok = cast_mem_admit_calc_visible(intFree, intLargest, psramFree);
    static uint32_t s_lastVisLogMs = 0;
    uint32_t now = millis();
    if (s_lastVisLogMs == 0 || now - s_lastVisLogMs >= 5000)
    {
        s_lastVisLogMs = now;
        LOG_CPRINTF("[cast] gate[%s] %s: intFree=%lu intLargest=%lu psram=%lu\n",
               tag ? tag : "?", ok ? "pass" : "reject", (unsigned long)intFree,
               (unsigned long)intLargest, (unsigned long)psramFree);
    }
    return ok;
}

/* AirPlay 侦听栈起栈门（2026-11-05；互审 v2 定案）：旧重门 36K 高于稳态余量
 * 31~34K=结构性永拒（ap=DEAD 实证，用户报「AirPlay 完全不可用」）。门值推导与
 * 预算注释见 CastServiceLogic.h（26K=侦听栈实测 22,044B+4K 余量）；与 DLNA
 * 可见门不共用（预算口径不同+独立限频静态，互审 P2-1）。 */
static bool cast_mem_admit_ap_visible(const char *tag)
{
    uint32_t intFree = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    uint32_t intLargest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    uint32_t psramFree = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    bool ok = cast_mem_admit_calc_ap_visible(intFree, intLargest, psramFree);
    static uint32_t s_lastApVisLogMs = 0;
    uint32_t now = millis();
    if (s_lastApVisLogMs == 0 || now - s_lastApVisLogMs >= 5000)
    {
        s_lastApVisLogMs = now;
        LOG_CPRINTF("[cast] gate[%s] %s: intFree=%lu intLargest=%lu psram=%lu\n",
               tag ? tag : "?", ok ? "pass" : "reject", (unsigned long)intFree,
               (unsigned long)intLargest, (unsigned long)psramFree);
    }
    return ok;
}
#endif

/* 低水位抢占（§7.3；用户定案 2026-10-19+互审吸收）：对侧会话占着内部堆时门永
 * 过不了（2.23.157 真机：DLNA 播放态 free 14K/largest 2.2K，而释放内存的互拆在
 * PLAYING 才发生）——先拆对方（take 序列带 IO3 静音窗防拆源爆音），有界轮询等
 * 回收后复测。成败两条路都立即 release 交还交接账：正式 take 由 PLAYING（AP）/
 * playUri（DL）在正确时点重挂，静音窗/DAC/功放/2s 预算全部走既有评审语义
 * （互审 P1-2 解法）；对侧拆了不自动恢复（控制点见已停止），重推即回。
 * 互审吸收：s_preempting 互斥双上下文（P2-1）；PSRAM 维度失败不白拆（P1-4）；
 * DL 方向 abortSession 不收会话内存，必须 drop_clients 断连完整释放+本地网收
 * 同权停（P1-1/P1-5）。 */
static bool castPreemptFor(uint8_t who)
{
#ifndef SIM_BUILD
    if (s_preempting)
        return false;
    bool other = (who == CAST_OWNER_AIRPLAY)
                     ? (Dlna::streaming() || netradio_ext_active() ||
                        netradio_audio_active() || netradio_audio_up())
                     : (AirPlay::streaming() || netradio_audio_active());
    /* §7.17 FM 传统源纳入抢占（实机矩阵 fm_to_ap/fm_to_dl 6/12 教训）：FM 播放期
     * 内存碎片化（intLargest≈7K）恒拒推送准入，而原 other 判定只查 DLNA/网收/AirPlay
     * =门拒后无抢占路径循环拒。推送=用户手机明确意图，§6.2 语义本就抢本地——
     * take 序列已有 radio_cmd_power(false) 停 FM（幂等），此处补判定即可触发。 */
    if (radio_bg_running() || radio_powered())
        other = true; /* FM 上电（前台播/bg 播）即视为占用方——§7.17 抢占判定 */
    /* AP 向收 audio_up（互审四轮按 §7.6 v2 刀3 修订）：终态全收落地后「管线驻留」
     * 是可回收项（收集点归还音频对象 ~13K+停流 13K），二轮 P1-1 的「打空」论据
     * 随收集生效失效；DL 向不加——暂停态由轻门免拆放行，拆了徒增 13K 重建/0.5s */
    if (!other)
        return false;
    if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < CAST_ADMIT_PSRAM_FREE_MIN)
        return false; /* PSRAM 维度不足：拆内部堆会话无效（P1-4） */
    s_preempting = true;
    LOG_CPRINTF("[cast] preempt %s: tearing down other session\n",
           who == CAST_OWNER_AIRPLAY ? "ap>dl" : "dl>ap");
    castArbTakeSequence(who);
    if (who == CAST_OWNER_DLNA)
    {
        /* take(DL) 已含 AP 全拆（§7.9 刀B3：abort+drop_clients）——此处不再重复
         * drop（互审 P2-2：双 drop 撞新 accept 的概率翻倍）；本地网收在此同权停 */
        netradio_cmd_stop();
        for (int i = 0; i < 30 && netradio_audio_active(); i++)
            vTaskDelay(pdMS_TO_TICKS(20)); /* 镜像 take AP 向停源等待 ~600ms */
    }
    /* 2.26.2 回归修复：轮询用**方向专用判据**（AP=2816 连续块；DL=4096）。
     * 真机：15K 竞技场后网收拆除态 largest 3572<4096 → 通用轮询烧满 3s 预算，
     * accept 侧 OPTIONS 响应推迟 4.1s > 发送端 4s 超时=推送握手失败。 */
    for (int i = 0; i < CAST_PREEMPT_POLL_N && !cast_mem_admit_now(who); i++)
        vTaskDelay(pdMS_TO_TICKS(CAST_PREEMPT_POLL_MS));
    if (cast_mem_admit_now(who))
    {
        /* 收敛等待（2.23.158 真机复盘）：对侧任务退出链异步落地，free 仍在涨时
         * 放行会撞后手装载门（网收 40K 门曾只见 37.2K=audio hold→门闩打回）——
         * 等 free 稳定（增幅<512B 或回落）再回，上限 1s */
        uint32_t last = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        for (int i = 0; i < 10; i++)
        {
            vTaskDelay(pdMS_TO_TICKS(100));
            uint32_t nowFree = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
            int32_t delta = (int32_t)(nowFree - last); /* 有符号差：回落也判收敛（互审 P2-1 无符号下溢） */
            if (delta < 512)
                break; /* 回落或走平=拆除链走完（或有新占用） */
            if (who == CAST_OWNER_DLNA && netradio_audio_gate_ok())
                break; /* 下游网收装载门已过，早退（互审二轮 P2-2） */
            last = nowFree;
        }
    }
    /* 旗先于尾 release 保持置位：release 的恢复分支靠 s_preempting 守卫区分
     * 「账务交还」（不恢复网收）与「真会话结束」（恢复）——先清旗=守卫失效，
     * 恢复账被 preempt 提前消费（2.24.11 真机取证：恢复的 cmd_play 被 PLAYING
     * take 的 park 打断=网收死在半路，终局 teardown 时账已清永不恢复） */
    castArbReleaseSequence(who); /* 交还交接账（P1-2）；正式 take 在 PLAYING/playUri 重挂 */
    s_preempting = false;
    /* 2.26.1 二次收敛窗（v4 真机时序取证）：release 会触发 DAC/功放/网收 keep-window
     * 与 collect 尾段（2MB 环/lwIP 缓冲异步归还）——settle 首检曾见 14700/2676
     * （teardown 后 20764/4340 已过线，release 瞬时回落），数行日志后即 51K/31K。
     * 原序「先等后 release」漏掉这段=手机被误拒且不重推。有界 1.2s，过门即走。 */
    {
        uint32_t t0 = millis();
        while (!cast_mem_admit_now(who) && millis() - t0 < 1200)
            vTaskDelay(pdMS_TO_TICKS(100));
    }
    /* 2.26.1：AP 方向用 2816 连续块门（网收 TLS 碎片态实测 3188，通用 4096 恒拒
     * =手机推流被拒）；DL 方向维持 4096。判据推导见 CastServiceLogic.h。 */
    if (who == CAST_OWNER_AIRPLAY ? cast_mem_admit_ap_settled("preempt-settled")
                                  : cast_mem_admit("preempt-settled"))
    {
        LOG_CPRINTF("[cast] preempt ok: gate re-passed (task hwm=%u)\n",
               (unsigned)uxTaskGetStackHighWaterMark(NULL));
        return true;
    }
    LOG_CPRINTF("[cast] preempt fail: still low mem after teardown\n");
    /* 互审四轮 P2：失败终值无条件打（5s 限频会吞轮询中间值，此行必现可归因） */
    LOG_CPRINTF("[cast] preempt fail final: intFree=%lu intLargest=%lu psram=%lu\n",
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    if (s_takeoverReq == who)
        s_takeoverReq = CAST_OWNER_NONE; /* 失败不残留抢页旗（互审 P2-2） */
#endif
    return false;
}

static bool castAdmitAp(void)
{
#ifndef SIM_BUILD
    /* 2.26.2 订阅强制刷新窗口：新会话一律拒绝（文案由控制点重试；不置拒推旗） */
    if (s_listenSuspend || subSyncForceActive())
    {
        LOG_CPRINTF("[cast] admit reject: subsync window (ap)\n");
        return false;
    }
    /* §7.24 P0-2：已停用/切换退场中的协议不得受理新会话（accept 前置闸） */
    if (!castPushOutputAllowed(CAST_PUSH_AIRPLAY))
    {
        LOG_CPRINTF("[cast] admit reject: airplay not active (ap)\n");
        return false;
    }
    /* §7.9 刀C4：本地接管保护窗（5s，仅真实释放过会话才布防）——在途 PLAY 的
     * 反抢（互审 P1-8）与手机自动重推都在此窗内被拒；不置拒推旗（非资源语义） */
    if ((s_owner == CAST_OWNER_NET || s_owner == CAST_OWNER_RADIO) &&
        s_localTakeoverMs != 0 && lv_tick_get() - s_localTakeoverMs < 5000)
    {
        LOG_CPRINTF("[cast] admit reject: local takeover grace (ap)\n");
        return false;
    }
    if (alarm_ring_active())
    {
        LOG_CPRINTF("[cast] admit reject: alarm active (ap)\n"); /* 拒因可见（互审 P1-2） */
        s_rejectAp++; /* 闹铃拒不置反馈旗：非资源语义，页面不弹「资源不足」 */
        return false; /* 闹铃优先（§4.2/D1；互审 P1-4）：铃期新会话不受理——控制点报
                         错、铃毕重推即成功；抢页例外已由 tick 判定 */
    }
    if (g_wifiOwner == WIFI_OWNER_SETTING)
    {
        LOG_CPRINTF("[cast] admit reject: prio-conn window (ap)\n");
        return false; /* 设置页优先连接换网窗口：暂不受理（v2.23.194 §2.3，窗口秒级；
                         控制点报错可重试，不置拒推旗=非资源语义）*/
    }
#endif
#ifndef SIM_BUILD
    /* 章程模型（M 架构回归，2026-11-07）：admit=纯拒因门+水位门，**不停车**。
     * 停车让位挂在 PLAYING 事件的 take 序列（castArbTakeSequence AIRPLAY 分支，
     * 静音→DAC→功放→park 有序链）——accept 即停车的旧形态两个真机实证缺陷：
     * ① park 阻塞 accept 任务 2~3s+，OPTIONS 超 4s 无响应=手机「连接半天」；
     * ② 探针/端口扫描连 7000 也白停网收（断开靠 DISCONNECTED 兜底恢复，纯损耗）。
     * 会话资源需求主体（receiver 面）已在开机常驻 init（listenWanted=true）；
     * PLAYING 期 audio_output 的不足由本门兜底拒绝+preempt。 */
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < s_apAdmitGateFree)
    {
        LOG_CPRINTF("[cast] gate[initial-ap] reject: intFree=%lu intLargest=%lu\n",
               (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
               (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        /* 2.25.22：抢占成功不得直接 return——必须继续走下方切池（原实现
         * `return true` 跳过池，使网收/FM 在播时退回动态任务 → receiver 建不出）。 */
        if (!castPreemptFor(CAST_OWNER_AIRPLAY))
        {
            s_rejectAp++;
            s_rejectFlagMs = lv_tick_get();
            s_rejectFlag = true;
            return false;
        }
    }
    /* 段二插桩（2026-11-05 互审 P0-1）：accept 时三值回填——会话门 36K 重校准的
     * 数据源（不得凭印象改值；配合 STREAMING 期快照对账会话真实成本） */
    LOG_CPRINTF("[cast] initial-ap admit: intFree=%lu intLargest=%lu psram=%lu\n",
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    /* 2.25.15（B-full 按需切池）：会话任务（client/audio/ctrl/ap_play）全静态，
     * 切不出=干净拒绝（半会话会连环抢块失败/看门狗）。tick 无会话时非阻塞释放。 */
    if (!ap_pool_intact() && !ap_pool_cut())
    {
        LOG_CPRINTF("[cast] admit reject: pool cut fail (ap)\n");
        /* 2.25.20 诊断：切池失败当场 dump 内部堆块分布（定位碎片来源） */
        {
            static uint8_t s_dumpN = 0;
            if (s_dumpN < 3)
            {
                s_dumpN++;
                LOG_CPRINTF("[cast] heap dump #%u (internal)\n", (unsigned)s_dumpN);
                heap_caps_print_heap_info(MALLOC_CAP_INTERNAL);
            }
        }
        s_rejectAp++;
        s_rejectFlagMs = lv_tick_get();
        s_rejectFlag = true;
        return false;
    }
#endif /* !SIM_BUILD（heap 段——sim 无 heap_caps 桩，admit 放行=sim 场景注态模型） */
    return true;
}

static bool castAdmitDl(void)
{
#ifndef SIM_BUILD
    /* 2.26.2 订阅强制刷新窗口：新会话一律拒绝（控制点稍后重推即回） */
    if (s_listenSuspend || subSyncForceActive())
    {
        LOG_CPRINTF("[cast] admit reject: subsync window (dl)\n");
        return false;
    }
    /* §7.24 P0-2：已停用/切换退场中不得受理 DLNA 新会话 */
    if (!castPushOutputAllowed(CAST_PUSH_DLNA))
    {
        LOG_CPRINTF("[cast] admit reject: dlna not active (dl)\n");
        return false;
    }
    /* §7.9 刀C4：同 castAdmitAp——置于水位门/preempt 之前（窗内不得拆本地会话） */
    if ((s_owner == CAST_OWNER_NET || s_owner == CAST_OWNER_RADIO) &&
        s_localTakeoverMs != 0 && lv_tick_get() - s_localTakeoverMs < 5000)
    {
        LOG_CPRINTF("[cast] admit reject: local takeover grace (dl)\n");
        return false; /* handleSoap Play 侧落 fault 501（控制点稍后重推即回） */
    }
    if (alarm_ring_active())
    {
        LOG_CPRINTF("[cast] admit reject: alarm active (dl)\n");
        s_rejectDl++; /* 闹铃拒不置反馈旗：非资源语义 */
        return false; /* 同上：DLNA Play 受理前拒（fault Insufficient resources） */
    }
    if (g_wifiOwner == WIFI_OWNER_SETTING)
    {
        LOG_CPRINTF("[cast] admit reject: prio-conn window (dl)\n");
        return false; /* 设置页优先连接换网窗口（v2.23.194 §2.3，同 castAdmitAp）*/
    }
#endif
#ifndef SIM_BUILD
    /* DLNA ext 会话门（2026-11-06 校准 36K→30K；互审数据回填制）：=248 后 Audio
     * 对象开机预热常驻+adopt，会话边际成本下降；2026-11-06 实测拒绝点 intFree=
     * 33704/intLargest=14836（idle，无网收会话）。accept 三值插桩回填实测，失败/
     * 贴线上调（互审 P0-1 段二纪律）。AirPlay 会话门 36K 不动（accept 实测仅
     * 13.7K，36K 干净拒绝优于半会话——窗口方案替代）。 */
    {
        uint32_t intFree = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        uint32_t intLargest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
        uint32_t psramFree = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        /* 2.26.8（用户定案）：DLNA 轻门复用退役——网收在播不再免停直用管线，
         * 与 AirPlay 同口径「全停让位」：门拒 → castPreemptFor(DL) 全停网收
         * （ext_leave+STOP+collect+任务退栈）→ 门复核 → playUri take 冷启 ext。
         * 原轻门分支（cast_mem_admit_light 管线复用）删除。 */
        if (!cast_mem_admit_calc_dl_session(intFree, intLargest, psramFree))
        {
            LOG_CPRINTF("[cast] gate[initial-dl] reject: intFree=%lu intLargest=%lu psram=%lu\n",
                   (unsigned long)intFree, (unsigned long)intLargest,
                   (unsigned long)psramFree);
            if (castPreemptFor(CAST_OWNER_DLNA)) /* 对侧 AirPlay 在播→先拆（§7.3） */
                return true;
#ifndef SIM_BUILD
        /* （页面态轻门/收集兜底在下方） */
#endif
        s_rejectDl++;
        s_rejectFlagMs = lv_tick_get(); /* P2-4 陈旧消费判定锚（先戳后旗消消费竞态，码审 P2-3） */
        s_rejectFlag = true; /* 拒推沿→页面「资源不足，无法播放」（2026-10-20 需求②） */
        return false;
        }
        /* 段二插桩（2026-11-06 互审 P0-1）：accept 三值回填——30K 校准的实测依据
         * （post-start free/hwm 下降趋势与 [MEM]/tele 联合判读） */
        LOG_CPRINTF("[cast] initial-dl admit: intFree=%lu intLargest=%lu psram=%lu\n",
               (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
               (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
               (unsigned long)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        return true;
    }
#endif /* !SIM_BUILD（DLNA heap 段——sim admit 放行） */
}

/* ================= 中央仲裁 API（owner 登记/踢推送；§6.2 登记挂点表） ================= */
CastOwner cast_arb_owner(void) { return (CastOwner)s_owner; }
bool cast_arb_active(void)
{
    return s_owner == CAST_OWNER_AIRPLAY || s_owner == CAST_OWNER_DLNA;
}

void cast_arb_take(CastOwner who)
{
    if (who == CAST_OWNER_AIRPLAY || who == CAST_OWNER_DLNA)
    {
        castArbTakeSequence((uint8_t)who); /* 门面回调外显式接管（诊断/测试用） */
        return;
    }
    /* 传统源登记（LVGL/任务上下文）。§7.9 刀B1（互审 P0-4）：完整释放版——原轻路径
     * 仅 abortSession（只停输出面，AP 会话内存 30-45K 滞留=问题②主诉）+stopStream。
     * 现 AP 补 rtsp_server_drop_clients 异步全拆（client 任务自走 cleanup=任务/套接字/
     * 缓冲全收；mDNS 广播+RTSP 侦听保留=「只保留侦听」，iPhone 见断开重推即回）；
     * DLNA stopStream 链本就全收媒体面（NCMD_STOP→collect→任务退栈） */
#ifdef SIM_BUILD
    s_owner = (uint8_t)who; /* sim：无硬件侧会话可释放，仅登记 owner */
#else
    /* 2.26.8：恢复账已退役（推送结束回主菜单），原「清账防异步复电」随之消失 */
    bool apHad = AirPlay::streaming() || AirPlay::clientConnected();
    bool dlHad = Dlna::streaming();
    /* §7.25：先记在途 client 数——RadioUI 的 radio_cmd_page_enter 可能已 abortSession
     * 清掉 clientConnected 旗，但 RTSP TCP 会话还在（手机仍显示「已连接」）。
     * 因此 drop 必须无条件执行（无 client 时 no-op），不能只挂在 apHad 分支。 */
    uint8_t apClients = rtsp_server_client_count();
    if (apHad)
    {
        AirPlay::abortSession();    /* 同步停输出面（毫秒级，防双声源窗） */
        /* 码审 P2-5：owner 仍=AIRPLAY 时先走 release 序列——否则覆盖 owner 后
         * abortSession 内的 arbitrate(false) 因 mine=false 跳过 netradio_dac_release
         * =g_dacHold 永久滞 1，后续一切 netDacPower(false) 被门控（DAC 挂电泄漏） */
        if (s_owner == CAST_OWNER_AIRPLAY)
            castArbReleaseSequence(CAST_OWNER_AIRPLAY);
    }
    rtsp_server_drop_clients(); /* 异步全拆（置旗+shutdown，client 任务上下文自清） */
    s_owner = (uint8_t)who;
    if (dlHad)
        Dlna::stopStream();
    if (apHad || dlHad || apClients)
    {
        s_localTakeoverMs = lv_tick_get(); /* 刀C4：布防保护窗（有真实会话/在途 client） */
        LOG_CPRINTF("[cast] local takeover owner=%u: ap=%d dl=%d clients=%u released\n",
               (unsigned)who, (int)apHad, (int)dlHad, (unsigned)apClients);
    }
    /* 回页账不清（真机 R1 修正）：本分支同时是恢复链入口（cmd_play/page_enter→
     * take(NET/RADIO)），清账会误杀恢复伴生的回页窗；用户接管场景由 tick 消费
     * 的 onCastPage 守卫天然取消（用户切页=current≠castPage）。 */
#endif
}

void cast_arb_release(CastOwner who)
{
    if ((uint8_t)who == CAST_OWNER_AIRPLAY || (uint8_t)who == CAST_OWNER_DLNA)
        castArbReleaseSequence((uint8_t)who);
    else if (s_owner == (uint8_t)who)
        s_owner = CAST_OWNER_NONE;
}

/* ================= 协议服务状态机 ================= */
#ifndef SIM_BUILD
static void cast_try_start_ap(void)
{
    if (AirPlay::state() == AirPlayState::IDLE && AirPlay::enabled())
    {
        g_wifiHoldBits |= WIFI_HOLD_AIRPLAY; /* 同步置位：防 tick 500ms 窗内 netSvc 尾杀网 */
        /* 章程模型（M 架构回归，2026-11-07）：侦听常驻=完整栈一次建全（会话面
         * output/receiver+RTSP accept+mDNS）。窗口模型的 mDNS-only 分流遗产：
         * 不置 listenWanted 则 start 跳过 receiver init → 手机推 RECORD 必 500
         * （真机取证 2.24.11：7000 通是 heal 重建 accept 的假象，会话面 NULL）。
         * 协议切走走 AirPlay::stop() 复位（start 序列外不遗留）。 */
        AirPlay::setListenWanted(true);
        /* §13.4：显式传名（NVS airplay/name 优先>MyRadio-MAC后缀）——修裸名
         * "MyRadio"（AirPlay 内部缺省不带后缀，两协议口径不一致） */
        AirPlay::start(cast_ap_device_name());
    }
}

static void cast_try_start_dl(void)
{
    if (!Dlna::started() && Dlna::enabled())
    {
        g_wifiHoldBits |= WIFI_HOLD_DLNA;
        Dlna::start(cast_dlna_device_name()); /* MyRadio-MAC后四位（2026-10-19 用户定案） */
    }
}
#endif

/* WiFi 自动拉起（两旧 UI 的 ensure 合一为服务级一份：水位门/owner 门/5s 节流） */
static bool castWifiEnsure(void)
{
#ifndef SIM_BUILD
    if (castWifiConnected())
    {
        /* 2026-11-02：本次拉起的凭据连上了 → 写共享「上次成功」供 netSvc 起步。
         * setter 内部已按「当前 SSID == 该条凭据」校验（互审 P2-1 收口）。 */
        if (!s_upPrev && s_begunIdx != 0xFF)
            wifiStoreSetLastGood(s_begunIdx);
        if (!s_upPrev)
        {
            /* 连上沿清在场列表/负缓存（方案 v1.1）：下次断连从 lastGood 快路径重走 */
            s_wifiPresentN = 0;
            s_wifiPresentPos = 0;
            s_wifiNegCacheMs = 0;
        }
        s_upPrev = true;
        return true;
    }
    s_upPrev = false;
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < 25000)
        return false; /* 2.23.133 低水位门（begin=phy init NO_MEM abort 死机） */
    if (g_wifiOwner == WIFI_OWNER_PROV)
        return false; /* 配网 softAP 会话持有，别抢（门户 J.2） */
    if (g_wifiOwner == WIFI_OWNER_OTA)
        return false; /* netSvc 心跳接管期：等它收尾（2.23.127 防 begin/关网互抢） */
    if (g_wifiOwner == WIFI_OWNER_SETTING)
        return false; /* 设置页优先连接换网窗口：等它结算（v2.23.194 §2.3 避让）*/
    /* 2026-11-02：他方正在持网连接（网收/天气）期间不并发 begin——避免两条管线同时
     * 扫不同 SSID 互相打断，也避免终态事件跨归因误判快速失败。对方 give-up/连上后
     * 本函数下一拍自然恢复。 */
    if (g_wifiOwner == WIFI_OWNER_NETRADIO || g_wifiOwner == WIFI_OWNER_WEATHER)
        return false;
    uint32_t now = millis();
    uint8_t n = wifiStoreCount();
    if (n == 0)
        return false; /* 凭据仓空=从未配网 */
    if (!s_wifiIdxInit || s_wifiVer != wifiStoreVer())
    {
        s_wifiVer = wifiStoreVer(); /* 仓变更（置顶/删除/新配网）→ 重新取 lastGood */
        s_wifiIdx = wifiStoreLastGood();
        s_wifiIdxInit = true;
    }
    if (s_wifiIdx >= n)
        s_wifiIdx = 0;
    /* 2026-11-02：本次尝试内出现终态断开事件（AP 不在/认证失败）→ 立即轮换下一条；
     * 原实现恒用 [0]，[0] 的网络关掉后推送服务永远起不来。仅当**确有可轮换的下一条**
     * 时才绕过 5s 节流；单凭据场景保持 5s 重试节奏（互审 P2-3：避免 2.5s 一轮的
     * 空口空转）。 */
    uint32_t tm = wifiRetryLastTerminalMs();
    bool terminal = (tm != 0 && s_wifiTryMs != 0 &&
                     wrFailFastDueSince(tm, s_wifiTryMs, now,
                                        WR_FAILFAST_SETTLE_MS, WR_FAILFAST_HOLD_MS));
    /* ===== 在场过滤择优（方案 v1.1 §2.2；互审 P0-1 时序反转）=====
     * 首个终态失败才扫描（盲试一次失败≈一次全信道扫描，扫描前置=常见场景净回归）。
     * n≤1 跳过（单凭据扫不扫都得试它）；负缓存 60s 内不重扫；15s 发起节流。 */
    if (terminal && n > 1 && s_wifiScanState == 0 &&
        s_wifiPresentN == 0 && s_wifiNegCacheMs != 0 && now - s_wifiNegCacheMs < 60000)
    {
        /* 负缓存期：直接走既有全仓盲轮（下方 rotate），不扫描 */
    }
    else if (terminal && n > 1 && s_wifiScanState == 0 && s_wifiPresentN == 0 &&
             (s_wifiNegCacheMs == 0 || now - s_wifiNegCacheMs >= 60000) &&
             (s_wifiScanLastMs == 0 || now - s_wifiScanLastMs >= 15000))
    {
        uint32_t ver = wifiStoreVer();
        if (wifiCredsScanKick(ver) == 0)
        {
            s_wifiScanState = 1;
            s_wifiScanStartMs = now;
            s_wifiScanVer = ver;
            s_wifiTryMs = now; /* 扫描期冻结 begin 节流基准 */
            return false; /* 本拍转扫描，下拍起 poll */
        }
    }
    if (s_wifiScanState == 1)
    {
        /* SCANNING：6s 看门狗（P0-2：库超时恒 60s 且自连循环会打断） */
        uint8_t kept[WSTORE_CAP];
        int8_t rc = wifiCredsScanCollect(s_wifiScanVer, kept, WSTORE_CAP);
        if (rc == 0 && now - s_wifiScanStartMs < 6000)
            return false; /* 进行中 */
        s_wifiScanState = 0;
        s_wifiScanLastMs = now;
        if (rc == 0)
        {
            wifiCredsScanAbort(); /* 6s 看门狗超时：清位回落盲轮 */
            LOG_PRINTLN("[cast] wifi scan watchdog -> blind rotate");
        }
        else if (rc > 0)
        {
            memcpy(s_wifiPresent, kept, rc);
            s_wifiPresentN = rc;
            s_wifiPresentPos = 0;
            s_wifiNegCacheMs = 0; /* 有匹配=清负缓存 */
            LOG_PRINTF("[cast] wifi present list n=%u, first idx=%u\n",
                          (unsigned)rc, (unsigned)kept[0]);
        }
        else if (rc == -4)
        {
            s_wifiNegCacheMs = now; /* 本方完成确认无匹配 → 60s 负缓存 */
            LOG_PRINTLN("[cast] wifi scan: no recorded ssid present (negcache 60s)");
        }
        /* -1 超时/-2 仓变/-3 非本方：回落盲轮，不写负缓存（P1-5） */
        if (s_wifiPresentN == 0)
            s_wifiIdx = 0; /* 回落：从仓序首重走盲轮 */
    }
    bool rotate = terminal && n > 1;
    if (!rotate && s_wifiTryMs != 0 && now - s_wifiTryMs < 5000)
        return false; /* 重连节流 */
    if (rotate)
    {
        if (s_wifiPresentN > 0)
        {
            /* 在场列表内轮换（P0-3：择优一次性后走列表；列表耗尽清表回落全仓盲轮） */
            s_wifiPresentPos++;
            if (s_wifiPresentPos >= s_wifiPresentN)
            {
                s_wifiPresentN = 0;
                s_wifiPresentPos = 0;
                s_wifiIdx = 0;
                LOG_PRINTLN("[cast] wifi present list exhausted -> blind rotate");
            }
            else
                s_wifiIdx = s_wifiPresent[s_wifiPresentPos];
        }
        else
            s_wifiIdx = (uint8_t)((s_wifiIdx + 1) % n);
        LOG_PRINTF("[cast] wifi rotate -> cred[%u] (reason=%u age=%ums present=%u)\n",
                      (unsigned)s_wifiIdx, (unsigned)wifiRetryLastTerminalReason(),
                      (unsigned)(now - tm), (unsigned)s_wifiPresentN);
    }
    char ssid[WSTORE_SSID_MAX + 1], pass[WSTORE_PASS_MAX + 1];
    if (!wifiStoreGet(s_wifiIdx, ssid, sizeof(ssid), pass, sizeof(pass)))
        return false;
    s_wifiTryMs = now;
    s_begunIdx = s_wifiIdx;
    LOG_PRINTF("[cast] wifiBegin: %s (cred[%u])\n", ssid, (unsigned)s_wifiIdx);
    /* 2026-11-02 互审 P1-3：本函数跑在 LVGL 500ms tick 上下文，必须用**非阻塞**入口
     * （阻塞版每次 120ms×N 会冻结渲染）。失败=驱动仍 connecting，下拍再试。 */
    if (!wifiCredsBeginTry(s_wifiIdx))
    {
        LOG_PRINTF("[cast] wifi begin busy (cred[%u])\n", (unsigned)s_wifiIdx);
        s_wifiTryMs = now; /* 本拍没发起：按节流下拍再试，防每 tick 空转 */
    }
    return false; /* 保持原返回语义：本拍未连上 */
#else
    return false;
#endif
}

#ifndef SIM_BUILD
/* 持有释放收尾（60s 宽限+四条件复查，AirPlayUI ap_wifi_release_cb 同款）：服务层
 * 触发条件=两协议都 OFF（页退不再触发——服务常驻不随页停） */
static void cast_wifi_release_cb(lv_timer_t *t)
{
    lv_timer_del(t);
    s_wifiReleaseTmr = NULL;
    if (wifiHoldActive() || !netradio_wifi_idle() || !weather_wifi_idle() || ota_busy())
        return; /* 他方已持网，交还关网责任 */
    if (g_wifiOwner == WIFI_OWNER_NONE) /* OTA 归属不碰（netSvcConnect 在途保护） */
    {
        LOG_PRINTLN("[cast] wifi release: idle -> WIFI_OFF");
        WiFi.disconnect(true, true);
        WiFi.mode(WIFI_OFF);
    }
}

static void castWifiRelease(void)
{
    if (s_wifiReleaseTmr)
        return;
    s_wifiReleaseTmr = lv_timer_create(cast_wifi_release_cb, 60000, NULL);
    lv_timer_set_repeat_count(s_wifiReleaseTmr, 1);
}

/* WiFi 断连事件（两旧 UI 各注册一次合一：限频取证+10s 未回拆残局） */
static void cast_wifi_evt_cb(WiFiEvent_t ev, WiFiEventInfo_t info)
{
    static int64_t s_lastLogUs = 0;
    (void)ev;
    int reason = info.wifi_sta_disconnected.reason;
    int64_t nowUs = esp_timer_get_time();
    if (nowUs - s_lastLogUs >= 10000000LL)
    {
        s_lastLogUs = nowUs;
        LOG_PRINTF("[cast] STA_DISCONNECTED reason=%d status=%d\n",
                      reason, (int)WiFi.status());
    }
    if (s_wifiDownMs == 0)
        s_wifiDownMs = millis();
    s_wifiDown = true;
}
#endif

/* 推送会话活判据（v1.1 P1-2→真机 R1 修正）：只认推送侧活动。**不含本地源
 * take**——网收/FM 恢复链必经 cmd_play/page_enter→cast_arb_take(NET/RADIO)
 * （置 s_takeMs/s_owner），把它算「会话活」=置窗恒拒（R1 取证：released 后
 * 0.3s 的 take(NET) 误杀回页窗）。交接计时只对推送 owner 有意义；挂起抢页
 * 请求只认推送协议（本地源请求非会话）。 */
static bool cast_push_session_live(void)
{
    if (s_preempting)
        return true;
    if (AirPlay::streaming() || AirPlay::clientConnected())
        return true;
    if (Dlna::streaming())
        return true;
    /* s_takeMs 项删除（第三轮 R1 取证）：恢复链 take(NET) 内 :818 release 时点
     * s_owner 尚=AP 旧值+takeMs 新值=误判；推送 take 在途已由 clientConnected
     * （accept 即置）兜住，本项只误伤。 */
    if (s_takeoverReq == (uint8_t)CAST_OWNER_AIRPLAY ||
        s_takeoverReq == (uint8_t)CAST_OWNER_DLNA)
        return true;
    return false;
}

/* ================= 抢页消费（tick=LVGL 上下文；§4.2） ================= */
static uint8_t castPageIdOf(void)
{
    const AppPage *p = app_ui_current_page();
    if (p == &wifiProvPage)
        return CAST_PAGE_PORTAL;
    if (p == &bootPage)
        return CAST_PAGE_BOOT;
    return CAST_PAGE_OTHER;
}

static void castConsumeTakeover(void)
{
    uint8_t req = s_takeoverReq;
    if (req == CAST_OWNER_NONE)
        return;
    /* 服务全关或请求协议已被关（v1.2 互审 P1-4）：旗作废——双关后旧请求不得把用户
     * 拉进 castPage 落在全关提示页 */
    if (!cast_svc_serving() ||
        (req == CAST_OWNER_AIRPLAY && !AirPlay::enabled()) ||
        (req == CAST_OWNER_DLNA && !Dlna::enabled()))
    {
        s_takeoverReq = CAST_OWNER_NONE;
        return;
    }
#ifndef SIM_BUILD
    bool allowed = cast_takeover_allowed(castPageIdOf(), brightness_is_off(),
                                         ota_busy(), alarm_ring_active());
#else
    bool allowed = cast_takeover_allowed(castPageIdOf(), false, false, false);
#endif
    if (!allowed)
        return; /* 挂起：旗保留，例外解除沿下拍自愈补跳（四观察点收敛一处） */
    app_ui_go(&castPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
    /* 成功判定（互审 P1-5）：app_ui_go 节流窗静默丢弃→旗下拍重试 */
    if (app_ui_current_page() == &castPage)
        s_takeoverReq = CAST_OWNER_NONE;
    /* 2.26.8：来源页记录退役（回页目标恒=主菜单，用户定案） */
}

/* 回页消费（tick=LVGL 上下文；方案 v1.1 §2.4）：宽限窗到点复核会话活（防回页
 * 反杀重连 P0-1——FM/网收页 create 走 cast_arb_take 拆新会话），例外分流：
 * 熄屏=挂起顺延（不亮屏，亮屏沿自愈，P1-1）；其余不满足=取消清账。
 * 前置清除类判定（会话活/已离页）在 decide 返回 false 时按中间量分流取消。 */
static void castConsumeReturnPage(void)
{
    if (s_returnPageDueMs == 0)
        return;
    uint32_t now = (uint32_t)lv_tick_get();
    /* 宽限 = want 时刻起算（release 置 wantMs），到点才判会话活 */
    if ((int32_t)(now - s_returnPageDueMs - (uint32_t)CAST_RETURN_GRACE_MS) < 0)
        return;
    bool onCastPage = (app_ui_current_page() == &castPage);
    bool live = cast_push_session_live();
#ifdef SIM_BUILD
    bool screenOff = false; /* sim 无亮度桩（对齐 castConsumeTakeover 惯例） */
#else
    bool screenOff = brightness_is_off();
#endif
    /* 2.26.8（用户定案）：目标恒=主菜单；仅用户仍在推送页时导航（已离开不拽人） */
    const AppPage *tgt = &menuPage;
    if (live || !onCastPage)
    {
        /* 会话活（手机重连/新交接在途）或用户已自行离页=取消（P0-2/P1-2） */
        s_returnPageDueMs = 0;
        LOG_CPRINTF("[cast] return-page cancel (live=%d page=%d)\n", (int)live, (int)onCastPage);
        return;
    }
#ifdef SIM_BUILD
    bool recentInput = false, otaBusy = false, alarmOn = false;
#else
    bool recentInput = (uint32_t)(now - app_ui_last_input_ms()) < 1000;
    bool otaBusy = ota_busy();
    bool alarmOn = alarm_ring_active();
#endif
    bool go = cast_return_decide(now, s_returnPageDueMs, live, onCastPage,
                                 /*targetOk=*/true, screenOff, otaBusy, alarmOn,
                                 recentInput);
    if (go)
    {
        app_ui_go(tgt, LV_SCR_LOAD_ANIM_FADE_IN, 250);
        if (app_ui_current_page() == tgt)
            LOG_CPRINTF("[cast] return-page -> menu done\n");
        /* 无论 go 成败都收账（成功=到达；失败=下拍不再重试，防 livelock P1-5-A） */
        s_returnPageDueMs = 0;
    }
    else if (screenOff)
    {
        /* 熄屏挂起顺延（P1-1：看片熄屏是主场景；回页不打亮度打点=不会亮屏） */
        s_returnPageDueMs = now + CAST_RETURN_GRACE_MS;
    }
    else
    {
        /* OTA/闹钟/近输入：取消（近输入顺延取消而非重试=用户正在操作，尊重） */
        s_returnPageDueMs = 0;
        LOG_CPRINTF("[cast] return-page cancel (input/ota/alarm)\n");
    }
}

/* ================= 保活 tick（500ms LVGL timer；方案 §3.2） ================= */

#ifndef SIM_BUILD
/* §7.17 碎片化看门狗（纯观测兜底）：总量充裕+最大块持续 5 分钟 <2K=碎片化瘫痪
 * （真机 intFree=15K/largest=1.1K 实录，无 compaction 只会加深）→受控 esp_restart。
 * 灾难回滚注记（2026-10-22）：原 §7.16 探测任务+服务双翻自愈整组撤除——探测在
 * 网收播放常态低水位下误判「服务死亡」→反复 cast_set_*_enabled 双翻重启 AirPlay
 * 栈→iPhone 对重启后的 mDNS 自动重连→会话建立→抢播踢网收+跳推送页=「网收不播
 * +莫名跳推送」灾难（用户实机报障）。探测式自愈在低水位常态不可用，留档 git。 */
static uint32_t s_fragMs = 0;

static void castFragWatch(void)
{
    uint32_t now = millis();
    uint32_t freeI = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    uint32_t largI = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    if (freeI > 20000 && largI < 2048)
    {
        if (s_fragMs == 0)
        {
            s_fragMs = now;
            LOG_PRINTF("[cast] fragmentation detected (free=%u largest=%u), watching 5min\n",
                          (unsigned)freeI, (unsigned)largI);
        }
        else if (now - s_fragMs > 300000)
        {
            LOG_PRINTLN("[cast] fragmentation 5min sustained -> controlled restart");
            Serial.flush();
            esp_restart();
        }
    }
    else
    {
        s_fragMs = 0;
    }
}
#endif

#ifndef SIM_BUILD
/* ===== §7.20 八步③：listener 被动恢复（health DEAD 判据驱动） =====
 * 原则（sol §7.18.8 步骤3）：只重建失效的 listener，保留 mDNS/SSDP 注册；
 * 禁整栈双翻（不碰 enabled 位、不调 AirPlay::stop/start）。指数退避 5→10→20→40→80s，
 * 冷却窗 60s；交接窗（s_takeMs/s_preempting）内不动手。 */
static uint8_t s_apHealN = 0, s_dlHealN = 0;
static uint32_t s_apHealNextMs = 0, s_dlHealNextMs = 0;
static volatile bool s_dlHealBusy = false;

static uint32_t heal_backoff_ms(uint8_t n) /* 5,10,20,40,80 上限 */
{
    uint32_t v = 5000u << (n > 5 ? 5 : n);
    return v > 80000u ? 80000u : v;
}

/* DLNA 服务任务恢复：stop/start 有焚毁等待（≤3s）→ 独立一次性任务，禁阻塞 LVGL */
static void castDlnaHealTask(void *)
{
    LOG_PRINTLN("[cast] heal dl: restarting dlna_srv task");
    Dlna::stop();
    vTaskDelay(pdMS_TO_TICKS(300));
    if (Dlna::enabled())
    {
        Dlna::start(cast_dlna_device_name());
    }
    LOG_PRINTF("[cast] heal dl: done started=%d hb=%u\n",
                  (int)Dlna::started(), (unsigned)Dlna::heartbeatMs());
    s_dlHealBusy = false;
    vTaskDelete(NULL);
}

/* §7.22d DLNA HTTP 探活任务：60s 一次、3s 响应窗、连续 3 次失败=handler 卡死。
 * 独立任务上下文（不在 LVGL tick 阻塞）；会话在播不探（handler 正忙属正常）。
 * DLNA 走 SSDP，重启会重播 alive（对控制点=设备重新出现，不涉 iPhone mDNS 抢播）。 */
static volatile bool s_dlHttpProbeDead = false;

static void castDlnaProbeTask(void *)
{
    uint8_t fail = 0;
    for (;;)
    {
        vTaskDelay(pdMS_TO_TICKS(60000));
        if (!Dlna::enabled())
        {
            /* P1-1：非选中协议的探活任务不常驻——退出并把创建位归还 tick，
             * 下次选中 DLNA 时按需重建（3KB 栈随生命周期，不白占内部堆）。 */
            LOG_CPRINTF("[cast] dl probe task exit (dlna disabled)\n");
            s_dlProbeStarted = false;
            vTaskDelete(NULL);
        }
        if (!Dlna::started() || Dlna::streaming() ||
            s_pushPhase != CPP_IDLE || s_pushRunning != s_pushDesired)
        {
            fail = 0;
            continue;
        }
        bool ok = false;
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd >= 0)
        {
            int fl = fcntl(fd, F_GETFL, 0);
            if (fl >= 0)
                fcntl(fd, F_SETFL, fl | O_NONBLOCK);
            struct sockaddr_in a;
            memset(&a, 0, sizeof(a));
            a.sin_family = AF_INET;
            a.sin_port = htons(49152);
            a.sin_addr.s_addr = htonl(0x7F000001);
            if (connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0 ||
                errno == EINPROGRESS || errno == EAGAIN)
            {
                /* §7.30 BUG-4 修订：①请求必须以空行 \r\n\r\n 结尾——dlna_http.c
                 * 只在收齐头结束符后 dispatch，缺行=服务端永等=探活 100% 假阴性
                 * （心跳新鲜却 unresponsive x3 的真凶，待机期无谓 srv 重启每
                 * ~3min 一轮=堆碎裂引擎）；②EINPROGRESS 后先确认连接完成再发；
                 * ③send 计量（MSG_DONTWAIT 部分写重试）。 */
                static const char req[] = "GET /description.xml HTTP/1.1\r\n"
                                          "HOST: x\r\n"
                                          "Connection: close\r\n"
                                          "\r\n";
                const size_t reqLen = sizeof(req) - 1;
                int soerr = 0;
                socklen_t sl = sizeof(soerr);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl) != 0)
                    soerr = -1; /* 探测失败按连接失败处理 */
                size_t sent = 0;
                if (soerr == EINPROGRESS || soerr == EAGAIN || soerr == EWOULDBLOCK)
                {
                    soerr = EINPROGRESS;
                    for (int i = 0; i < 50 && soerr == EINPROGRESS; i++)
                    {
                        vTaskDelay(pdMS_TO_TICKS(10));
                        socklen_t sl2 = sizeof(soerr);
                        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl2) != 0)
                            break;
                    }
                }
                if (soerr == 0)
                {
                    for (int i = 0; i < 50 && sent < reqLen; i++)
                    {
                        ssize_t sn = send(fd, req + sent, reqLen - sent, MSG_DONTWAIT);
                        if (sn > 0)
                            sent += (size_t)sn;
                        else
                            vTaskDelay(pdMS_TO_TICKS(10));
                    }
                }
                if (sent == reqLen)
                {
                    for (int i = 0; i < 60 && !ok; i++)
                    {
                        vTaskDelay(pdMS_TO_TICKS(50));
                        char b[32];
                        if (recv(fd, b, sizeof(b), MSG_DONTWAIT) > 0)
                            ok = true; /* dispatch 必回 HTTP 状态行：收到任意字节=handler 活 */
                    }
                }
            }
            struct linger lg = { .l_onoff = 1, .l_linger = 0 };
            setsockopt(fd, SOL_SOCKET, SO_LINGER, &lg, sizeof(lg));
            close(fd);
        }
        fail = ok ? 0 : (uint8_t)(fail + 1);
        if (fail >= 3)
        {
            LOG_PRINTLN("[cast] heal dl: http unresponsive x3 -> flag restart");
            fail = 0;
            s_dlHttpProbeDead = true;
        }
    }
}

static void castListenerHeal(void)
{
    uint32_t now = millis();
    if (s_listenSuspend)
        return; /* 2.26.2 订阅刷新 tier2.5：侦听面主动暂停期不得 heal 重建（会立刻吃回刚释放的内存） */
    /* §7.24 P0-1 配套：协议栈尚未建立（START）或切换中绝不 heal——否则
     * 「已 enabled 但 start 未完成」会被误判 listener DEAD，restartListener()
     * 抢先把 accept 链建起来，随后 AirPlay::start 的 rtsp_server_start 必失败
     * （真机实测 259/ESP_ERR_INVALID_ARG + mDNS 服务已存在，栈永久半启动）。 */
    if (s_pushPhase != CPP_IDLE || s_pushRunning != s_pushDesired)
        return;
    if (s_takeMs != 0 || s_preempting)
        return; /* 交接窗内不动（避免与新源启动竞争） */
    if (!castWifiConnected())
        return;

    /* AirPlay：enabled + 侦听死 + 无活动会话（有会话时 listener 必活）。
     * 常驻模型（M 架构回归，2026-11-07）：协议选 AirPlay=侦听常驻——侦听死=
     * 真异常，heal 重建（窗口模型的 WAITING/SESSION 门随窗口机制退役）。 */
    if (AirPlay::enabled() && !AirPlay::listenerAlive() &&
        AirPlay::state() != AirPlayState::STREAMING &&
        (!s_apHealNextMs || (int32_t)(now - s_apHealNextMs) >= 0))
    {
        s_apHealN = (uint8_t)(s_apHealN + 1);
        LOG_PRINTF("[cast] heal ap #%u: listener DEAD -> rebuild accept task\n",
                      (unsigned)s_apHealN);
        bool ok = AirPlay::restartListener();
        if (ok)
        {
            s_apHealN = 0; /* 成功即复位退避；仍死则继续退避 */
            s_apHealNextMs = now + 5000;
        }
        else
        {
            s_apHealNextMs = now + heal_backoff_ms(s_apHealN);
            LOG_PRINTF("[cast] heal ap #%u FAIL, next in %ums\n",
                          (unsigned)s_apHealN, (unsigned)heal_backoff_ms(s_apHealN));
        }
    }

    /* DLNA：enabled + started + 心跳停走（>5s）→ 一次性任务重启服务任务；
     * §7.22b：心跳活但 HTTP handler 卡死（任务在跑、新连接无响应=用户「DLNA 时灵
     * 时不灵」）→ 本地自探活判死（连续 2 次无响应）也重启。DLNA 走 SSDP，重启会
     * 重播 alive（对 DLNA 控制点=正常的设备出现，不涉及 iPhone mDNS 抢播）。 */
    /* §7.22d：探活移到独立任务（tick 内 3s 阻塞会卡 LVGL——设计错误修正）；
     * 本处只读任务置的旗。 */
    /* §7.29 刀二：ext 会话活动期抑制 DLNA heal——srv 任务在转接窗自认延迟
     * 2~3s（§7.9 刀D3），心跳停 5s 即误判死→stop/start 10K 内部堆进出=
     * 内部堆碎裂引擎（DLNA×HTTPS 压测实锤：每推送周期一轮 restart，且深碎
     * 态 restart 后 SSDP 失联）。会话在跑时 srv 慢是预期，重启是毁灭 */
    if (netradio_ext_active())
        return;
    uint32_t hb = Dlna::heartbeatMs();
    bool dlHbDead = Dlna::enabled() && Dlna::started() && hb != 0 && (now - hb) > 5000;
    bool dlHttpDead = s_dlHttpProbeDead;
    if (dlHttpDead)
        s_dlHttpProbeDead = false;
    bool dlDead = dlHbDead || dlHttpDead;
    if (dlDead && !s_dlHealBusy &&
        (!s_dlHealNextMs || (int32_t)(now - s_dlHealNextMs) >= 0))
    {
        s_dlHealN = (uint8_t)(s_dlHealN + 1);
        LOG_PRINTF("[cast] heal dl #%u: heartbeat stale %ums%s -> restart task\n",
                      (unsigned)s_dlHealN, (unsigned)(now - hb),
                      dlHttpDead ? " + http unresponsive" : "");
        s_dlHealBusy = true;
        BaseType_t ok = xTaskCreate(castDlnaHealTask, "castHeal", 4096, NULL, 2, NULL);
        if (ok != pdPASS)
        {
            s_dlHealBusy = false;
            s_dlHealNextMs = now + heal_backoff_ms(s_dlHealN);
        }
        else
        {
            s_dlHealNextMs = now + 60000; /* 冷却 60s（重启本身有耗时） */
        }
    }
}

static void cast_health_log(void)
{
    /* §7.19 验收基建：30s 一次服务健康上报（listener 存活=终极目标②的可判定证据；
     * 心跳停走且 enabled 在=侦听已死，八步③被动恢复的触发源） */
    static uint32_t lastMs = 0;
    uint32_t now = millis();
    if (lastMs && now - lastMs < 30000)
        return;
    lastMs = now;
    uint32_t rxp = 0, decp = 0, dropp = 0, undp = 0;
    AirPlay::streamStats(&rxp, &decp, &dropp, &undp);
    extern uint32_t g_castTickN; /* 2.26.1 诊断：tick 存活计数（cast_tick_cb 自增） */
    LOG_PRINTF("[cast] health t=%u ap=%s dl=%s push=%u/%u/%u ap_dec=%u net_up=%d net_pcm=%u "
                  "free=%u largest=%u\n",
                  (unsigned)g_castTickN,
                  AirPlay::enabled() ? (AirPlay::listenerAlive() ? "listen" : "DEAD") : "off",
                  Dlna::enabled() ? ((Dlna::heartbeatMs() != 0 &&
                                      (now - Dlna::heartbeatMs()) < 3000) ? "listen" : "DEAD")
                                  : "off",
                  (unsigned)s_pushDesired, (unsigned)s_pushRunning, (unsigned)s_pushPhase,
                  (unsigned)decp, (int)netradio_audio_up(),
                  (unsigned)netradio_first_pcm_seq(),
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
}
#endif /* SIM_BUILD：listener 自愈/健康上报仅真机（串口/WiFi/socket 实体） */

/* ===== §7.24 推送协议状态机实现（互审 P0-1/P0-3/P0-5） ===== */
static uint32_t castPushNow(void)
{
#ifdef SIM_BUILD
    return (uint32_t)lv_tick_get(); /* sim 无 Arduino millis */
#else
    return millis();
#endif
}
#ifndef SIM_BUILD
static bool pushNvsLoad(uint8_t *v)
{
    nvs_handle_t h;
    if (nvs_open("castcfg", NVS_READONLY, &h) != ESP_OK)
        return false; /* 键不存在=首次升级，由 castPushInit 迁移旧两键 */
    esp_err_t e = nvs_get_u8(h, "proto", v);
    nvs_close(h);
    return e == ESP_OK;
}
static bool pushNvsSave(uint8_t v)
{
    nvs_handle_t h;
    if (nvs_open("castcfg", NVS_READWRITE, &h) != ESP_OK)
        return false;
    bool ok = (nvs_set_u8(h, "proto", v) == ESP_OK) && (nvs_commit(h) == ESP_OK);
    nvs_close(h);
    return ok; /* 单键单次 commit=掉电要么旧值要么新值，绝不出现双开中间态 */
}
#else
static uint8_t s_simProto = CAST_PUSH_AIRPLAY;
static bool s_simProtoSaved = false;
static bool pushNvsLoad(uint8_t *v)
{
    if (!s_simProtoSaved)
        return false;
    *v = s_simProto;
    return true;
}
static bool pushNvsSave(uint8_t v)
{
    s_simProto = v;
    s_simProtoSaved = true;
    return true;
}
#endif

static bool pushRunningNow(uint8_t p)
{
    if (p == CAST_PUSH_AIRPLAY)
        return AirPlay::state() != AirPlayState::IDLE;
    if (p == CAST_PUSH_DLNA)
        return Dlna::started();
    return false;
}
static bool pushDrained(uint8_t p)
{
    if (p == CAST_PUSH_AIRPLAY)
        return AirPlay::drained();
    if (p == CAST_PUSH_DLNA)
        return Dlna::drained();
    return true;
}

static void castPushInit(void)
{
    if (s_pushInited)
        return;
    s_pushInited = true;
    uint8_t v = CAST_PUSH_OFF;
    bool has = pushNvsLoad(&v);
    if (!has || v > CAST_PUSH_DLNA)
    {
        /* 首次升级迁移：旧固件两键双开→保留 AirPlay（用户主力 iPhone）；
         * 两键单开→沿用；全关→关。迁移结果写新单键，旧两键仅作兼容镜像。 */
        bool ap = AirPlay::enabled(), dl = Dlna::enabled();
        if (ap && dl)
        {
            v = CAST_PUSH_AIRPLAY;
            LOG_CPRINTF("[cast] push proto migrate both->airplay\n");
        }
        else
            v = (uint8_t)cast_push_migrate_choice(ap, dl);
        pushNvsSave(v);
    }
    s_pushDesired = v;
    /* 镜像对齐：非目标协议一律 enabled=0（服务 tick 的持网位/启停全部跟随镜像） */
    if (v != CAST_PUSH_AIRPLAY && AirPlay::enabled())
        AirPlay::setEnabled(false);
    if (v != CAST_PUSH_DLNA && Dlna::enabled())
        Dlna::setEnabled(false);
    if (v == CAST_PUSH_AIRPLAY && !AirPlay::enabled())
        AirPlay::setEnabled(true);
    if (v == CAST_PUSH_DLNA && !Dlna::enabled())
        Dlna::setEnabled(true);
    s_pushRunning = pushRunningNow(CAST_PUSH_AIRPLAY) ? CAST_PUSH_AIRPLAY
                    : pushRunningNow(CAST_PUSH_DLNA) ? CAST_PUSH_DLNA
                                                     : CAST_PUSH_OFF;
    if (s_pushRunning != CAST_PUSH_OFF && s_pushRunning != v)
    {
        s_pushPhase = CPP_DRAIN; /* 启动早期残留栈（正常不可达）=先退净 */
        if (s_pushRunning == CAST_PUSH_AIRPLAY)
            cast_set_airplay_enabled(false);
        else
            cast_set_dlna_enabled(false);
    }
    else
        s_pushPhase = (v == CAST_PUSH_OFF) ? CPP_IDLE : CPP_START;
    s_pushPhaseMs = castPushNow();
    s_pushForceStop = false;
    LOG_CPRINTF("[cast] push init desired=%u running=%u phase=%u\n",
           (unsigned)s_pushDesired, (unsigned)s_pushRunning, (unsigned)s_pushPhase);
}

/* 500ms tick 顶端调用：驱动 desired/running/phase 串行迁移（LVGL 单线程） */
static void castPushTick(void)
{
    castPushInit();
    uint32_t now = castPushNow();

    /* ===== OTA 升级暂挂应用（附录 T；LVGL 上下文单点写状态机，netSvc 只置旗） =====
     * 对齐 cast_set_push_proto(OFF) 的非 NVS 子集：关 enabled 镜像（顺带 s_stopReq*=
     * true，下一拍消费停栈）+ RAM 压 desired=OFF + 运行栈转 DRAIN。NVS 单键偏好不动，
     * 重启后 castPushInit 按偏好自恢复。 */
    if (s_otaSuspend && !s_otaApplied)
    {
        s_otaApplied = true;
        if (AirPlay::enabled())
            cast_set_airplay_enabled(false);
        if (Dlna::enabled())
            cast_set_dlna_enabled(false);
        uint8_t running = pushRunningNow(CAST_PUSH_AIRPLAY) ? CAST_PUSH_AIRPLAY
                          : pushRunningNow(CAST_PUSH_DLNA) ? CAST_PUSH_DLNA
                                                           : CAST_PUSH_OFF;
        s_pushRunning = running;
        s_pushDesired = CAST_PUSH_OFF;
        s_pushForceStop = false;
        s_pushPhaseMs = now;
        s_pushPhase = (running != CAST_PUSH_OFF) ? CPP_DRAIN : CPP_IDLE;
        g_wifiHoldBits |= WIFI_HOLD_CASTSW;
        LOG_CPRINTF("[cast] ota suspend applied running=%u\n", (unsigned)running);
    }

    /* P0-5：切换窗持网位——DRAIN/START 期间即使短暂零 enabled 也不得触发
     * 60s 关网宽限（宽限起点必须从「真正 desired=OFF 且旧栈退净」重新计时） */
    if (s_pushPhase == CPP_DRAIN || s_pushPhase == CPP_START)
        g_wifiHoldBits |= WIFI_HOLD_CASTSW;
    else
        g_wifiHoldBits &= (uint8_t)~WIFI_HOLD_CASTSW;

    if (s_pushPhase == CPP_DRAIN)
    {
        uint8_t old = s_pushRunning;
        if (old == CAST_PUSH_OFF || pushDrained(old))
        {
            LOG_CPRINTF("[cast] push drain done old=%u drained=1\n", (unsigned)old);
            s_pushRunning = CAST_PUSH_OFF;
            s_pushPhase = (s_pushDesired == CAST_PUSH_OFF) ? CPP_IDLE : CPP_START;
            s_pushPhaseMs = now;
            s_pushForceStop = false;
            return;
        }
        uint32_t el = now - s_pushPhaseMs;
        if (el > 5000 && !s_pushForceStop)
        {
            /* 5s 软超时：强制再停一次（stop 幂等），再给 3s 退净 */
            s_pushForceStop = true;
            LOG_CPRINTF("[cast] push drain slow old=%u -> force stop\n", (unsigned)old);
            if (old == CAST_PUSH_AIRPLAY)
            {
                AirPlay::stop();
                s_stopReqAp = false;
            }
            else if (old == CAST_PUSH_DLNA)
            {
                Dlna::stop();
                s_stopReqDl = false;
            }
        }
        if (el > 8000)
        {
            /* P0-1 硬收口：旧栈 8s 未退净 → 目标不启动，落 OFF（绝不双栈并存）。
             * zombie 只能靠重启清扫，故此处不重试启用任何协议。
             * OTA 暂挂期分支（附录 T）：不写 NVS（用户协议偏好必须原样保留）、
             * 不落 CPP_ERROR——静默收口 OFF/IDLE，zombie 留给重启清扫（用户定案
             * 失败零恢复，挂起期窗口内可见后果=设置页显示「关闭」+主菜单推送图标
             * 隐藏，重启后自愈）。 */
            LOG_CPRINTF("[cast] push drain TIMEOUT old=%u -> forced off%s\n",
                   (unsigned)old, s_otaSuspend ? " (ota suspended)" : "");
            if (s_otaSuspend)
            {
                s_pushRunning = CAST_PUSH_OFF;
                s_pushPhase = CPP_IDLE;
                s_stopReqAp = false;
                s_stopReqDl = false;
                return;
            }
            s_pushDesired = CAST_PUSH_OFF;
            s_pushRunning = CAST_PUSH_OFF;
            pushNvsSave(CAST_PUSH_OFF);
            AirPlay::setEnabled(false);
            Dlna::setEnabled(false);
            s_stopReqAp = false;
            s_stopReqDl = false;
            s_pushPhase = CPP_ERROR;
            s_pushPhaseMs = now;
        }
        return;
    }

    if (s_pushPhase == CPP_START)
    {
        if (s_pushDesired == CAST_PUSH_OFF)
        {
            s_pushPhase = CPP_IDLE;
            return;
        }
        /* 目标使能（幂等；cast_set_*_enabled 内会取消残留 60s 关网 timer）：
         * 起栈仍走下方既有状态机（水位门/重试节流/WiFi 就绪沿全部复用） */
        if (s_pushDesired == CAST_PUSH_AIRPLAY && !AirPlay::enabled())
            cast_set_airplay_enabled(true);
        if (s_pushDesired == CAST_PUSH_DLNA && !Dlna::enabled())
            cast_set_dlna_enabled(true);
        if (pushRunningNow(s_pushDesired))
        {
            s_pushRunning = s_pushDesired;
            s_pushPhase = CPP_IDLE;
            s_pushPhaseMs = now;
            LOG_CPRINTF("[cast] push start ok proto=%u\n", (unsigned)s_pushDesired);
        }
        return;
    }

    if (s_pushPhase == CPP_IDLE)
    {
        /* 运行位对账：栈意外消失（WiFi 掉线拆栈/协议层自停）→ 回 START 自动拉起 */
        if (s_pushDesired != CAST_PUSH_OFF && s_pushRunning == s_pushDesired &&
            !pushRunningNow(s_pushDesired))
        {
            LOG_CPRINTF("[cast] push stack lost proto=%u -> restart\n",
                   (unsigned)s_pushDesired);
            s_pushRunning = CAST_PUSH_OFF;
            s_pushPhase = CPP_START;
            s_pushPhaseMs = now;
        }
#ifndef SIM_BUILD
        /* 切到关闭且旧栈已退净：从此刻重新起 60s 关网宽限（切换窗内被取消过）。
         * castWifiRelease 幂等（timer 已在=no-op）；已关网则不再重复布防。 */
        if (s_pushDesired == CAST_PUSH_OFF && !cast_svc_serving() && castWifiConnected())
            castWifiRelease();
#endif
    }
    /* CPP_ERROR：保持静默直到用户重新选择。若已收口到关闭，仍需起 60s 关网宽限 */
    if (s_pushPhase == CPP_ERROR)
    {
#ifndef SIM_BUILD
        if (s_pushDesired == CAST_PUSH_OFF && !cast_svc_serving() && castWifiConnected())
            castWifiRelease();
#endif
    }
}


static void cast_tick_cb(lv_timer_t *t)
{
    (void)t;
    g_castTickN++;
    castPushTick(); /* §7.24：先驱动协议切换状态机（可能改变 enabled 镜像） */
    /* 2.25.15：无 AP 会话时把静态池非阻塞还给系统（本地源冷启动不吃池占用） */
#ifndef SIM_BUILD
    if (ap_pool_intact() && !AirPlay::streaming() && !AirPlay::clientConnected() &&
        rtsp_server_client_count() == 0 && !s_preempting)
        ap_pool_try_release();
#endif
    bool apEn = AirPlay::enabled();
    bool dlEn = Dlna::enabled();
#ifndef SIM_BUILD
    cast_health_log();
    castListenerHeal(); /* §7.20 listener 被动恢复（只重建 listener，保留 mDNS/SSDP） */
    castFragWatch(); /* §7.17 碎片化看门狗（纯观测；探测式自愈已回滚，见上注记） */

/* 应用层问答探测：连接→发请求→等响应头片段；2s 超时=失能。 */
    /* --- 持网位（服务级：非 OFF 即置位；§3.2）+ 开关收会话旗消费 --- */
    if (apEn)
        g_wifiHoldBits |= WIFI_HOLD_AIRPLAY;
    else
        g_wifiHoldBits &= (uint8_t)~WIFI_HOLD_AIRPLAY;
    if (dlEn)
        g_wifiHoldBits |= WIFI_HOLD_DLNA;
    else
        g_wifiHoldBits &= (uint8_t)~WIFI_HOLD_DLNA;

    if (s_stopReqAp)
    {
        s_stopReqAp = false;
        if (AirPlay::state() != AirPlayState::IDLE)
            AirPlay::stop(); /* mDNS 注销+仲裁归还+焚毁唯一路径（§3.4 冻结代价已接受）。
             * 已接受风险（互审 P2 认账）：与 RTSP 任务在途 take 序列（600ms 等待窗）并发
             * 时，序列尾部动作可能落在已收停子系统上——门面幂等+2s 兜底收口 */
    }
    if (s_stopReqDl)
    {
        s_stopReqDl = false;
        /* 先安全收会话（§6.4；互审 P0-2）：Dlna::stop() 只收广播/控制面，不碰
         * netradio ext 媒体面——不先 stopStream 则关开关后音乐继续放且永不受控 */
        if (Dlna::streaming())
        {
            if (s_owner == CAST_OWNER_DLNA)
                castArbReleaseSequence(CAST_OWNER_DLNA);
            Dlna::stopStream();
        }
        if (Dlna::started())
            Dlna::stop(); /* byebye+任务收停+内存对账（焚毁等待 §3.4） */
    }

    /* --- WiFi 掉线拆残局（>10s 未回+服务在跑→stop，就绪沿 tick 补起） --- */
    if (s_wifiDown)
    {
        if (castWifiConnected())
        {
            s_wifiDown = false;
            s_wifiDownMs = 0;
        }
        else if (s_wifiDownMs != 0 && millis() - s_wifiDownMs > 10000)
        {
            s_wifiDownMs = 0;
            if (AirPlay::state() != AirPlayState::IDLE)
            {
                LOG_PRINTLN("[cast] wifi down >10s: stop AirPlay stack");
                AirPlay::stop();
            }
            if (Dlna::started())
            {
                LOG_PRINTLN("[cast] wifi down >10s: stop DLNA stack");
                Dlna::stop();
            }
        }
    }

    Dlna::tick(); /* 引擎门闩消费→DMR 状态迁移→终结沿仲裁归还（互审 P0-1：原 DlnaUI
                     页 timer 职责随服务化迁入——漏接=DLNA 状态机整体停摆） */
#ifndef SIM_BUILD
    /* §7.25 切歌静音窗收口：首 PCM 或超时（AP 2.5s / DL 8s）后释放 */
    if (s_trackMute)
    {
        uint8_t tw = s_trackWho;
        bool pcmOk = false;
        if (tw == CAST_OWNER_AIRPLAY)
        {
            uint32_t rxp = 0, dec = 0, dr = 0, un = 0;
            AirPlay::streamStats(&rxp, &dec, &dr, &un);
            pcmOk = dec > s_trackApBase;
        }
        else if (tw == CAST_OWNER_DLNA)
            pcmOk = netradio_first_pcm_seq() > s_trackPcmBase;
        uint32_t win = (tw == CAST_OWNER_AIRPLAY) ? 2500u : 8000u;
        if (pcmOk || millis() - s_trackMs >= win)
        {
            radio_extmute_release("castTrack");
            s_trackMute = false;
            LOG_PRINTF("[cast] track-mute off who=%u reason=%s\n",
                          (unsigned)tw, pcmOk ? "pcm" : "timeout");
        }
    }
#endif
#ifndef SIM_BUILD
    /* P1-1：DLNA 探活任务按需创建（仅选中 DLNA 时常驻；任务在协议关闭后自退） */
    if (dlEn && !s_dlProbeStarted)
    {
        if (xTaskCreate(castDlnaProbeTask, "castdlprobe", 3072, NULL, 1, NULL) == pdPASS)
            s_dlProbeStarted = true;
    }
#endif

    /* --- 镜像功放对账（§13.8 兜底闸；置于 Dlna::tick 后让 DLNA 终态释放先落地） ---
     * 根因=网收侧 amp_hold(false)（STOP 终态/页 DELETE/extStopFull）迟到覆盖
     * take 的 true→功放拉低=STREAMING 无声。主闸=NetRadio 侧 cast_arb_active 守卫
     * （结构性拦截）；本对账=账翻转沿发：DL want 含 CONNECTING（快失败也保终结沿
     * 补发 false，互审代码轮 P1-1）与 PAUSED（暂停期保功放）。传统源接管后
     * want 恒 false 且账已被 release 清→零动作（不顶网收回传的 true，P0-2）。 */
    {
        bool want = (s_owner == CAST_OWNER_AIRPLAY && AirPlay::streaming()) ||
                    (s_owner == CAST_OWNER_DLNA &&
                     (Dlna::state() == Dlna::State::CONNECTING ||
                      Dlna::state() == Dlna::State::PLAYING ||
                      Dlna::state() == Dlna::State::PAUSED));
        if (want != s_ampAssert)
        {
            s_ampAssert = want;
            radio_cmd_amp_hold(want);
        }
    }

    /* 全关短 路（v1.2 互审 P0-3）：双协议都关=本机未配置推送——不拉网不重试不拆残局，
     * 否则 60s 关网后被下一拍 tick 重新 WiFi.begin 连回=「全关仍常驻 WiFi」。
     * 只保留 Dlna::tick（内部 !started 早退）、旗消费与抢页清旗。 */
    if (!apEn && !dlEn)
        return;

    bool up = castWifiConnected();
    /* §7.15 刀4：已连也强制关 modem sleep——castWifiEnsure 已连早退不设此位，
     * 待机页 WiFi 处 modem sleep 时**组播包在 DTIM 间隙大量丢失**：手机/PC 发的
     * M-SEARCH 单包组播石沉大海=「手机看不到 DLNA 信号」真根因（对照实验：组播
     * 入站流 5 包正常、设备应答 0；NOTIFY 发送方向不受影响故 60s 周期刀仅半效）。
     * AirPlay 可见=mDNS 走 iPhone 缓存+周期 announce 不依赖单包查询。推送服务
     * 常驻=WiFi 低时延常驻（124 教训同款；USB 供电功耗不敏感）。幂等每拍设。 */
    if (up)
        WiFi.setSleep(false);
    static bool s_wasUp = false;
    bool wifiEdge = up && !s_wasUp;
    s_wasUp = up;
    castWifiEnsure(); /* 未连时按内部节流尝试（连上后为 no-op；互审 P2 恒真条件清理） */

    /* --- AirPlay 状态机 --- */
    bool blockedApTry = false, blockedDlTry = false; /* 本拍是否发生门拒 */
    bool startedApTry = false, startedDlTry = false; /* 本拍是否实际发起 start（码审 P1-1 清沿） */
    if (apEn && !s_listenSuspend)
    {
        AirPlayState st = AirPlay::state();
        if (st == AirPlayState::IDLE && up &&
            cast_retry_due(millis(), s_apLastTryMs, wifiEdge))
        {
            s_apLastTryMs = millis();
            /* AirPlay 侦听栈起栈门=AP 专用可见门 26K/8.2K（2026-11-05；旧重门
             * 36K 高于稳态余量 31~34K=结构性永拒，ap=DEAD 实证）。会话准入重门
             * 不动（真内存需求+抢占兜底）。 */
            if (cast_mem_admit_ap_visible("tick-ap"))
            {
                cast_try_start_ap();
                startedApTry = true;
            }
            else
                blockedApTry = true;
            /* 水位不过：RETRY 节流（148 低内存窗口不硬起；3s 后重试） */
        }
    }
    /* --- DLNA 状态机（3s 周期重试为行为增强——现状只有上升沿补起，§1 表） --- */
    if (dlEn && !s_listenSuspend)
    {
        if (!Dlna::started() && up && cast_retry_due(millis(), s_dlLastTryMs, wifiEdge))
        {
            s_dlLastTryMs = millis();
            /* §7.7.3 C6：DLNA start 挂可见性门（非重门）——SSDP 广播是会话/抢占
             * 的前置，重门口径（36K 会话预接管）把服务拦死=控制点永不可见=结构性
             * 死锁（AirPlay 先起占 30-45K 后恒拒）。真推流仍走 Play 链重门+抢占。 */
            if (cast_mem_admit_visible("tick-dl"))
            {
                cast_try_start_dl();
                startedDlTry = true;
            }
            else
                blockedDlTry = true;
        }
    }
#ifndef SIM_BUILD
    /* P2-5 分协议+真粘滞（162 注释意图落地：原实现局部量每拍重置，「资源不足，
     * 无法启用」只在门拒拍可见=页面 500ms 采样随机闪）。置位=门拒拍；清沿=
     * 发起过 start（码审 P1-1：门过但 start 失败有自己的 startErr/startStage
     * 取证与右上「启动失败」态，不再用 blocked 文案重复误导）/服务起来/开关关/
     * WiFi 掉（无网≠资源拒）。 */
    if (blockedApTry)
        s_blockedAp = true;
    if (startedApTry || !apEn || AirPlay::state() != AirPlayState::IDLE || !up)
        s_blockedAp = false;
    if (blockedDlTry)
        s_blockedDl = true;
    if (startedDlTry || !dlEn || Dlna::started() || !up)
        s_blockedDl = false;
#else
    (void)blockedApTry; (void)blockedDlTry; /* sim：s_blockedAp/Dl 由 cast_sim_set_start_blocked 注态 */
#endif

    /* --- 交接超时兜底+静音释放（§6.3/§6.2；s_takeMs 非零=交接在途） --- */
    if (s_takeMs != 0 && !s_preempting) /* 抢占拆解窗内 2s 兜底不收账（互审 P1-2） */
    {
        uint8_t who = s_muteWho;
        bool playing =
            (who == CAST_OWNER_AIRPLAY) ? AirPlay::state() == AirPlayState::STREAMING
                                        : Dlna::state() == Dlna::State::PLAYING;
        /* 2.26.1 诊断（v4 复测：第 3 轮起 mute-off ACK 缺失但音频帧在走）：
         * take 在途期 1s 限频快照——pending/takeMs/playing/pcm 四要素定位 */
        {
            static uint32_t s_takeDbgMs = 0;
            uint32_t dbgNow = millis();
            if (s_takeDbgMs == 0 || dbgNow - s_takeDbgMs >= 1000)
            {
                uint32_t rxp0 = 0, dec0 = 0, dr0 = 0, un0 = 0;
                AirPlay::streamStats(&rxp0, &dec0, &dr0, &un0);
                LOG_CPRINTF("[handoff] take pending: who=%u takeMs=%u now=%u pending=%d "
                       "playing=%d dec=%u base=%u\n",
                       (unsigned)who, (unsigned)s_takeMs, (unsigned)dbgNow,
                       (int)s_mutePending, (int)playing, (unsigned)dec0,
                       (unsigned)s_handoffApDecBase);
                s_takeDbgMs = dbgNow;
            }
        }
        /* §7.21 八步④ 首帧门：终极目标⑤要求「新源开播成功后再取消静音」。
         * §7.24 互审 P0-4 收紧：**没有首 PCM 证据不得解静音**（旧实现 2s/6s 后
         * reason=timeout 也解静音=把失败当成功）。有界兜底改为「失败收口」：
         * AP 4s / DLNA 8s 仍无首帧 → 判交接失败，拆掉新源输出面并归还静音/
         * DAC/功放（此时无声源，解静音安全），日志 reason=FAIL 供验收判负。 */
        uint32_t hardFailMs = (who == CAST_OWNER_AIRPLAY) ? 4000u : 8000u;
        bool hardFail = (millis() - s_takeMs) >= hardFailMs;
        uint32_t apDecoded = 0;
        bool pcmOk = false;
        if (who == CAST_OWNER_AIRPLAY)
        {
            uint32_t rxp = 0, dropp = 0, undp = 0;
            AirPlay::streamStats(&rxp, &apDecoded, &dropp, &undp);
            pcmOk = apDecoded > s_handoffApDecBase; /* 增量而非累计（P0-4） */
        }
        else
            pcmOk = netradio_first_pcm_seq() > s_handoffPcmBase;
        if (s_mutePending && millis() - s_takeMs >= 400 && playing && pcmOk)
        {
            radio_extmute_release(who == CAST_OWNER_AIRPLAY ? "castAp" : "castDl");
            /* §7.19 验收基建：mute-off ACK——记录此刻的新源证据（AirPlay 已解码包数/
             * 网收首帧计数）。 */
            {
                uint32_t rxp = 0, decp = 0, dropp = 0, undp = 0;
                AirPlay::streamStats(&rxp, &decp, &dropp, &undp);
                LOG_PRINTF("[handoff] mute-off who=%u reason=pcm ap_decoded=%u "
                              "net_first_pcm=%u old_released=%d rel_wait=%ums dl_state=%d\n",
                              (unsigned)who, (unsigned)decp,
                              (unsigned)netradio_first_pcm_seq(),
                              (int)s_handoffOldReleased,
                              (unsigned)s_handoffRelWaitMs, (int)Dlna::state());
            }
            s_mutePending = false;
            s_takeMs = 0; /* 交接已完成（互审 P0-3③）：清在途锚——防后续暂停态
                             （playing 翻假）被 2s 兜底常态误触+误清 owner */
        }
        else if (s_mutePending && playing && hardFail)
        {
            /* 交接失败收口（P0-4）：不出声就不许「算完成」。拆新源输出面→
             * 仲裁归还（静音/DAC/功放全收）→ 强制清静音计数。用户可重推。 */
            LOG_PRINTF("[handoff] mute-off FAIL who=%u reason=timeout hard=%ums "
                          "ap_decoded=%u net_first_pcm=%u\n",
                          (unsigned)who, (unsigned)hardFailMs,
                          (unsigned)apDecoded,
                          (unsigned)netradio_first_pcm_seq());
            s_timeouts++;
            if (who == CAST_OWNER_AIRPLAY)
                AirPlay::abortSession();
            else
                Dlna::stopStream();
            castArbReleaseSequence(who);
            radio_extmute_force_clear("castTimeout");
        }
        else if (cast_take_timeout(millis(), s_takeMs, playing))
        {
            LOG_PRINTF("[cast] take timeout who=%u -> force release\n", who);
            s_timeouts++;
            radio_extmute_force_clear("castTimeout"); /* 残留计数一次清（互审 P1-3） */
            castArbReleaseSequence(who); /* 静音/DAC/功放全收——「不管成败都关」的闸 */
        }
    }
#endif
    /* --- 抢页消费（sim 也走：cast 场景注入旗出图） --- */
    castConsumeTakeover();
    /* --- 推送结束自动回页（方案 v1.1；LVGL 上下文同拍消费） --- */
    castConsumeReturnPage();
}

/* ================= 开关 API（即时生效；§3.2/§3.3） ================= */
bool cast_airplay_enabled(void) { return AirPlay::enabled(); }
bool cast_dlna_enabled(void) { return Dlna::enabled(); }

void cast_set_airplay_enabled(bool en)
{
    bool cur = AirPlay::enabled();
    if (en == cur)
        return;
    AirPlay::setEnabled(en); /* NVS 落盘（门面接口；disable 后广播随 stop 停） */
    if (en)
    {
        s_stopReqAp = false; /* 关后立刻开：撤销在途停服务旗（互审 P1-7），否则下一拍
                                照 stop=服务被停掉再重起+在会话被拆 */
#ifndef SIM_BUILD
        g_wifiHoldBits |= WIFI_HOLD_AIRPLAY; /* 同步置位（互审 P2）：防 60s 释放 timer
                                                先于下一拍 tick 触发=刚开就被关网 */
        /* §7.24 P0-5：取消切换前遗留的 60s 关网宽限——新协议必须从此刻起
         * 重新获得完整宽限（旧 timer 到期即关网会把刚开始的新协议打掉） */
        if (s_wifiReleaseTmr)
        {
            lv_timer_del(s_wifiReleaseTmr);
            s_wifiReleaseTmr = NULL;
        }
        castWifiEnsure(); /* 开关开：当场尝试拉网（节流内 may 早退，tick 就绪沿补起） */
#endif
        s_apLastTryMs = 0; /* 清重试节流：下一拍立即尝试 */
    }
    else
    {
        s_stopReqAp = true; /* 收会话由 tick 消费（焚毁等待 §3.4） */
#ifndef SIM_BUILD
        if (!cast_svc_serving())
        {
            s_takeoverReq = CAST_OWNER_NONE; /* v1.2 P1-4：全关作废在途抢页 */
            /* 回页账同清（协议全关=回页无意义） */
            s_returnPageDueMs = 0;
            castWifiRelease(); /* 双协议全关：60s 宽限后无他方持网则关网还窗 */
        }
#endif
    }
}

void cast_set_dlna_enabled(bool en)
{
    bool cur = Dlna::enabled();
    if (en == cur)
        return;
    Dlna::setEnabled(en);
    if (en)
    {
        s_stopReqDl = false; /* 互审 P1-7 同款 */
#ifndef SIM_BUILD
        g_wifiHoldBits |= WIFI_HOLD_DLNA; /* 同步置位（互审 P2 同款窄竞态） */
        /* §7.24 P0-5 同款：取消切换前遗留关网宽限 */
        if (s_wifiReleaseTmr)
        {
            lv_timer_del(s_wifiReleaseTmr);
            s_wifiReleaseTmr = NULL;
        }
#endif
        s_dlLastTryMs = 0;
    }
    else
    {
        s_stopReqDl = true;
#ifndef SIM_BUILD
        if (!cast_svc_serving())
        {
            s_takeoverReq = CAST_OWNER_NONE; /* v1.2 P1-4 同款 */
            /* 回页账同清（协议全关=回页无意义） */
            s_returnPageDueMs = 0;
            castWifiRelease(); /* 双协议全关：关网还窗（服务级宽限链接线，原页退职责） */
        }
#endif
    }
}

bool cast_svc_serving(void) { return AirPlay::enabled() || Dlna::enabled(); }

/* ===== §7.24 推送协议单选（三声源目标） ===== */
CastPushProto cast_push_proto_get(void)
{
    castPushInit(); /* 纯读：迁移只发生在 init（互审 P0-3：getter 无写副作用） */
    return (CastPushProto)s_pushDesired;
}

/* 诊断钩子（'~g<n>'，批4 v6 探针）：运行期覆盖 AP accept 门（KB 单位）。
 * 仅用于单次闭环账闭合探针（互审 P1-14：批4 两段三值非同次运行，须同次回填）。
 * n=0 恢复默认 36000；不落 NVS、重启即默认——发版零影响。 */
void cast_debug_ap_gate(uint32_t kb)
{
    s_apAdmitGateFree = (kb == 0) ? 36000UL : kb * 1024UL;
    LOG_CPRINTF("[cast] debug ap gate -> %lu B (0=default 36K)\n",
           (unsigned long)s_apAdmitGateFree);
}

/* ===== 推送协议选择（章程模型 M：AirPlay=侦听常驻，手机随时推）=====
 * 会话准入（castAdmitAp）时网收停车退栈（netradio_park_for_window）——
 * 2.26.8 恢复账退役：推送结束回主菜单，不自动恢复原播放。 */
bool cast_airplay_session_live(void)
{
    /* accept 到断开全程（握手期 clientConnected 已置；音频期 streaming 置位）。
     * 网收 UI 自愈门用：会话存活=网收被合法抢占（park），不得复活抢堆。 */
    return AirPlay::clientConnected() || AirPlay::streaming();
}

bool cast_airplay_owning(void)
{
    /* 持有期=take 序列起（s_owner 置 AIRPLAY 即生效，早于 clientConnected——
     * admit preempt 同步 take 期 accept 还没 emit CLIENT_CONNECTED，heal 门
     * 若只看 session_live 会复活网收=释放门超时+响一声又停，2.24.11 取证）。
     * release 清 owner 后回 false。 */
    bool own = s_owner == CAST_OWNER_AIRPLAY || cast_airplay_session_live();
#ifndef SIM_BUILD
    /* 2.26.1 诊断：**异常态**才打——owning=false 但 RTSP 客户端在（=accept→RECORD
     * 窗内 clientConnected 未置位/owner 已被 preempt release 清空的形态，heal 会
     * 误复活网收踢掉客户端）。空闲常态不刷屏（1s 限频）。sim 无 rtsp 实体，编译剔除。 */
    if (!own && rtsp_server_client_count() > 0)
    {
        static uint32_t s_lastOwLogMs = 0;
        uint32_t now = millis();
        if (s_lastOwLogMs == 0 || now - s_lastOwLogMs >= 1000)
        {
            s_lastOwLogMs = now;
            LOG_CPRINTF("[cast] owning=false: owner=%u cc=%d st=%d clients=%d\n",
                   (unsigned)s_owner, (int)AirPlay::clientConnected(),
                   (int)AirPlay::streaming(), (int)rtsp_server_client_count());
        }
    }
#endif
    return own;
}

bool cast_push_window_active(void)
{
    /* 2.26.8（取证 R1 实锤）：覆盖 take 序列起点→真会话结束 release 全程，
     * 包括 preempt 内部 release（owner=NONE）与 PLAYING 前 SETUP 窗——
     * 页面复活路径（NetRadioUI heal 等）以此闭嘴，防吃掉推送会话内存。 */
    return s_pushWindow;
}

void cast_suspend_listeners(void)
{
    if (s_listenSuspend)
        return;
    s_listenSuspend = true;
    LOG_CPRINTF("[cast] listeners suspend (subsync)\n");
#ifndef SIM_BUILD
    /* 会话已由 tier2 先停；此处只拆侦听面（设备侧可自动重开，手机端短暂不可见） */
    if (AirPlay::enabled() && AirPlay::state() != AirPlayState::IDLE)
        AirPlay::stop();
    if (Dlna::started())
        Dlna::stop();
#endif
}

void cast_resume_listeners(void)
{
    if (!s_listenSuspend)
        return;
    s_listenSuspend = false;
    LOG_CPRINTF("[cast] listeners resume (subsync)\n");
    /* 不在此直接起栈：cast tick 按 desired/enable + 既有可见性门自动重开 */
}

bool cast_set_push_proto(CastPushProto p)
{
    if (p != CAST_PUSH_OFF && p != CAST_PUSH_AIRPLAY && p != CAST_PUSH_DLNA)
        return false; /* CAST_PUSH_BOTH=值域占位，明确拒绝（设置页已先给 toast） */
    castPushInit();
    if (s_otaSuspend)
    {
        /* OTA 暂挂期（附录 T）：只落 NVS+RAM 意愿，不驱状态机（栈禁起）。重启后
         * castPushInit 按新偏好拉起——用户在升级窗内改协议不丢、也不破坏暂挂。 */
        if (!pushNvsSave((uint8_t)p))
        {
            LOG_CPRINTF("[cast] push proto save FAIL (ota suspended) p=%u\n", (unsigned)p);
            return false;
        }
        s_pushDesired = (uint8_t)p;
        LOG_CPRINTF("[cast] push proto req (ota suspended) -> %u\n", (unsigned)p);
        return true;
    }
    /* P0-3 掉电一致性：先单键提交目标（原子），再串行停旧、待退净、起新。
     * 中途失败允许落到旧值或 OFF，永远不会落到「两协议都 enabled」。 */
    if (!pushNvsSave((uint8_t)p))
    {
        LOG_CPRINTF("[cast] push proto save FAIL p=%u\n", (unsigned)p);
        return false;
    }
    uint8_t running = pushRunningNow(CAST_PUSH_AIRPLAY) ? CAST_PUSH_AIRPLAY
                      : pushRunningNow(CAST_PUSH_DLNA) ? CAST_PUSH_DLNA
                                                       : CAST_PUSH_OFF;
    s_pushRunning = running;
    s_pushDesired = (uint8_t)p;
    s_pushForceStop = false;
    s_pushPhaseMs = castPushNow();

    /* 立即关旧入口（协议层 enabled 检查会拒绝迟到 PLAY/续播/重复 PLAY） */
    if (p != CAST_PUSH_AIRPLAY && AirPlay::enabled())
        cast_set_airplay_enabled(false);
    if (p != CAST_PUSH_DLNA && Dlna::enabled())
        cast_set_dlna_enabled(false);

    if (running != CAST_PUSH_OFF && running != (uint8_t)p)
        s_pushPhase = CPP_DRAIN; /* 旧栈退净前绝不启用新栈（P0-1） */
    else if (p == CAST_PUSH_OFF)
        s_pushPhase = CPP_IDLE;
    else
        s_pushPhase = (running == (uint8_t)p) ? CPP_IDLE : CPP_START;

    /* 切换窗持网 + 取消残留 60s 关网 timer（P0-5：宽限从真正 OFF 重新计时） */
    g_wifiHoldBits |= WIFI_HOLD_CASTSW;
#ifndef SIM_BUILD
    if (s_wifiReleaseTmr)
    {
        lv_timer_del(s_wifiReleaseTmr);
        s_wifiReleaseTmr = NULL;
    }
#endif
#ifdef SIM_BUILD
    /* sim 无 500ms tick 实体：直接落 enabled 镜像，供界面场景出图 */
    if (s_pushPhase == CPP_START)
    {
        if (p == CAST_PUSH_AIRPLAY)
            cast_set_airplay_enabled(true);
        else if (p == CAST_PUSH_DLNA)
            cast_set_dlna_enabled(true);
        s_pushRunning = (uint8_t)p;
        s_pushPhase = CPP_IDLE;
    }
#endif
    LOG_CPRINTF("[cast] push proto req -> %u running=%u phase=%u\n",
           (unsigned)p, (unsigned)s_pushRunning, (unsigned)s_pushPhase);
    return true;
}

/* ===== OTA 升级暂挂（附录 T；用户定案失败零恢复——无 end()，只由重启解除） ===== */

void cast_ota_suspend_begin(void)
{
    /* netSvc 上下文：只写单字节旗，状态机全由 LVGL tick 下一拍应用（零竞态；
     * 对齐 s_takeoverReq 单向通知先例）。重复 begin 幂等。 */
    if (!s_otaSuspend)
        LOG_CPRINTF("[cast] ota suspend begin\n");
    s_otaSuspend = true;
}

bool cast_ota_suspend_drained(void)
{
    /* 生效位前置（互审 P1-5）：初始态 running=OFF+phase=IDLE 与「已退净」不可区分，
     * 未应用就报净会让 netSvc 抢跑。DRAIN 中/硬超时 zombie（OFF+IDLE）同判净——
     * 内存门兜底，zombie 由重启清扫。 */
    return s_otaApplied && s_pushRunning == CAST_PUSH_OFF && s_pushPhase == CPP_IDLE;
}

/* §7.25 切歌静音窗：先挂 IO3，等新曲首 PCM（AP 解码增量 / DL 首帧计数）后释放；
 * 超时兜底（AP 2.5s / DL 8s）防永久静音。重复触发=刷新窗口不叠计数。 */
/* 2.26.6：退推送页主动终止手机连接——abortSession 只拆输出面（AirPlay2 的
 * RTSP/数据通道/事件通道仍在线，手机端呈现「仍连接」）；与抢占路径同款
 * drop_clients 全拆（置旗+shutdown，client 任务上下文自清）。mDNS 广播不动
 * （侦听保留）=重推即回。 */
void cast_push_drop_clients(void)
{
#ifndef SIM_BUILD
    rtsp_server_drop_clients();
#endif
}

void cast_track_mute_begin(uint8_t owner)
{
    if (owner != CAST_OWNER_AIRPLAY && owner != CAST_OWNER_DLNA)
        return;
#ifdef SIM_BUILD
    (void)owner;
#else    if (s_trackMute)
    {
        /* 快速连切：沿用已挂的 hold，只把窗口/基线刷新到本次 */
        s_trackMs = millis();
        if (owner == CAST_OWNER_AIRPLAY)
        {
            uint32_t rxp = 0, dec = 0, dr = 0, un = 0;
            AirPlay::streamStats(&rxp, &dec, &dr, &un);
            s_trackApBase = dec;
        }
        else
            s_trackPcmBase = netradio_first_pcm_seq();
        return;
    }
    s_trackMute = true;
    s_trackWho = owner;
    s_trackMs = millis();
    if (owner == CAST_OWNER_AIRPLAY)
    {
        uint32_t rxp = 0, dec = 0, dr = 0, un = 0;
        AirPlay::streamStats(&rxp, &dec, &dr, &un);
        s_trackApBase = dec;
    }
    else
        s_trackPcmBase = netradio_first_pcm_seq();
    radio_extmute_hold("castTrack");
    LOG_PRINTF("[cast] track-mute on who=%u\n", (unsigned)owner);
#endif
}

bool cast_wifi_ready(void)
{
#ifndef SIM_BUILD
    return castWifiConnected();
#else
    return false; /* sim 无网络栈：UI 显「等待网络」态 */
#endif
}
bool cast_airplay_session_active(void) { return AirPlay::streaming(); }
bool cast_dlna_session_active(void) { return Dlna::streaming(); }
uint32_t cast_reject_airplay(void) { return s_rejectAp; }

bool cast_push_reject_consume(void)
{
    if (!s_rejectFlag)
        return false;
    s_rejectFlag = false;
    /* P2-4：拒绝多发生在非推送页（DLNA Play 拒不触发抢页），旗留到用户下次进页
     * 才被消费——>5s 陈旧拒不弹（与本次操作无关的误导提示） */
    return lv_tick_get() - s_rejectFlagMs <= 5000;
}

bool cast_start_blocked(void) { return s_blockedAp || s_blockedDl; }
bool cast_start_blocked_ap(void) { return s_blockedAp; } /* 码审 P1-1：页面按视图选位防误伤已起协议 */
bool cast_start_blocked_dl(void) { return s_blockedDl; }
uint32_t cast_reject_dlna(void) { return s_rejectDl; }
uint32_t cast_arb_timeouts(void) { return s_timeouts; }
void cast_test_hooks(uint8_t *takeoverReq, uint32_t *takeMs)
{
    if (takeoverReq) *takeoverReq = s_takeoverReq;
    if (takeMs) *takeMs = s_takeMs;
}

#ifdef SIM_BUILD
void cast_sim_takeover(CastOwner who) { castArbTakeSequence((uint8_t)who); }
void cast_sim_set_start_blocked(bool b) { s_blockedAp = b; s_blockedDl = b; }
void cast_sim_push_reject(void) { s_rejectFlagMs = lv_tick_get(); s_rejectFlag = true; }
#endif

/* ================= 启动挂点（main.cpp setup 尾；幂等） ================= */
void cast_svc_init(void)
{
    if (s_inited)
        return;
    s_inited = true;
    /* 仲裁+准入门注入（服务级常驻——不再依赖进页，§1 差距 2 修正） */
    AirPlay::setArbitration(castArbitrateAp);
    Dlna::setArbitration(castArbitrateDl);
    /* §7.25：换曲静音钩子（手机端换歌/设备端 next 都走同一窗） */
    AirPlay::setTrackChangeHook(castTrackApCb);
    Dlna::setTrackHook(castTrackDlCb);
#ifndef SIM_BUILD
    rtsp_server_set_admit(castAdmitAp);
#endif
    Dlna::setAdmission(castAdmitDl);
#ifndef SIM_BUILD
    if (!s_wifiEvtReg)
    {
        s_wifiEvtReg = true;
        WiFi.onEvent(cast_wifi_evt_cb, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
    }
    /* §7.24：首启即完成旧双开 NVS 迁移（必须先于任何 start 判定，防两栈同起） */
    CastPushProto pp = cast_push_proto_get();
    LOG_PRINTF("[cast] svc init: push=%s ap=%d dlna=%d int=%u psram=%u\n",
                  pp == CAST_PUSH_AIRPLAY ? "airplay" : pp == CAST_PUSH_DLNA ? "dlna" : "off",
                  (int)AirPlay::enabled(), (int)Dlna::enabled(),
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
#endif
    lv_timer_create(cast_tick_cb, 500, NULL); /* 常驻保活 tick（服务生命周期与页解耦） */
    /* P1-1：DLNA 探活任务不在此无条件创建——由 tick 按「当前协议=DLNA」惰性建 */
}

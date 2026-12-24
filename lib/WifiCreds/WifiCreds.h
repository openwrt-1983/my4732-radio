/**
 * @file WifiCreds.h
 * @brief WiFi 凭据仓（NVS）与会话归属仲裁（NetRadio / Weather / WifiProv 共享）
 *
 * v2（docs/WiFi配网方案.md §5）：原硬编码 APP_WIFI_CREDS[] 删除，NVS 成为唯一凭据来源，
 * 最多 5 组、同名去重置顶（最近配置优先）、满员淘汰末位；纯逻辑在 WifiStoreLogic.h（可 native 测）。
 * 归属仲裁背景：断网是异步的（PAGE_LEAVE 入队后由各任务稍后执行 WIFI_OFF），期间后进入
 * 的页面可能已 WiFi.begin——离页方仅在 owner==self 时才 disconnect+WIFI_OFF，防止迟到
 * 的断网掐断他方会话；被掐方将其视为普通失败走自身超时/重试自愈。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "WifiStoreLogic.h"
#include "WifiRetryLogic.h"

/* 会话归属（单点真相；volatile 跨任务读写，uint8 天然原子；
 * PROV=配网任务持有期间，NTP/其他业务不得碰 WiFi，配网结束释放回 NONE；
 * OTA=netSvc（对时+心跳+检查+刷写）持有，docs/OTA与心跳上报方案.md §4.3） */
enum WifiOwner : uint8_t
{
    WIFI_OWNER_NONE = 0,
    WIFI_OWNER_NETRADIO,
    WIFI_OWNER_WEATHER,
    WIFI_OWNER_PROV,
    WIFI_OWNER_OTA,
    /* 尾追（v2.23.194 docs/WiFi状态统一与配置交互修复方案.md §2.1）：设置页「设为
     * 优先」触发的优先连接持有（WifiConn 模块）；RAM volatile 不落盘，既有判等
     * 零影响（他方读到=「有人持有」）。CastSvc 受理闸/ensure 以此避让换网窗口 */
    WIFI_OWNER_SETTING
};
extern volatile uint8_t g_wifiOwner;

/* ===== 延时关网（§17.15，docs/半圆波段轮盘方案.md）=====
 * 退页不再立即 WIFI_OFF：保关联 WIFI_IDLE_KEEP_MS 再真关（窗口内重进页=秒连）。
 * g_wifiBorrowed=他方正借用本方连接（天气页借用网收持网；天气任务循环连续维护，
 * 网收/天气的窗口到期判定读它：借位中=KEEP 滑窗，绝不清锚——防「借位期到期清锚
 * →他方离页不再关」的永久漏关链，互审 P0-1）。volatile uint8 跨任务单字节原子。 */
#define WIFI_IDLE_KEEP_MS 120000UL /* 窗口 2min（用户拍板默认；后续可升级设置项） */
extern volatile uint8_t g_wifiBorrowed;

/* ===== 网保持位图（2.23.127，AirPlay 断连根因配套）=====
 * 背景：netSvc 心跳结尾曾无条件 disconnect+WIFI_OFF（own 时），而 AirPlay 只
 * WiFi.begin 不认领 owner、其 g_wifiBorrowed 又被天气任务每 100ms 覆写（多写者
 * 互拍）——每轮心跳杀一次网=AirPlay 会话 113 断连（真机 125 日志铁证：每轮
 * [netsvc]→[OTA]→[rbsync] 后紧跟 [AirPlay] wifiBegin）。
 * 语义：各持有方只置/清「自己的位」（原子单字节），读方 wifiHoldActive() 判任一
 * 位亮=有长连接方需要网，各 WIFI_OFF 关网点（netSvc 尾/NetRadio FORCE_OFF 等）
 * 过此谓词。位持有方自己负责「释放+收尾关网」。
 * 例外：WifiProv endSession 不过（配网显式动作优先级最高，PROV 持有期 AirPlay
 * ensure 已被挡，收尾后 AirPlay tick 自愈重连）——复核 P2-4 口径对齐。
 * volatile uint8 跨任务单字节原子（与 g_wifiOwner/g_wifiBorrowed 同款）。 */
#define WIFI_HOLD_AIRPLAY 0x01 /* CastSvc（音频推送终极形态方案.md §3.2）：服务开关开即置位（原 AirPlayUI 页级随迁） */
#define WIFI_HOLD_DLNA 0x02 /* CastSvc：服务开关开即置位（原 DlnaUI 页级随迁）；DLNA音频渲染器方案.md §5.4 */
#define WIFI_HOLD_CASTSW 0x04 /* §7.24：推送协议切换窗（DRAIN/START）——期间短暂无 enabled 协议也不得触发 60s 关网 */
#define WIFI_HOLD_RC 0x08 /* RemoteCtl（docs/远程控制方案.md §5.2）：设置开即置位——rc 开启=WiFi
                           * 常驻（空闲 2min 关网会让远程永久失联）；清位=设置关/OTA suspend，
                           * 收尾关网交既有空闲机制（netSvc 尾/netradio 空闲窗） */
#define WIFI_HOLD_SUBSYNC 0x10 /* 2.26.2 订阅强制刷新窗口（docs/播放中刷新订阅方案.md）：
                                * 刷新期网收停播+同步任务运行，必须保 WiFi 不被 keep 窗/netSvc 尾
                                * 关闭；窗口结束即清位（清位前重挂 keep 锚） */
extern volatile uint8_t g_wifiHoldBits;
static inline bool wifiHoldActive(void)
{
    return g_wifiBorrowed != 0 || g_wifiHoldBits != 0;
}
/* RC 远程在持（2026-11-15 加载慢根修）：modem sleep 让 RC 响应被 DTIM 唤醒节奏
 * 拖到秒级（全网同症：ESPAsyncWebServer#437 等，标准修法 setSleep(false)）。
 * keep 窗/退页省电臂在 RC 在持时必须跳过 setSleep(true)。 */
static inline bool wifiHoldRcActive(void)
{
    return (g_wifiHoldBits & WIFI_HOLD_RC) != 0;
}

/* ===== 凭据仓运行时 API（RAM 镜像 + Preferences("wificreds") 落盘；内部互斥锁保护） =====
 * setup 早期 wifiStoreInit() 一次；此后任意任务可读写。 */
void wifiStoreInit(void);
uint8_t wifiStoreCount(void);
bool wifiStoreGet(uint8_t idx, char *ssid, size_t ssidCap, char *pass, size_t passCap);
void wifiStorePut(const char *ssid, const char *pass); /* 同名去重+置顶+落盘（仅连接成功后调用） */
bool wifiStoreDel(uint8_t idx);                        /* 删除（门户/设备端管理；落盘） */
bool wifiStoreTop(uint8_t idx);                        /* 置顶（门户"改为优先"/设备端"设为优先"；落盘） */
void wifiStoreClear(void);                             /* 清空含 skip 标志+落盘（回首次引导态） */
bool wifiStoreSkipGet(void);
void wifiStoreSetSkip(bool skip);                      /* 落盘 */
uint8_t wifiStoreVer(void);                            /* 仓版本号（写路径自增，RAM 计数不落盘；
 WiFi设置方案 §8 D1：业务连接序列起步快照比对，变了→记忆序号归零重试 [0]=优先先行） */

/* ===== 上次成功连接的网络下标（2026-11-02 WiFi 重试管线优化）=====
 * 跨模块共享、NVS 持久（namespace "wificreds"，key "last"）：netSvc / 推送服务这类
 * 无自记忆的管线据此从「最近能用的网络」起步，避免每次开机都从 [0] 硬试到可用网络。
 * 任何凭据仓变更（新增/删除/置顶/清空）都会把它清零——索引语义已随顺序变化。 */
uint8_t wifiStoreLastGood(void);
void wifiStoreSetLastGood(uint8_t idx); /* 与当前值相同则不落盘（省 NVS 擦写） */

/* 最近一次「终态断开」事件时刻（2026-11-02 快速失败；0=本次启动尚未发生）。
 * 终态原因见 WifiRetryLogic.h wrReasonTerminal（AP 不在/密码错/认证失败）。
 * 各连接管线拿它与本次尝试起点比对 + wrFailFastDue() 判断是否提前换下一条。 */
uint32_t wifiRetryLastTerminalMs(void);
uint8_t wifiRetryLastTerminalReason(void); /* 最近终态断开原因码（诊断/日志用；0=无） */

/* 用第 idx 条凭据发起一次 STA 连接（2026-11-02）：先断开在途尝试并等状态机落地
 * （背靠背 begin 被底层拒绝的旧坑），再 STA/sleep(false)/begin。供没有自管重试状态机
 * 的调用方轮换使用（WebDAV ext worker——netRadioTask 在 ext 态已停泊，无人驱动
 * wifiMachine）。返回 false=无该条凭据 / 内部堆低于 25K / begin 被驱动拒绝（重试 10 次后）。 */
bool wifiCredsBeginAt(uint8_t idx);
/* ===== 在场过滤扫描（docs/WiFi择优连接方案.md v1.1 §2.2；互审 P0-2/P1-2/P1-5 全吸收）=====
 * 三步式：Kick（async 发起，全局 busy 单点+AutoReconnect(false) 窗）→
 * Collect（轮询；6s 看门狗在调用方侧，本函数只判完成态；仓 ver 快照比对防
 * SCANNING 中删 AP 的 idx 漂移）→ Abort（scanDelete+清 busy+恢复 AutoReconnect）。
 * 互斥：g_wifiScanBusy 全局单点（配网门户 softAP 扫描互踩防护）。 */
extern volatile bool g_wifiScanBusy;
uint8_t wifiCredsScanKick(uint32_t ver);  /* 0=已发起 1=拒绝（busy/connecting/未启动/仓空） */
int8_t wifiCredsScanCollect(uint32_t ver, uint8_t *kept, uint8_t cap); /* 0=进行中
    n>0=在场数（kept=仓序 idx）；-1=超时/异常已清；-2=仓已变已清；-3=非本方完成已清；-4=本方完成但无匹配 */
void wifiCredsScanAbort(void);            /* 任何放弃路径：清 busy+scanDelete+恢复自连 */

/* 非阻塞版（2026-11-02 互审 P1-3）：只做一次 disconnect+mode+sleep+begin，不等沉降、
 * 不重试——供 **LVGL 任务上下文**（推送服务 castWifiEnsure）使用，避免 120ms×N 冻结
 * 渲染。返回 false=本次未真正发起（驱动仍在 connecting/低内存），调用方按节流下拍再试。 */
bool wifiCredsBeginTry(uint8_t idx);

/* 按 NVS 配置（disp_wifipwr）应用 WiFi 发射功率（docs/无线功率设置方案.md v1.1）。
 * 硬约束：① 必须排在 esp_wifi_set_country_code 之后（国家码映射会覆盖 max_tx_power）；
 * ② WiFi.mode(WIFI_OFF) 必然 deinit → 功率设置随之丢失，故每次 begin 后必设；
 * ③ NVS 读失败（0xFF）=不干预保持 IDF 20dBm；WiFi 未 started 静默跳过（下次 begin 兜底）。
 * 返回 true=本次实际写入成功。 */
bool wifiTxPowerApply(void);

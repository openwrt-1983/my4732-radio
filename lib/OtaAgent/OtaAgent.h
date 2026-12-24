/**
 * @file OtaAgent.h
 * @brief OTA 固件升级 + 开机心跳上报（docs/OTA与心跳上报方案.md §4/§6）
 *
 * 职责：配置读写（Preferences("ota")）、心跳发送、manifest 拉取解析、下载刷写执行体、
 * mark-valid 自检、失败降级链。纯 C 接口无平台头依赖（lib/OtaAgent 不含 Arduino.h），
 * PC 模拟器经 sim/ota_stub.cpp 提供同签名假体；实现体在 OtaAgent.cpp（Arduino 侧）。
 *
 * 线程模型：netSvc 任务（main.cpp，替代原 ntpTask）驱动全部网络动作；UI/串口钩子
 * 只投命令标志（uint8 位图，单字节原子）与读快照；g_otaPct 等快照字段 1 字节/对齐写。
 * 升级执行体 ota_run_upgrade() 阻塞分钟级，仅在 netSvc 会话内调用（WiFi 已连）。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* base_url 上限（接口常量；UI/门户段共用） */
#define OTA_URL_MAX 96

/* ===== 阶段与进度快照（UI 唯一数据源；ota_get_progress 线程安全口径=单写者 netSvc） ===== */
enum OtaPhase : uint8_t
{
    OTA_IDLE = 0,    /* 空闲 */
    OTA_CHECKING,    /* 检查中（拉 manifest） */
    OTA_DOWNLOADING, /* 下载中 */
    OTA_FLASHING,    /* 写入中（与下载同循环，阶段名区分显示） */
    OTA_DONE,        /* 完成（即将重启） */
    OTA_FAIL         /* 失败（msg=中文原因） */
};

struct OtaProgress
{
    uint8_t phase;      /* OtaPhase */
    uint8_t pct;        /* 0~100（下载/写入） */
    uint8_t hasUpdate;  /* 清单版本 > 当前版本 */
    uint8_t notesN;     /* 更新说明条数（0~6；正文经 ota_get_notes 取，P2-2 栈侧） */
    char remoteVer[16]; /* 清单版本（检查成功后非空） */
    char msg[48];       /* 中文短文案（进度/失败原因，须在字体子集内） */
};

/* ===== 生命周期 ===== */
void ota_agent_init(void);           /* setup 早期：NVS 开、bootcnt++、回滚检测→降级链 */
void ota_mark_tick(uint32_t nowMs);  /* lvgl_task 每圈调：开机 90s 存活基线 mark（方案 §6.4） */

/* ===== netSvc 会话内调用（WiFi 已连上下文） ===== */
bool ota_heartbeat_once(void); /* 心跳一次；成功时顺带 mark-valid 提前路径 */
void ota_check_cycle(void);        /* 拉 manifest 比较：有新版按生效 mode 分支（提示位/触发升级） */
void ota_check_manual(bool on);    /* 手动检查标志（2.22.2）：命令驱动检查失败置 OTA_FAIL 可见，
                                      周期检查保持静默（"失败不阻塞正常功能"口径） */
void ota_run_upgrade(void); /* 前置停服腾资源+下载+SHA256 校验+切槽（阻塞，附录 T）：
                             * 全路径（手动/自动/强制）先停掉网收/推送栈/FM 再刷，
                             * 2026-10-26 用户定案取消「手动播放中拒绝/自动空闲才刷」 */
bool otaConsumeCommands(bool *upgraded); /* 消费命令位图（check/upgrade/force）；netSvc 会话内调 */
bool ota_has_command(void);   /* 命令位图非零（netSvc 30s 命令期判据） */
bool ota_cmd_expired(uint32_t nowMs); /* 命令超时（10min 未消费）：调用方清位图置 FAIL（P0-2） */
void ota_drop_commands(void); /* 清命令位图（超时/消费后） */
void ota_fail_msg(const char *msg); /* 置 OTA_FAIL+文案（netSvc 超时兜底用，P0-2） */

/* ===== 命令与唤醒注入（附录 Q：UI 路径同样必须踢醒 netSvc，P0-1） ===== */
typedef void (*OtaWakeFn)(void);   /* netSvc 队列踢醒（main 注入 netsvc_kick） */
typedef bool (*OtaReconnectFn)(void); /* 归属安全重连（main 注入包装体，P1-2） */
typedef void (*OtaRcSuspendFn)(void); /* 远程控制停服（RemoteCtl.rc_ota_suspend；只落旗零竞态，
                                        * docs/远程控制方案.md §5.6——互审 P1-14 双注入解 LDF 环，
                                        * OtaAgent 不 include RemoteCtl） */
typedef bool (*OtaRcIdleFn)(void);    /* 远程控制已停监听（teardown 收敛判据；未注入=true） */
void ota_set_wake_fn(OtaWakeFn fn);
void ota_set_reconnect_fn(OtaReconnectFn fn);
void ota_set_rc_suspend_fn(OtaRcSuspendFn fn);
void ota_set_rc_idle_fn(OtaRcIdleFn fn);

/* ===== 命令（UI/串口钩子投递；netSvc 消费后执行） ===== */
bool ota_cmd_check(void);         /* 请求检查+提示（设置页/串口 'V'） */
bool ota_cmd_upgrade(void);       /* 请求升级（设置页"立即升级"；先停服腾资源再刷，附录 T） */
bool ota_cmd_force_upgrade(void); /* 强制升级（串口 'V'+数字：跳过版本比较；真机验收/UI 坏版本救援用） */
void ota_cmd_rollback(void);      /* 回滚到旧槽并重启（串口 'V''V'；canRollBack 才执行） */

/* ===== 状态读（任意任务） ===== */
void ota_get_progress(OtaProgress *out);
bool ota_busy(void);                    /* 升级会话进行中（lvgl_task 熄屏/休眠抑制判据） */
const char *ota_cur_version(void);      /* FW_VERSION_STRING */
uint8_t ota_get_notes(char out[][49], uint8_t maxN); /* 更新说明正文（附录 R v2；返回条数） */
bool ota_pending_notice(char *ver, size_t cap); /* "发现新版本"提示位（NVS 持久，读后保留） */
void ota_clear_notice(void);
uint8_t ota_effective_mode(void);       /* 生效模式（含降级链：failcnt≥3 时 2→1） */

/* ===== 缺字上报（附录 I：网收台名/节目名出现字库外汉字 → 心跳 miss= 上报平台） =====
 * 记录域：CJK 扩展A+基本区（与平台 missFieldParse 白名单一致）；LV_SYMBOL 私有区、
 * ASCII、假名谚文一律不收。持久化 NVS("ota")，最多 OTA_MISS_MAX 字；去重后仅新字写
 * NVS（磨损可忽略）。心跳成功（200/204）才清空，失败保留下轮再报。 */
#define OTA_MISS_MAX 10
void ota_missing_note(uint32_t cp); /* 记录缺字码点（去重；满 OTA_MISS_MAX 丢弃） */
int  ota_missing_count(void);       /* 当前记录数 0~OTA_MISS_MAX */
int  ota_missing_get(uint32_t *out, int cap); /* 拷出记录（≤cap），返回实际个数 */
void ota_missing_clear(void);       /* 清空（RAM+NVS；心跳成功后由 netSvc 调） */

/* ===== Seek 诊断上报（2026-10-26 QQ音乐拖进度取证：B354 无串口，DLNA Seek 命令
 * 形态（Unit/gate/seekable）经心跳 &sd= 上报 NAS access_log 远程读取。
 * RAM 仅存最近 OTA_SEEKDIAG_MAX 条（重启丢可接受=诊断新鲜度优先）；code:
 * 1=rejected-unit 2=rejected-gate 3=accepted。心跳成功即清（同 miss 语义）。 */
#define OTA_SEEKDIAG_MAX 3
#define OTA_SEEKDIAG_UNIT_MAX 15
void ota_seekdiag_note(uint8_t code, const char *unit); /* Dlna Seek 路径调 */
int  ota_seekdiag_urlparam(char *out, size_t cap);      /* netSvc 心跳组装调；返回写入长 */
void ota_seekdiag_clear(void);      /* 心跳成功后由 netSvc 调（同 miss 语义） */

/* ===== 配置（NVS "ota"；门户段 P1 接入） ===== */
bool ota_get_base_url(char *buf, size_t cap); /* 空=功能整体关闭（心跳/检查/升级全跳过） */
bool ota_set_base_url(const char *url);       /* 须 http(s):// 前缀，≤96 字符 */
uint8_t ota_get_mode(void);                   /* 0=仅手动（默认）1=开机检查+提示 2=条件自动 */
void ota_set_mode(uint8_t m);
uint8_t ota_get_channel(void);                /* 更新通道 0=稳定版（默认）1=测试版（附录 H；
                                              读侧 clamp>1 归 0） */
void ota_set_channel(uint8_t c);              /* 仅收 0/1；UI 零写快照，旧通道快照由读侧
                                              代际过滤呈空（附录 H P0-1） */
uint32_t ota_boot_count(void);

/* ===== 串口 base_url 输入模式（'M'；P0 无门户段时的配置通道） ===== */
void ota_serial_input_begin(void);  /* 'M' 置位（LVGL 线程只做这件事） */
void ota_serial_input_poll(void);   /* netSvc 每圈调：非阻塞读行→写入 NVS；30s 超时自退 */
bool ota_serial_input_active(void); /* selftest_timer_cb 顶部检查：活跃时让出串口字符 */

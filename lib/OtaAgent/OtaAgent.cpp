/**
 * @file OtaAgent.cpp
 * @brief OTA 固件升级 + 开机心跳上报实现（docs/OTA与心跳上报方案.md §4/§6；接口见 OtaAgent.h）
 *
 * 关键事实依据（方案 §1，互审取证）：
 *   - Update.end(false) 一步完成：SHA256 校验（setSHA256 设入后）→ 镜像 esp_image_verify
 *     → esp_ota_set_boot_partition 切槽；失败自动 abort 不切槽，旧固件毫发无损；
 *   - bootloader 自动回滚已启用（CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y）：刷入后
 *     ESP_OTA_IMG_PENDING_VERIFY 态，未 mark valid 前再次复位即回滚旧槽；
 *   - 写 flash 期间双核 XIP 停摆 → 刷写前必须真停播（轮询 NP_IDLE，cmd_stop 是异步不构成保证）；
 *   - 下载循环每 64KB 显式 vTaskDelay(1)：内网快时 socket 可能长时间不阻塞，
 *     "写块 ms 级自然让出"不成立，IDLE0 饿死 5s 即 panic（TWDT 实证）。
 *
 * 编译门控：本实现体仅固件侧（Arduino）编译。native 只测 OtaVersion 纯函数，
 * PC 模拟器走 sim/ota_stub.cpp 假体——PIO native 全量跑时 LDF 会把本库整体卷入，
 * 无 ARDUINO 宏时编为空 TU（对齐 lib_ignore=ConfigStore 的分层惯例）。
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "OtaAgent.h"

#if ARDUINO /* ===== 固件侧实现（native/sim 不编） ===== */

#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <Update.h>
#include <freertos/FreeRTOS.h> /* portMUX（附录 I 缺字缓存跨任务锁） */
#include <string.h>            /* memcpy（缺字快照）/ strcmp */

#include "esp_ota_ops.h"
#include "NetRadio.h" /* netradio_ext_active：§12 H1 推荐案（ext 播放中自动升级延后一周期） */
#include "CrashLog.h" /* §17.1 心跳带复位原因 */
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_heap_caps.h"

#include "FwVersion.h"
#include "OtaVersion.h"
#include "OtaUrl.h" /* base_url 校验权威纯函数（附录 P.3 单一真源；'M' 与门户同规则） */
#include "OtaNotes.h" /* notes 拆行纯函数（附录 R v2） */
#include "NetRadio.h" /* netradio_get_status/cmd_stop/collect_pending（停服腾资源，附录 T） */
#include "AlarmClock.h" /* 响铃期抑制自动升级（闹钟方案 §2.2.5，互审 P1-3；纯头无环） */
#include "CastService.h" /* cast_ota_suspend_begin/drained（推送栈暂挂退净，附录 T；纯头无环） */
#include "Radio.h" /* radio_ota_begin/end + radio_ready/powered（FM 停播，附录 T；纯头无环） */

/* ===== NVS 键（Preferences "ota"） =====
 * srv=服务器 base_url；mode=升级模式；bootcnt=开机计数（心跳 bc）；
 * pendver=上次尝试升级的版本（mark valid 清）；failver/failcnt=失败降级链；
 * notice="发现新版本"提示位；pendup=mode2 登记的待升级版本 */
#define OTA_NS "ota"
#define OTA_KEY_SRV "srv"
#define OTA_KEY_MODE "mode"
#define OTA_KEY_CHAN "chan" /* 更新通道 0=stable 1=beta（附录 H） */
#define OTA_KEY_BOOTCNT "bootcnt"
#define OTA_KEY_PENDVER "pendver"
#define OTA_KEY_FAILVER "failver"
#define OTA_KEY_FAILCNT "failcnt"
#define OTA_KEY_NOTICE "notice"
#define OTA_KEY_PENDUP "pendup"
#define OTA_KEY_MISSBUF "missbuf" /* 缺字码点数组 blob（附录 I） */
#define OTA_KEY_MISSN "missn"     /* 缺字当前个数 0~OTA_MISS_MAX（附录 I） */

/* OTA_URL_MAX 定义在 OtaAgent.h（UI 共用） */
#define OTA_FAIL_LIMIT 3        /* 同一版本连续失败 ≥3 降级（方案 §6.4） */
#define OTA_MARK_BASELINE_MS 90000UL /* 90s 存活基线 mark（不依赖网络，防断网翻烙饼） */
#define OTA_MIN_FREE_HEAP (40 * 1024)  /* 刷写前置内存门槛（NET_AUDIO_MIN_FREE 先例） */
#define OTA_MIN_MAXBLK (8 * 1024)
#define OTA_DL_BUF 4096         /* 下载缓冲：静态数组（不上栈防爆栈、不上 PSRAM——
                                   写 flash cache-off 期间外部 RAM 不可访问，方案 P0-2） */
#define OTA_SESSION_BUDGET_MS 90000UL /* 会话硬上限（DNS 卡死兜底，方案 P1-8） */

/* ===== 进度快照（单写者 netSvc；字节段写，读侧容忍轻微撕裂） ===== */
static volatile uint8_t s_phase = OTA_IDLE;
static volatile uint8_t s_pct = 0;
static volatile uint8_t s_hasUpdate = 0;
static char s_remoteVer[16] = {0};
static char s_msg[48] = {0};
static char s_manifestUrl[OTA_URL_MAX] = {0}; /* 清单指向的固件路径 */
static uint32_t s_manifestSize = 0;
static char s_manifestSha[65] = {0};
static char s_notes[OTA_NOTES_MAX][OTA_NOTE_MAX + 1]; /* 更新说明（附录 R v2） */
static volatile uint8_t s_notesN = 0;
/* 快照通道代际戳（附录 H P0-1）：检查成功时由 netSvc 打当前通道；
 * UI 读侧 s_snapChan≠当前通道 → 呈空快照。0xFF=开机未检查过。UI 线程零写快照 */
static volatile uint8_t s_snapChan = 0xFF;

/* ===== 命令位图（单字节原子；UI/串口置位，netSvc 消费清零） ===== */
static volatile uint8_t s_cmd = 0;
static volatile uint32_t s_cmdAt = 0; /* 命令置位时刻（10min 超时兜底，P0-2） */
#define CMD_CHECK (1 << 0)
#define CMD_UPGRADE (1 << 1)
#define CMD_FORCE (1 << 2)

/* 唤醒/重连注入（附录 Q P0-1/P1-2；sim 桩不注入为 NULL 安全） */
static OtaWakeFn s_wakeFn = NULL;
static OtaReconnectFn s_reconnFn = NULL;
void ota_set_wake_fn(OtaWakeFn fn) { s_wakeFn = fn; }
void ota_set_reconnect_fn(OtaReconnectFn fn) { s_reconnFn = fn; }
/* 远程控制停服注入（docs/远程控制方案.md §5.6；互审 P1-14 双函数解 LDF 环：
 * OtaAgent 不持任何 RemoteCtl 符号——suspend 只落旗，idle 供 otaTeardownWait 收敛） */
static OtaRcSuspendFn s_rcSuspendFn = NULL;
static OtaRcIdleFn s_rcIdleFn = NULL;
void ota_set_rc_suspend_fn(OtaRcSuspendFn fn) { s_rcSuspendFn = fn; }
void ota_set_rc_idle_fn(OtaRcIdleFn fn) { s_rcIdleFn = fn; }
static void rcSuspendSafe(void)
{
    if (s_rcSuspendFn)
        s_rcSuspendFn(); /* RemoteCtl 侧幂等；未注入（sim）=跳过 */
}
static bool rcIdleSafe(void)
{
    return s_rcIdleFn ? s_rcIdleFn() : true;
}
static void wakeKick(void)
{
    if (s_wakeFn)
        s_wakeFn();
}

#define OTA_CMD_TIMEOUT_MS (10UL * 60UL * 1000UL)
bool ota_cmd_expired(uint32_t nowMs)
{
    return s_cmd != 0 && s_cmdAt != 0 && nowMs - s_cmdAt > OTA_CMD_TIMEOUT_MS;
}
void ota_drop_commands(void) { s_cmd = 0; s_cmdAt = 0; }

static void setPhase(uint8_t ph, const char *msg); /* 前置（实现在快照段） */

void ota_fail_msg(const char *msg)
{
    if (s_phase == OTA_IDLE || s_phase == OTA_FAIL)
        setPhase(OTA_FAIL, msg ? msg : "网络不可用，请检查 Wi-Fi");
}

/* ===== NVS 惰性单例（任务上下文调用；netSvc/UI 同用，Preferences 自带互斥） ===== */
static Preferences s_prefs;
static bool s_prefsOpen = false;
static bool prefsOpen(void)
{
    if (s_prefsOpen)
        return true;
    s_prefsOpen = s_prefs.begin(OTA_NS, false);
    return s_prefsOpen;
}

/* ===== 缺字上报（附录 I：接口见 OtaAgent.h；写入方=lvgl_task，消费方=netSvc 心跳） =====
 * 加载：ota_agent_init() 启动单线程期一次性 NVS→RAM（互审 P1-2：懒加载与跨任务写并发
 * 会撕裂/覆盖，改为启动期预载后此模块再无 NVS 读）。
 * 并发：RAM 快照受 s_missMux 保护；NVS 写一律锁外（flash 写不可关中断——互审 P0-1：
 * 原实现把 putBytes 放临界区，NVS 内部互斥阻塞时关中断窗口可拉 ms 级；现锁内只做
 * 栈快照、锁外落盘）；nvs API 自带内部锁。崩溃窗口最多丢一条未落盘缺字，可接受。 */
static uint32_t s_missCp[OTA_MISS_MAX];
static uint8_t s_missN = 0;
static portMUX_TYPE s_missMux = portMUX_INITIALIZER_UNLOCKED;

static void missLoadFromNvs(void) /* 仅 ota_agent_init 调用（单线程期，无锁安全） */
{
    uint8_t n = s_prefs.getUChar(OTA_KEY_MISSN, 0);
    if (n > OTA_MISS_MAX)
        n = OTA_MISS_MAX;
    if (n > 0)
        s_prefs.getBytes(OTA_KEY_MISSBUF, s_missCp, sizeof(s_missCp[0]) * (size_t)n);
    s_missN = n;
}

void ota_missing_note(uint32_t cp)
{
    /* CJK 扩展A + 基本区（与平台 missFieldParse 白名单一致）；符号/PUA/其他文字不收 */
    if (!((cp >= 0x3400 && cp <= 0x4DBF) || (cp >= 0x4E00 && cp <= 0x9FFF)))
        return;
    uint32_t snap[OTA_MISS_MAX] = {0};
    uint8_t n = 0;
    portENTER_CRITICAL(&s_missMux);
    for (int i = 0; i < s_missN; i++)
    {
        if (s_missCp[i] == cp)
        {
            portEXIT_CRITICAL(&s_missMux);
            return;
        }
    }
    if (s_missN < OTA_MISS_MAX)
    {
        s_missCp[s_missN++] = cp;
        n = s_missN;
        memcpy(snap, s_missCp, sizeof(snap[0]) * (size_t)n);
    }
    portEXIT_CRITICAL(&s_missMux);
    if (n > 0 && prefsOpen()) /* 仅新字写 NVS（去重后低频，磨损可忽略）；满 10 丢弃不写 */
    {
        s_prefs.putBytes(OTA_KEY_MISSBUF, snap, sizeof(snap[0]) * (size_t)n); /* 先 blob */
        s_prefs.putUChar(OTA_KEY_MISSN, n);                                   /* 后计数：读长门控 */
    }
}

int ota_missing_count(void)
{
    portENTER_CRITICAL(&s_missMux);
    uint8_t n = s_missN;
    portEXIT_CRITICAL(&s_missMux);
    return n;
}

int ota_missing_get(uint32_t *out, int cap)
{
    if (!out || cap <= 0)
        return 0;
    portENTER_CRITICAL(&s_missMux);
    int n = (s_missN < cap) ? s_missN : cap;
    for (int i = 0; i < n; i++)
        out[i] = s_missCp[i];
    portEXIT_CRITICAL(&s_missMux);
    return n;
}

void ota_missing_clear(void)
{
    portENTER_CRITICAL(&s_missMux);
    s_missN = 0;
    portEXIT_CRITICAL(&s_missMux);
    if (prefsOpen())
    {
        s_prefs.putUChar(OTA_KEY_MISSN, 0);
        s_prefs.remove(OTA_KEY_MISSBUF);
    }
}

/* ===== Seek 诊断（2026-10-26 QQ音乐拖进度取证；RAM 环形 3 条，无 NVS——诊断
 * 新鲜度优先。单写者=Dlna 任务/soap 上下文，读=netSvc 心跳组装，spin 锁同族） ===== */
static uint8_t s_sdCode[OTA_SEEKDIAG_MAX];
static char s_sdUnit[OTA_SEEKDIAG_MAX][OTA_SEEKDIAG_UNIT_MAX];
static int s_sdN = 0;
static portMUX_TYPE s_sdMux = portMUX_INITIALIZER_UNLOCKED;

void ota_seekdiag_note(uint8_t code, const char *unit)
{
    if (!unit)
        unit = "?";
    portENTER_CRITICAL(&s_sdMux);
    int idx = (s_sdN < OTA_SEEKDIAG_MAX) ? s_sdN : (OTA_SEEKDIAG_MAX - 1);
    if (s_sdN < OTA_SEEKDIAG_MAX)
        s_sdN++;
    else
    {
        memmove(s_sdCode, s_sdCode + 1, OTA_SEEKDIAG_MAX - 1); /* 满=挤掉最旧 */
        memmove(s_sdUnit, s_sdUnit + 1, (OTA_SEEKDIAG_MAX - 1) * OTA_SEEKDIAG_UNIT_MAX);
    }
    s_sdCode[idx] = code;
    /* 白名单净化（SOAP 注入面：Unit 内容仅收字母数字下划线，防破坏 &sd= 分隔符） */
    int w = 0;
    for (int i = 0; unit[i] && w < OTA_SEEKDIAG_UNIT_MAX - 1; i++)
    {
        char ch = unit[i];
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
            (ch >= '0' && ch <= '9') || ch == '_')
            s_sdUnit[idx][w++] = ch;
    }
    s_sdUnit[idx][w] = 0;
    if (!w)
        strcpy(s_sdUnit[idx], "?");
    portEXIT_CRITICAL(&s_sdMux);
}

int ota_seekdiag_urlparam(char *out, size_t cap)
{
    uint8_t code[OTA_SEEKDIAG_MAX];
    char unit[OTA_SEEKDIAG_MAX][OTA_SEEKDIAG_UNIT_MAX];
    portENTER_CRITICAL(&s_sdMux);
    int n = s_sdN;
    for (int i = 0; i < n; i++)
    {
        code[i] = s_sdCode[i];
        memcpy(unit[i], s_sdUnit[i], OTA_SEEKDIAG_UNIT_MAX);
    }
    portEXIT_CRITICAL(&s_sdMux);
    if (n == 0 || cap < 8)
    {
        if (cap)
            out[0] = 0;
        return 0;
    }
    /* 形如 "&sd=3,REL_TIME;2,ABS_COUNT"（unit 已是 ASCII 白名单态——SOAP Unit
     * 标签内容经 sscanf 白名单化再入存，此处直拼；cap 富余 SD 满载 ~55B） */
    size_t o = (size_t)snprintf(out, cap, "&sd=");
    for (int i = 0; i < n && o < cap - 4; i++)
        o += (size_t)snprintf(out + o, cap - o, "%s%u,%s", i ? ";" : "", code[i], unit[i]);
    return (int)o;
}

void ota_seekdiag_clear(void)
{
    portENTER_CRITICAL(&s_sdMux);
    s_sdN = 0;
    portEXIT_CRITICAL(&s_sdMux);
}

/* 拼心跳缺字参数：产出 "&miss=<percent-encoded UTF-8>"；无记录产出空串。
 * 先快照再编码（锁内拷出，锁外编码）；10 汉字 = UTF-8 30B → 编码 90B，
 * 缓冲 OTA_MISS_MAX*12+16 恒足；截断防御照写。 */
static void ota_missing_urlparam(char *out, size_t cap)
{
    static const char HEXD[] = "0123456789ABCDEF"; /* 勿名 HEX：Arduino Print.h 有同名宏 */
    uint32_t cps[OTA_MISS_MAX];
    int n = ota_missing_get(cps, OTA_MISS_MAX);
    size_t o = 0;
    if (cap == 0)
        return;
    out[0] = 0;
    if (n == 0)
        return;
    if (cap < 8)
        return; /* "&miss="+NUL 下限 */
    out[o++] = '&';
    out[o++] = 'm';
    out[o++] = 'i';
    out[o++] = 's';
    out[o++] = 's';
    out[o++] = '=';
    for (int i = 0; i < n; i++)
    {
        uint32_t cp = cps[i];
        uint8_t b[4];
        int n;
        if (cp >= 0x10000)
        {
            b[0] = 0xF0 | ((cp >> 18) & 7);
            b[1] = 0x80 | ((cp >> 12) & 0x3F);
            b[2] = 0x80 | ((cp >> 6) & 0x3F);
            b[3] = 0x80 | (cp & 0x3F);
            n = 4;
        }
        else /* 缺字表内只有 CJK=3 字节区；2 字节分支纯防御 */
        {
            b[0] = 0xE0 | ((cp >> 12) & 0xF);
            b[1] = 0x80 | ((cp >> 6) & 0x3F);
            b[2] = 0x80 | (cp & 0x3F);
            n = 3;
        }
        for (int k = 0; k < n; k++)
        {
            if (o + 4 > cap)
            {
                out[o] = 0;
                return;
            }
            out[o++] = '%';
            out[o++] = HEXD[b[k] >> 4];
            out[o++] = HEXD[b[k] & 0xF];
        }
    }
    out[o] = 0;
}

/* ===== mark-valid 与降级链内部 ===== */
static void markValidNow(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY)
    {
        esp_err_t e = esp_ota_mark_app_valid_cancel_rollback();
        LOG_PRINTF("[OTA] mark valid: %s\n", esp_err_to_name(e));
        if (e == ESP_OK && prefsOpen())
        {
            s_prefs.remove(OTA_KEY_PENDVER); /* 新固件健康：清链（方案 §6.4） */
            s_prefs.remove(OTA_KEY_FAILVER);
            s_prefs.remove(OTA_KEY_FAILCNT);
        }
    }
}

static bool pendingState(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    return esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY;
}

static void setPhase(uint8_t ph, const char *msg)
{
    s_phase = ph;
    if (msg)
        snprintf(s_msg, sizeof(s_msg), "%s", msg);
    LOG_PRINTF("[OTA] phase=%u %s\n", ph, msg ? msg : "");
}

/* ===== 生命周期 ===== */

void ota_agent_init(void)
{
    if (!prefsOpen())
        return;
    uint32_t bc = s_prefs.getULong(OTA_KEY_BOOTCNT, 0) + 1;
    s_prefs.putULong(OTA_KEY_BOOTCNT, bc);
    missLoadFromNvs(); /* 附录 I：缺字表启动期预载（单线程期，此后 RAM 快照+锁，无 NVS 读） */

    /* 回滚检测进降级链（方案 §6.4）：last_invalid 非空=上次刷入被 bootloader 回滚，
     * 结合 pendver（升级开始前登记）累计失败次数；≥3 自动降 mode=1 防死循环 */
    if (esp_ota_get_last_invalid_partition() != NULL && pendingState() == false)
    {
        char pv[16] = {0};
        s_prefs.getString(OTA_KEY_PENDVER, pv, sizeof(pv));
        if (pv[0])
        {
            char fv[16] = {0};
            s_prefs.getString(OTA_KEY_FAILVER, fv, sizeof(fv));
            uint32_t fc = (strcmp(fv, pv) == 0) ? s_prefs.getULong(OTA_KEY_FAILCNT, 0) + 1 : 1;
            s_prefs.putULong(OTA_KEY_FAILCNT, fc);
            s_prefs.putString(OTA_KEY_FAILVER, pv);
            LOG_PRINTF("[OTA] rollback detected: ver=%s failcnt=%lu\n", pv, (unsigned long)fc);
            if (fc >= OTA_FAIL_LIMIT && s_prefs.getUChar(OTA_KEY_MODE, 0) == 2)
            {
                s_prefs.putUChar(OTA_KEY_MODE, 1);
                LOG_PRINTLN("[OTA] mode downgrade 2->1 (rollback loop guard)");
            }
            s_prefs.remove(OTA_KEY_PENDUP); /* 待升级登记作废 */
            s_prefs.remove(OTA_KEY_PENDVER);
        }
    }
    LOG_PRINTF("[OTA] init v%s bootcnt=%lu srv=%s mode=%u\n", FW_VERSION_STRING,
                  (unsigned long)bc,
                  s_prefs.getString(OTA_KEY_SRV, String("")).c_str(),
                  s_prefs.getUChar(OTA_KEY_MODE, 0));
}

void ota_mark_tick(uint32_t nowMs)
{
    static bool s_checked = false;
    if (s_checked || nowMs < OTA_MARK_BASELINE_MS)
        return;
    s_checked = true; /* 到点只判一次；mark 后 bootloader 不再回滚本槽 */
    if (pendingState())
    {
        LOG_PRINTLN("[OTA] baseline mark (90s alive)");
        markValidNow();
    }
}

/* ===== 配置（供 UI/串口/门户） ===== */

/* 编译期默认 base_url（2026-09-30 用户定案）：NVS 未配置时回退公网 NAS——
 * 心跳/清单/升级/目录同步/门户/设置 UI 全走 ota_get_base_url，一处回退全生效。
 * 清空配置 = 回到本默认（不再是"关闭 OTA"）。 */
#define OTA_BASE_URL_DEFAULT "http://ieomkg.myds.me:20001/my4732radio"

bool ota_get_base_url(char *buf, size_t cap)
{
    if (!buf || cap == 0)
        return false;
    buf[0] = 0;
    if (!prefsOpen())
        return false;
    s_prefs.getString(OTA_KEY_SRV, buf, cap);
    if (buf[0] == 0)
        snprintf(buf, cap, "%s", OTA_BASE_URL_DEFAULT); /* 未配置 → 出厂默认 */
    return true;
}

bool ota_set_base_url(const char *url)
{
    if (!url)
        return false;
    /* 附录 P.3：校验收敛到 OtaUrl 权威纯函数（门户 hOtaSet 同源；'M' 通道自动同规则）。
     * trim 仅空格/制表符；清空（trim 后空串）走原清除分支 */
    char clean[OTA_URL_MAX + 2];
    int reason = 0;
    if (!otaUrlValidate(url, clean, sizeof(clean), &reason))
        return false; /* ERR_PREFIX/CHARS/LEN */
    if (!prefsOpen())
        return false;
    if (reason == OTA_URL_OK_CLEAR)
    {
        s_prefs.remove(OTA_KEY_SRV);
        return true;
    }
    return s_prefs.putString(OTA_KEY_SRV, clean) > 0;
}

uint8_t ota_get_mode(void)
{
    return prefsOpen() ? s_prefs.getUChar(OTA_KEY_MODE, 0) : 0;
}

void ota_set_mode(uint8_t m)
{
    if (m > 2 || !prefsOpen())
        return;
    s_prefs.putUChar(OTA_KEY_MODE, m);
}

/* ===== 更新通道（附录 H）：0=stable 1=beta；manifest 路径中段唯一差异 ===== */
uint8_t ota_get_channel(void)
{
    uint8_t c = prefsOpen() ? s_prefs.getUChar(OTA_KEY_CHAN, 0) : 0;
    return c > 1 ? 0 : c; /* clamp：NVS 脏值归 stable，防 UI 值列与 URL 分叉（互审 P2-2） */
}

void ota_set_channel(uint8_t c)
{
    if (c > 1 || !prefsOpen())
        return;
    s_prefs.putUChar(OTA_KEY_CHAN, c);
    /* 注意：UI 线程零写快照（单写者纪律）；旧通道快照由 ota_get_progress 读侧
     * 代际过滤呈空，升级入口按代际强制重拉（附录 H P0-1 修法） */
}

uint8_t ota_effective_mode(void)
{
    uint8_t m = ota_get_mode();
    if (m == 2 && prefsOpen() && s_prefs.getULong(OTA_KEY_FAILCNT, 0) >= OTA_FAIL_LIMIT)
        m = 1; /* 降级链生效（回滚/失败循环保护） */
    return m;
}

uint32_t ota_boot_count(void)
{
    return prefsOpen() ? s_prefs.getULong(OTA_KEY_BOOTCNT, 0) : 0;
}

/* ===== 心跳（方案 §4.4） ===== */

static void macSn(char out[13])
{
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA); /* efuse 真源，不依赖 WiFi 启动态 */
    snprintf(out, 13, "%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

bool ota_heartbeat_once(void)
{
    char base[OTA_URL_MAX + 1];
    if (!ota_get_base_url(base, sizeof(base)))
        return false;

    for (int attempt = 0; attempt < 2; attempt++) /* 最多 2 次共 ≤10s（方案 §4.3） */
    {
        char sn[13];
        macSn(sn);
        time_t now = time(nullptr);
        uint32_t epoch = (now > 1000000000) ? (uint32_t)now : 0; /* 未对上报 0（服务端丢弃） */
        /* 远程控制发现扩展（docs/远程控制方案.md §3.3）：心跳带局域网 IP，平台记录后
         * NAS 控制页自动填充设备地址（未连接=空串，服务端按无值处理） */
        char ipb[16] = "";
        if (WiFi.status() == WL_CONNECTED)
        {
            IPAddress lip = WiFi.localIP();
            snprintf(ipb, sizeof(ipb), "%u.%u.%u.%u", lip[0], lip[1], lip[2], lip[3]);
        }
        /* 附录 I：缺字参数（空记录=空串）；重试同样携带（服务端幂等，且缺字以 RAM 当前态为准） */
        char miss[OTA_MISS_MAX * 12 + 16];
        ota_missing_urlparam(miss, sizeof(miss));
        char sd[64];
        ota_seekdiag_urlparam(sd, sizeof(sd));
        char url[OTA_URL_MAX + 320]; /* §17.10 P1-6 余量重算（附录 I 扩 + §3.3 ip=）：
                                      * rs ~38B + miss ≤96B + sd ≤55B + ip ≤19B 后 ~370B < 416 缓冲 */
        snprintf(url, sizeof(url), "%s/hb?sn=%s&fw=%s&epoch=%lu&bc=%lu&ip=%s&%s%s%s",
                 base, sn, FW_VERSION_STRING, (unsigned long)epoch,
                 (unsigned long)ota_boot_count(), ipb, crashlog_rs_param(), miss, sd); /* §17.1 通道 3：复位原因留痕 NAS access_log */
        HTTPClient http;
        http.setConnectTimeout(5000);
        http.setTimeout(5000);
        if (!http.begin(url))
            return false;
        int code = http.GET();
        http.end();
        LOG_PRINTF("[OTA] hb #%d code=%d miss=%d\n", attempt, code, ota_missing_count());
        if (code == 200 || code == 204)
        {
            markValidNow(); /* 提前路径：网络栈实证可用（方案 §6.4） */
            ota_missing_clear(); /* 附录 I：成功才清；失败保留，下轮心跳再报 */
            ota_seekdiag_clear(); /* Seek 诊断同语义：成功即清（access_log 已落） */
            return true;
        }
        if (code < 0)
            break; /* 连接类失败不重试（NAS 不在，等 6h 周期） */
    }
    return false;
}

/* ===== 清单检查（方案 §4.3 ④ / §6.1） ===== */

/* 返回 0=成功；1=404 该通道暂无版本；-1=其他失败（附录 H P1-6 细分语义） */
static int fetchManifest(char *body, size_t cap)
{
    char base[OTA_URL_MAX + 1];
    if (!ota_get_base_url(base, sizeof(base)))
        return -1;
    char url[OTA_URL_MAX + 48];
    /* 通道中段（附录 H）：stable=/fw/manifest.json，beta=/fw/beta/manifest.json */
    snprintf(url, sizeof(url), "%s/fw/%smanifest.json?t=%lu", base,
             ota_get_channel() == 1 ? "beta/" : "",
             (unsigned long)millis()); /* 缓存破坏参数（?t= 双保险，方案 §5.1） */
    HTTPClient http;
    http.setConnectTimeout(5000);
    http.setTimeout(5000);
    http.addHeader("Accept-Encoding", "identity"); /* 防 nginx gzip 压 json（互审 P1-3） */
    if (!http.begin(url))
    {
        LOG_PRINTLN("[OTA] manifest http.begin fail");
        return -1;
    }
    int code = http.GET();
    LOG_PRINTF("[OTA] manifest GET code=%d len=%d url=%s\n", code, http.getSize(), url);
    if (code == 404)
    {
        http.end();
        return 1; /* 通道存在但未发版：确定性结论，不进重试链 */
    }
    if (code != 200)
    {
        http.end();
        return -1;
    }
    /* 只读 manifest 大小（<2K），不整包读流媒体级大响应 */
    int len = http.getSize();
    if (len <= 0 || (size_t)len >= cap)
    {
        http.end();
        return -1;
    }
    int n = http.getStreamPtr()->readBytes(body, len);
    http.end();
    if (n != len)
        return -1;
    body[n] = 0;
    return 0;
}

static volatile bool s_manualCheck = false; /* 手动检查标志（命令驱动，2.22.2） */

void ota_check_manual(bool on) { s_manualCheck = on; }

void ota_check_cycle(void)
{
    setPhase(OTA_CHECKING, NULL);
    char body[1024];
    int frc = fetchManifest(body, sizeof(body));
    if (frc != 0)
    {
        /* 404=通道未发版：确定性结论不重试（附录 H P1-6）；手动检查置 FAIL 文案
         * 让用户看见，周期检查静默归 IDLE（每 6h 一次不 toast 打扰） */
        if (frc == 1)
        {
            setPhase(s_manualCheck ? OTA_FAIL : OTA_IDLE,
                     s_manualCheck ? "该通道暂无版本" : NULL);
            s_manualCheck = false;
            return;
        }
        /* 网络失败（-1）：手动检查失败（附录 Q P1-4）命令期内重挂位图自动重试——
         * 路由器时通时断的主要形态是"连上但请求失败"，一次失败不该终结；
         * 周期检查保持静默。文案区分"连不上 Wi-Fi"与"服务器无应答"。 */
        bool wifiUp = (WiFi.status() == WL_CONNECTED);
        if (s_manualCheck)
        {
            s_cmd |= CMD_CHECK;
            s_cmdAt = millis();
            setPhase(OTA_CHECKING, wifiUp ? "服务器无应答，重试中…" : "正在连接 Wi-Fi…");
            wakeKick();
        }
        else
            setPhase(OTA_IDLE, NULL);
        return;
    }
    JsonDocument doc;
    if (deserializeJson(doc, body) != DeserializationError::Ok)
    {
        if (s_manualCheck)
        {
            s_cmd |= CMD_CHECK;
            s_cmdAt = millis();
            setPhase(OTA_CHECKING, "服务器无应答，重试中…");
            wakeKick();
        }
        else
            setPhase(OTA_IDLE, NULL);
        return;
    }
    const char *ver = doc["version"] | "";
    const char *url = doc["url"] | "";
    uint32_t size = doc["size"].as<uint32_t>(); /* uint32 必须显式 as（AGENTS 坑 8） */
    const char *sha = doc["sha256"] | "";
    /* notes 双形态（附录 R v2 P1-4/P0-1）：字符串多行（平台形态）/数组（兼容形态）；
     * 缺字段=空；逐条类型判断（松弛纪律）；otaNotesSplit 负责截断/控制字符/上限 */
    s_notesN = 0;
    JsonArrayConst notesArr = doc["notes"].as<JsonArrayConst>();
    if (doc["notes"].is<JsonArrayConst>() && !notesArr.isNull())
    {
        char joined[OTA_NOTES_MAX * (OTA_NOTE_MAX + 1)] = {0};
        size_t off = 0;
        for (JsonVariantConst item : notesArr)
        {
            if (!item.is<const char *>() || s_notesN >= OTA_NOTES_MAX)
                continue;
            const char *s = item.as<const char *>();
            if (!s || !s[0])
                continue;
            off += snprintf(joined + off, sizeof(joined) - off, "%s\n", s);
            if (off >= sizeof(joined))
                break;
        }
        s_notesN = otaNotesSplit(joined, s_notes, OTA_NOTES_MAX);
    }
    else if (doc["notes"].is<const char *>())
    {
        s_notesN = otaNotesSplit(doc["notes"].as<const char *>(), s_notes, OTA_NOTES_MAX);
    }
    OtaVersion rv;
    bool verOk = otaVersionParse(ver, &rv);
    snprintf(s_remoteVer, sizeof(s_remoteVer), "%s", ver);
    s_hasUpdate = (verOk && otaVersionNewer(ver, FW_VERSION_STRING)) ? 1 : 0;
    LOG_PRINTF("[OTA] manifest ver=%s size=%lu hasUpdate=%d\n", ver,
                  (unsigned long)size, s_hasUpdate);
    s_manualCheck = false; /* 检查成功：手动标志消费（后续按 mode 分支） */
    s_snapChan = ota_get_channel(); /* 快照打当前通道代际（附录 H P0-1；读侧过滤锚点） */

    if (!s_hasUpdate)
    {
        setPhase(OTA_IDLE, NULL);
        return;
    }
    snprintf(s_manifestUrl, sizeof(s_manifestUrl), "%s", url);
    s_manifestSize = size;
    snprintf(s_manifestSha, sizeof(s_manifestSha), "%s", sha);

    uint8_t mode = ota_effective_mode();
    if (mode == 1)
    {
        if (prefsOpen())
            s_prefs.putString(OTA_KEY_NOTICE, ver); /* 设置页提示位（P0 口径） */
        setPhase(OTA_IDLE, NULL);
    }
    else if (mode == 2)
    {
        /* 2026-10-26 用户定案（附录 T）：发现新版直接停播升级，取消「空闲才刷」门。
         * 响铃期例外保留（互审 P0-4：原门在死代码 should_upgrade_now 里，活路径从未
         * 有此防护——esp_restart 无声打断响铃且当天闹钟丢失；登记待刷，下轮 6h 重试）。
         * 重试节流=6h 检查周期+既有三连败降级链（pendup 仅为崩溃记录，成功清除）。
         * §12 互审 E（H1 修复推荐案，待用户确认）：ext 会话播放中（WebDAV/DLNA）
         * 同响铃期豁免——用户「选完 wma 设备重启」实报，esp_restart 落在选曲后=
         * 升级打断被感知为死机；延后≠拒绝（上限一个检查周期）。 */
        if (prefsOpen())
            s_prefs.putString(OTA_KEY_PENDUP, ver);
        if (alarm_ring_active())
        {
            setPhase(OTA_IDLE, NULL);
            LOG_PRINTLN("[OTA] pending upgrade (ringing)");
        }
        else if (netradio_ext_active())
        {
            setPhase(OTA_IDLE, NULL);
            LOG_PRINTLN("[OTA] pending upgrade (ext playing, next cycle)");
        }
        else
        {
            setPhase(OTA_IDLE, NULL);
            ota_run_upgrade();
        }
    }
    else
    {
        setPhase(OTA_IDLE, NULL); /* mode=0：仅记录快照（手动页可见"已是最新"） */
    }
}

bool ota_pending_notice(char *ver, size_t cap)
{
    if (!ver || cap == 0 || !prefsOpen())
        return false;
    return s_prefs.getString(OTA_KEY_NOTICE, ver, cap) > 0;
}

void ota_clear_notice(void)
{
    if (prefsOpen())
        s_prefs.remove(OTA_KEY_NOTICE);
}

/* ota_should_upgrade_now 已随附录 T 删除（全仓无固件调用方的死代码，互审 P0-5；
 * 其响铃门迁入 mode 2 活分支——原防护只存在于死代码，实际从未生效）。 */

/* ===== 命令与状态读 ===== */

/* 入口统一：FAIL 是可复位终态（P0-3——此前 FAIL 后除重启再也点不动）；
 * 命令置位即置 CHECKING"正在连接 Wi-Fi…"（P0-4——pending 期不再显示陈旧快照）；
 * 置位后必踢醒 netSvc（P0-1——UI 路径与串口路径同权）。 */
static bool cmdEnter(uint8_t bit)
{
    if (s_phase == OTA_FAIL)
    {
        s_phase = OTA_IDLE; /* FAIL 复位受理（重按即重发） */
        s_msg[0] = 0;
    }
    if (s_phase != OTA_IDLE)
        return false; /* 真忙（CHECKING/DOWNLOADING/FLASHING） */
    s_cmd |= bit;
    s_cmdAt = millis();
    s_phase = OTA_CHECKING;
    snprintf(s_msg, sizeof(s_msg), "%s", bit == CMD_CHECK ? "正在连接 Wi-Fi…" : "准备升级…");
    wakeKick();
    return true;
}

bool ota_cmd_check(void)
{
    bool ok = cmdEnter(CMD_CHECK);
    if (ok)
        s_manualCheck = true; /* 命令驱动检查失败对用户可见（2.22.2） */
    return ok;
}

bool ota_cmd_upgrade(void)
{
    return cmdEnter(CMD_UPGRADE);
}

bool ota_cmd_force_upgrade(void)
{
    return cmdEnter(CMD_FORCE);
}

void ota_cmd_rollback(void)
{
    if (!Update.canRollBack())
    {
        LOG_PRINTLN("[OTA] rollback unavailable");
        return;
    }
    LOG_PRINTLN("[OTA] rollback -> reboot");
    if (Update.rollBack())
        esp_restart();
    LOG_PRINTLN("[OTA] rollback failed");
}

void ota_get_progress(OtaProgress *out)
{
    if (!out)
        return;
    out->phase = s_phase;
    out->pct = s_pct;
    out->hasUpdate = s_hasUpdate;
    out->notesN = s_notesN; /* count 后写（撕裂容忍口径） */
    snprintf(out->remoteVer, sizeof(out->remoteVer), "%s", s_remoteVer);
    snprintf(out->msg, sizeof(out->msg), "%s", s_msg);
    /* 通道代际过滤（附录 H P0-1）：快照属旧通道 → 对 UI 呈空（FAIL 归 IDLE），
     * 防"发现新版本/失败原因"幽灵残留；单写者纪律不变（UI 零写快照） */
    if (s_snapChan != ota_get_channel())
    {
        out->remoteVer[0] = 0;
        out->hasUpdate = 0;
        out->notesN = 0;
        if (out->phase == OTA_FAIL)
        {
            out->phase = OTA_IDLE;
            out->msg[0] = 0;
        }
    }
}

bool ota_busy(void)
{
    return s_phase == OTA_CHECKING || s_phase == OTA_DOWNLOADING ||
           s_phase == OTA_FLASHING;
}

const char *ota_cur_version(void) { return FW_VERSION_STRING; }

uint8_t ota_get_notes(char out[][OTA_NOTE_MAX + 1], uint8_t maxN)
{
    if (maxN > s_notesN)
        maxN = s_notesN;
    for (uint8_t i = 0; i < maxN; i++)
        strcpy(out[i], s_notes[i]);
    return maxN; /* count 后写（单写者 netSvc，读侧容忍撕裂口径不变） */
}

bool ota_has_command(void) { return s_cmd != 0; }

/* ===== 升级执行体（方案 §6.2/§6.3；netSvc 会话内调用） ===== */

static void failChainBump(void)
{
    if (!prefsOpen())
        return;
    char pv[16] = {0};
    if (s_prefs.getString(OTA_KEY_PENDVER, pv, sizeof(pv)) <= 0)
        return;
    char fv[16] = {0};
    s_prefs.getString(OTA_KEY_FAILVER, fv, sizeof(fv));
    uint32_t fc = (strcmp(fv, pv) == 0) ? s_prefs.getULong(OTA_KEY_FAILCNT, 0) + 1 : 1;
    s_prefs.putULong(OTA_KEY_FAILCNT, fc);
    s_prefs.putString(OTA_KEY_FAILVER, pv);
    LOG_PRINTF("[OTA] fail chain: ver=%s cnt=%lu\n", pv, (unsigned long)fc);
    if (fc >= OTA_FAIL_LIMIT && ota_get_mode() == 2)
    {
        s_prefs.putUChar(OTA_KEY_MODE, 1);
        LOG_PRINTLN("[OTA] mode downgrade 2->1");
    }
}

/* ===== 升级前停服腾资源（附录 T，2026-10-26 用户定案：全路径直接停播升级） ===== */

/* 失败路径统一收口：撤 IO3 OTA 静音位。服务按用户定案零恢复——推送栈保持暂挂、
 * FM/网收不自动复播（已下电的 FM 进页自恢复，网收回页手动开）。 */
static void otaTeardownCleanup(void)
{
    radio_ota_end();
}

/* 停服序列发起。置 CHECKING 必须最先——ota_busy() 门（lvgl 熄屏/休眠抑制、
 * netradio 关网门、进度页输入锁）在停服全程需为真（互审 P0-1）。
 * netradio_wifi_release_request 不调用：ota_busy 下为 no-op，且其任务已退分支
 * 有关网副作用（互审 P0-1/P1-8）。 */
static void otaTeardownStart(bool *fmPowering)
{
    setPhase(OTA_CHECKING, "正在停止后台服务…");
    rcSuspendSafe(); /* 远程控制先停（最便宜：旗落 rcTask ~40ms 自停；收敛判据见 Wait） */
    *fmPowering = radio_ota_begin(); /* IO3 专用静音位（cast 计数窗的 2s/4s 泄漏守卫
                                      * 语义不适用，互审 P0-2）+ 页非活跃才下电 FM */
    netradio_cmd_stop();
    cast_ota_suspend_begin(); /* 推送栈暂挂：RAM 压 desired=OFF（NVS 单键不动），
                               * LVGL tick 下一拍退净；netSvc 只置旗零竞态 */
}

/* 轮询收敛（阻塞 netSvc，vTaskDelay 节拍不违反 §9a）。返回 false=网收 9s 未停净：
 * 「刷写前必须真停播」是本文件头注不变量（cmd_stop 异步不构成保证），诚实失败；
 * 推送栈/FM 超时只记日志继续——由后移内存门裁决（FM 无 ESP32 内存可腾、
 * zombie 由重启清扫）。9s 上限覆盖 tick 500ms 应用拍+DRAIN 8s 硬收口（互审 P1-1）。 */
static bool otaTeardownWait(bool fmPowering)
{
    uint32_t t0 = millis();
    bool netIdle = false;
    bool rcOk = true;
    bool rcLogged = false;
    while (millis() - t0 < 9000)
    {
        NetRadioStatus st;
        netradio_get_status(&st);
        netIdle = (st.playState == NP_IDLE && !netradio_collect_pending());
        bool castOk = cast_ota_suspend_drained();
        bool fmDown = !fmPowering || !radio_ready() || !radio_powered();
        rcOk = rcIdleSafe(); /* 远程控制监听已停（2s 上限：旗落 ~40ms 自停，超时只记日志） */
        if (!rcOk && !rcLogged && millis() - t0 > 2000)
        {
            rcLogged = true;
            LOG_PRINTLN("[OTA] rc stop TIMEOUT (continue)");
        }
        if (netIdle && castOk && fmDown)
            break;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    LOG_PRINTF("[OTA] teardown %s %lums intFree=%u largest=%u\n",
                  netIdle ? "ok" : "NET-TIMEOUT",
                  (unsigned long)(millis() - t0),
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    if (!netIdle)
        return false;
    vTaskDelay(pdMS_TO_TICKS(200)); /* 停播收尾余量（原 autoStop 路径同款） */
    return true;
}

static void otaRunUpgradeImpl(void); /* 前置（防嵌套包装体见下） */

void ota_run_upgrade(void)
{
    /* 防嵌套（互审 P1-2）：缺快照补拉清单时 ota_check_cycle 的 mode2 分支会再入
     * 本函数，无守卫=嵌套整轮升级（双下载/双 teardown/无清单字段时无限递归爆栈）。 */
    static bool s_inRunUpgrade = false;
    if (s_inRunUpgrade)
        return;
    s_inRunUpgrade = true;
    otaRunUpgradeImpl();
    s_inRunUpgrade = false;
}

static void otaRunUpgradeImpl(void)
{
    LOG_PRINTF("[OTA] run_upgrade enter phase=%u\n", s_phase);
    if (s_phase != OTA_IDLE)
        return;

    /* 手动直连命令时无 manifest 快照：先现场拉一次清单补齐 url/size/sha；
     * 通道代际不符（切通道后未重检）也强制重拉——堵幽灵快照跨通道下载（附录 H P1-2） */
    char base[OTA_URL_MAX + 1];
    if (!ota_get_base_url(base, sizeof(base)))
    {
        setPhase(OTA_FAIL, "未配置服务器");
        return;
    }
    if (s_manifestUrl[0] == 0 || s_manifestSize == 0 || s_snapChan != ota_get_channel())
    {
        setPhase(OTA_CHECKING, NULL);
        ota_check_cycle();
        if (!s_hasUpdate)
        {
            bool forced = (strcmp(s_remoteVer, "force") == 0);
            setPhase(OTA_FAIL, forced ? "清单获取失败" : "已是最新版本");
            return;
        }
        if (s_manifestUrl[0] == 0 || s_manifestSize == 0)
        {
            setPhase(OTA_FAIL, "清单获取失败");
            return;
        }
    }

    /* 前置 0：WiFi 自保（附录 Q D：命令保留期间网络可能又断；重连在停服门槛前，
     * 早期失败不烧停服代价）。归属安全重连由注入的包装体负责。 */
    if (WiFi.status() != WL_CONNECTED && s_reconnFn)
    {
        setPhase(OTA_CHECKING, "正在连接 Wi-Fi…");
        if (!s_reconnFn())
        {
            setPhase(OTA_FAIL, "Wi-Fi 连接失败");
            return; /* 未入下载，不动 failver */
        }
    }

    /* 前置 1（附录 T）：停服腾资源——静音→网收→推送栈→FM，取代原「内存不足，
     * 请停止播放后重试」「请先停止播放」「请先停止播放/投流」三道拒绝门
     * （2026-10-26 用户定案：不再拿提示挡用户）。清单/WiFi 失败已在前，
     * 不出现「没升成服务先没了」。 */
    bool fmPowering = false;
    otaTeardownStart(&fmPowering);
    if (!otaTeardownWait(fmPowering))
    {
        otaTeardownCleanup();
        setPhase(OTA_FAIL, "停止播放超时，请重试");
        return;
    }

    /* 前置 2（附录 T）：内存门后移+文案诚实化（停完再查，用户已无可停之物）。
     * 失败计入降级链（互审 P1-3：内存天花板固定的设备每 6h 白停一遍不可持续，
     * 三连败自动降 mode1——pendver 须先于 failChainBump 登记）。 */
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < OTA_MIN_FREE_HEAP ||
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) < OTA_MIN_MAXBLK)
    {
        if (prefsOpen())
            s_prefs.putString(OTA_KEY_PENDVER, s_remoteVer);
        failChainBump();
        otaTeardownCleanup();
        setPhase(OTA_FAIL, "停服后内存仍不足");
        return;
    }

    /* 登记 pendver：mark-valid/回滚检测都以此对账（方案 §6.4） */
    if (prefsOpen())
        s_prefs.putString(OTA_KEY_PENDVER, s_remoteVer);
    s_pct = 0;

    char url[OTA_URL_MAX + 128];
    snprintf(url, sizeof(url), "%s%s", base, s_manifestUrl);

    HTTPClient http;
    http.setConnectTimeout(8000);
    http.setTimeout(15000); /* 读超时：默认 5s 对 3.6MB 内网偏紧（互审 P1-3） */
    http.addHeader("Accept-Encoding", "identity");
    if (!http.begin(url))
    {
        setPhase(OTA_FAIL, "连接服务器失败");
        failChainBump();
        otaTeardownCleanup();
        return;
    }
    int code = http.GET();
    if (code != 200)
    {
        LOG_PRINTF("[OTA] firmware GET code=%d\n", code);
        http.end();
        setPhase(OTA_FAIL, "下载失败");
        failChainBump();
        otaTeardownCleanup();
        return;
    }
    int cl = http.getSize();
    if (cl != (int)s_manifestSize)
    { /* Content-Length 与清单不符：发错 bin/半包 */
        LOG_PRINTF("[OTA] size mismatch cl=%d manifest=%lu\n", cl, (unsigned long)s_manifestSize);
        http.end();
        setPhase(OTA_FAIL, "固件大小不符");
        failChainBump();
        otaTeardownCleanup();
        return;
    }

    /* ===== 下载自愈（附录 Q D；用户定案：断网自己重连自己重下） =====
     * 判据（P1-3 修订）：GET 后流超时降 2s（readBytes 最多阻塞 2s），累计零数据 ≥8s
     * 判断流；Update.write 返 0 属 flash 错误不混入网络重试。
     * 重试：WiFi 断 → 注入的归属安全重连（P1-2）→ Update.abort → http.end → 重 GET →
     * begin+setSHA256 重入（框架合法性：_abort 清 _size 后可重 begin）→ 从头下载（不做
     * Range——版本化文件名+SHA 全量校验兜底）。≤3 次；耗尽接 failChainBump（P1-6）。
     * 每轮 pct 保留（从头重下文案说明，P2）。 */
    setPhase(OTA_DOWNLOADING, "下载中");
    static uint8_t buf[OTA_DL_BUF];
    bool done = false;
    uint32_t doneBytes = 0;
    int attempt = 0;
    while (!done && attempt < 3)
    {
        if (attempt > 0)
        {
            LOG_PRINTF("[OTA] 下载重试 %d/3\n", attempt);
            setPhase(OTA_DOWNLOADING, "网络中断，重连重试中…");
            Update.abort();          /* 上轮半程作废（_size 清零，可重 begin） */
            http.end();              /* 销毁旧 client（流指针随之下岗） */
            if (s_reconnFn && !s_reconnFn())
            { /* 重连失败：短等再算一次重试（重连内部已凭据轮询） */
                attempt++;
                continue;
            }
            /* 重连成功：重新 GET */
            http.setConnectTimeout(8000);
            http.setTimeout(15000);
            if (!http.begin(url) || http.GET() != 200 || http.getSize() != (int)s_manifestSize)
            {
                http.end();
                attempt++;
                continue;
            }
            cl = http.getSize(); /* 同 size（上断言已保） */
        }
        if (!Update.begin((size_t)cl, U_FLASH))
        {
            LOG_PRINTF("[OTA] begin fail: %s\n", Update.errorString());
            http.end();
            setPhase(OTA_FAIL, strstr(Update.errorString(), "space") ? "空间不足" : "写入准备失败");
            failChainBump();
            otaTeardownCleanup();
            return; /* flash 错误不属网络重试 */
        }
        if (!Update.setSHA256(s_manifestSha))
        {
            LOG_PRINTLN("[OTA] bad sha256 field");
            Update.abort();
            http.end();
            setPhase(OTA_FAIL, "清单校验字段非法");
            failChainBump();
            otaTeardownCleanup();
            return;
        }
        http.setTimeout(15000); /* 2.22.7 回归修复：2s 超时+readBytes 组合在慢滴链路上
                                   频繁空转返回致进度永 0（2026-10-04 真机实锤）；改
                                   available 非阻塞模式后超时只作兜底 */
        WiFiClient *stream = http.getStreamPtr(); /* 每轮重取（end() 后旧指针悬空，P2） */
        uint32_t total = 0, lastYield = 0, zeroSince = 0, lastDiag = millis();
        bool netStall = false, ioFail = false;
        while (total < (uint32_t)cl)
        {
            int n;
            int avail = stream->available();
            if (avail > 0)
            { /* 缓冲有数据立即读走（非阻塞语义；readBytes 等 2s 满窗的慢滴空转根因） */
                n = stream->readBytes(buf, min((uint32_t)avail, (uint32_t)sizeof(buf)));
            }
            else
            {
                n = 0;
                vTaskDelay(pdMS_TO_TICKS(50)); /* 无数据 50ms 节拍（让出+省电） */
            }
            if (n <= 0)
            {
                if (zeroSince == 0)
                    zeroSince = millis();
                if (millis() - zeroSince >= 8000)
                { /* 累计零数据 ≥8s：断流（WiFi 断或服务器僵死） */
                    netStall = true;
                    break;
                }
                if (millis() - lastDiag >= 8000)
                { /* 诊断：慢滴/无数据可见化（下次排障不再盲） */
                    LOG_PRINTF("[OTA] dl stall total=%lu/%d (%lus)\n", (unsigned long)total,
                                  cl, (unsigned long)((millis() - zeroSince) / 1000));
                    lastDiag = millis();
                }
                continue;
            }
            zeroSince = 0;
            size_t w = Update.write((uint8_t *)buf, (size_t)n);
            if (w != (size_t)n)
            {
                ioFail = true; /* flash/尺寸错误：不属网络重试 */
                break;
            }
            total += (uint32_t)n;
            if (total - lastYield >= 65536)
            {
                s_pct = (uint8_t)(total * 100 / (uint32_t)cl);
                vTaskDelay(pdMS_TO_TICKS(1));
                lastYield = total;
            }
        }
        if (!netStall && !ioFail && total == (uint32_t)cl)
        {
            doneBytes = total;
            done = true;
        }
        else if (ioFail)
        {
            LOG_PRINTLN("[OTA] flash write fail");
            Update.abort();
            http.end();
            setPhase(OTA_FAIL, "写入失败");
            failChainBump();
            otaTeardownCleanup();
            return;
        }
        else
            attempt++; /* netStall：循环顶重连重下 */
    }
    http.end();

    if (!done)
    {
        LOG_PRINTLN("[OTA] 下载重试耗尽");
        Update.abort();
        setPhase(OTA_FAIL, "网络不稳定，请稍后重试");
        failChainBump(); /* P1-6：耗尽接降级链 */
        otaTeardownCleanup();
        return;
    }

    /* end(false)：SHA256 终校验 + 镜像结构校验 + 切槽一体；失败不切槽 */
    setPhase(OTA_FLASHING, "校验中");
    if (!Update.end(false))
    {
        LOG_PRINTF("[OTA] end fail(%u): %s\n", Update.getError(), Update.errorString());
        bool badSha = (Update.getError() == UPDATE_ERROR_SHA256);
        setPhase(OTA_FAIL, badSha ? "校验失败" : "升级失败");
        failChainBump();
        otaTeardownCleanup();
        return;
    }

    LOG_PRINTF("[OTA] flash ok %lu bytes, reboot in 3s\n", (unsigned long)doneBytes);
    s_pct = 100;
    setPhase(OTA_DONE, "升级完成，即将重启");
    if (prefsOpen())
    {
        s_prefs.remove(OTA_KEY_PENDUP);
        s_prefs.remove(OTA_KEY_NOTICE);
    }
    delay(3000);
    esp_restart();
}

/* ===== 命令消费（netSvc 会话内调用；返回是否处理了命令） ===== */
bool otaConsumeCommands(bool *upgraded)
{
    uint8_t c = s_cmd;
    if (!c)
        return false;
    LOG_PRINTF("[OTA] consume c=%u phase=%u\n", c, s_phase);
    if (s_phase == OTA_CHECKING)
    { /* 命令 pending 态复位（附录 Q P0-3）：否则升级执行体入口 phase!=IDLE 静默吞掉 */
        s_phase = OTA_IDLE;
        s_msg[0] = 0;
    }
    s_cmd = 0;
    if (c & CMD_CHECK)
        ota_check_cycle();
    if (c & CMD_FORCE)
    { /* 强制：无视版本比较（'V'+数字 / UI 坏版本救援），可停播兜底 */
        snprintf(s_remoteVer, sizeof(s_remoteVer), "force");
        s_hasUpdate = 1;
        /* 现场拉清单补齐 url/size/sha 快照 */
        char body[1024];
        bool fOk = fetchManifest(body, sizeof(body));
        LOG_PRINTF("[OTA] force fetch=%d body=%.80s\n", (int)fOk, body);
        if (fOk)
        {
            JsonDocument doc;
            if (deserializeJson(doc, body) == DeserializationError::Ok)
            {
                snprintf(s_manifestUrl, sizeof(s_manifestUrl), "%s", (const char *)(doc["url"] | ""));
                s_manifestSize = doc["size"].as<uint32_t>();
                snprintf(s_manifestSha, sizeof(s_manifestSha), "%s", (const char *)(doc["sha256"] | ""));
            }
        }
        ota_run_upgrade();
        if (upgraded)
            *upgraded = true;
    }
    else if (c & CMD_UPGRADE)
    {
        ota_run_upgrade(); /* 附录 T：先停服腾资源再刷（2026-10-26 用户定案） */
        if (upgraded)
            *upgraded = true;
    }
    return true;
}

/* ===== 串口 base_url 输入模式（'M'） ===== */
static bool s_urlInput = false;
static char s_urlBuf[OTA_URL_MAX + 8];
static size_t s_urlLen = 0;
static uint32_t s_urlAt = 0;

void ota_serial_input_begin(void)
{
    s_urlInput = true;
    s_urlLen = 0;
    s_urlAt = millis();
    LOG_PRINTLN("[OTA-M] 输入服务器地址(回车确认, 30s超时):");
}

bool ota_serial_input_active(void) { return s_urlInput; }

void ota_serial_input_poll(void)
{
    if (!s_urlInput)
        return;
    if (millis() - s_urlAt > 30000)
    {
        s_urlInput = false;
        LOG_PRINTLN("\n[OTA-M] timeout");
        return;
    }
    while (Serial.available())
    {
        char c = (char)Serial.read();
        if (c == '\r')
            continue;
        if (c == '\n')
        {
            s_urlBuf[s_urlLen] = 0;
            s_urlInput = false;
            if (s_urlLen == 0)
            {
                LOG_PRINTLN("[OTA-M] cleared");
                ota_set_base_url("");
            }
            else if (ota_set_base_url(s_urlBuf))
                LOG_PRINTF("[OTA-M] saved: %s\n", s_urlBuf);
            else
                LOG_PRINTLN("[OTA-M] invalid url (http(s)://, <=96)");
            return;
        }
        if (s_urlLen < sizeof(s_urlBuf) - 1)
            s_urlBuf[s_urlLen++] = c;
        s_urlAt = millis(); /* 有输入续期 */
    }
}

#else /* ===== 非 Arduino（PIO native 全量 LDF 卷入时编为占位空 TU） ===== */
typedef int otaAgentFirmwareOnlyPlaceholder;
#endif /* ARDUINO */

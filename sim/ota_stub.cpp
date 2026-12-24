/**
 * @file ota_stub.cpp
 * @brief OtaAgent 假体（PC 模拟器专用；docs/OTA与心跳上报方案.md §7 sim 接入）
 *
 * 提供与 lib/OtaAgent/OtaAgent.h 相同签名的空实现 + 场景注入接口 otaSimSetScene：
 *   0=默认（已配置服务器/已是最新） 1=发现新版本 2.22.0 2=升级中 45% 3=升级失败
 * SettingsUI 固件升级段在 sim 中编译真代码（UI 布局可出图验收），业务假走。
 */
#include "OtaAgent.h"
#include "OtaNotes.h"
#include "FwVersion.h"
#include <string.h>
#include <stdio.h>

static int s_simScene = 0;
static uint8_t s_simMode = 1;
static uint8_t s_simHasUpdate = 0;
static const char *SIM_VER = "2.22.0";
static uint8_t s_simChan = 0; /* 0=stable 1=beta（附录 H 演示态） */
static char s_simRemoteVer[16] = "2.22.0"; /* 场景/cmd_check 可改（附录 H） */

static char s_simNotes[OTA_NOTES_MAX][OTA_NOTE_MAX + 1];
static uint8_t s_simNotesN = 0;

extern "C" void otaSimSetScene(int kind)
{
    s_simScene = kind;
    s_simNotesN = 0;
    s_simHasUpdate = 0;
    snprintf(s_simRemoteVer, sizeof(s_simRemoteVer), "%s", SIM_VER);
    if (kind == 1)
    { /* 默认样本：3 条 */
        s_simHasUpdate = 1;
        s_simNotesN = 3;
        snprintf(s_simNotes[0], OTA_NOTE_MAX + 1, "新增更新内容弹窗");
        snprintf(s_simNotes[1], OTA_NOTE_MAX + 1, "修复下载卡 0%");
        snprintf(s_simNotes[2], OTA_NOTE_MAX + 1, "电台目录源可独立配置");
    }
    else if (kind == 11)
    { /* 上限样本：4 条×47B（合法 UTF-8 边界，15 汉字+2 数字；snprintf 劈字属样本
       * 自伤——真实 notes 来自 JSON；48B 劈字防御由 otaNotesSplit 边界回退负责） */
        s_simNotesN = 4;
        for (int i = 0; i < 4; i++)
            snprintf(s_simNotes[i], OTA_NOTE_MAX + 1,
                     "更新说明条目%02d一二三四五六七八九", i + 1);
        s_simHasUpdate = 1; /* 上限样本也要"发现新版"才触发弹窗 */
    }
    else if (kind == 13)
    { /* beta 通道态（附录 H）：测试版+发现 2.23.25 → 弹窗链演示 */
        s_simChan = 1;
        s_simHasUpdate = 1;
        snprintf(s_simRemoteVer, sizeof(s_simRemoteVer), "2.23.25");
        s_simNotesN = 2;
        snprintf(s_simNotes[0], OTA_NOTE_MAX + 1, "新增更新通道切换");
        snprintf(s_simNotes[1], OTA_NOTE_MAX + 1, "测试通道首版");
    }
    else if (kind == 14)
    { /* beta 通道未发版（附录 H P1-6）：检查行 FAIL 文案演示 */
        s_simChan = 1;
        s_simRemoteVer[0] = 0;
    }
    else if (kind == 15)
    { /* 检查中态（H.5 P2-2：右列"检查中…"出图用） */
        s_simHasUpdate = 0;
        s_simRemoteVer[0] = 0;
    }
    else if (kind == 16)
    { /* 满配滚动样本（附录 R v3）：6 条全上限 → 弹窗滚动链出图验证
       * （末条文案专用，滚到底才可见=出图自证滚动生效） */
        s_simHasUpdate = 1;
        s_simNotesN = 6;
        for (int i = 0; i < 5; i++)
            snprintf(s_simNotes[i], OTA_NOTE_MAX + 1, "滚动条目%02d一二三四五六七", i + 1);
        snprintf(s_simNotes[5], OTA_NOTE_MAX + 1, "第六条滚到底可见说明");
    }
    /* kind==12：退化态（无 notes，notesN=0） */
}

void ota_agent_init(void) {}
void ota_mark_tick(uint32_t) {}
bool ota_heartbeat_once(void) { return true; }
void ota_check_cycle(void) {}
void ota_run_upgrade(void) {} /* 附录 T：签名收缩（原 ota_run_upgrade_ex(bool)） */
bool ota_cmd_check(void)
{
    /* stub 检查：按通道给确定性结论（附录 H 演示；真机由 netSvc 拉清单）。
     * beta=2.23.25 有新版；stable=2.23.24 已是最新（FwVersion=2.23.24 口径）。
     * 场景出图链不投 CLICK，不触碰此路径，场景态安全 */
    s_simNotesN = 0;
    if (s_simChan == 1)
    {
        s_simHasUpdate = 1;
        snprintf(s_simRemoteVer, sizeof(s_simRemoteVer), "2.23.25");
        snprintf(s_simNotes[0], OTA_NOTE_MAX + 1, "新增更新通道切换");
        snprintf(s_simNotes[1], OTA_NOTE_MAX + 1, "测试通道首版");
    }
    else
    {
        s_simHasUpdate = 0;
        snprintf(s_simRemoteVer, sizeof(s_simRemoteVer), "2.23.24");
    }
    return true;
}
bool ota_cmd_upgrade(void) { return true; }
bool ota_cmd_force_upgrade(void) { return true; }
void ota_cmd_rollback(void) {}

uint8_t ota_get_notes(char out[][OTA_NOTE_MAX + 1], uint8_t maxN)
{
    if (maxN > s_simNotesN)
        maxN = s_simNotesN;
    for (uint8_t i = 0; i < maxN; i++)
        strcpy(out[i], s_simNotes[i]);
    return maxN;
}

void ota_get_progress(OtaProgress *out)
{
    if (!out)
        return;
    memset(out, 0, sizeof(*out));
    out->hasUpdate = s_simHasUpdate;
    snprintf(out->remoteVer, sizeof(out->remoteVer), "%s", s_simRemoteVer);
    out->notesN = s_simNotesN;
    switch (s_simScene)
    {
    case 1:
        out->phase = OTA_IDLE;
        out->hasUpdate = 1;
        break;
    case 11:
        out->phase = OTA_IDLE;
        out->hasUpdate = s_simHasUpdate; /* 由 otaSimSetScene 置 1 */
        break;
    case 12:
        out->phase = OTA_IDLE;
        out->hasUpdate = 0; /* 退化态：无 notes 也无新版 */
        break;
    case 13:
        out->phase = OTA_IDLE; /* beta 态：hasUpdate/ver/notes 由场景注入 */
        break;
    case 16:
        out->phase = OTA_IDLE; /* 6 条满配滚动（附录 R v3）：hasUpdate/notes 由场景注入 */
        break;
    case 14:
        out->phase = OTA_FAIL; /* beta 未发版：404 独立文案（附录 H P1-6） */
        snprintf(out->msg, sizeof(out->msg), "该通道暂无版本");
        break;
    case 15:
        out->phase = OTA_CHECKING; /* 检查中态（H.5 P2-2）：右列"检查中…" */
        break;
    case 2:
        out->phase = OTA_DOWNLOADING;
        out->pct = 45;
        snprintf(out->msg, sizeof(out->msg), "下载中…");
        break;
    case 3:
        out->phase = OTA_FAIL;
        snprintf(out->msg, sizeof(out->msg), "校验失败");
        break;
    default:
        out->phase = OTA_IDLE;
        out->hasUpdate = 0;
        break;
    }
}

bool ota_busy(void) { return s_simScene == 2; }
const char *ota_cur_version(void) { return FW_VERSION_STRING; }

bool ota_pending_notice(char *ver, size_t cap)
{
    if (s_simScene == 1 && ver && cap > 0)
    {
        snprintf(ver, cap, "%s", SIM_VER);
        return true;
    }
    return false;
}
void ota_clear_notice(void) {}

uint8_t ota_effective_mode(void) { return s_simMode; }
bool ota_get_base_url(char *buf, size_t cap)
{
    if (!buf || cap == 0)
        return false;
    snprintf(buf, cap, "http://192.168.1.10:8088");
    return true;
}
bool ota_set_base_url(const char *) { return true; }
uint8_t ota_get_mode(void) { return s_simMode; }
void ota_set_mode(uint8_t m) { s_simMode = m > 2 ? 0 : m; }
uint8_t ota_get_channel(void) { return s_simChan; }
void ota_set_channel(uint8_t c)
{
    if (c > 1 || s_simChan == c)
        return;
    s_simChan = c;
    /* 代际过滤演示（附录 H P0-1）：切通道旧快照对 UI 呈空 */
    s_simHasUpdate = 0;
    s_simNotesN = 0;
}
uint32_t ota_boot_count(void) { return 42; }

void ota_serial_input_begin(void) {}
void ota_serial_input_poll(void) {}
bool ota_serial_input_active(void) { return false; }

/* 附录 I 缺字上报假体：内存数组模拟（去重/上限/清空语义与真实现一致，供 sim 出图与联调） */
static uint32_t s_simMiss[OTA_MISS_MAX];
static int s_simMissN = 0;

void ota_missing_note(uint32_t cp)
{
    if (!((cp >= 0x3400 && cp <= 0x4DBF) || (cp >= 0x4E00 && cp <= 0x9FFF)))
        return;
    for (int i = 0; i < s_simMissN; i++)
        if (s_simMiss[i] == cp)
            return;
    if (s_simMissN < OTA_MISS_MAX)
        s_simMiss[s_simMissN++] = cp;
}
int ota_missing_count(void) { return s_simMissN; }
int ota_missing_get(uint32_t *out, int cap)
{
    if (!out || cap <= 0) return 0;
    int n = (s_simMissN < cap) ? s_simMissN : cap;
    for (int i = 0; i < n; i++) out[i] = s_simMiss[i];
    return n;
}
void ota_missing_clear(void) { s_simMissN = 0; }

/* Seek 诊断桩（sim 无心跳通道，内存环保语义一致） */
static uint8_t s_simSdCode[OTA_SEEKDIAG_MAX];
static char s_simSdUnit[OTA_SEEKDIAG_MAX][OTA_SEEKDIAG_UNIT_MAX];
static int s_simSdN = 0;
void ota_seekdiag_note(uint8_t code, const char *unit)
{
    int idx = (s_simSdN < OTA_SEEKDIAG_MAX) ? s_simSdN : (OTA_SEEKDIAG_MAX - 1);
    if (s_simSdN < OTA_SEEKDIAG_MAX)
        s_simSdN++;
    else
    {
        memmove(s_simSdCode, s_simSdCode + 1, OTA_SEEKDIAG_MAX - 1);
        memmove(s_simSdUnit, s_simSdUnit + 1, (OTA_SEEKDIAG_MAX - 1) * OTA_SEEKDIAG_UNIT_MAX);
    }
    s_simSdCode[idx] = code;
    snprintf(s_simSdUnit[idx], OTA_SEEKDIAG_UNIT_MAX, "%s", unit ? unit : "?");
}
int ota_seekdiag_urlparam(char *out, size_t cap)
{
    if (!s_simSdN || cap < 8) { if (cap) out[0] = 0; return 0; }
    size_t o = (size_t)snprintf(out, cap, "&sd=");
    for (int i = 0; i < s_simSdN; i++)
        o += (size_t)snprintf(out + o, cap - o, "%s%u,%s", i ? ";" : "",
                              s_simSdCode[i], s_simSdUnit[i]);
    return (int)o;
}
void ota_seekdiag_clear(void) { s_simSdN = 0; }
/* 附录 Q 新接口桩（sim 无 netSvc，NULL 安全） */
void ota_set_wake_fn(OtaWakeFn) {}
void ota_set_reconnect_fn(OtaReconnectFn) {}
bool ota_cmd_expired(uint32_t) { return false; }
void ota_drop_commands(void) {}
void ota_fail_msg(const char *) {}

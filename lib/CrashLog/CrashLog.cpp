/**
 * @file CrashLog.cpp
 * @brief 崩溃取证实现（§17.1；仅 ARDUINO 有真身，sim/native 编桩——SettingsUI 关于页共用）
 *
 * 捕获机制=Arduino 核心自带 panic 包装（esp32-hal-misc.c __wrap_esp_panic_handler，
 * 平台已链接 --wrap，勿重复加旗）——set_arduino_panic_handler 注册钩子，回调收到
 * arduino_panic_info_t（含故障 pc+60 帧回溯）。钩子在 panic 上下文执行：只做纯内存
 * 写（RTC NOINIT 结构），无 flash/printf/RTOS。
 * RTC 残留布局：magic 识别上电垃圾；boot 语义=读残留快照→清残留开新会话
 * （esp_reset_reason() 为 IDF 闩锁值，本 boot 即上次复位原因）。
 */
#include "CrashLog.h"
#include <string.h>
#include <stdio.h>

#ifdef ARDUINO

#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <Arduino.h>

/* RTC NOINIT 残留（.rtc_noinit 段：软重启保留、上电不初始化） */
typedef struct
{
    uint32_t magic;
    uint32_t panicPc;   /* 故障 PC（panic 钩子捕获；addr2line 解码锚点） */
    uint32_t bt0;       /* 回溯第 2 帧（bt[1]，第 0 帧=故障 PC 本身） */
    uint32_t bt1;       /* 回溯第 3 帧 */
    uint32_t bt2;       /* 回溯第 4 帧（取证扩容：rs 两层不够定位漂移崩） */
    uint32_t bt3;       /* 回溯第 5 帧 */
    uint32_t panicCore; /* 肇事核 */
    uint32_t hookRan;   /* §17.10 P0-1：钩子入口即置——区分「panic 未走钩子」vs「走了没值」 */
    uint32_t wheelFreeKb;  /* §17.10：轮盘呼起时内部堆剩余 KB（内存假说验证） */
    uint32_t wheelLargestKb; /* §17.10：呼起时最大连续块 KB */
    uint32_t hwmLvgl;   /* lvgl 任务高水位（字；×4=字节） */
    uint32_t upMin;     /* 信标时 uptime（分钟） */
} CrashRtc;

#define CRASH_MAGIC 0x43525333u /* 'CRS3' 布局 v3（+bt2/bt3）——旧 'CRS2' 残留判无效防错位读 */
static CrashRtc s_rtc __attribute__((section(".rtc_noinit")));

/* panic 钩子（§17.1 通道 1）：先落 RTC；默认打印+重启由核心 wrap 续行 */
static void crashlogPanicHook(arduino_panic_info_t *info, void *arg)
{
    (void)arg;
    s_rtc.magic = CRASH_MAGIC;
    s_rtc.hookRan = 1; /* §17.10：入口第一拍置位（独立字写防与 beacon 并发撕裂） */
    if (info)
    {
        s_rtc.panicPc = (uint32_t)info->pc;
        s_rtc.bt0 = info->backtrace_len > 1 ? info->backtrace[1] : 0;
        s_rtc.bt1 = info->backtrace_len > 2 ? info->backtrace[2] : 0;
        s_rtc.bt2 = info->backtrace_len > 3 ? info->backtrace[3] : 0;
        s_rtc.bt3 = info->backtrace_len > 4 ? info->backtrace[4] : 0;
        s_rtc.panicCore = (uint32_t)info->core;
    }
}

static CrashRtc s_residue; /* boot 快照（残留；magic 未命中时全零） */
static bool s_hasResidue = false;
static char s_rsParam[80]; /* 全现场 rs=PANIC.PC.BT0.BT1.BT2.HWM.UP（~62B；URL 352B 预算内，扩 2 帧后需加宽） */
static char s_rsTag[8];  /* 复位原因 tag（report 页显示用；init 填一次） */

void crashlog_init(void)
{
    esp_reset_reason_t rs = esp_reset_reason();
    set_arduino_panic_handler(crashlogPanicHook, NULL); /* 核心官方挂点（§17.1） */
    s_hasResidue = (s_rtc.magic == CRASH_MAGIC);
    if (s_hasResidue)
        s_residue = s_rtc;
    else
        memset(&s_residue, 0, sizeof(s_residue));
    memset(&s_rtc, 0, sizeof(s_rtc));
    s_rtc.magic = CRASH_MAGIC; /* 本会话信标/捕获从零积累 */
    Serial.printf("[crashlog] boot rs=%d residue=%d hookRan=%u pc=0x%08x bt=%08x/%08x/%08x/%08x core=%u hwm=%u wheelFree=%uK/%uK up=%u\n",
                  (int)rs, (int)s_hasResidue, (unsigned)s_residue.hookRan,
                  (unsigned)s_residue.panicPc,
                  (unsigned)s_residue.bt0, (unsigned)s_residue.bt1,
                  (unsigned)s_residue.bt2, (unsigned)s_residue.bt3,
                  (unsigned)s_residue.panicCore,
                  (unsigned)s_residue.hwmLvgl,
                  (unsigned)s_residue.wheelFreeKb, (unsigned)s_residue.wheelLargestKb,
                  (unsigned)s_residue.upMin);
    /* §17.8 P1-1（互审）：对齐 esp_reset_reason_t 真实枚举序（esp_system.h 0..15）——
     * 首版表缺 EXT/SLEEP 两项致 2 起整体错位（4=PANIC 被标成 IWDT，已影响取证结论） */
    static const char *RS_TAG[] = {"UNK", "PON", "EXT", "SW", "PANIC", "IWDT", "TWDT", "WDT",
                                   "SLEEP", "BROWN", "SDIO", "USB", "JTAG", "EFUSE", "GLITCH", "LOCKUP"};
    const char *tag = (rs >= 0 && rs < (int)(sizeof(RS_TAG) / sizeof(RS_TAG[0]))) ? RS_TAG[rs] : "UNK";
    /* 残留带 PC 时附低 32 位 hex（rs=PANIC.40381234）——崩溃 NAS 日志直接留 addr2line
     * 锚点；注意 rs=本 boot 复位原因、PC=残留里上一次 panic 的（OTA 后 rs=SW.<旧PC>）；
     * 无残留纯 tag（正常 SW/PON 重启不掺水） */
    snprintf(s_rsTag, sizeof(s_rsTag), "%s", tag);
    /* §17.10 全现场：rs=<tag>.<PC>.<BT0>.<HWM字>.<UP分>——一崩定位+水位画像；
     * 语义注意：rs=本 boot 复位原因，现场=残留里上一次 panic（OTA 后 rs=SW.<旧现场>） */
    if (s_hasResidue && (s_residue.panicPc || s_residue.hookRan))
        snprintf(s_rsParam, sizeof(s_rsParam), "rs=%s.%08X.%08X.%08X.%08X.%X.%X",
                 tag, (unsigned)s_residue.panicPc, (unsigned)s_residue.bt0,
                 (unsigned)s_residue.bt1, (unsigned)s_residue.bt2,
                 (unsigned)s_residue.hwmLvgl, (unsigned)s_residue.upMin);
    else
        snprintf(s_rsParam, sizeof(s_rsParam), "rs=%s", tag);
}

void crashlog_beacon(void)
{
    TaskHandle_t h = xTaskGetHandle("lvgl");
    if (h)
        s_rtc.hwmLvgl = (uint32_t)uxTaskGetStackHighWaterMark(h); /* FreeRTOS 语义=生命周期最低剩余，直接镜像 */
    s_rtc.upMin = (uint32_t)(millis() / 60000UL);
}

void crashlog_note_wheel_open(uint32_t freeKb, uint32_t largestKb)
{
    /* §17.10 P2-8：呼起时点快照（与 beacon 同 task 单写者；panic 钩子写独立字段） */
    s_rtc.wheelFreeKb = freeKb;
    s_rtc.wheelLargestKb = largestKb;
}

void crashlog_desc(char *out, size_t cap)
{
    if (!out || cap == 0)
        return;
    /* §17.8 关于页一行摘要（详情移 restartPage；原长串挤坨根因=文本 ~290px+与 hint 重叠） */
    if (!s_hasResidue)
        snprintf(out, cap, "上次重启:正常");
    else if (s_residue.panicPc)
        snprintf(out, cap, "上次重启:异常死机");
    else
        snprintf(out, cap, "上次重启:%s", s_rsTag); /* 无 PC 残留=非 panic 复位，按复位原因标 */
}

void crashlog_report(char *out, size_t cap)
{
    if (!out || cap == 0)
        return;
    if (!s_hasResidue)
    {
        snprintf(out, cap, "上次运行正常");
        return;
    }
    /* 六行详情（§17.8 重启记录页；每行 ≤22 全角位防溢出） */
    char bt[40] = "无";
    if (s_residue.bt0)
        snprintf(bt, sizeof(bt), "0x%08X/0x%08X", (unsigned)s_residue.bt0, (unsigned)s_residue.bt1);
    char wm[20] = "无";
    if (s_residue.hwmLvgl)
        snprintf(wm, sizeof(wm), "%uB", (unsigned)s_residue.hwmLvgl * 4);
    char tail[32] = "呼起:无";
    if (s_residue.wheelFreeKb || s_residue.wheelLargestKb)
        snprintf(tail, sizeof(tail), "呼起:%uK/%uK",
                 (unsigned)s_residue.wheelFreeKb, (unsigned)s_residue.wheelLargestKb); /* §17.11：呼起水位读数（未呼起=无） */
    snprintf(out, cap,
             "类型:%s\n复位:%s\nPC:0x%08X\n回溯:%s\n栈余:%s\n运行:%u分钟 %s",
             s_residue.panicPc ? "异常死机" : "欠压或硬件复位",
             s_rsTag, (unsigned)s_residue.panicPc, bt, wm, (unsigned)s_residue.upMin, tail);
}

const char *crashlog_rs_param(void) { return s_rsParam; }

#else /* !ARDUINO：sim/native 桩（SettingsUI 关于页编译面） */

static char s_rsParam[8] = "";
static char s_stubReport[256] = "上次运行正常";
static bool s_stubHasResidue = false; /* sim 注入开关（restart_full 六行态出图用） */

void crashlog_init(void) {}
void crashlog_beacon(void) {}
void crashlog_note_wheel_open(uint32_t freeKb, uint32_t largestKb) { (void)freeKb; (void)largestKb; }
extern "C" void uiSimSetCrashResidue(int on) /* §17.8 P1-3：注入假残留（六行布局验证） */
{
    s_stubHasResidue = on != 0;
    if (on)
        snprintf(s_stubReport, sizeof(s_stubReport),
                 "类型:异常死机\n复位:PANIC\nPC:0x42051A3C\n回溯:0x42048F12/0x42050B88\n栈余:1848B\n运行:35分钟 呼起:28K/4K");
    else
        snprintf(s_stubReport, sizeof(s_stubReport), "上次运行正常");
}
void crashlog_desc(char *out, size_t cap)
{
    if (out && cap)
        snprintf(out, cap, s_stubHasResidue ? "上次重启:异常死机" : "上次重启:正常");
}
void crashlog_report(char *out, size_t cap)
{
    if (out && cap)
        snprintf(out, cap, "%s", s_stubReport);
}
const char *crashlog_rs_param(void) { return s_rsParam; }

#endif

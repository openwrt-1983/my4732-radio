/**
 * @file Brightness.cpp
 * @brief 背光亮度实现：百分比 → 8bit 占空比（通道/频率/引脚见 Pins.h）+ 自动熄屏
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "Brightness.h"
#include "BrightnessFade.h"
#include <Arduino.h>
#include <Preferences.h>
#include <atomic>
#include "Pins.h"

static uint8_t s_pct = 0;
static uint16_t s_autooffSec = 0;     /* 0=关 */
static uint16_t s_dimSec = 0;         /* 闲置变暗秒数（0=关；docs/亮度变暗方案.md §4） */
static uint32_t s_lastActivityMs = 0;
static bool s_offState = false;       /* 熄屏态（历史名 s_dimmed 实义为熄屏，v3 改名消歧） */
static bool s_dimActive = false;      /* 变暗态（10% 档；真"变暗"，与熄屏区分） */
static bool s_autooffSuppressed = false; /* 熄屏抑制（§17 v1.5）：页面所有权语义（时钟页在其=压制与复位），
                                          * 非运行时瞬态——brightness_init 重入不得触碰（见 init 注释） */
static uint8_t s_pctBeforeDim = 0;    /* 熄屏前的记忆亮度 stash（ping 恢复用） */
static bool s_prefsOk = false;
static Preferences s_prefs;
/* 功放 AB/D 模式原子影子（docs/功放AB-D模式控制方案.md v2）：UI 写侧 write-through，
 * radioTask 补脉冲 ensure 无锁读（Preferences 不跨任务并发）；brightness_init 从 NVS 播种 */
static std::atomic<uint8_t> s_ampModeRt{0};

/* 变暗档占空比百分比（方案 §3：固定 10%；观感偏暗/偏亮只调此一处，真机 §8.6 验收） */
#define BL_DIM_PCT 10u

/* 渐变状态机（§11）+ 当前占空比镜像（互审 P1-2：全仓唯一"实际占空比"载体，
 * 渐变 from 的来源；所有 PWM 写入点必须经 bl_write 维护） */
static BlFader s_fader;
static uint8_t s_curDuty = 0;
static bool s_fadeIsOff = false; /* 完成日志方向（fade done off 0% / dim 10%） */

/* 唯一 PWM 写入 helper：镜像 s_curDuty 后直写（apply/ping/渐变拍共用） */
static void bl_write(uint8_t duty)
{
    s_curDuty = duty;
    ledcWrite(PIN_LCD_BL, duty);
}

void brightness_init(void)
{
    /* core3（IDF5）LEDC 新 API：按引脚附着，废弃 ledcSetup/ledcAttachPin 通道写法 */
    ledcAttach(PIN_LCD_BL, BL_FREQ_HZ, BL_RESOLUTION);
    bl_write(0); /* 先灭：启动动画 80~430ms 渐亮 */
    s_pct = 0;
    s_lastActivityMs = millis();
    s_dimActive = false; /* 瞬态清零兜底（互审 P1-2：SleepTimer ext1 失败会在运行中重入本函数） */
    s_offState = false;
    /* 注意：本函数会被 ext1 失败回退在运行期重入——**不得**在此触碰 s_autooffSuppressed
     * （§17 v1.5 互审 P1-2：抑制位=页面所有权语义而非运行时态，时钟页在场时清位会造成
     * "页面还在、屏却重新自动熄屏"的反需求 bug；重启复位由 BSS 清零天然保证） */
    s_fader.cancel(); /* 渐变态同清（§11：init 是瞬时路径） */

    /* NVS 记忆恢复（namespace "disp"） */
    s_prefsOk = s_prefs.begin("disp", false);
    s_ampModeRt.store(disp_ampmode()); /* 功放模式影子播种（radioTask ensure 读口；须在 begin 之后） */
    if (s_prefsOk)
    {
        if (s_prefs.getUChar("ver", 0) == 1)
        {
            s_pct = s_prefs.getUChar("pct", 60);
            if (s_pct > 100) s_pct = 60;
            s_autooffSec = s_prefs.getUShort("autooff", 0);
            s_dimSec = s_prefs.getUShort("dimsec", 0); /* 老设备缺 key 默认 0=关（升级无感） */
        }
        else
        {
            /* 首次开机：写入默认档（否则恢复值=0，启动动画渐亮目标不亮屏） */
            s_prefs.putUChar("ver", 1);
            s_prefs.putUChar("pct", 75);
            s_pct = 75;
        }
    }
    if (s_pct == 0) s_pct = 75; /* 恢复值兜底（NVS 初始化失败等）：启动动画必须有亮目标 */
    LOG_PRINTF("[INIT] bl: pct=%u autooff=%us dimsec=%us\n", s_pct, s_autooffSec, s_dimSec);
}

/* 仅生效不落盘（内部动画路径：启动渐亮等——开机流程不得覆写用户存档）。
 * 所有 PWM 直写的唯一喉咙，统一清瞬态（互审 P1-2）+ 取消渐变（§11）：BootAnim
 * 渐亮、SleepTimer ext1 失败回退等路径若在渐变/变暗/熄屏中直写占空比，标志残留
 * 会让守卫条件永假（此后永不变暗） */
void brightness_apply(uint8_t pct)
{
    if (pct > 100) pct = 100;
    s_pct = pct;
    s_dimActive = false;
    s_offState = false;
    s_fader.cancel();
    bl_write(BlFader::dutyOfPct(pct));
}

void brightness_set(uint8_t pct)
{
    brightness_apply(pct);
    if (s_prefsOk) s_prefs.putUChar("pct", s_pct);
    s_lastActivityMs = millis(); /* 用户显式设置=活动 */
}

uint8_t brightness_get(void)
{
    return s_offState ? s_pctBeforeDim : s_pct; /* 变暗态也返回记忆值：弹窗显示/±5 步进作用于用户值（方案 §2.1） */
}

void brightness_set_autooff(uint16_t seconds)
{
    s_autooffSec = seconds;
    if (s_prefsOk) s_prefs.putUShort("autooff", s_autooffSec);
    s_lastActivityMs = millis();
}

uint16_t brightness_get_autooff(void) { return s_autooffSec; }

void brightness_set_dimsec(uint16_t seconds)
{
    s_dimSec = seconds;
    if (s_prefsOk) s_prefs.putUShort("dimsec", s_dimSec);
    s_lastActivityMs = millis();
}

uint16_t brightness_get_dimsec(void) { return s_dimSec; }

bool brightness_activity_ping(void)
{
    s_lastActivityMs = millis();
    s_fader.cancel(); /* 瞬时路径取消渐变（D2 拍板：唤醒不渐亮，§11.2） */
    if (s_offState)
    {
        s_offState = false;
        s_dimActive = false;
        s_pct = s_pctBeforeDim;
        bl_write(BlFader::dutyOfPct(s_pct));
        LOG_PRINTF("[BL] wake off->normal %u%%\n", s_pct);
        return true; /* 本次从熄屏唤醒（§10：调用方吞掉该拍业务） */
    }
    if (s_dimActive)
    {
        s_dimActive = false;
        bl_write(BlFader::dutyOfPct(s_pct));
        LOG_PRINTF("[BL] wake dim->normal %u%%\n", s_pct);
    }
    return false; /* DIM 恢复不算"唤醒"：事件照常执行（§10.2） */
}

bool brightness_is_off(void) { return s_offState; }

void brightness_suppress_autooff(bool on)
{
    /* 幂等契约（§17 v1.5 互审 P1-1）：同值静默——防未来任何重复/周期调用把闲置
     * 计时无限推后（变暗/熄屏双双永不触发） */
    if (s_autooffSuppressed == on)
        return;
    s_autooffSuppressed = on;
    s_lastActivityMs = millis(); /* 值变拍重起算闲置：进/离页从当拍计（§17 设计 1） */
    LOG_PRINTLN(on ? "[BL] autooff suppressed" : "[BL] autooff restored");
}

bool brightness_autooff_suppressed(void) { return s_autooffSuppressed; }

uint8_t disp_animfx(void)
{
    return s_prefsOk ? (s_prefs.getUChar("animfx", 0) > 1 ? 0 : s_prefs.getUChar("animfx", 0)) : 0;
}

void disp_set_animfx(uint8_t fx)
{
    if (fx > 1) fx = 1;
    if (s_prefsOk) s_prefs.putUChar("animfx", fx);
}

uint8_t disp_freqfont(void)
{
    return s_prefsOk ? (s_prefs.getUChar("freqfont", 0) > 1 ? 0 : s_prefs.getUChar("freqfont", 0)) : 0;
}

void disp_set_freqfont(uint8_t f)
{
    if (f > 1) f = 1;
    if (s_prefsOk) s_prefs.putUChar("freqfont", f);
}

uint8_t disp_menuicons(void)
{
    /* 默认 1=彩色图标（v2.23 定版 Fluent 3D）；脏值回退默认 */
    uint8_t v = s_prefsOk ? s_prefs.getUChar("menuicons", 1) : 1;
    return v > 1 ? 1 : v;
}

void disp_set_menuicons(uint8_t style)
{
    if (style > 1) style = 1;
    if (s_prefsOk) s_prefs.putUChar("menuicons", style);
}

uint8_t disp_bootpage(void)
{
    /* 默认 0=主菜单（升级无感）；脏值 >3 回退主菜单（docs/开机默认方案.md §3）。
     * 网收开关关（六项优化方案 §B）：网收默认页读取侧钳回主菜单（NVS 不回写，
     * 重开后自动恢复）——三处开机装配镜像（src/main.cpp + sim 双份）读同一入口，零守卫 */
    uint8_t v = s_prefsOk ? s_prefs.getUChar("bootpage", 0) : 0;
    if (v > 3) v = 0;
    if (v == 3 && !disp_netradio()) v = 0;
    return v;
}

void disp_set_bootpage(uint8_t v)
{
    if (v > 3) v = 0;
    if (s_prefsOk) s_prefs.putUChar("bootpage", v);
}

uint8_t disp_netradio(void)
{
    return s_prefsOk ? (s_prefs.getUChar("netradio", 1) != 0) : 1; /* 默认开（六项优化方案 §B） */
}

void disp_set_netradio(uint8_t en)
{
    if (s_prefsOk) s_prefs.putUChar("netradio", en ? 1 : 0);
}

uint8_t disp_bandmenu(void)
{
    /* §17.23 波段菜单样式：0=轮盘 1=条带 2=自动；默认自动（升级零感知=现 beta 行为） */
    uint8_t v = s_prefsOk ? s_prefs.getUChar("bandmenu", 2) : 2;
    return v > 2 ? 2 : v;
}

void disp_set_bandmenu(uint8_t v)
{
    if (v > 2) v = 2;
    if (s_prefsOk) s_prefs.putUChar("bandmenu", v);
}

uint8_t disp_clkview(void)
{
    /* 时钟页视图记忆（日历天气方案 §16 v1.4.3）：0=翻页（默认）/1=段码；脏值钳翻页 */
    uint8_t v = s_prefsOk ? s_prefs.getUChar("clkview", 0) : 0;
    return v > 1 ? 0 : v;
}

void disp_set_clkview(uint8_t v)
{
    if (v > 1) v = 0;
    if (s_prefsOk) s_prefs.putUChar("clkview", v);
}

uint8_t disp_uifont(void)
{
    /* 0=标准 / 1=大字（docs/字体大小切换方案.md §4.1）；脏值归标准档 */
    return s_prefsOk ? (s_prefs.getUChar("uifont", 0) > 1 ? 0 : s_prefs.getUChar("uifont", 0)) : 0;
}

void disp_set_uifont(uint8_t v)
{
    if (v > 1) v = 1;
    if (s_prefsOk) s_prefs.putUChar("uifont", v);
}

uint8_t disp_simpleview(void)
{
    /* §31 收音机简约播放页（0=完整 / 1=简约）；脏值归完整 */
    return s_prefsOk ? (s_prefs.getUChar("simple", 0) > 1 ? 0 : s_prefs.getUChar("simple", 0)) : 0;
}

void disp_set_simpleview(uint8_t v)
{
    if (v > 1) v = 0; /* 脏值归关（与 getter 口径一致，互审 P2） */
    if (s_prefsOk) s_prefs.putUChar("simple", v);
}

uint8_t disp_skin(void)
{
    /* 0=玄金/1=沧青/2=鎏金/3=iPod银/4..8=LCD 单色肤（墨玉/缥青/宣纸/琥珀夜/荧翠夜，
     * 2026-10-26 定稿五肤）；脏值归玄金 */
    return s_prefsOk ? (s_prefs.getUChar("skin", 0) > 8 ? 0 : s_prefs.getUChar("skin", 0)) : 0;
}

void disp_set_skin(uint8_t v)
{
    if (v > 8) v = 0;
    if (s_prefsOk) s_prefs.putUChar("skin", v);
}

uint8_t disp_dialdet(void)
{
    /* 拨轮格数（0=15格原装 4计数/格（默认）/ 1=30格半周期 2计数/格）；脏值归 0（与 simpleview 同口径） */
    return s_prefsOk ? (s_prefs.getUChar("dialdet", 0) > 1 ? 0 : s_prefs.getUChar("dialdet", 0)) : 0;
}

void disp_set_dialdet(uint8_t v)
{
    if (v > 1) v = 0;
    if (s_prefsOk) s_prefs.putUChar("dialdet", v);
}

uint8_t disp_dbgmem(void)
{
    /* 调试信息开关（2026-11-03）：0=关（默认）/1=开；脏值归 0（与 dialdet 同口径） */
    return s_prefsOk ? (s_prefs.getUChar("dbgmem", 0) > 1 ? 0 : s_prefs.getUChar("dbgmem", 0)) : 0;
}

void disp_set_dbgmem(uint8_t en)
{
    if (en > 1) en = 0;
    /* NVS 近满时 putUChar 返回 0：留日志，不静默丢记忆（2026-11-02 NVS 实锤后加） */
    if (s_prefsOk && s_prefs.putUChar("dbgmem", en) == 0)
        LOG_PRINTLN("[disp] dbgmem save fail");
}

uint8_t disp_wifipwr(void)
{
    /* 无线功率（docs/无线功率设置方案.md v1.1）：0=高15dBm(默认)/1=中11dBm/2=低7dBm；
     * 脏值归 0。NVS 读失败返回 0xFF=不干预（wifiTxPowerApply 跳过保持 IDF 20dBm，
     * 不得把 NVS 异常静默解释成用户选高档——互审 P1-5） */
    if (!s_prefsOk)
        return 0xFF;
    uint8_t v = s_prefs.getUChar("wifipwr", 0);
    return v > 2 ? 0 : v;
}

void disp_set_wifipwr(uint8_t v)
{
    if (v > 2) v = 0;
    if (s_prefsOk && s_prefs.putUChar("wifipwr", v) == 0)
        LOG_PRINTLN("[disp] wifipwr save fail");
}

/* 功放 AB/D/自动 模式（docs/功放AB-D模式控制方案.md v2/§11；2026-11-05，v3 增自动档 11-08）：
 * 0=D类(默认)/1=A/B类/2=自动（FM 域→AB、5102 路径→D；radioTask ensure 按挂点声源选档）。
 * 原子影子 s_ampModeRt（文件头声明）：UI 写侧 write-through，radioTask 补脉冲 ensure
 * 无锁读（Preferences 不跨任务并发，互审 P1-7）；brightness_init 从 NVS 播种。 */
uint8_t disp_ampmode(void)
{
    /* 脏值归 0=出厂 D 类（读失败按默认档，非 0xFF 不干预口径——D 类是硬件默认，
     * "不干预"与"选 D"对芯片行为同义）。旧固件读到 2 会 clamp 归 0=D，降级安全（§11.3.6） */
    if (!s_prefsOk)
        return 0;
    uint8_t v = s_prefs.getUChar("ampmode", 0);
    return v > 2 ? 0 : v;
}

void disp_set_ampmode(uint8_t v)
{
    if (v > 2) v = 0;
    s_ampModeRt.store(v); /* 先发布影子：即使 NVS 写失败，本次运行仍按用户选择 */
    if (s_prefsOk && s_prefs.putUChar("ampmode", v) == 0)
        LOG_PRINTLN("[disp] ampmode save fail");
}

uint8_t disp_ampmode_rt(void) { return s_ampModeRt.load(); }

uint8_t disp_rc(void)
{
    /* 远程控制开关（docs/远程控制方案.md v1.2）：0=关（默认）/1=开；脏值归 0。
     * 默认关=零暴露零占用（无任务/无 hold/无监听）；OTA suspend 不写本键
     * （NVS 偏好不动，重启自恢复——cast 推送偏好同款语义） */
    if (!s_prefsOk)
        return 0;
    uint8_t v = s_prefs.getUChar("rc", 0);
    return v > 1 ? 0 : v;
}

void disp_set_rc(uint8_t en)
{
    if (en > 1) en = 0;
    if (s_prefsOk && s_prefs.putUChar("rc", en) == 0)
        LOG_PRINTLN("[disp] rc save fail");
}

void brightness_autooff_tick(void)
{
    /* 决策核在纯头（native 可测，§11.4）；判定序=渐变推进→熄屏早退→起渐变（P0-1）。
     * 渐灭起点置位（D1 拍板）：s_offState 在 startOff 拍即 true，§10 吞拍窗口随之
     * 覆盖整个渐灭过程 */
    uint32_t now = millis();
    /* 熄屏抑制（§17 v1.5）：置位期间 autooff 按 0 判定（判定核 autooffSec==0 既有语义
     * =不熄屏），dimSec 原样传——"熄屏停、变暗留" */
    uint16_t autooffEff = s_autooffSuppressed ? 0 : s_autooffSec;
    BlTickIo io = s_fader.tick(now, s_offState, s_dimActive, now - s_lastActivityMs,
                               autooffEff, s_dimSec, s_curDuty, s_pct, BL_DIM_PCT);
    if (io.startOff)
    {
        s_pctBeforeDim = (s_pct == 0) ? 60 : s_pct;
        s_dimActive = false; /* OFF 吸收 DIM（方案 §2.1 转移表） */
        s_offState = true;
        s_fadeIsOff = true;
        LOG_PRINTLN("[BL] idle -> off"); /* 渐变起点打印（verify_dim_serial.py 逐字节断言） */
    }
    if (io.startDim)
    {
        s_dimActive = true;
        s_fadeIsOff = false;
        LOG_PRINTF("[BL] idle -> dim %u%%\n", io.dimPct);
    }
    if (io.write)
        bl_write(io.writeDuty);
    if (io.fadeDone)
    {
        if (s_fadeIsOff)
            LOG_PRINTLN("[BL] fade done off 0%");
        else
            LOG_PRINTF("[BL] fade done dim %u%%\n", BL_DIM_PCT);
    }
}

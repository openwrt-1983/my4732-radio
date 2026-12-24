/**
 * @file Brightness.h
 * @brief 背光亮度模块（GPIO38 LEDC PWM，0~100%）+ 自动熄屏
 *
 * 从 main.cpp 迁出（原 apply_brightness）；启动动画渐亮也要驱动背光，
 * 抽成独立模块避免反向依赖主程序。
 * v2（交互方案 §3.1 亮度项）：自动熄屏（秒，0=关）+ 活动打点唤醒，
 * 由 main loop 调 brightness_autooff_tick()、拨轮/按键回调调 brightness_activity_ping()。
 * v3（docs/亮度变暗方案.md）：熄屏前加闲置变暗中间档（三态 NORMAL→DIM(10%)→OFF，
 * 变暗与熄屏并发独立计时，已熄屏则变暗无效——tick 判定熄屏优先）。
 */
#pragma once
#include <stdint.h>

/* 初始化 LEDC（初始占空比 0，全灭；点屏流程见 main.cpp）；同时恢复 NVS 记忆 */
void brightness_init(void);

/* 设置亮度百分比（>100 钳位为 100）；NVS 记忆并刷新活动时间 */
void brightness_set(uint8_t pct);

/* 仅生效不落盘（内部动画路径：启动渐亮等——开机流程不得覆写用户存档） */
void brightness_apply(uint8_t pct);

/* 当前亮度百分比（熄屏中返回记忆值） */
uint8_t brightness_get(void);

/* ===== 自动熄屏（交互方案 v2） ===== */

/* 设置自动熄屏秒数（0=永不）；接受任意秒值（存储无档位限制），常用档见各菜单：
 * 收音机/网收菜单=关/3/15/30/60/120/300，设置页=关/3/5/10/15/60（方案 §3.2）；NVS 记忆 */
void brightness_set_autooff(uint16_t seconds);

/* 当前自动熄屏秒数（0=关） */
uint16_t brightness_get_autooff(void);

/* ===== 闲置变暗（docs/亮度变暗方案.md） ===== */

/* 设置闲置变暗秒数（0=关）：闲置到时背光降到约 10%（BL_DIM_PCT），与熄屏并发独立
 * 计时（起算点同为最后活动）；变暗档 ≥ 熄屏档时熄屏先到、变暗自然不出现；NVS 记忆 */
void brightness_set_dimsec(uint16_t seconds);

/* 当前闲置变暗秒数（0=关） */
uint16_t brightness_get_dimsec(void);

/* 活动打点：任意拨轮/按键事件调用；熄屏中则立即恢复背光（唤醒手势同时正常执行业务）。
 * 返回 true=本次调用从熄屏唤醒（docs/亮度变暗方案.md §10：AppUI 据此吞掉唤醒拍，
 * 让"第一下只亮屏不切换功能"；其余调用点忽略返回值，行为与 v2.23.16 一致）。
 * 变暗（DIM）态恢复返回 false（DIM 可读，事件照常执行） */
bool brightness_activity_ping(void);

/* 当前是否处于熄屏态（调试/注释用；吞咽判定统一走 ping 返回值防顺序陷阱） */
bool brightness_is_off(void);

/* ===== 熄屏抑制（日历天气方案 §17 v1.5；时钟页相框场景） ===== */

/* 瞬态抑制「闲置自动熄屏」（不落 NVS）：置位期间 autooff 判定按 0 处理（不熄屏），
 * 变暗（dimsec）原样生效；用户设置值与 brightness_get_autooff() 读数不受影响。
 * 幂等：同值调用静默返回（不刷新计时、不打日志）；值变才刷新活动时间（进/离页从
 * 当拍重起算闲置）+ 打 [BL] 日志。时钟页 create/DELETE 成对调用；init 不触碰
 * （ext1 失败会运行期重入 init，清位=反需求 bug，见 .cpp 注释）。 */
void brightness_suppress_autooff(bool on);

/* 当前抑制态（调试/断言用） */
bool brightness_autooff_suppressed(void);

/* 周期检查（main loop 调用）：渐变推进（§11）+ 到时起渐暗/渐灭（渐变起点打
 * [BL] 日志；恢复时瞬时回到记忆亮度，D2 拍板） */
void brightness_autooff_tick(void);

/* ===== 显示设置（"disp" namespace 属主；v2.12 刻度尺动画效果 1/2） ===== */
uint8_t disp_animfx(void);          /* 0=效果1 指针居中滚动 / 1=效果2 指针跟随+15% 边界滚动 */
void disp_set_animfx(uint8_t fx);
uint8_t disp_freqfont(void);        /* 频率大字风格（v2.17b）：0=经典 montserrat_48 / 1=数码 DSEG7 60px */
void disp_set_freqfont(uint8_t f);

/* 主菜单图标风格（v2.23；0=字体符号 / 1=彩色位图 Fluent 3D；NVS 记忆，默认 1）。
 * 切换后回主菜单时 AppUI 重建页面自动生效，无需刷新调用 */
uint8_t disp_menuicons(void);
void disp_set_menuicons(uint8_t style);

/* UI 字体大小（docs/字体大小切换方案.md；0=标准 / 1=大字（长辈模式）；NVS 记忆，脏值归 0。
 * 生效模型：设置页自身即时重排（settingsRelayoutList），其余页面回主菜单重建生效 */
uint8_t disp_uifont(void);
void disp_set_uifont(uint8_t v);

/* 收音机简约界面（§31：0=完整主界面（默认）/1=只显频率+频道名的简约播放页；
 * 收音机页「其他→简约界面」开关，NVS 记忆开机恢复） */
uint8_t disp_simpleview(void);
void disp_set_simpleview(uint8_t v);

/* 开机默认页（docs/开机默认方案.md；0=主菜单（默认）/1=日历天气/2=收音机/3=网络收音机；
 * NVS 记忆，>3 脏值按 0 解释。页面指针映射在 src/main.cpp 装配段，本模块不依赖 UI */
uint8_t disp_bootpage(void);
void disp_set_bootpage(uint8_t v);

/* 网络收音机功能开关（docs/收音机与系统级六项优化方案.md §B；1=开（默认）/0=关；
 * 关=主菜单隐藏网收卡+轮盘 NET 收敛+开机默认网收项失效。系统级 UI 入口开关，与
 * bootpage/menuicons 同族；读取时序=页面 create 期（brightness_init 已先行） */
uint8_t disp_netradio(void);
uint8_t disp_bandmenu(void);   /* §17.23 波段菜单样式：0=轮盘 1=条带 2=自动（默认，脏值钳自动） */
void disp_set_bandmenu(uint8_t v);
void disp_set_netradio(uint8_t en);

/* 时钟页视图记忆（日历天气方案 §16 v1.4.3；0=翻页（默认）/1=段码；NVS 记忆，
 * >1 脏值钳翻页。读写时序=时钟页 create 期读一次、用户切换时写一次（非高频） */
uint8_t disp_clkview(void);
void disp_set_clkview(uint8_t v);

/* 拨轮格数（docs/设置菜单扩展与全局音量方案.md §拨轮格数；0=15格原装（默认，4 计数/格，
 * 如 SIQ-02FVS3 15脉冲/15格）/ 1=30格半周期（2 计数/格，如 EC11B15202AA 15脉冲/30格）；
 * NVS 记忆，>1 脏值归 0。本模块只存档位，解码档映射（0→4/1→2）与即时生效在
 * main.cpp/s_dial（uiDialDetSet），设置页「拨轮格数」行读写） */
uint8_t disp_skin(void);   /* UI 皮肤 0..2（风格统一方案 §4.5；0=玄金 1=沧青 2=鎏金；月银判死） */
void disp_set_skin(uint8_t v);
uint8_t disp_dialdet(void);
void disp_set_dialdet(uint8_t v);

/* 调试信息开关（2026-11-03 方案；0=关（默认）/1=开；开=左下角内存浮窗 UiMemOverlay，
 * NVS 记忆，脏值归 0。设置页设备参数「调试信息」行读写；开机由 main 据此决定是否建窗） */
uint8_t disp_dbgmem(void);
void disp_set_dbgmem(uint8_t en);

/* 无线功率（docs/无线功率设置方案.md v1.1；2026-11-03）：
 * 0=高15dBm（默认）/1=中11dBm/2=低7dBm，脏值归 0；
 * NVS 读失败返回 **0xFF=不干预**（wifiTxPowerApply 跳过，保持 IDF 默认 20dBm——
 * 不得把"NVS 异常"静默解释成"用户选了高档"，互审 P1-5） */
uint8_t disp_wifipwr(void);
void disp_set_wifipwr(uint8_t v);

/* 远程控制开关（docs/远程控制方案.md v1.2；2026-11-03）：0=关（默认）/1=开，脏值归 0。
 * NVS 读失败返回 0（默认关=零暴露零占用）。OTA suspend 不写本键（偏好不动，重启自恢复） */
uint8_t disp_rc(void);
void disp_set_rc(uint8_t en);

/* 功放模式（docs/功放AB-D模式控制方案.md v2/§11；2026-11-05，v3 增自动档 11-08）：
 * 0=D类（默认）/1=A/B类/2=自动（FM 域→AB 防 D 类 PWM 干扰 SI4732；5102 路径→D 省电），
 * 脏值归 0。NVS key "ampmode"（namespace "disp"）。
 * **跨任务口径**：UI 写侧 disp_set_ampmode=落 NVS+write-through 原子影子；
 * radioTask 的补脉冲 ensure 只读 disp_ampmode_rt()（原子影子，**不碰 NVS**——
 * Preferences 实例不得跨任务并发，互审 P1-7）。生效模型=延后应用：切档只落存储，
 * 下次功放开启序列内由 radioTask 补脉冲生效（互审 P0-1：UI 上下文禁碰 IO3/IO10） */
uint8_t disp_ampmode(void);       /* 读 NVS（UI/值列用；脏值归 0=出厂 D 类） */
void disp_set_ampmode(uint8_t v); /* 写 NVS + 同步原子影子 */
uint8_t disp_ampmode_rt(void);    /* 运行时影子（radioTask 无锁读口；brightness_init 播种） */

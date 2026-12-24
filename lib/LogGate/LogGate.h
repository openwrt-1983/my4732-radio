#pragma once
/* =====================================================================
 * LogGate —— 全局日志输出门（docs/全局日志门方案.md，2.26.13）
 *
 * 决策（2026-11-12 用户拍板）：默认关；门关保留 ERROR 级；Serial 侧全量调用点
 * 宏短路；旁路命令 ~log。数据通道（Serial.write/SNAP 帧）与 CrashLog 不入此门。
 *
 * 两套宏：
 *  - LOG_PRINTF/LOG_PRINT/LOG_PRINTLN：Serial 风格调用点（pass1，734 处）。
 *    device=门控 Serial；sim/native=空展开（与既有 #ifdef ARDUINO 守卫同口径）。
 *  - LOG_CPRINTF：printf 风格调用点（pass2，项目代码裸 printf 收编；AirPlay/Dlna
 *    链 .c 与 CastSvc 等老式诊断）。
 *    device=门控输出（C++=Serial.printf / C=printf）；sim/native=裸 printf 直通
 *    （保护 sim 控制台诊断输出与现状逐字节一致）。
 *  vendor（libfaad/WmaDec vendor）不入门=已知残留（错误级调试路径）。
 *
 * 非 ARDUINO stub：API 走函数级 static 单例，UI 行可编译可操作（sim 出图可见翻转）。
 *
 * 新代码约定：业务日志一律走 LOG_* 宏；直写 Serial.print 系/printf 会绕过门
 * （code review 把关）；esp_log TAG 提级必须注册 refresher，否则门关漏日志。
 * ===================================================================== */

#include <stdio.h> /* LOG_CPRINTF 的 printf 直通/声明（C/C++ 通用） */

#if defined(ARDUINO) && defined(__cplusplus)

#include <Arduino.h>
#include "esp_log.h"

extern volatile bool g_logOutOn; /* 门态单点真源：字节写原子，任意任务读写 */

inline bool logGateOn(void) { return g_logOutOn; }

/* TAG 提级刷新回调：入参 esp_log_level_t（int 收敛避免头耦合） */
typedef void (*logGateTagRefreshFn)(int level);

void logGateBegin(void); /* setup 早期调用一次：NVS 装载 + esp_log 侧应用 */
void logGateSet(bool on); /* 运行期切门：NVS 持久 + esp_log 侧同步 */
void logGateSetTagRefresher(logGateTagRefreshFn fn); /* 注册即按当前门态应用一次 */

/* 调用点短路宏：门关=一次 volatile 读，格式化/写全免；门开=与裸调用逐字节一致 */
#define LOG_PRINTF(...)  do { if (logGateOn()) Serial.printf(__VA_ARGS__); } while (0)
#define LOG_PRINT(...)   do { if (logGateOn()) Serial.print(__VA_ARGS__); } while (0)
#define LOG_PRINTLN(...) do { if (logGateOn()) Serial.println(__VA_ARGS__); } while (0)
#define LOG_CPRINTF(...) do { if (logGateOn()) Serial.printf(__VA_ARGS__); } while (0)

#elif defined(ARDUINO) /* ---- C 源（AirPlay/Dlna 链 .c）：只能用 printf 通道 ---- */

#include <stdbool.h>
#include "esp_log.h"

extern volatile bool g_logOutOn;

static inline bool logGateOn(void) { return g_logOutOn; }

#define LOG_CPRINTF(...) do { if (logGateOn()) printf(__VA_ARGS__); } while (0)

#else /* SIM_BUILD / native */

#include <stdbool.h>

/* stub：函数级 static 单例（跨 TU 唯一），sim 设置页翻转会话内可见；不持久 */
static inline bool *logGateSimVal(void) { static bool v = false; return &v; }
static inline bool logGateOn(void) { return *logGateSimVal(); }
static inline void logGateSet(bool on) { *logGateSimVal() = on; }
static inline void logGateBegin(void) {}
static inline void logGateSetTagRefresher(void (*fn)(int)) { (void)fn; }

#define LOG_PRINTF(...)  do { } while (0)
#define LOG_PRINT(...)   do { } while (0)
#define LOG_PRINTLN(...) do { } while (0)
/* sim/native 保持裸 printf：sim 控制台诊断输出与现状逐字节一致 */
#define LOG_CPRINTF(...) do { printf(__VA_ARGS__); } while (0)

#endif /* ARDUINO */

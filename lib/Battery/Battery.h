/**
 * @file Battery.h
 * @brief 电池电量模块（GPIO4 ADC1 采样 + 曲线查表百分比 + 满充锚点自学习 + 充电软判定）
 *
 * 采样方法同 LilyGo 官方例程 GetBatteryVoltage（16 连采均值，板载分压软件还原
 * 系数 ×2.000 理论分压比；2026-10-09 万用表 14 点实测标定，旧 1.907 系 USB 在位
 * 污染值）；百分比与自校准逻辑见 BatteryLogic.h
 * （docs/电池电量自校准方案.md v1.2：21 点放电曲线查表替代线性映射治"中段跳水"，
 * 满充平台自动学习锚点 NVS 持久化，等效分压系数自动重标定）；>4250mV 判未接电池。
 * 注意：sample() 内 16 连采无间隔（原 main.cpp 版本每次 delay(2) 共阻塞 32ms，
 * 会掉帧），周期性调用由调用方定时器驱动（main.cpp 500ms）。
 */
#pragma once
#include <stdint.h>

/* 初始化 ADC + 加载 NVS 满充锚点（读回钳位） */
void battery_init(void);

/* 采样一次（16 连采均值），结果存内部；约耗时 <5ms；内部推进电量/充电/学习状态机，
 * 学习命中时按 ≥15mV 差写 NVS（每次充电会话至多一次） */
void battery_sample(void);

/* 最近一次采样电压 mV（未采样过返回 0） */
uint32_t battery_mv(void);

/* 电量百分比（曲线查表，500ms 缓存；放电中单调不升、死区 2%）；USB 供电时无意义 */
int32_t battery_pct(void);

/* 是否 USB 供电（>4250mV，即未接电池、充电 IC 悬浮） */
bool battery_on_usb(void);

/* 充电中（软判定：电压阈值滞回 + 缓升趋势；插电后数秒~十几秒亮起，
 * 满电电池刚拔线几分钟内可能短暂误亮，该误亮同时会开一次学习会话，
 * 但武装位+净升约束保证不产生学习，见方案 §3.2） */
bool battery_charging(void);

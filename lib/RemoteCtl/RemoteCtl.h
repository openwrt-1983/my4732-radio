/**
 * @file RemoteCtl.h
 * @brief 局域网远程控制服务（docs/远程控制方案.md v1.2；TCP 8123 JSON API）
 *
 * 形态：设备只出轻量 JSON API（不托管任何网页资源），控制页在 NAS。默认关闭=零占用
 * （无任务/无 hold/无监听）。命令执行二分（方案 §5.3）：
 *   - 直调（rcTask 内）：vol 按 src 路由 / sleep / FM 前台（radio_page_active）tune·seek·
 *     preset（radio_powered）——凡改声源归属的**不走此路**；
 *   - 执行器（LVGL 上下文 200ms lv_timer 消费意图队列）：source/net·station/fav·recall/
 *     FM 非前台两段式——复刻 UI 既有路径（停开顺序/静音窗/页面状态与面板操作一致）。
 * 生命周期：LVGL 只写 desired（设置页 rc_apply_enabled / OTA 注入 rc_ota_suspend），
 * rcTask 自拆自删（跨任务删对象=use-after-free，互审 P0-4）；WiFi ensure 经
 * wifiPrioKick 在 LVGL 上下文踢（wifiPrioKick 的 LVGL 契约）。
 * sim：本 .cpp/.cpp 不入 sim 编译，stub 在 sim/radio_stub.cpp。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

/* LVGL 上下文（main setup 尾）：按 NVS disp/rc 恢复 desired + 建 timer/task（幂等） */
void rc_ui_init(void);

/* LVGL 上下文（设置页切换）：写 NVS + desired + 建/删 timer + 建/收 task。 */
void rc_apply_enabled(bool en);

/* 设置开且未被 OTA suspend（netSvc 接管条件 main.cpp:1345 用它，不用裸 NVS 位；
 * timer 自门控与执行器槽清理判据同源）。任意任务可读。 */
bool rc_desired(void);

/* 窗口期抑制（AirPush 窗口 v1.3 M1，docs/AirPlay会话式按需开启方案.md §2/§3.3）：
 * true=任务下一拍协作自拆（收 8.2K）且 execTick 不 re-arm；false=恢复（execTick
 * 按 desired 正常 re-arm）。不落 NVS——窗口语义易失。 */
void rcSuppress(bool on);

/* 监听中（OTA rcIdle 收敛判据经 rc_ota_idle 间接；诊断/测试用）。任意任务可读。 */
bool rc_server_running(void);

/* OTA 暂挂（任意上下文安全：netSvc 经 ota_set_rc_suspend_fn 注入调用）——只置 off 旗，
 * 不删任何对象（rcTask 自循环发现后停监听+自删）；rc 关闭态幂等。 */
void rc_ota_suspend(void);

/* OTA 收敛判据（任意上下文）：rc 未在监听（rc 本来就关=恒 true）。 */
bool rc_ota_idle(void);

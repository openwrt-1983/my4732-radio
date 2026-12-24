/**
 * @file VolumeMap.h
 * @brief 音量真源（分源独立控制；NVS "volmap" namespace + 1.5s 防抖落盘）
 *
 * 架构（docs/音量分源独立控制方案.md；原全局单值设计见 docs/设置菜单扩展与全局音量方案.md
 * §3.7 与 docs/网收响度对齐方案.md，API 已按分源模式演进）：
 *   - 模式 vmode（NVS）：0=统一（收音机/网收共用 gvol 真源，网收另经响度 trim 下修），
 *     1=独立（收音机槽 volr / 网收槽 voln 各自记忆，TV 式分源）；缺键=统一（老存档零迁移）。
 *   - init：main setup 最先调（先于 radio_init/netradio_init）；装载新键+sanitize+半写
 *     一致性修复（reconcile 自愈，方案 §3.1）；
 *   - 槽位读写：固件侧一律用 volmap_get_radio/net（读）与 volmap_notify_radio/net（任务侧
 *     写回）；统一模式下槽 API 退化为 gvol（行为与旧单值 API 逐比特一致）。
 *     旧单值 API volmap_get/set/notify 已删除——漏改调用点=编译错误（防 net 侧误写 radio 槽）。
 *   - 落盘：值变化才置脏 + 1.5s 防抖软定时器一次写入（防旋转写放大）；flushLocked 键序
 *     volr→voln→vsplit→vmode（mode 最后，中断半写安全，方案 §3.1）；volmap_flush() 供
 *     离页钩子/休眠屏障强制落盘。
 *   - 首拆播种（方案 §3.3，互审 P0-1）：vsplit==0 且切独立时 volr=gvol、
 *     voln=volmap_split_seed_net(gvol,trim)（等效响度折算，切换经库内 gain_ramp 平滑防暴音）。
 * 跨任务（radio 任务/netradio 任务/main/LVGL）并发由内部互斥量串行化。
 * PC 模拟：VolumeMap.cpp 不参与 sim 编译，stub 在 sim/radio_stub.cpp 提供同签名实现
 * （共享 g_volGlobal，可演示跨页同步）。
 */
#pragma once
#include <stdint.h>

/* 初始化（幂等）：载入/迁移真源，建互斥量与防抖定时器 */
void volmap_init(void);

/* ===== 模式（方案 §3.3）===== */
uint8_t volmap_mode(void);          /* 0=统一 1=独立（持锁读，UI 语境） */
void    volmap_set_mode(uint8_t m); /* 切模式：幂等（m==现值直接返回）；首拆折算播种+置脏+重臂 */

/* ===== 槽位读（统一=gvol；独立=各自槽；取锁超时兜底返回对应槽缓存，互审 P3-2）===== */
uint8_t volmap_get_radio(void);
uint8_t volmap_get_net(void);

/* ===== 槽位写回（任务侧；统一=写 gvol，独立=写对应槽）===== */
void volmap_notify_radio(uint8_t v);
void volmap_notify_net(uint8_t v);

/* 立即落盘脏值（无脏值时空操作）；离页/休眠屏障调用 */
void volmap_flush(void);

/* ===== 网收响度对齐 trim（docs/网收响度对齐方案.md §4.2 演进，docs/音量分源独立控制方案.md §3.2）=====
 * raw 读取口=存储原值（弹窗编辑口径，两模式同值）；eff 读取口=音频路径有效值
 * （独立模式恒 0=trim 旁路，统一模式=raw）。读口无锁：音频任务每 tick（网收音量曲线
 * 求值 + VU 补偿）调用，照抄取锁读会引入每 1ms 一次的阻塞面——volatile int8 单字节读
 * 天然原子，直读。写口（设置页响度弹窗）持锁；落盘走 1.5s 防抖定时器与 volmap_flush()。 */
int8_t volmap_net_trim(void);          /* raw 存储值（dB，[-30,0]；init 前返回出厂缺省） */
float  volmap_net_trim_eff_db(void);   /* 有效 trim（曲线/VU 补偿读取口；不得取锁） */
void   volmap_set_net_trim(int8_t db); /* 弹窗写入：持锁钳位→更新缓存→置脏→重臂防抖定时器 */

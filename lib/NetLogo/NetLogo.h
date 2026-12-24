/**
 * @file NetLogo.h
 * @brief 网络收音机台标图取图模块（docs/网络收音机台标图方案.md v1.2 P1：QTFM 设备直取）
 *
 * 职责：为播放页台标块提供台标瓦片（64×66，v2.21.3）。QTFM 台按 cid 直取
 * （rapi.qingting.fm 元数据 → pic.qtfm.cn 图床，全 http 明文）；PSRAM LRU 缓存；
 * TJpgDec（LVGL vendor，LV_USE_TJPGD=1）scale=0 流式解码、outfunc 内即时降采样。
 *
 * 生命周期（方案 §4，全部由 netRadioTask 收口，UI 层只读）：
 *   netlogo_init()      —— NCMD_PAGE_ENTER（bg 接管幂等；失效标记的 LRU 在此延后释放）
 *   netlogo_shutdown()  —— NCMD_STOP（snapPlay(NP_IDLE) 前）/ PAGE_LEAVE 非 bg 分支（断网前）
 * 红线：明文 http 零 TLS；单飞行；prio≤1/core0；水位门独立于 NET_AUDIO_MIN_*；
 * 任何失败回落首字块（UI 永远有合法显示），传输类异常触发会话级 kill switch。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define NETLOGO_TILE_W 64
#define NETLOGO_TILE_H 66 /* v2.21.3：与 NetLogoLogic NL_TILE_* 同步（盒滤波映射目标尺寸） */

#define NETLOGO_KEY_NONE 0u /* 0=无台标（本地/订阅台 P2 前恒回落首字块） */

/* 会话（重）进入：失效标记的 LRU 在此释放重建；bg 接管（任务在跑）时幂等保留 */
void netlogo_init(void);

/* 会话终结：置失效旗（UI 下一 tick 藏图）+ 停任务（join ≤2s）；LRU 保留到下次 init。
 * 仅 netRadioTask 调用（NCMD_STOP / PAGE_LEAVE 非 bg），禁在 LVGL/UI 上下文调。 */
void netlogo_shutdown(void);

/* 表达"想要 key 的台标"（幂等：在途/已就绪/负缓存内不重发；调用方自控 600ms 稳定窗） */
void netlogo_request(uint32_t key);

/* 2.23.89 排查开关（NVS netlogo/en，默认开）：关=request 直拒=台标全链停用。
 * 真机三崩二分用：关台标跑一天不崩=真凶在 netlogo 链；仍崩=在别处。 */
bool netlogo_enabled(void);
void netlogo_set_enabled(bool en);

/* key 的瓦片是否就绪（失效旗置位后恒 false，UI 据此藏图） */
bool netlogo_ready(uint32_t key);

/* 就绪瓦片直通指针（NETLOGO_TILE_* RGB565，LVGL 原生序，与 FFT canvas 同序）；未就绪 NULL。
 * 指针由 LRU 持有（会话内稳定）；显示期间该槽受 MRU 保护不被改写。 */
const uint16_t *netlogo_tile(uint32_t key);

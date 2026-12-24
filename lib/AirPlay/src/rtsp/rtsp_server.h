#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Start the AirPlay RTSP server on port 7000
 * Handles initial connection requests from iOS devices
 */
esp_err_t rtsp_server_start(void);

/**
 * Stop the RTSP server
 */
void rtsp_server_stop(void);
/* §7.19 验收基建：listener 存活证据（心跳时间戳 + running/socket 位） */
uint32_t rtsp_server_heartbeat_ms(void);
bool rtsp_server_listening(void);
/* §7.24 P0-1：在途 client 任务数（槽 task!=NULL）——协议切换的退净判据 */
uint8_t rtsp_server_client_count(void);

/**
 * Set volume from AirPlay (in dB, range -144 to 0)
 * @param volume_db Volume in dB (0 = max, -144 = mute)
 */
void airplay_set_volume(float volume_db);

/**
 * Get current volume as Q15 scale factor for audio processing
 * @return Q15 fixed-point multiplier (0 = mute, 32768 = unity)
 */
int32_t airplay_get_volume_q15(void);

/**
 * Request resume during the AirPlay v1 grace period.
 * Called from the play/pause button when the source is still AirPlay
 * but the RTSP connection has been torn down (paused). Sends a DACP
 * playpause to the phone so it reconnects.
 */
void rtsp_server_request_resume(void);

/* ===== 会话准入水位门（音频推送终极形态方案 §7.1；本项目适配层新增） =====
 * CastSvc 在 start 前注入；accept 成功后、client 任务创建前调用——返回 false=
 * 拒绝本次连接（内部堆/最大块/PSRAM 三门不过，135 栈溢出+111 贴线教训的预判化），
 * iOS 端表现为「无法连接」，设备侧不建任务不分配。NULL=不设门（直通）。 */
void rtsp_server_set_admit(bool (*fn)(void));

/* 断开当前 RTSP 客户端（本项目适配层新增，§7.3 抢占 DL 方向专用）：
 * 对两个 client 槽置 should_stop+shutdown——走既有 cleanup 路径完整释放会话
 * （audio_recv/ctrl/rtsp client 任务+套接字）。abortSession 只停输出面不收
 * 这些内存（互审 P1-1），真释放必须断连接。无连接时 no-op。 */
void rtsp_server_drop_clients(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

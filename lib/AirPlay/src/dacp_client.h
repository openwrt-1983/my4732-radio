#pragma once

#include <stdint.h>
#include <stdbool.h>

/**
 * DACP (Digital Audio Control Protocol) client.
 *
 * Sends commands back to the AirPlay source device (iPhone/Mac) so its
 * UI reflects changes made via hardware buttons on the receiver.
 *
 * Only works with AirPlay 1 connections — modern iOS AirPlay 2 does not
 * send DACP-ID/Active-Remote headers and uses the Media Remote Protocol
 * (MRP) instead, which we do not implement.  When DACP headers are
 * present we discover the client's DACP port via mDNS (_dacp._tcp) and
 * authenticate our HTTP requests with the Active-Remote token.
 *
 * Commands are HTTP GET requests to the client:
 *   GET /ctrl-int/1/playpause
 *   GET /ctrl-int/1/nextitem
 *   GET /ctrl-int/1/previtem
 *   GET /ctrl-int/1/volumeup
 *   GET /ctrl-int/1/volumedown
 *   GET /ctrl-int/1/setproperty?dmcp.volume=<0-100>
 */

/**
 * Initialize the DACP client (lazy since 2026-11-06: actual object creation
 * happens on first session via dacp_ensure_started; kept for API compat).
 */
void dacp_init(void);
/* 全停归还；返回是否完整回收（worker 未退出时队列/互斥量保留，宁漏不崩——
 * 2026-11-06 互审 P1-4） */
bool dacp_deinit(void);

/**
 * Store the DACP session identifiers from the RTSP handshake.
 * Called when DACP-ID and Active-Remote headers are parsed.
 *
 * @param dacp_id       Client's DACP-ID (hex string, e.g. "A1B2C3D4E5F6")
 * @param active_remote Client's Active-Remote token
 * @param client_ip     Client's IPv4 address (network byte order)
 */
void dacp_set_session(const char *dacp_id, const char *active_remote,
                      uint32_t client_ip);

/**
 * §7.25 fallback: iOS 26 AirPlay 2 不发送 DACP-ID/Active-Remote。
 * 记录 RTSP 对端 IP，按 IP 匹配 _dacp._tcp 服务并尝试无令牌反控。
 * 已有完整 DACP 会话时忽略。
 */
void dacp_set_client_ip(uint32_t client_ip);

/* 测试专用：跳过 mDNS，直接指定 DACP 端口（自动化验证命令链） */
void dacp_debug_set_port(uint16_t port);

/* §7.25：反控是否就绪（会话有效且端口已发现）——UI 据此提示「手机不支持遥控」 */
bool dacp_control_ready(void);

/**
 * Clear the DACP session (on client disconnect).
 */
void dacp_clear_session(void);

/**
 * Send play/pause toggle command to the AirPlay client.
 */
void dacp_send_playpause(void);

/**
 * Send next track command to the AirPlay client.
 */
void dacp_send_next(void);

/**
 * Send previous track command to the AirPlay client.
 */
void dacp_send_prev(void);

/**
 * Send volume up step command to the AirPlay client.
 */
void dacp_send_volume_up(void);

/**
 * Send volume down step command to the AirPlay client.
 */
void dacp_send_volume_down(void);

/**
 * Send absolute volume change to the AirPlay client.
 * @param volume_percent Volume 0-100 (DACP linear scale)
 */
void dacp_send_volume(float volume_percent);

/**
 * Check whether a DACP session is currently active.
 * @return true if DACP-ID and Active-Remote are set
 */
bool dacp_is_active(void);

/**
 * Probe mDNS to check if the client's DACP service is still advertised.
 * Used in AirPlay v1 mode to differentiate pause from genuine disconnect.
 * @return true if the _dacp._tcp service matching the current session is found
 */
bool dacp_probe_service(void);

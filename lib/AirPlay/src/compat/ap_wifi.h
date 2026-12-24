/**
 * @file wifi.h
 * @brief 上游 wifi.h 桩（lib/AirPlay 专用）：STA MAC 串 + 连接态直读 ESP-IDF
 *
 * 本机 WiFi 管理在 WifiCreds/portal 体系；桩只提供协议层需要的两个只读口。
 * 连接态走 esp_netif（不引 Arduino WiFi.h，保持纯 C）。
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void wifi_get_mac_str(char *mac_str, size_t len);
bool wifi_is_connected(void);

#ifdef __cplusplus
}
#endif

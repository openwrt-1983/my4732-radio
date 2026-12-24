#pragma once
#include <esp_err.h>

/**
 * Initialize mDNS and advertise AirPlay 2 services
 *
 * This publishes:
 * - _airplay._tcp service (AirPlay 2)
 * - _raop._tcp service (Remote Audio Output Protocol)
 *
 * With all required TXT records for iOS to recognize the device
 *
 * @return ESP_OK，或 mdns_init/service_add 失败码（2026-11-05 事务化：失败由
 *         AirPlay::start 上抛为 stage="mdns" 并触发 partial-start 清理；本函数
 *         内部不再 ESP_ERROR_CHECK（NO_MEM 直接 abort）且 service_add 先判重）
 */
esp_err_t mdns_airplay_init(void);

/**
 * @file wifi_compat.c
 * @brief wifi.h 桩实现：STA MAC 串（mdns_airplay 设备 ID 用）+ esp_netif 连接态
 */
#include "ap_wifi.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include <stdio.h>

void wifi_get_mac_str(char *mac_str, size_t len)
{
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(mac_str, len, "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

bool wifi_is_connected(void)
{
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!sta) return false;
    return esp_netif_is_netif_up(sta);
}

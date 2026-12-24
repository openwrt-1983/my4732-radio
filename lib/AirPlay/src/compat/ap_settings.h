/**
 * @file settings.h
 * @brief 上游 settings.h 桩（lib/AirPlay 专用）：设备名/音量/WiFi 凭据的最小实现
 *
 * 上游 settings.c 依赖其 NVS schema+DAC 链；桩保留协议层引用的 API 签名，
 * 实现收敛为：设备名/WiFi 凭据由门面注入（来源=本机 NVS airplay/* 与 WifiCreds）、
 * 音量内存态+ESP-IDF nvs 持久化、EQ/biamp/sub 系列恒 NOT_SUPPORTED。
 * API 签名与上游 settings.h 一致（rtsp_handlers/mdns_airplay 零改动）。
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define SETTINGS_EQ_BANDS 15
#define SETTINGS_NAME_MAX 64

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t settings_init(void);
esp_err_t settings_get_volume(float *volume_db);
esp_err_t settings_set_volume(float volume_db);
esp_err_t settings_persist_volume(void);
esp_err_t settings_get_wifi_ssid(char *ssid, size_t len);
esp_err_t settings_get_wifi_password(char *password, size_t len);
esp_err_t settings_set_wifi_credentials(const char *ssid, const char *password);
bool settings_has_wifi_credentials(void);
esp_err_t settings_get_device_name(char *name, size_t len);
esp_err_t settings_set_device_name(const char *name);
void settings_device_name_to_hostname(const char *name, char *out, size_t out_len);
esp_err_t settings_get_eq_gains(float gains_db[SETTINGS_EQ_BANDS]);
esp_err_t settings_set_eq_gains(const float gains_db[SETTINGS_EQ_BANDS]);

/* biamp/sub/bt/led/channel 系列（rtsp_handlers 引用面）：恒不支持 */
esp_err_t settings_set_biamp_crossover(float hz);
esp_err_t settings_set_biamp_eq(const float gains_db[SETTINGS_EQ_BANDS]);
esp_err_t settings_set_biamp_swap(bool swap);
esp_err_t settings_set_dual_mode(bool dual);
esp_err_t settings_set_sub_crossover(float hz);
esp_err_t settings_set_sub_eq(const float gains_db[SETTINGS_EQ_BANDS]);
esp_err_t settings_set_sub_offset(float offset_db);

/* 门面注入口（AirPlay.cpp 启动前调；来源=本机 NVS/WifiCreds） */
void ap_compat_set_device_info(const char *name, const char *ssid, const char *pass);

#ifdef __cplusplus
}
#endif

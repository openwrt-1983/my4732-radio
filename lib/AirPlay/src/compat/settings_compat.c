/**
 * @file settings_compat.c
 * @brief settings.h 桩实现（docs/AirPlay接收方案.md §6.1 compat/）
 *
 * 设备名默认 "MyRadio"（NVS airplay/name 门面注入覆盖）；音量内存态+nvs 持久化
 * （namespace "airplay"，键 vol，dB 浮点）；WiFi 凭据门面注入（本机 WifiCreds 桥）。
 */
#include "ap_settings.h"
#include "ap_dac.h"
#include "esp_log.h"
#include "nvs.h"
#include <string.h>
#include <stdio.h>
#include "esp_mac.h"

static const char *TAG = "ap_settings";

static char s_name[SETTINGS_NAME_MAX] = "MyRadio";
static char s_ssid[33] = "";
static char s_pass[65] = "";
static float s_volume_db = -20.0f;
static bool s_volLoaded = false;

void ap_compat_set_device_info(const char *name, const char *ssid, const char *pass)
{
    if (name && name[0]) {
        strncpy(s_name, name, sizeof(s_name) - 1);
        s_name[sizeof(s_name) - 1] = '\0';
        /* P2-7（§7.7.1）：最终生效名日志（settings_init 的 init 行打的是 NVS/默认
         * 名非最终名；mDNS 注册前的最后锚点，真机核对广播名用） */
        ESP_LOGI(TAG, "device name -> '%s'", s_name);
    }
    if (ssid) {
        strncpy(s_ssid, ssid, sizeof(s_ssid) - 1);
        s_ssid[sizeof(s_ssid) - 1] = '\0';
    }
    if (pass) {
        strncpy(s_pass, pass, sizeof(s_pass) - 1);
        s_pass[sizeof(s_pass) - 1] = '\0';
    }
}

esp_err_t settings_init(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open("airplay", NVS_READONLY, &h);
    if (err == ESP_OK) {
        size_t len = sizeof(s_name);
        if (nvs_get_str(h, "name", s_name, &len) != ESP_OK)
            strcpy(s_name, "MyRadio");
        int32_t mb = 0;
        if (nvs_get_i32(h, "vol_mb", &mb) == ESP_OK) {
            s_volume_db = mb / 100.0f;
            s_volLoaded = true;
        }
        nvs_close(h);
    }
    ESP_LOGI(TAG, "init name='%s' vol=%.1fdB", s_name, s_volume_db);
    return ESP_OK;
}

esp_err_t settings_get_volume(float *volume_db)
{
    if (!volume_db) return ESP_ERR_INVALID_ARG;
    *volume_db = s_volume_db;
    return ESP_OK;
}

esp_err_t settings_set_volume(float volume_db)
{
    s_volume_db = volume_db;
    return ESP_OK;
}

esp_err_t settings_persist_volume(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open("airplay", NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_i32(h, "vol_mb", (int32_t)(s_volume_db * 100));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t settings_get_wifi_ssid(char *ssid, size_t len)
{
    if (!ssid || len < 1) return ESP_ERR_INVALID_ARG;
    strncpy(ssid, s_ssid, len - 1);
    ssid[len - 1] = '\0';
    return s_ssid[0] ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t settings_get_wifi_password(char *password, size_t len)
{
    if (!password || len < 1) return ESP_ERR_INVALID_ARG;
    strncpy(password, s_pass, len - 1);
    password[len - 1] = '\0';
    return s_pass[0] ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t settings_set_wifi_credentials(const char *ssid, const char *password)
{
    /* 上游 web 门户专用；本机凭据管理在 WifiCreds/门户——不落地 */
    (void)ssid; (void)password;
    return ESP_ERR_NOT_SUPPORTED;
}

bool settings_has_wifi_credentials(void) { return s_ssid[0] != '\0'; }

esp_err_t settings_get_device_name(char *name, size_t len)
{
    if (!name || len < 1) return ESP_ERR_INVALID_ARG;
    strncpy(name, s_name, len - 1);
    name[len - 1] = '\0';
    return ESP_OK;
}

esp_err_t settings_set_device_name(const char *name)
{
    if (!name || !name[0]) return ESP_ERR_INVALID_ARG;
    strncpy(s_name, name, sizeof(s_name) - 1);
    s_name[sizeof(s_name) - 1] = '\0';
    nvs_handle_t h;
    esp_err_t err = nvs_open("airplay", NVS_READWRITE, &h);
    if (err == ESP_OK) {
        nvs_set_str(h, "name", s_name);
        nvs_commit(h);
        nvs_close(h);
    }
    return ESP_OK;
}

void settings_device_name_to_hostname(const char *name, char *out, size_t out_len)
{
    if (!out || out_len < 2) return;
    size_t j = 0;
    for (size_t i = 0; name && name[i] && j < out_len - 1; i++) {
        char c = name[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
            out[j++] = c;
        } else if (j > 0 && out[j - 1] != '-') {
            out[j++] = '-';
        }
    }
    while (j > 0 && out[j - 1] == '-') j--;
    if (j == 0) {
        uint8_t mac[6] = {0};
        esp_read_mac(mac, ESP_MAC_WIFI_STA);
        snprintf(out, out_len, "esp32-airplay-%02x%02x%02x", mac[3], mac[4], mac[5]);
        return;
    }
    out[j] = '\0';
}

esp_err_t settings_get_eq_gains(float gains_db[SETTINGS_EQ_BANDS])
{
    if (!gains_db) return ESP_ERR_INVALID_ARG;
    for (int i = 0; i < SETTINGS_EQ_BANDS; i++) gains_db[i] = 0.0f;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t settings_set_eq_gains(const float gains_db[SETTINGS_EQ_BANDS])
{
    (void)gains_db;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t settings_set_biamp_crossover(float hz) { (void)hz; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t settings_set_biamp_eq(const float gains_db[SETTINGS_EQ_BANDS]) { (void)gains_db; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t settings_set_biamp_swap(bool swap) { (void)swap; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t settings_set_dual_mode(bool dual) { (void)dual; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t settings_set_sub_crossover(float hz) { (void)hz; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t settings_set_sub_eq(const float gains_db[SETTINGS_EQ_BANDS]) { (void)gains_db; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t settings_set_sub_offset(float offset_db) { (void)offset_db; return ESP_ERR_NOT_SUPPORTED; }

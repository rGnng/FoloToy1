#include "svc_settings.h"
#include <string.h>
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_timer.h"
#include "esp_log.h"

static const char *TAG = "svc_cfg";
static const char *NVS_NS = "folo_cfg";
static int64_t s_last_activity_us = 0;

static folo_settings_t s_cfg = {
    .brightness = 75,
    .volume = 65,
    .wifi_enabled = 0,
    .ble_enabled = 1,
    .tts_enabled = 1,
    .sleep_timer_min = 30,
    .ble_peer_valid = 0,
    .ble_peer_addr = {0},
    .ble_peer_type = 0,
    .ble_peer_name = "",
    .wifi_ssid = "",
    .wifi_pass = "",
};

esp_err_t svc_settings_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        uint8_t v = 0;
        if (nvs_get_u8(h, "bright", &v) == ESP_OK && v >= 5 && v <= 100) s_cfg.brightness = v;
        if (nvs_get_u8(h, "vol", &v) == ESP_OK && v <= 100) s_cfg.volume = v;
        if (nvs_get_u8(h, "wifi_en", &v) == ESP_OK) s_cfg.wifi_enabled = v ? 1 : 0;
        if (nvs_get_u8(h, "ble_en", &v) == ESP_OK) s_cfg.ble_enabled = v ? 1 : 0;
        if (nvs_get_u8(h, "tts_en", &v) == ESP_OK) s_cfg.tts_enabled = v ? 1 : 0;
        if (nvs_get_u8(h, "slp_min", &v) == ESP_OK && v <= 120) s_cfg.sleep_timer_min = v;
        if (nvs_get_u8(h, "bp_vld", &v) == ESP_OK) s_cfg.ble_peer_valid = v ? 1 : 0;
        if (nvs_get_u8(h, "bp_typ", &v) == ESP_OK) s_cfg.ble_peer_type = v;

        size_t len = sizeof(s_cfg.ble_peer_addr);
        if (nvs_get_blob(h, "bp_addr", s_cfg.ble_peer_addr, &len) != ESP_OK || len != 6) {
            s_cfg.ble_peer_valid = 0;
        }
        len = sizeof(s_cfg.ble_peer_name);
        if (nvs_get_str(h, "bp_name", s_cfg.ble_peer_name, &len) != ESP_OK) s_cfg.ble_peer_name[0] = '\0';

        len = sizeof(s_cfg.wifi_ssid);
        if (nvs_get_str(h, "ssid", s_cfg.wifi_ssid, &len) != ESP_OK) s_cfg.wifi_ssid[0] = '\0';
        len = sizeof(s_cfg.wifi_pass);
        if (nvs_get_str(h, "pass", s_cfg.wifi_pass, &len) != ESP_OK) s_cfg.wifi_pass[0] = '\0';
        nvs_close(h);
    }

    s_last_activity_us = esp_timer_get_time();
    ESP_LOGI(TAG, "Loaded settings: bright=%u%% vol=%u%% wifi=%u ble=%u sleep=%um saved_rem='%s'",
             s_cfg.brightness, s_cfg.volume, s_cfg.wifi_enabled, s_cfg.ble_enabled,
             s_cfg.sleep_timer_min, s_cfg.ble_peer_valid ? s_cfg.ble_peer_name : "");
    return ESP_OK;
}

const folo_settings_t *svc_settings_get(void)
{
    return &s_cfg;
}

folo_settings_t *svc_settings_mut(void)
{
    return &s_cfg;
}

esp_err_t svc_settings_save(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;

    nvs_set_u8(h, "bright", s_cfg.brightness);
    nvs_set_u8(h, "vol", s_cfg.volume);
    nvs_set_u8(h, "wifi_en", s_cfg.wifi_enabled);
    nvs_set_u8(h, "ble_en", s_cfg.ble_enabled);
    nvs_set_u8(h, "tts_en", s_cfg.tts_enabled);
    nvs_set_u8(h, "slp_min", s_cfg.sleep_timer_min);
    nvs_set_u8(h, "bp_vld", s_cfg.ble_peer_valid);
    nvs_set_u8(h, "bp_typ", s_cfg.ble_peer_type);
    nvs_set_blob(h, "bp_addr", s_cfg.ble_peer_addr, 6);
    nvs_set_str(h, "bp_name", s_cfg.ble_peer_name);
    nvs_set_str(h, "ssid", s_cfg.wifi_ssid);
    nvs_set_str(h, "pass", s_cfg.wifi_pass);

    err = nvs_commit(h);
    nvs_close(h);
    return err;
}

void svc_sleep_timer_kick(void)
{
    s_last_activity_us = esp_timer_get_time();
}

bool svc_sleep_timer_expired(void)
{
    uint8_t mins = s_cfg.sleep_timer_min;
    if (mins == 0) return false;
    int64_t now = esp_timer_get_time();
    if (s_last_activity_us == 0) {
        s_last_activity_us = now;
        return false;
    }
    int64_t limit_us = (int64_t)mins * 60LL * 1000000LL;
    return (now - s_last_activity_us) >= limit_us;
}

uint32_t svc_sleep_timer_remaining_sec(void)
{
    uint8_t mins = s_cfg.sleep_timer_min;
    if (mins == 0) return 0;
    int64_t elapsed_us = esp_timer_get_time() - s_last_activity_us;
    int64_t limit_us = (int64_t)mins * 60LL * 1000000LL;
    if (elapsed_us >= limit_us) return 0;
    return (uint32_t)((limit_us - elapsed_us) / 1000000LL);
}

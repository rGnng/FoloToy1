#include "svc_wifi.h"
#include "svc_http.h"
#include "svc_settings.h"
#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "svc_wifi";

static folo_wifi_status_t s_st = {0};
static SemaphoreHandle_t s_lock = NULL;
static esp_netif_t *s_netif = NULL;
static bool s_wifi_inited = false;
static int s_retry_cnt = 0;
static svc_wifi_change_cb_t s_on_change = NULL;

static void notify_change(void)
{
    if (s_on_change) s_on_change();
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_STA_START: {
            const folo_settings_t *cfg = svc_settings_get();
            if (cfg->wifi_ssid[0] != '\0') {
                xSemaphoreTake(s_lock, portMAX_DELAY);
                s_st.connecting = true;
                strncpy(s_st.ssid, cfg->wifi_ssid, sizeof(s_st.ssid) - 1);
                xSemaphoreGive(s_lock);
                s_retry_cnt = 0;
                esp_wifi_connect();
            }
            notify_change();
            break;
        }
        case WIFI_EVENT_STA_DISCONNECTED: {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_st.connected = false;
            s_st.ip[0] = '\0';
            s_st.rssi = 0;
            bool should_retry = s_st.enabled && (svc_settings_get()->wifi_ssid[0] != '\0') && (s_retry_cnt < 4);
            if (should_retry) {
                s_retry_cnt++;
                s_st.connecting = true;
            } else {
                s_st.connecting = false;
            }
            xSemaphoreGive(s_lock);
            svc_http_stop();
            if (should_retry) {
                esp_wifi_connect();
            }
            notify_change();
            break;
        }
        default:
            break;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        wifi_ap_record_t ap = {0};
        esp_wifi_sta_get_ap_info(&ap);

        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_st.connected = true;
        s_st.connecting = false;
        s_st.rssi = ap.rssi;
        snprintf(s_st.ip, sizeof(s_st.ip), IPSTR, IP2STR(&ev->ip_info.ip));
        strncpy(s_st.ssid, (const char *)ap.ssid, sizeof(s_st.ssid) - 1);
        xSemaphoreGive(s_lock);
        s_retry_cnt = 0;
        ESP_LOGI(TAG, "Connected to '%s', IP=%s, RSSI=%d", s_st.ssid, s_st.ip, s_st.rssi);
        svc_http_start();
        notify_change();
    }
}

esp_err_t svc_wifi_init(svc_wifi_change_cb_t on_change)
{
    s_on_change = on_change;
    s_lock = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    s_netif = esp_netif_create_default_wifi_sta();
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));

    if (svc_settings_get()->wifi_enabled) {
        return svc_wifi_set_enabled(true);
    }
    return ESP_OK;
}

static esp_err_t ensure_wifi_driver(void)
{
    if (s_wifi_inited) return ESP_OK;
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_init failed: %s", esp_err_to_name(err));
        return err;
    }
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_MIN_MODEM));
    s_wifi_inited = true;
    return ESP_OK;
}

esp_err_t svc_wifi_set_enabled(bool enable)
{
    if (enable) {
        esp_err_t err = ensure_wifi_driver();
        if (err != ESP_OK) return err;

        const folo_settings_t *scfg = svc_settings_get();
        if (scfg->wifi_ssid[0] != '\0') {
            wifi_config_t wcfg = {0};
            strncpy((char *)wcfg.sta.ssid, scfg->wifi_ssid, sizeof(wcfg.sta.ssid) - 1);
            strncpy((char *)wcfg.sta.password, scfg->wifi_pass, sizeof(wcfg.sta.password) - 1);
            wcfg.sta.threshold.authmode = (scfg->wifi_pass[0] == '\0') ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA_WPA2_PSK;
            esp_wifi_set_config(WIFI_IF_STA, &wcfg);
        }

        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_st.enabled = true;
        xSemaphoreGive(s_lock);

        err = esp_wifi_start();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_wifi_start failed: %s", esp_err_to_name(err));
            return err;
        }
        ESP_LOGI(TAG, "Wi-Fi enabled");
    } else {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_st.enabled = false;
        s_st.connected = false;
        s_st.connecting = false;
        s_st.ip[0] = '\0';
        s_st.rssi = 0;
        xSemaphoreGive(s_lock);

        if (s_wifi_inited) {
            svc_http_stop();
            esp_wifi_disconnect();
            esp_wifi_stop();
            esp_wifi_deinit();
            s_wifi_inited = false;
        }
        ESP_LOGI(TAG, "Wi-Fi disabled (SRAM reclaimed)");
    }

    svc_settings_mut()->wifi_enabled = enable ? 1 : 0;
    svc_settings_save();
    notify_change();
    return ESP_OK;
}

esp_err_t svc_wifi_connect(const char *ssid, const char *pass)
{
    if (!ssid || ssid[0] == '\0') return ESP_ERR_INVALID_ARG;
    folo_settings_t *scfg = svc_settings_mut();
    strncpy(scfg->wifi_ssid, ssid, sizeof(scfg->wifi_ssid) - 1);
    scfg->wifi_ssid[sizeof(scfg->wifi_ssid) - 1] = '\0';
    strncpy(scfg->wifi_pass, pass ? pass : "", sizeof(scfg->wifi_pass) - 1);
    scfg->wifi_pass[sizeof(scfg->wifi_pass) - 1] = '\0';
    scfg->wifi_enabled = 1;
    svc_settings_save();

    if (!s_wifi_inited || !s_st.enabled) {
        return svc_wifi_set_enabled(true);
    }

    wifi_config_t wcfg = {0};
    strncpy((char *)wcfg.sta.ssid, scfg->wifi_ssid, sizeof(wcfg.sta.ssid) - 1);
    strncpy((char *)wcfg.sta.password, scfg->wifi_pass, sizeof(wcfg.sta.password) - 1);
    wcfg.sta.threshold.authmode = (scfg->wifi_pass[0] == '\0') ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
    esp_wifi_disconnect();
    esp_wifi_set_config(WIFI_IF_STA, &wcfg);
    s_retry_cnt = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.connecting = true;
    strncpy(s_st.ssid, scfg->wifi_ssid, sizeof(s_st.ssid) - 1);
    xSemaphoreGive(s_lock);
    notify_change();
    return esp_wifi_connect();
}

void svc_wifi_get_status(folo_wifi_status_t *out)
{
    if (!out) return;
    if (!s_lock) {
        memset(out, 0, sizeof(*out));
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_st.connected) {
        wifi_ap_record_t ap = {0};
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            s_st.rssi = ap.rssi;
        }
    }
    *out = s_st;
    xSemaphoreGive(s_lock);
}

bool svc_wifi_is_connected(void)
{
    return s_st.connected;
}

bool svc_wifi_suspend_for_app(void)
{
    if (!s_lock) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool was_enabled = s_st.enabled;
    if (was_enabled) {
        s_st.enabled = false;
        s_st.connected = false;
        s_st.connecting = false;
        s_st.ip[0] = '\0';
        s_st.rssi = 0;
    }
    xSemaphoreGive(s_lock);

    if (!was_enabled) return false;

    if (svc_http_is_running()) {
        vTaskDelay(pdMS_TO_TICKS(40)); // Allow any in-flight HTTP response (e.g. /api/run) to flush
        svc_http_stop();
    }
    if (s_wifi_inited) {
        esp_wifi_disconnect();
        esp_wifi_stop();
        esp_wifi_deinit();
        s_wifi_inited = false;
    }
    ESP_LOGI(TAG, "Wi-Fi suspended for offline ELF (free=%u B, max_blk=%u B)",
             (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL));
    notify_change();
    return true;
}

void svc_wifi_resume_from_app(void)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool already_on = s_st.enabled;
    xSemaphoreGive(s_lock);
    if (already_on) return;

    esp_err_t err = ensure_wifi_driver();
    if (err != ESP_OK) return;

    const folo_settings_t *scfg = svc_settings_get();
    if (scfg->wifi_ssid[0] != '\0') {
        wifi_config_t wcfg = {0};
        strncpy((char *)wcfg.sta.ssid, scfg->wifi_ssid, sizeof(wcfg.sta.ssid) - 1);
        strncpy((char *)wcfg.sta.password, scfg->wifi_pass, sizeof(wcfg.sta.password) - 1);
        wcfg.sta.threshold.authmode = (scfg->wifi_pass[0] == '\0') ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA_WPA2_PSK;
        esp_wifi_set_config(WIFI_IF_STA, &wcfg);
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.enabled = true;
    xSemaphoreGive(s_lock);

    err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi resume start failed: %s", esp_err_to_name(err));
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_st.enabled = false;
        xSemaphoreGive(s_lock);
        return;
    }
    ESP_LOGI(TAG, "Wi-Fi resumed after ELF exit");
    notify_change();
}

void svc_wifi_stop_for_sleep(void)
{
    svc_http_stop();
    if (s_wifi_inited) {
        esp_wifi_disconnect();
        esp_wifi_stop();
    }
}

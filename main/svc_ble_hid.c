#include "svc_ble_hid.h"
#include "svc_settings.h"
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "esp_bt.h"
#include "esp_log.h"
#include "esp_hidh.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_hs_adv.h"
#include "host/ble_store.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"

static const char *TAG = "svc_ble_host";

#define BLE_HID_SVC_UUID16      0x1812
#define BLE_SCAN_DURATION_MS    6000

typedef struct {
    uint8_t bda[6];
    uint8_t addr_type;
    char name[32];
} connect_req_t;

static SemaphoreHandle_t s_lock = NULL;
static svc_ble_change_cb_t s_on_change = NULL;
static svc_ble_action_cb_t s_on_action = NULL;
static esp_hidh_dev_t *s_dev = NULL;
static volatile bool s_conn_task_active = false;

typedef enum {
    REM_PROFILE_GENERIC = 0,
    REM_PROFILE_HIBY_RM01 = 1,
} ble_remote_profile_t;

static folo_ble_status_t s_st = {
    .remote_battery = -1,
};
static ble_remote_profile_t s_profile = REM_PROFILE_GENERIC;
static volatile bool s_stack_ready = false;
static volatile bool s_bg_reconnect = false;
static uint8_t s_prev_kbd_key = 0;
static uint16_t s_prev_cc_val = 0;

static void start_bg_reconnect_scan(void);

static bool is_hiby_remote_name(const char *name)
{
    if (!name || !name[0]) return false;
    // Match "HiBy Digital RM01" or any "HiBy" variant (case-insensitive)
    for (const char *p = name; *p; p++) {
        if ((p[0] == 'H' || p[0] == 'h') &&
            (p[1] == 'I' || p[1] == 'i') &&
            (p[2] == 'B' || p[2] == 'b') &&
            (p[3] == 'Y' || p[3] == 'y')) {
            return true;
        }
    }
    return false;
}

void ble_store_config_init(void);

static void notify_change(void)
{
    if (s_on_change) s_on_change();
}

static void emit_action(folo_remote_action_t act, const char *label)
{
    if (s_lock) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        snprintf(s_st.last_key, sizeof(s_st.last_key), "%s", label ? label : "");
        xSemaphoreGive(s_lock);
    }
    if (s_on_action && act != FOLO_REM_ACT_NONE) {
        s_on_action(act, label);
    } else {
        notify_change();
    }
}

static bool is_hid_appearance(uint16_t app)
{
    // Bluetooth SIG HID appearance range: 0x03C0..0x03CF (Generic HID, Keyboard, Mouse, Joystick, Gamepad, etc.)
    return (app >= 0x03C0 && app <= 0x03CF);
}

static void record_scanned_dev(const uint8_t bda[6], uint8_t addr_type, int8_t rssi,
                               uint16_t appearance, const char *name)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int idx = -1;
    for (int i = 0; i < s_st.scan_count; i++) {
        if (memcmp(s_st.devs[i].bda, bda, 6) == 0) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        if (s_st.scan_count < FOLO_BLE_MAX_SCAN_DEVS) {
            idx = s_st.scan_count++;
        } else {
            // Replace weakest RSSI if new device is stronger
            int worst = 0;
            for (int i = 1; i < FOLO_BLE_MAX_SCAN_DEVS; i++) {
                if (s_st.devs[i].rssi < s_st.devs[worst].rssi) worst = i;
            }
            if (rssi > s_st.devs[worst].rssi) idx = worst;
        }
    }
    if (idx >= 0) {
        memcpy(s_st.devs[idx].bda, bda, 6);
        s_st.devs[idx].addr_type = addr_type;
        s_st.devs[idx].rssi = rssi;
        if (appearance) s_st.devs[idx].appearance = appearance;
        if (name && name[0]) {
            strncpy(s_st.devs[idx].name, name, sizeof(s_st.devs[idx].name) - 1);
            s_st.devs[idx].name[sizeof(s_st.devs[idx].name) - 1] = '\0';
        } else if (s_st.devs[idx].name[0] == '\0') {
            snprintf(s_st.devs[idx].name, sizeof(s_st.devs[idx].name),
                     "HID-%02X%02X", bda[1], bda[0]);
        }
    }
    xSemaphoreGive(s_lock);
}

static void spawn_connect_task(const connect_req_t *req);

static int nimble_scan_gap_cb(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_DISC: {
        const struct ble_gap_disc_desc *d = &event->disc;
        const folo_settings_t *cfg = svc_settings_get();
        bool is_saved = (cfg->ble_peer_valid && memcmp(cfg->ble_peer_addr, d->addr.val, 6) == 0);

        // Background reconnect mode: match saved remote immediately (including Directed Adv with 0 payload!)
        if (s_bg_reconnect) {
            if (is_saved && !s_st.connected && !s_st.connecting) {
                s_bg_reconnect = false;
                ble_gap_disc_cancel();
                connect_req_t req = {0};
                memcpy(req.bda, d->addr.val, 6);
                req.addr_type = d->addr.type;
                strncpy(req.name, cfg->ble_peer_name, sizeof(req.name) - 1);
                ESP_LOGI(TAG, "Saved remote '%s' seen (rssi=%d), auto-reconnecting...", req.name, d->rssi);
                spawn_connect_task(&req);
            }
            return 0;
        }

        struct ble_hs_adv_fields fields = {0};
        if (d->length_data > 0 && ble_hs_adv_parse_fields(&fields, d->data, d->length_data) != 0) {
            if (!is_saved) return 0;
        }

        bool is_hid = false;
        for (int i = 0; i < fields.num_uuids16; i++) {
            if (ble_uuid_u16(&fields.uuids16[i].u) == BLE_HID_SVC_UUID16) {
                is_hid = true;
                break;
            }
        }
        uint16_t appearance = fields.appearance_is_present ? fields.appearance : 0;
        if (is_hid_appearance(appearance)) {
            is_hid = true;
        }
        if (!is_hid && !is_saved) {
            return 0;
        }

        char name[32] = {0};
        if (fields.name && fields.name_len > 0) {
            size_t n = fields.name_len < sizeof(name) - 1 ? fields.name_len : sizeof(name) - 1;
            memcpy(name, fields.name, n);
            name[n] = '\0';
        } else if (is_saved && cfg->ble_peer_name[0]) {
            strncpy(name, cfg->ble_peer_name, sizeof(name) - 1);
        }

        record_scanned_dev(d->addr.val, d->addr.type, d->rssi, appearance, name);
        ESP_LOGI(TAG, "Found BLE HID: '%s' (%02x:%02x:%02x:%02x:%02x:%02x) rssi=%d app=0x%04x",
                 name[0] ? name : "(unnamed)",
                 d->addr.val[5], d->addr.val[4], d->addr.val[3],
                 d->addr.val[2], d->addr.val[1], d->addr.val[0],
                 d->rssi, appearance);
        notify_change();
        return 0;
    }

    case BLE_GAP_EVENT_DISC_COMPLETE:
        xSemaphoreTake(s_lock, portMAX_DELAY);
        bool was_ui_scan = s_st.scanning;
        s_st.scanning = false;
        xSemaphoreGive(s_lock);
        s_bg_reconnect = false;
        if (was_ui_scan) {
            ESP_LOGI(TAG, "BLE HID scan complete: %d remote(s)", s_st.scan_count);
            notify_change();
            // Resume silent background reconnect for saved remote if not connected
            if (s_st.enabled && !s_st.connected && !s_st.connecting && svc_settings_get()->ble_peer_valid) {
                start_bg_reconnect_scan();
            }
        }
        return 0;

    default:
        return 0;
    }
}

static void start_bg_reconnect_scan(void)
{
    if (!s_stack_ready || !s_st.enabled || s_st.connected || s_st.connecting || s_st.scanning) return;
    if (!svc_settings_get()->ble_peer_valid) return;
    if (ble_gap_disc_active()) return;

    uint8_t own_addr_type = 0;
    if (ble_hs_id_infer_auto(0, &own_addr_type) != 0) return;

    // Low-duty continuous passive listener so waking the paired remote reconnects immediately
    struct ble_gap_disc_params params = {0};
    params.filter_duplicates = 0;
    params.passive = 1;
    params.itvl = 0x100;   // 160 ms interval
    params.window = 0x30;  // 30 ms window (~19% duty, low power & Wi-Fi friendly)

    s_bg_reconnect = true;
    int rc = ble_gap_disc(own_addr_type, BLE_HS_FOREVER, &params, nimble_scan_gap_cb, NULL);
    if (rc != 0) {
        s_bg_reconnect = false;
        ESP_LOGW(TAG, "bg reconnect scan failed rc=%d", rc);
    } else {
        ESP_LOGI(TAG, "Listening in background for saved remote '%s'...", svc_settings_get()->ble_peer_name);
    }
}

static void parse_keyboard_input(const uint8_t *data, size_t len)
{
    if (len < 1) return;
    uint8_t mod = (len >= 3) ? data[0] : 0;
    uint8_t key = 0;
    if (len >= 3) {
        for (size_t i = 2; i < len; i++) {
            if (data[i] != 0) { key = data[i]; break; }
        }
    } else {
        key = data[0];
    }

    if (key == 0 && mod == 0) {
        s_prev_kbd_key = 0;
        return;
    }
    uint8_t sig = key ? key : (uint8_t)(0xF0 | (mod & 0x0F));
    if (sig == s_prev_kbd_key) return;
    s_prev_kbd_key = sig;

    if (s_profile == REM_PROFILE_HIBY_RM01) {
        if (key == 0x65 || ((mod & 0x08) && (key == 0x0B || key == 0x28 || key == 0x29 || key == 0x00))) {
            emit_action(FOLO_REM_ACT_HOME, "HiBy: MENU");
            return;
        }
    }

    char label[28];
    switch (key) {
    case 0x52: // Up Arrow
    case 0x4B: // Page Up
        emit_action(FOLO_REM_ACT_UP, "KBD: UP");
        break;
    case 0x51: // Down Arrow
    case 0x4E: // Page Down
        emit_action(FOLO_REM_ACT_DOWN, "KBD: DOWN");
        break;
    case 0x50: // Left Arrow
        emit_action(FOLO_REM_ACT_LEFT, "KBD: LEFT");
        break;
    case 0x4F: // Right Arrow
        emit_action(FOLO_REM_ACT_RIGHT, "KBD: RIGHT");
        break;
    case 0x28: // Enter
    case 0x2C: // Space
    case 0x58: // Keypad Enter
        emit_action(FOLO_REM_ACT_OK, "KBD: OK");
        break;
    case 0x29: // Esc
    case 0x2A: // Backspace
        emit_action(FOLO_REM_ACT_HOME, "KBD: BACK");
        break;
    case 0x80: // Volume Up
        if (s_profile == REM_PROFILE_HIBY_RM01) emit_action(FOLO_REM_ACT_UP, "HiBy: UP");
        else emit_action(FOLO_REM_ACT_VOL_UP, "KBD: VOL+");
        break;
    case 0x81: // Volume Down
        if (s_profile == REM_PROFILE_HIBY_RM01) emit_action(FOLO_REM_ACT_DOWN, "HiBy: DOWN");
        else emit_action(FOLO_REM_ACT_VOL_DOWN, "KBD: VOL-");
        break;
    case 0x7F: // Mute
        emit_action(FOLO_REM_ACT_MUTE, "KBD: MUTE");
        break;
    default:
        snprintf(label, sizeof(label), "KBD:%02X/%02X", mod, key);
        emit_action(FOLO_REM_ACT_NONE, label);
        break;
    }
}

static void parse_consumer_hiby_rm01(uint16_t val, size_t len)
{
    (void)len;
    char label[28];
    // Verified HiBy Digital RM01 exact Consumer Control codes:
    //   0x0001 = Vol+ (UP), 0x0002 = Vol- (DOWN),
    //   0x0010 = Prev (LEFT), 0x0020 = Next (RIGHT),
    //   0x0004 = Play (OK)
    switch (val) {
    case 0x0001:
    case 0x00E9: emit_action(FOLO_REM_ACT_UP, "HiBy: UP"); return;
    case 0x0002:
    case 0x00EA: emit_action(FOLO_REM_ACT_DOWN, "HiBy: DOWN"); return;
    case 0x0010:
    case 0x00B6: emit_action(FOLO_REM_ACT_LEFT, "HiBy: LEFT"); return;
    case 0x0020:
    case 0x00B5: emit_action(FOLO_REM_ACT_RIGHT, "HiBy: RIGHT"); return;
    case 0x0004:
    case 0x00CD:
    case 0x00B0:
    case 0x00B1: emit_action(FOLO_REM_ACT_OK, "HiBy: OK"); return;
    case 0x0223:
    case 0x0224:
    case 0x0040:
    case 0x0046: emit_action(FOLO_REM_ACT_HOME, "HiBy: MENU"); return;
    default: break;
    }

    snprintf(label, sizeof(label), "HiBy CC:0x%04X", val);
    emit_action(FOLO_REM_ACT_NONE, label);
}

static void parse_consumer_generic(uint16_t val)
{
    char label[28];
    switch (val) {
    case 0x0042: emit_action(FOLO_REM_ACT_UP, "CC: UP"); return;
    case 0x0043: emit_action(FOLO_REM_ACT_DOWN, "CC: DOWN"); return;
    case 0x0044: emit_action(FOLO_REM_ACT_LEFT, "CC: LEFT"); return;
    case 0x0045: emit_action(FOLO_REM_ACT_RIGHT, "CC: RIGHT"); return;
    case 0x0041:
    case 0x00CD:
    case 0x00B0: emit_action(FOLO_REM_ACT_OK, "CC: OK"); return;
    case 0x0223:
    case 0x0224:
    case 0x0046: emit_action(FOLO_REM_ACT_HOME, "CC: BACK"); return;
    case 0x00E9: emit_action(FOLO_REM_ACT_VOL_UP, "CC: VOL+"); return;
    case 0x00EA: emit_action(FOLO_REM_ACT_VOL_DOWN, "CC: VOL-"); return;
    case 0x00E2: emit_action(FOLO_REM_ACT_MUTE, "CC: MUTE"); return;
    case 0x006F: emit_action(FOLO_REM_ACT_BRIGHT_UP, "CC: BRI+"); return;
    case 0x0070: emit_action(FOLO_REM_ACT_BRIGHT_DOWN, "CC: BRI-"); return;
    case 0x0030:
    case 0x0032: emit_action(FOLO_REM_ACT_SLEEP, "CC: SLEEP"); return;
    default:
        snprintf(label, sizeof(label), "CC: 0x%04X", val);
        emit_action(FOLO_REM_ACT_NONE, label);
        return;
    }
}

static void parse_consumer_input(const uint8_t *data, size_t len)
{
    if (len < 1) return;
    uint16_t val = (len >= 2) ? (uint16_t)(data[0] | ((uint16_t)data[1] << 8)) : (uint16_t)data[0];

    if (val == 0) {
        s_prev_cc_val = 0;
        return;
    }
    if (val == s_prev_cc_val) return;
    s_prev_cc_val = val;

    if (s_profile == REM_PROFILE_HIBY_RM01) {
        parse_consumer_hiby_rm01(val, len);
    } else {
        parse_consumer_generic(val);
    }
}

static void hidh_event_cb(void *handler_args, esp_event_base_t base, int32_t id, void *event_data)
{
    esp_hidh_event_t event = (esp_hidh_event_t)id;
    esp_hidh_event_data_t *param = (esp_hidh_event_data_t *)event_data;

    switch (event) {
    case ESP_HIDH_OPEN_EVENT:
        if (param->open.status == ESP_OK && param->open.dev) {
            const char *name = esp_hidh_dev_name_get(param->open.dev);
            const uint8_t *bda = esp_hidh_dev_bda_get(param->open.dev);
            ESP_LOGI(TAG, "HID Remote OPEN: '%s'", name ? name : "(unnamed)");

            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_dev = param->open.dev;
            s_st.connecting = false;
            s_st.connected = true;
            s_st.remote_battery = -1;
            if (name && name[0]) {
                strncpy(s_st.peer_name, name, sizeof(s_st.peer_name) - 1);
                s_st.peer_name[sizeof(s_st.peer_name) - 1] = '\0';
            }
            bool hiby = is_hiby_remote_name(s_st.peer_name) ||
                        is_hiby_remote_name(svc_settings_get()->ble_peer_name);
            s_profile = hiby ? REM_PROFILE_HIBY_RM01 : REM_PROFILE_GENERIC;
            snprintf(s_st.last_key, sizeof(s_st.last_key),
                     s_profile == REM_PROFILE_HIBY_RM01 ? "HiBy RM01 Ready" : "Connected");
            xSemaphoreGive(s_lock);
            ESP_LOGI(TAG, "Active remote profile: %s ('%s')",
                     s_profile == REM_PROFILE_HIBY_RM01 ? "HiBy RM01" : "Generic",
                     s_st.peer_name);

            // Request low-latency BLE connection interval (7.5ms - 15ms) for snappy remote response
            if (bda) {
                ble_addr_t peer = { .type = svc_settings_get()->ble_peer_type };
                memcpy(peer.val, bda, 6);
                struct ble_gap_conn_desc desc;
                if (ble_gap_conn_find_by_addr(&peer, &desc) == 0) {
                    struct ble_gap_upd_params upd = {
                        .itvl_min = 6,   // 7.5 ms
                        .itvl_max = 12,  // 15 ms
                        .latency = 0,
                        .supervision_timeout = 300,
                    };
                    ble_gap_update_params(desc.conn_handle, &upd);
                }
            }

            // Persist paired remote to NVS for auto-reconnect
            if (bda) {
                folo_settings_t *cfg = svc_settings_mut();
                cfg->ble_peer_valid = 1;
                memcpy(cfg->ble_peer_addr, bda, 6);
                strncpy(cfg->ble_peer_name, s_st.peer_name, sizeof(cfg->ble_peer_name) - 1);
                svc_settings_save();
            }
        } else {
            ESP_LOGW(TAG, "HID Remote OPEN failed (status=%d)", param->open.status);
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_st.connecting = false;
            s_st.connected = false;
            snprintf(s_st.last_key, sizeof(s_st.last_key), "Connect Failed");
            xSemaphoreGive(s_lock);
        }
        notify_change();
        break;

    case ESP_HIDH_BATTERY_EVENT:
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_st.remote_battery = param->battery.level;
        xSemaphoreGive(s_lock);
        ESP_LOGI(TAG, "Remote battery: %u%%", param->battery.level);
        notify_change();
        break;

    case ESP_HIDH_INPUT_EVENT: {
        ESP_LOGI(TAG, "HID INPUT usage=%s id=%u len=%u",
                 esp_hid_usage_str(param->input.usage),
                 param->input.report_id, (unsigned)param->input.length);
        ESP_LOG_BUFFER_HEX(TAG, param->input.data, param->input.length);

        if (param->input.usage == ESP_HID_USAGE_KEYBOARD) {
            parse_keyboard_input(param->input.data, param->input.length);
        } else if (param->input.usage == ESP_HID_USAGE_CCONTROL) {
            parse_consumer_input(param->input.data, param->input.length);
        } else if (param->input.usage == ESP_HID_USAGE_MOUSE && param->input.length >= 1) {
            uint8_t b = param->input.data[0];
            if (b & 0x01) emit_action(FOLO_REM_ACT_OK, "MOUSE: L-CLICK");
            else if (b & 0x02) emit_action(FOLO_REM_ACT_HOME, "MOUSE: R-CLICK");
        } else if (param->input.length > 0) {
            char raw[28];
            if (param->input.length >= 2) {
                snprintf(raw, sizeof(raw), "RAW[%u]: %02X %02X",
                         param->input.report_id, param->input.data[0], param->input.data[1]);
            } else {
                snprintf(raw, sizeof(raw), "RAW[%u]: %02X",
                         param->input.report_id, param->input.data[0]);
            }
            emit_action(FOLO_REM_ACT_NONE, raw);
        }
        break;
    }

    case ESP_HIDH_CLOSE_EVENT:
        ESP_LOGI(TAG, "HID Remote CLOSED");
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_dev = NULL;
        s_profile = REM_PROFILE_GENERIC;
        s_st.connected = false;
        s_st.connecting = false;
        s_st.remote_battery = -1;
        snprintf(s_st.last_key, sizeof(s_st.last_key), "Disconnected");
        xSemaphoreGive(s_lock);
        s_prev_kbd_key = 0;
        s_prev_cc_val = 0;
        notify_change();
        // Automatically resume background listener so pressing any key on the remote reconnects it
        if (s_st.enabled && svc_settings_get()->ble_peer_valid) {
            start_bg_reconnect_scan();
        }
        break;

    default:
        break;
    }
}

static void connect_oneshot_task(void *arg)
{
    connect_req_t *req = (connect_req_t *)arg;

    if (ble_gap_disc_active()) {
        ble_gap_disc_cancel();
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.scanning = false;
    s_st.connecting = true;
    strncpy(s_st.peer_name, req->name[0] ? req->name : "BLE Remote", sizeof(s_st.peer_name) - 1);
    snprintf(s_st.last_key, sizeof(s_st.last_key), "Connecting...");
    xSemaphoreGive(s_lock);
    notify_change();

    svc_settings_mut()->ble_peer_type = req->addr_type;

    ESP_LOGI(TAG, "Opening BLE HID remote '%s' (type=%u)...", req->name, req->addr_type);
    esp_hidh_dev_t *dev = esp_hidh_dev_open(req->bda, ESP_HID_TRANSPORT_BLE, req->addr_type);
    if (!dev) {
        ESP_LOGW(TAG, "esp_hidh_dev_open failed");
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_st.connecting = false;
        snprintf(s_st.last_key, sizeof(s_st.last_key), "Connect Failed");
        xSemaphoreGive(s_lock);
        notify_change();
        if (s_st.enabled && svc_settings_get()->ble_peer_valid) {
            vTaskDelay(pdMS_TO_TICKS(300));
            start_bg_reconnect_scan();
        }
    }

    free(req);
    s_conn_task_active = false;
    vTaskDelete(NULL);
}

static void spawn_connect_task(const connect_req_t *req)
{
    if (s_conn_task_active) return;
    connect_req_t *copy = malloc(sizeof(connect_req_t));
    if (!copy) return;
    *copy = *req;
    s_conn_task_active = true;
    if (xTaskCreate(connect_oneshot_task, "ble_conn", 3584, copy, 4, NULL) != pdPASS) {
        free(copy);
        s_conn_task_active = false;
    }
}

static void nimble_sync_cb(void)
{
    s_stack_ready = true;
    ESP_LOGI(TAG, "NimBLE Central synced");
    if (s_st.enabled && svc_settings_get()->ble_peer_valid) {
        start_bg_reconnect_scan();
    }
}

static void nimble_host_task(void *param)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

esp_err_t svc_ble_hid_init(svc_ble_change_cb_t on_change, svc_ble_action_cb_t on_action)
{
    s_on_change = on_change;
    s_on_action = on_action;
    s_lock = xSemaphoreCreateMutex();
    s_st.enabled = svc_settings_get()->ble_enabled ? true : false;

    esp_err_t err = esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "classic bt mem release: %s", esp_err_to_name(err));
    }

    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_bt_controller_init(&bt_cfg));
    ESP_ERROR_CHECK(esp_bt_controller_enable(ESP_BT_MODE_BLE));
    ESP_ERROR_CHECK(esp_nimble_init());

    esp_hidh_config_t hidh_cfg = {
        .callback = hidh_event_cb,
        .event_stack_size = 3072,
        .callback_arg = NULL,
    };
    ESP_ERROR_CHECK(esp_hidh_init(&hidh_cfg));

    // Override security to Just Works + Bonding so standard BLE remotes pair without PIN
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sync_cb = nimble_sync_cb;

    ble_store_config_init();
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

    nimble_port_freertos_init(nimble_host_task);

    ESP_LOGI(TAG, "NimBLE HID Host initialized (enabled=%d)", s_st.enabled);
    return ESP_OK;
}

esp_err_t svc_ble_hid_set_enabled(bool enable)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.enabled = enable;
    xSemaphoreGive(s_lock);
    svc_settings_mut()->ble_enabled = enable ? 1 : 0;
    svc_settings_save();

    if (!enable) {
        if (ble_gap_disc_active()) ble_gap_disc_cancel();
        svc_ble_hid_disconnect();
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_st.scanning = false;
        xSemaphoreGive(s_lock);
    }
    notify_change();
    return ESP_OK;
}

esp_err_t svc_ble_hid_scan_start(void)
{
    if (!s_stack_ready) return ESP_ERR_INVALID_STATE;
    if (!s_st.enabled) {
        svc_ble_hid_set_enabled(true);
    }
    if (s_bg_reconnect && ble_gap_disc_active()) {
        s_bg_reconnect = false;
        ble_gap_disc_cancel();
        vTaskDelay(pdMS_TO_TICKS(30));
    }
    if (ble_gap_disc_active()) return ESP_OK;

    uint8_t own_addr_type = 0;
    int rc = ble_hs_id_infer_auto(0, &own_addr_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_hs_id_infer_auto failed rc=%d", rc);
        return ESP_FAIL;
    }

    s_bg_reconnect = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.scanning = true;
    s_st.scan_count = 0;
    snprintf(s_st.last_key, sizeof(s_st.last_key), "Scanning...");
    xSemaphoreGive(s_lock);
    notify_change();

    struct ble_gap_disc_params params = {0};
    params.filter_duplicates = 1;
    params.passive = 0; // Active scan to receive device names in scan response
    params.itvl = 0x50;
    params.window = 0x30;

    rc = ble_gap_disc(own_addr_type, BLE_SCAN_DURATION_MS, &params, nimble_scan_gap_cb, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_disc failed rc=%d", rc);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_st.scanning = false;
        xSemaphoreGive(s_lock);
        notify_change();
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "BLE HID scan started (%d ms)...", BLE_SCAN_DURATION_MS);
    return ESP_OK;
}

esp_err_t svc_ble_hid_connect_index(int idx)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (idx < 0 || idx >= s_st.scan_count || s_st.connecting) {
        xSemaphoreGive(s_lock);
        return ESP_ERR_INVALID_ARG;
    }
    connect_req_t req = {0};
    memcpy(req.bda, s_st.devs[idx].bda, 6);
    req.addr_type = s_st.devs[idx].addr_type;
    strncpy(req.name, s_st.devs[idx].name, sizeof(req.name) - 1);
    xSemaphoreGive(s_lock);

    if (s_st.connected) {
        svc_ble_hid_disconnect();
    }
    spawn_connect_task(&req);
    return ESP_OK;
}

esp_err_t svc_ble_hid_connect_saved(void)
{
    const folo_settings_t *cfg = svc_settings_get();
    if (!cfg->ble_peer_valid) return ESP_ERR_NOT_FOUND;
    start_bg_reconnect_scan();
    return ESP_OK;
}

esp_err_t svc_ble_hid_disconnect(void)
{
    esp_hidh_dev_t *dev = s_dev;
    if (dev) {
        esp_hidh_dev_close(dev);
    }
    return ESP_OK;
}

esp_err_t svc_ble_hid_clear_bonds(void)
{
    svc_ble_hid_disconnect();
    int rc = ble_store_clear();
    folo_settings_t *cfg = svc_settings_mut();
    cfg->ble_peer_valid = 0;
    cfg->ble_peer_name[0] = '\0';
    svc_settings_save();
    ESP_LOGI(TAG, "Cleared BLE remote bonds (rc=%d)", rc);
    notify_change();
    return (rc == 0) ? ESP_OK : ESP_FAIL;
}

void svc_ble_hid_get_status(folo_ble_status_t *out)
{
    if (!out) return;
    if (!s_lock) {
        memset(out, 0, sizeof(*out));
        out->remote_battery = -1;
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int cnt = 0;
    ble_store_util_count(BLE_STORE_OBJ_TYPE_OUR_SEC, &cnt);
    s_st.bond_count = cnt;
    *out = s_st;
    xSemaphoreGive(s_lock);
}

bool svc_ble_hid_is_connected(void)
{
    return s_st.connected;
}

void svc_ble_hid_stop_for_sleep(void)
{
    if (ble_gap_disc_active()) ble_gap_disc_cancel();
    svc_ble_hid_disconnect();
    vTaskDelay(pdMS_TO_TICKS(50));
    nimble_port_stop();
    esp_bt_controller_disable();
}

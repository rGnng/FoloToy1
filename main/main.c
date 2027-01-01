#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_private/esp_clk.h"
#include "esp_sleep.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_rom_crc.h"

#include "board_pins.h"
#include "host_api.h"
#include "bsp_i2c.h"
#include "bsp_display.h"
#include "bsp_audio.h"
#include "bsp_buttons.h"
#include "svc_settings.h"
#include "svc_wifi.h"
#include "svc_ble_hid.h"
#include "svc_storage.h"
#include "svc_app_runtime.h"
#include "svc_tts.h"
#include "svc_http.h"
#include "ui_host.h"

static const char *TAG = "folo_host";

// Two-stage sleep: Stage 1 keeps BLE alive in Light Sleep for 12 hours (remote wakeable),
// then automatically transitions to Stage 2 Deep Sleep (<0.2mA, side-button wake).
#define FOLO_STANDBY_STAGE1_US (12LL * 3600LL * 1000000LL)

static QueueHandle_t s_btn_q = NULL;
static QueueHandle_t s_rem_q = NULL;
static TaskHandle_t s_main_task = NULL;
static uint8_t s_pre_mute_vol = 65;
static char s_cli_launch_path[64] = {0};
static volatile bool s_cli_sleep_req = false;

static void on_http_launch(const char *elf_path)
{
    if (!elf_path || !elf_path[0]) return;
    snprintf(s_cli_launch_path, sizeof(s_cli_launch_path), "%s", elf_path);
    if (s_main_task) xTaskNotifyGive(s_main_task);
}

static void enter_deep_sleep_now(void)
{
    ESP_LOGI(TAG, "Stage 2: Entering deep sleep (short press side button to wake)...");
    svc_tts_stop();
    if (!bsp_display_is_screen_off()) {
        bsp_audio_play_tone(520, 60);
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    if (!bsp_buttons_prepare_deep_sleep()) {
        ESP_LOGW(TAG, "Deep sleep aborted (button still held)");
        ui_host_clear_sleep_request();
        svc_sleep_timer_kick();
        return;
    }

    bsp_display_sleep();
    bsp_audio_sleep();
    bsp_battery_sleep();
    svc_ble_hid_stop_for_sleep();
    svc_wifi_stop_for_sleep();
    bsp_i2c_deinit_for_sleep();

    esp_deep_sleep_start();
}

static void enter_sleep_two_stage(void)
{
    folo_ble_status_t ble = {0};
    svc_ble_hid_get_status(&ble);
    if (!ble.enabled) {
        // BLE is disabled -> no remote can wake the device, go straight to deep sleep
        enter_deep_sleep_now();
        return;
    }

    ESP_LOGI(TAG, "Stage 1: BLE-keepalive Light Sleep standby (12h -> deep sleep)");
    svc_tts_stop();
    bsp_audio_play_tone(520, 50);
    vTaskDelay(pdMS_TO_TICKS(90));
    bsp_audio_enter_standby_now();

    bool wifi_was_on = svc_wifi_suspend_for_app();
    bsp_display_set_screen_off(true);
    bsp_buttons_set_standby_mode(true);

    // Drain any residual events from the sleep trigger
    folo_btn_evt_t bevt;
    folo_remote_action_t ract;
    if (s_btn_q) while (xQueueReceive(s_btn_q, &bevt, 0) == pdTRUE) {}
    if (s_rem_q) while (xQueueReceive(s_rem_q, &ract, 0) == pdTRUE) {}
    ulTaskNotifyTake(pdTRUE, 0);

    bool prev_ble_conn = svc_ble_hid_is_connected();
    int64_t start_us = esp_timer_get_time();

    while (1) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));

        bool wake = false;
        if (s_btn_q && xQueueReceive(s_btn_q, &bevt, 0) == pdTRUE) {
            wake = true;
            while (xQueueReceive(s_btn_q, &bevt, 0) == pdTRUE) {}
        }
        if (s_rem_q && xQueueReceive(s_rem_q, &ract, 0) == pdTRUE) {
            wake = true;
            while (xQueueReceive(s_rem_q, &ract, 0) == pdTRUE) {}
        }
        bool now_ble_conn = svc_ble_hid_is_connected();
        if (!prev_ble_conn && now_ble_conn) {
            // Remote woke from its own sleep and reconnected -> wake immediately (never swallow 1st key)
            wake = true;
        }
        prev_ble_conn = now_ble_conn;

        if (wake) {
            ESP_LOGI(TAG, "Waking from Stage 1 BLE standby");
            bsp_buttons_set_standby_mode(false);
            bsp_display_set_screen_off(false);
            if (wifi_was_on) svc_wifi_resume_from_app();
            ui_host_clear_sleep_request();
            s_cli_sleep_req = false;
            ui_host_request_redraw();
            svc_sleep_timer_kick();
            bsp_audio_play_tone(880, 35);
            return;
        }

        if ((esp_timer_get_time() - start_us) >= FOLO_STANDBY_STAGE1_US) {
            ESP_LOGI(TAG, "Stage 1 standby (12h) elapsed -> transitioning to Stage 2 deep sleep");
            bsp_buttons_set_standby_mode(false);
            enter_deep_sleep_now();
            return;
        }
    }
}

static void on_service_state_change(void)
{
    ui_host_request_redraw();
    if (s_main_task) xTaskNotifyGive(s_main_task);
}

static void on_ble_remote_action(folo_remote_action_t action, const char *label)
{
    svc_sleep_timer_kick();
    ESP_LOGI(TAG, "Remote action=%d (%s)", (int)action, label ? label : "");
    if (s_rem_q) {
        xQueueSend(s_rem_q, &action, 0);
    }
    if (s_main_task) xTaskNotifyGive(s_main_task);
}

static void apply_remote_action(folo_remote_action_t act)
{
    switch (act) {
    case FOLO_REM_ACT_VOL_UP: {
        int v = bsp_audio_get_volume() + 5;
        if (v > 100) v = 100;
        bsp_audio_set_volume((uint8_t)v);
        svc_settings_mut()->volume = (uint8_t)v;
        svc_settings_save();
        bsp_audio_play_tone(880, 35);
        ui_host_request_redraw();
        break;
    }
    case FOLO_REM_ACT_VOL_DOWN: {
        int v = bsp_audio_get_volume() - 5;
        if (v < 0) v = 0;
        bsp_audio_set_volume((uint8_t)v);
        svc_settings_mut()->volume = (uint8_t)v;
        svc_settings_save();
        if (v > 0) bsp_audio_play_tone(660, 35);
        ui_host_request_redraw();
        break;
    }
    case FOLO_REM_ACT_MUTE: {
        uint8_t cur = bsp_audio_get_volume();
        if (cur > 0) {
            s_pre_mute_vol = cur;
            bsp_audio_set_volume(0);
            svc_settings_mut()->volume = 0;
        } else {
            uint8_t nv = s_pre_mute_vol > 0 ? s_pre_mute_vol : 50;
            bsp_audio_set_volume(nv);
            svc_settings_mut()->volume = nv;
            bsp_audio_play_tone(880, 35);
        }
        svc_settings_save();
        ui_host_request_redraw();
        break;
    }
    case FOLO_REM_ACT_BRIGHT_UP: {
        int b = bsp_display_get_brightness() + 5;
        if (b > 100) b = 100;
        bsp_display_set_brightness((uint8_t)b);
        svc_settings_mut()->brightness = (uint8_t)b;
        svc_settings_save();
        bsp_audio_click();
        ui_host_request_redraw();
        break;
    }
    case FOLO_REM_ACT_BRIGHT_DOWN: {
        int b = bsp_display_get_brightness() - 5;
        if (b < 5) b = 5;
        bsp_display_set_brightness((uint8_t)b);
        svc_settings_mut()->brightness = (uint8_t)b;
        svc_settings_save();
        bsp_audio_click();
        ui_host_request_redraw();
        break;
    }
    case FOLO_REM_ACT_SLEEP:
        enter_sleep_two_stage();
        break;
    default:
        ui_host_handle_remote(act);
        break;
    }
}

static void print_status(void)
{
    folo_battery_t bat = {0};
    folo_wifi_status_t wst = {0};
    folo_ble_status_t bst = {0};
    bsp_battery_read(&bat);
    svc_wifi_get_status(&wst);
    svc_ble_hid_get_status(&bst);

    printf("\n--- FoloToy Host OS v1 ---\n");
    printf("CPU / Heap: %u MHz | free %u B (min %u B, max_blk %u B)\n",
           (unsigned)(esp_clk_cpu_freq() / 1000000),
           (unsigned)esp_get_free_heap_size(),
           (unsigned)esp_get_minimum_free_heap_size(),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT));
    printf("Battery   : %u%% (%u mV, %.1f C)\n", bat.soc_pct, bat.voltage_mv, bat.temp_c);
    uint8_t slp_m = svc_settings_get()->sleep_timer_min;
    printf("Bright/Vol: %u%% / %u%% | TTS=%s | SleepTimer=%um",
           bsp_display_get_brightness(), bsp_audio_get_volume(),
           svc_tts_is_enabled() ? "ON" : "OFF", (unsigned)slp_m);
    if (slp_m > 0) {
        printf(" (rem %us)\n", (unsigned)svc_sleep_timer_remaining_sec());
    } else {
        printf(" (OFF)\n");
    }
    printf("Wi-Fi     : %s | conn=%d | ssid='%s' | ip=%s\n",
           wst.enabled ? "ON" : "OFF", wst.connected, wst.ssid, wst.ip);
    printf("BLE Host  : %s | scan=%d | conn=%d | peer='%s' | bonds=%d\n",
           bst.enabled ? "ON" : "OFF", bst.scanning, bst.connected, bst.peer_name, bst.bond_count);
    if (bst.scan_count > 0) {
        printf("Scanned BLE Remotes:\n");
        for (int i = 0; i < bst.scan_count; i++) {
            printf("  [%d] '%s' (%02x:%02x:%02x:%02x:%02x:%02x) rssi=%d app=0x%04x\n",
                   i, bst.devs[i].name,
                   bst.devs[i].bda[5], bst.devs[i].bda[4], bst.devs[i].bda[3],
                   bst.devs[i].bda[2], bst.devs[i].bda[1], bst.devs[i].bda[0],
                   bst.devs[i].rssi, bst.devs[i].appearance);
        }
    }
    printf("ADC GPIO0 : %d mV\n\n", bsp_buttons_read_mv());
}

static void print_elf_list(void)
{
    size_t total = 0, used = 0;
    svc_storage_get_info(&total, &used);
    static folo_elf_entry_t s_cli_apps[FOLO_MAX_ELF_APPS];
    int n = svc_storage_list_apps(s_cli_apps, FOLO_MAX_ELF_APPS);
    printf("Storage: %u / %u B used | %d ELF app(s):\n",
           (unsigned)used, (unsigned)total, n);
    for (int i = 0; i < n; i++) {
        printf("  [%d] %-16s %6u B  (%s)\n", i, s_cli_apps[i].name, (unsigned)s_cli_apps[i].size, s_cli_apps[i].path);
    }
}

// ---- USB-Serial/JTAG Storage File Manager (fs ls / fs rm / fs put) ----
#define FS_UPLOAD_CHUNK 512

static bool is_valid_storage_name(const char *name)
{
    if (!name || !name[0]) return false;
    size_t len = strlen(name);
    if (len > 30) return false; // SPIFFS default max object name is 31 chars ("/" + name)
    for (size_t i = 0; i < len; i++) {
        char c = name[i];
        if (c == '/' || c == '\\' || c < 0x21 || c > 0x7E) return false;
    }
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return false;
    return true;
}

static bool usb_read_exact(uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    size_t got = 0;
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000LL;
    while (got < len) {
        int64_t rem_us = deadline - esp_timer_get_time();
        if (rem_us <= 0) return false;
        uint32_t wait_ms = (uint32_t)(rem_us / 1000LL);
        if (wait_ms > 50) wait_ms = 50;
        if (wait_ms < 1) wait_ms = 1;
        int n = usb_serial_jtag_read_bytes(buf + got, len - got, pdMS_TO_TICKS(wait_ms));
        if (n > 0) got += (size_t)n;
    }
    return true;
}

static void handle_fs_ls(void)
{
    size_t total = 0, used = 0;
    svc_storage_get_info(&total, &used);
    printf("@FS:INFO %u %u\n", (unsigned)used, (unsigned)total);
    DIR *d = opendir(FOLO_STORAGE_MOUNT_POINT);
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (ent->d_name[0] == '.') continue;
            char path[64];
            snprintf(path, sizeof(path), "%s/%.48s", FOLO_STORAGE_MOUNT_POINT, ent->d_name);
            struct stat st;
            unsigned sz = (stat(path, &st) == 0) ? (unsigned)st.st_size : 0;
            printf("@FS:FILE %u %s\n", sz, ent->d_name);
        }
        closedir(d);
    }
    printf("@FS:END\n");
    fflush(stdout);
}

static void handle_fs_rm(const char *name)
{
    if (!is_valid_storage_name(name)) {
        printf("@FS:ERR bad_name\n");
        fflush(stdout);
        return;
    }
    bool is_vpk = (strcmp(name, "voice.pak") == 0);
    if (is_vpk) svc_tts_unload_pack();

    char path[64];
    snprintf(path, sizeof(path), "%s/%s", FOLO_STORAGE_MOUNT_POINT, name);
    if (unlink(path) == 0) {
        ui_host_refresh_apps();
        if (s_main_task) xTaskNotifyGive(s_main_task);
        printf("@FS:OK rm %s\n", name);
    } else {
        if (is_vpk) svc_tts_reload_pack();
        printf("@FS:ERR unlink_failed\n");
    }
    fflush(stdout);
}

static void handle_fs_put(const char *args)
{
    char name[36] = {0};
    unsigned long total_sz = 0;
    if (sscanf(args, "%31s %lu", name, &total_sz) != 2 || !is_valid_storage_name(name) || total_sz == 0) {
        printf("@FS:ERR usage\n");
        fflush(stdout);
        return;
    }

    size_t st_total = 0, st_used = 0;
    svc_storage_get_info(&st_total, &st_used);
    // Allow overwriting an existing file of comparable size
    char path[64];
    snprintf(path, sizeof(path), "%s/%s", FOLO_STORAGE_MOUNT_POINT, name);
    struct stat st_old;
    size_t old_sz = (stat(path, &st_old) == 0) ? (size_t)st_old.st_size : 0;
    if (total_sz > (st_total - st_used + old_sz)) {
        printf("@FS:ERR no_space\n");
        fflush(stdout);
        return;
    }

    bool is_vpk = (strcmp(name, "voice.pak") == 0);
    if (is_vpk) svc_tts_unload_pack();

    FILE *fp = fopen(path, "wb");
    if (!fp) {
        if (is_vpk) svc_tts_reload_pack();
        printf("@FS:ERR open_failed\n");
        fflush(stdout);
        return;
    }

    static uint8_t s_rx_buf[FS_UPLOAD_CHUNK];
    printf("@FS:READY %d\n", FS_UPLOAD_CHUNK);
    fflush(stdout);

    size_t written = 0;
    uint32_t file_crc = 0;
    bool ok = true;

    while (written < total_sz) {
        // Wait for 2-byte sync header 0xAA 0x55
        uint8_t b = 0;
        bool synced = false;
        int64_t sync_dl = esp_timer_get_time() + 5000000LL;
        while (esp_timer_get_time() < sync_dl) {
            if (!usb_read_exact(&b, 1, 200)) continue;
            if (b == 0xAA) {
                uint8_t b2 = 0;
                if (usb_read_exact(&b2, 1, 500) && b2 == 0x55) {
                    synced = true;
                    break;
                }
            }
        }
        if (!synced) {
            printf("@FS:ERR timeout\n");
            fflush(stdout);
            ok = false;
            break;
        }

        uint8_t hdr[6];
        if (!usb_read_exact(hdr, 6, 1500)) {
            printf("@FS:ERR hdr_timeout\n");
            fflush(stdout);
            ok = false;
            break;
        }

        uint16_t clen = (uint16_t)hdr[0] | ((uint16_t)hdr[1] << 8);
        uint32_t expect_crc = (uint32_t)hdr[2] | ((uint32_t)hdr[3] << 8) |
                              ((uint32_t)hdr[4] << 16) | ((uint32_t)hdr[5] << 24);
        if (clen == 0) {
            printf("@FS:ERR aborted\n");
            fflush(stdout);
            ok = false;
            break;
        }
        if (clen > FS_UPLOAD_CHUNK || written + clen > total_sz) {
            printf("@FS:ERR bad_len\n");
            fflush(stdout);
            ok = false;
            break;
        }

        if (!usb_read_exact(s_rx_buf, clen, 2500)) {
            printf("@FS:NAK timeout\n");
            fflush(stdout);
            continue;
        }

        uint32_t got_crc = esp_rom_crc32_le(0, s_rx_buf, clen);
        if (got_crc != expect_crc) {
            printf("@FS:NAK crc\n");
            fflush(stdout);
            continue;
        }

        if (fwrite(s_rx_buf, 1, clen, fp) != clen) {
            printf("@FS:ERR write_failed\n");
            fflush(stdout);
            ok = false;
            break;
        }
        written += clen;
        file_crc = esp_rom_crc32_le(file_crc, s_rx_buf, clen);
        printf("@FS:ACK %u\n", (unsigned)written);
        fflush(stdout);
    }

    fclose(fp);
    if (!ok) {
        unlink(path);
        if (is_vpk) svc_tts_reload_pack();
        return;
    }

    if (is_vpk) svc_tts_reload_pack();
    ui_host_refresh_apps();
    if (s_main_task) xTaskNotifyGive(s_main_task);

    printf("@FS:DONE %08x\n", (unsigned)file_crc);
    fflush(stdout);
}

static void handle_cli_line(char *line)
{
    while (*line == ' ' || *line == '\t') line++;
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n' || line[len - 1] == ' ')) {
        line[--len] = '\0';
    }
    if (len == 0) return;

    if (strcmp(line, "help") == 0) {
        printf("Commands:\n"
               "  status                 - Show system/heap/radio/remotes status\n"
               "  wifi on|off            - Toggle Wi-Fi STA\n"
               "  wifi <ssid> [password] - Save & connect Wi-Fi\n"
               "  ble on|off|scan        - Control BLE HID Host / scan remotes\n"
               "  ble connect <idx>      - Connect scanned BLE remote #idx\n"
               "  ble disconnect|clear   - Disconnect or clear paired remotes\n"
               "  bright <5-100>         - Set display brightness\n"
               "  vol <0-100>            - Set speaker volume\n"
               "  elf ls                 - List ELF apps in /storage\n"
               "  elf run <name|path>    - Load and run an ELF app\n"
               "  fs ls                  - List all files in /storage\n"
               "  fs rm <name>           - Delete a file in /storage\n"
               "  fs put <name> <size>   - Upload file over USB serial (see tools/upload.py)\n"
               "  tts on|off             - Toggle robotic TTS readout\n"
               "  say <text>             - Speak English text via SAM TTS\n"
               "  spell <text>           - Spell letters/digits via SAM TTS\n"
               "  beep                   - Play test chime\n"
               "  sleeptimer <0|min>     - Set auto-sleep timer in minutes (0=OFF)\n"
               "  sleep                  - Enter deep sleep (short press wakes)\n");
    } else if (strcmp(line, "status") == 0) {
        print_status();
    } else if (strcmp(line, "elf ls") == 0) {
        print_elf_list();
    } else if (strcmp(line, "fs ls") == 0) {
        handle_fs_ls();
    } else if (strncmp(line, "fs rm ", 6) == 0) {
        const char *arg = line + 6;
        while (*arg == ' ') arg++;
        handle_fs_rm(arg);
    } else if (strncmp(line, "fs put ", 7) == 0) {
        handle_fs_put(line + 7);
    } else if (strncmp(line, "elf run ", 8) == 0) {
        const char *arg = line + 8;
        while (*arg == ' ') arg++;
        if (*arg == '/') {
            snprintf(s_cli_launch_path, sizeof(s_cli_launch_path), "%s", arg);
        } else if (strstr(arg, ".elf")) {
            snprintf(s_cli_launch_path, sizeof(s_cli_launch_path), "%s/%s", FOLO_STORAGE_MOUNT_POINT, arg);
        } else {
            snprintf(s_cli_launch_path, sizeof(s_cli_launch_path), "%s/%s.elf", FOLO_STORAGE_MOUNT_POINT, arg);
        }
        printf("Launching '%s'...\n", s_cli_launch_path);
        if (s_main_task) xTaskNotifyGive(s_main_task);
    } else if (strcmp(line, "tts on") == 0) {
        svc_tts_set_enabled(true);
        svc_settings_mut()->tts_enabled = 1;
        svc_settings_save();
        ui_host_request_redraw();
        svc_tts_speak("Voice on");
        printf("OK tts=ON\n");
    } else if (strcmp(line, "tts off") == 0) {
        svc_tts_set_enabled(false);
        svc_settings_mut()->tts_enabled = 0;
        svc_settings_save();
        ui_host_request_redraw();
        printf("OK tts=OFF\n");
    } else if (strncmp(line, "say ", 4) == 0) {
        svc_tts_speak_force(line + 4);
        printf("OK say '%s'\n", line + 4);
    } else if (strncmp(line, "spell ", 6) == 0) {
        svc_tts_spell_force(line + 6);
        printf("OK spell '%s'\n", line + 6);
    } else if (strcmp(line, "beep") == 0) {
        bsp_audio_play_tone(880, 120);
        printf("OK beep\n");
    } else if (strcmp(line, "sleep") == 0) {
        s_cli_sleep_req = true;
        if (s_main_task) xTaskNotifyGive(s_main_task);
        printf("OK sleep (two-stage)\n");
    } else if (strcmp(line, "deepsleep") == 0) {
        printf("OK deep sleep now\n");
        enter_deep_sleep_now();
    } else if (strncmp(line, "sleeptimer ", 11) == 0) {
        int m = (strcmp(line + 11, "off") == 0) ? 0 : atoi(line + 11);
        if (m < 0) m = 0;
        if (m > 120) m = 120;
        svc_settings_mut()->sleep_timer_min = (uint8_t)m;
        svc_settings_save();
        svc_sleep_timer_kick();
        ui_host_request_redraw();
        printf("OK sleeptimer=%dm\n", m);
    } else if (strncmp(line, "bright ", 7) == 0) {
        int b = atoi(line + 7);
        if (b < 5) b = 5;
        if (b > 100) b = 100;
        bsp_display_set_brightness((uint8_t)b);
        svc_settings_mut()->brightness = (uint8_t)b;
        svc_settings_save();
        ui_host_request_redraw();
        printf("OK bright=%d%%\n", b);
    } else if (strncmp(line, "vol ", 4) == 0) {
        int v = atoi(line + 4);
        if (v < 0) v = 0;
        if (v > 100) v = 100;
        bsp_audio_set_volume((uint8_t)v);
        svc_settings_mut()->volume = (uint8_t)v;
        svc_settings_save();
        bsp_audio_play_tone(880, 60);
        ui_host_request_redraw();
        printf("OK vol=%d%%\n", v);
    } else if (strcmp(line, "ble on") == 0) {
        svc_ble_hid_set_enabled(true);
        printf("OK ble=ON\n");
    } else if (strcmp(line, "ble off") == 0) {
        svc_ble_hid_set_enabled(false);
        printf("OK ble=OFF\n");
    } else if (strcmp(line, "ble scan") == 0) {
        svc_ble_hid_scan_start();
        printf("OK ble scan started\n");
    } else if (strncmp(line, "ble connect ", 12) == 0) {
        int idx = atoi(line + 12);
        esp_err_t err = svc_ble_hid_connect_index(idx);
        printf("%s ble connect %d\n", err == ESP_OK ? "OK" : "ERR", idx);
    } else if (strcmp(line, "ble disconnect") == 0) {
        svc_ble_hid_disconnect();
        printf("OK ble disconnected\n");
    } else if (strcmp(line, "ble clear") == 0) {
        svc_ble_hid_clear_bonds();
        printf("OK ble bonds cleared\n");
    } else if (strcmp(line, "wifi on") == 0) {
        svc_wifi_set_enabled(true);
        printf("OK wifi=ON\n");
    } else if (strcmp(line, "wifi off") == 0) {
        svc_wifi_set_enabled(false);
        printf("OK wifi=OFF\n");
    } else if (strncmp(line, "wifi ", 5) == 0) {
        char *ssid = line + 5;
        char *sp = strchr(ssid, ' ');
        const char *pass = "";
        if (sp) {
            *sp = '\0';
            pass = sp + 1;
        }
        svc_wifi_connect(ssid, pass);
        printf("OK connecting to '%s'\n", ssid);
    } else {
        printf("Unknown command '%s' (type 'help')\n", line);
    }
}

static void cli_task(void *arg)
{
    usb_serial_jtag_driver_config_t cfg = {
        .tx_buffer_size = 512,
        .rx_buffer_size = 1024,
    };
    usb_serial_jtag_driver_install(&cfg);

    char line[128];
    size_t pos = 0;
    uint8_t ch = 0;

    while (1) {
        int n = usb_serial_jtag_read_bytes(&ch, 1, portMAX_DELAY);
        if (n == 1) {
            if (ch == '\r' || ch == '\n') {
                line[pos] = '\0';
                if (pos > 0) handle_cli_line(line);
                pos = 0;
            } else if (ch == 0x7F || ch == '\b') {
                if (pos > 0) pos--;
            } else if (pos + 1 < sizeof(line)) {
                line[pos++] = (char)ch;
            }
        }
    }
}

static void log_heap(const char *stage)
{
    ESP_LOGI(TAG, "[RAM] %-18s free=%6u B  min=%6u B  max_blk=%6u B",
             stage,
             (unsigned)esp_get_free_heap_size(),
             (unsigned)esp_get_minimum_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT));
}

void app_main(void)
{
    ESP_LOGI(TAG, "=== FoloToy Host OS v1 (LVGL 9) booting (wake_cause=%d) ===", (int)esp_sleep_get_wakeup_cause());
#if CONFIG_PM_ENABLE
    esp_pm_config_t pm_cfg = {
        .max_freq_mhz = 160,
        .min_freq_mhz = 40,
        .light_sleep_enable = true,
    };
    esp_err_t pm_err = esp_pm_configure(&pm_cfg);
    ESP_LOGI(TAG, "PM configured (160<->40MHz DFS + Auto Light Sleep): %s", esp_err_to_name(pm_err));
#endif
    log_heap("00-boot");

    ESP_ERROR_CHECK(svc_settings_init());
    const folo_settings_t *cfg = svc_settings_get();
    ESP_ERROR_CHECK(svc_storage_init());

    ESP_ERROR_CHECK(bsp_i2c_init());
    bsp_battery_init();
    log_heap("10-i2c+nvs");

    ESP_ERROR_CHECK(bsp_display_init(cfg->brightness));
    log_heap("20-disp+lvgl");

    ESP_ERROR_CHECK(bsp_audio_init(cfg->volume));
    ESP_ERROR_CHECK(svc_tts_init(cfg->tts_enabled != 0));
    log_heap("30-audio+tts");

    s_main_task = xTaskGetCurrentTaskHandle();
    s_btn_q = xQueueCreate(8, sizeof(folo_btn_evt_t));
    s_rem_q = xQueueCreate(8, sizeof(folo_remote_action_t));
    ESP_ERROR_CHECK(bsp_buttons_init(s_btn_q));
    bsp_buttons_set_notify_task(s_main_task);
    svc_app_runtime_init(s_btn_q, s_rem_q, apply_remote_action, enter_sleep_two_stage);

    ui_host_init();
    svc_http_set_launch_cb(on_http_launch);
    ESP_ERROR_CHECK(svc_wifi_init(on_service_state_change));
    ESP_ERROR_CHECK(svc_ble_hid_init(on_service_state_change, on_ble_remote_action));
    ui_host_render_if_needed();
    vTaskDelay(pdMS_TO_TICKS(150)); // Let LVGL render first frame
    log_heap("40-ui+ble-ready");

    xTaskCreate(cli_task, "host_cli", 4096, NULL, 3, NULL);
    print_status();
    vTaskDelay(pdMS_TO_TICKS(40));
    // Clean atomic two-note startup chime after boot burst settles
    bsp_audio_play_startup_chime();
    if (svc_tts_is_enabled()) {
        vTaskDelay(pdMS_TO_TICKS(360)); // Wait for startup chime (~210 ms + DMA tail) to finish cleanly
        ui_host_announce_boot();
    }

    int64_t last_bat_us = esp_timer_get_time();
    folo_btn_evt_t evt;
    folo_remote_action_t rem_act;

    while (1) {
        // Zero-latency wake on BLE remote/state notify, or 15ms poll for local ADC buttons
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(15));

        while (xQueueReceive(s_btn_q, &evt, 0) == pdTRUE) {
            svc_sleep_timer_kick();
            bsp_pm_cpu_boost(1200);
            ui_host_handle_button(&evt);
        }
        while (xQueueReceive(s_rem_q, &rem_act, 0) == pdTRUE) {
            svc_sleep_timer_kick();
            bsp_pm_cpu_boost(1200);
            apply_remote_action(rem_act);
        }

        const char *launch = ui_host_launch_requested();
        if (launch) {
            char path[64];
            snprintf(path, sizeof(path), "%s", launch);
            ui_host_clear_launch_request();
            svc_sleep_timer_kick();
            svc_app_launch(path);
        } else if (s_cli_launch_path[0]) {
            char path[64];
            snprintf(path, sizeof(path), "%s", s_cli_launch_path);
            s_cli_launch_path[0] = '\0';
            svc_sleep_timer_kick();
            svc_app_launch(path);
        }

        if (s_cli_sleep_req || ui_host_sleep_requested() || svc_sleep_timer_expired()) {
            s_cli_sleep_req = false;
            enter_sleep_two_stage();
        }

        int64_t now = esp_timer_get_time();
        if (now - last_bat_us >= 5000000) {
            last_bat_us = now;
            ui_host_request_redraw();
        }

        ui_host_render_if_needed();
    }
}

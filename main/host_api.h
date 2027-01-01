#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FOLO_HOST_API_VERSION 6

// Idle timeout action modes for ELF apps
#define FOLO_IDLE_DEEP_SLEEP  0  // Default: enter deep sleep after Sleep Timer expires
#define FOLO_IDLE_SCREEN_OFF  1  // Keep CPU running (e.g. active countdown), blank LCD + backlight instead

// ELF App Metadata (stored in `.folo_meta` section, read by Host OS before launch)
#define FOLO_APP_META_MAGIC    0x4F4C4F46U  // "FOLO" (little-endian)
#define FOLO_APP_META_VERSION  1U

#define FOLO_APP_CAP_WIFI      (1U << 0)    // Keep Wi-Fi + HTTP alive while running
#define FOLO_APP_CAP_BLE       (1U << 1)    // Reserved for future BLE control

typedef struct {
    uint32_t magic;        // FOLO_APP_META_MAGIC
    uint32_t meta_version; // FOLO_APP_META_VERSION
    uint32_t api_version;  // Required host API version
    uint32_t flags;        // Bitmask of FOLO_APP_CAP_* (0 = offline app -> auto-suspend Wi-Fi)
    char     name[24];     // Optional display name
} folo_app_meta_t;

#define FOLO_APP_META_DEFINE(_name, _flags)                                 \
    __attribute__((section(".folo_meta"), used, visibility("default")))     \
    const folo_app_meta_t folo_app_meta = {                                 \
        .magic        = FOLO_APP_META_MAGIC,                                \
        .meta_version = FOLO_APP_META_VERSION,                              \
        .api_version  = FOLO_HOST_API_VERSION,                              \
        .flags        = (_flags),                                           \
        .name         = (_name),                                            \
    }

// Display geometry (240x320 ST7789 with rounded corners)
#define FOLO_DISP_W           240
#define FOLO_DISP_H           320
#define FOLO_SAFE_X           16
#define FOLO_SAFE_Y           18
#define FOLO_SAFE_W           208
#define FOLO_SAFE_H           276

typedef enum {
    FOLO_BTN_NONE = -1,
    FOLO_BTN_UP   = 0,
    FOLO_BTN_DOWN = 1,
    FOLO_BTN_OK   = 2,
} folo_btn_id_t;

typedef enum {
    FOLO_BTN_EVT_PRESS = 0,
    FOLO_BTN_EVT_LONG_PRESS,
    FOLO_BTN_EVT_DOUBLE_CLICK,
    FOLO_BTN_EVT_REPEAT,
} folo_btn_evt_type_t;

typedef struct {
    folo_btn_id_t id;
    folo_btn_evt_type_t type;
    int voltage_mv;
} folo_btn_evt_t;

typedef enum {
    FOLO_REM_ACT_NONE = 0,
    FOLO_REM_ACT_UP,
    FOLO_REM_ACT_DOWN,
    FOLO_REM_ACT_LEFT,
    FOLO_REM_ACT_RIGHT,
    FOLO_REM_ACT_OK,
    FOLO_REM_ACT_HOME,
    FOLO_REM_ACT_VOL_UP,
    FOLO_REM_ACT_VOL_DOWN,
    FOLO_REM_ACT_MUTE,
    FOLO_REM_ACT_BRIGHT_UP,
    FOLO_REM_ACT_BRIGHT_DOWN,
    FOLO_REM_ACT_SLEEP,
} folo_remote_action_t;

typedef enum {
    FOLO_IN_NONE = 0,
    FOLO_IN_UP,
    FOLO_IN_DOWN,
    FOLO_IN_LEFT,
    FOLO_IN_RIGHT,
    FOLO_IN_OK,
    FOLO_IN_BACK,
} folo_input_key_t;

typedef struct {
    folo_input_key_t key;
    bool repeat;
    bool long_press;
    bool from_remote;
} folo_app_input_t;

typedef struct {
    uint8_t brightness;       // 5..100 (%)
    uint8_t volume;           // 0..100 (%)
    uint8_t wifi_enabled;     // 0 or 1
    uint8_t ble_enabled;      // 0 or 1
    uint8_t tts_enabled;      // 0 or 1 (offline neural TTS)
    uint8_t sleep_timer_min;  // 0 = OFF, or auto-sleep timeout in minutes (default 30)
    uint8_t ble_peer_valid;   // 0 or 1 (saved external BLE remote)
    uint8_t ble_peer_addr[6];
    uint8_t ble_peer_type;
    char ble_peer_name[32];
    char wifi_ssid[33];
    char wifi_pass[65];
} folo_settings_t;

typedef struct {
    bool valid;
    uint16_t voltage_mv;
    uint8_t soc_pct;
    float temp_c;
} folo_battery_t;

// Opaque handle for Host-managed LVGL widgets
typedef void *folo_ui_obj_t;

#define FOLO_ALIGN_LEFT   0
#define FOLO_ALIGN_CENTER 1
#define FOLO_ALIGN_RIGHT  2

// Stable Host Service Table passed to ELF apps: int folo_app_main(const folo_host_api_t *host)
typedef struct {
    uint32_t api_version;

    // System & timing
    uint32_t (*millis)(void);
    void (*delay_ms)(uint32_t ms);
    uint32_t (*random_u32)(void);
    void (*log_info)(const char *tag, const char *msg);

    // Hardware control & status
    void (*set_brightness)(uint8_t pct);
    uint8_t (*get_brightness)(void);
    void (*set_volume)(uint8_t pct);
    uint8_t (*get_volume)(void);
    void (*get_battery)(folo_battery_t *out);
    bool (*wifi_is_connected)(void);
    bool (*ble_remote_is_connected)(void);
    void (*enter_deep_sleep)(void);

    // Audio (ES8311 @ 16 kHz)
    void (*play_tone)(uint16_t freq_hz, uint16_t duration_ms);
    uint32_t (*audio_sample_rate)(void);
    int (*audio_write_pcm_mono)(const int16_t *samples, size_t count);
    void (*audio_flush_silence)(void);

    // On-device robotic TTS (SAM)
    bool (*tts_is_enabled)(void);
    void (*tts_speak)(const char *text);
    void (*tts_spell)(const char *text);
    void (*tts_stop)(void);
    bool (*tts_is_speaking)(void);

    // Unified input (physical 3-button + BLE remote)
    bool (*poll_input)(folo_app_input_t *out, uint32_t timeout_ms);

    // Persistent key-value storage (NVS)
    int32_t (*kv_get_i32)(const char *ns, const char *key, int32_t default_val);
    bool (*kv_set_i32)(const char *ns, const char *key, int32_t val);

    // Host-backed LVGL UI primitives (safe for 240x320 rounded screen)
    bool (*ui_lock)(uint32_t timeout_ms);
    void (*ui_unlock)(void);
    folo_ui_obj_t (*ui_screen)(void);
    void (*ui_clear)(uint32_t bg_hex);
    folo_ui_obj_t (*ui_box)(folo_ui_obj_t parent, int x, int y, int w, int h,
                            uint32_t bg_hex, uint32_t border_hex, int border_w, int radius);
    folo_ui_obj_t (*ui_label)(folo_ui_obj_t parent, int x, int y, int w,
                              const char *text, uint8_t font_px, uint32_t color_hex, uint8_t align);
    folo_ui_obj_t (*ui_bar)(folo_ui_obj_t parent, int x, int y, int w, int h,
                            int32_t min_v, int32_t max_v, int32_t val,
                            uint32_t bg_hex, uint32_t ind_hex);
    folo_ui_obj_t (*ui_mono_bitmap)(folo_ui_obj_t parent, int x, int y, int w, int h,
                                    const uint8_t *bits_msb, uint32_t fg_hex, uint32_t bg_hex);
    void (*ui_mono_bitmap_set_fg)(folo_ui_obj_t obj, uint32_t fg_hex);
    void (*ui_obj_set_pos)(folo_ui_obj_t obj, int x, int y);
    void (*ui_obj_set_size)(folo_ui_obj_t obj, int w, int h);
    void (*ui_obj_set_hidden)(folo_ui_obj_t obj, bool hidden);
    void (*ui_obj_set_style)(folo_ui_obj_t obj, uint32_t bg_hex, uint32_t border_hex, int border_w);
    void (*ui_obj_clean)(folo_ui_obj_t obj);
    void (*ui_obj_delete)(folo_ui_obj_t obj);
    void (*ui_label_set_text)(folo_ui_obj_t obj, const char *text);
    void (*ui_label_set_color)(folo_ui_obj_t obj, uint32_t color_hex);
    void (*ui_bar_set_value)(folo_ui_obj_t obj, int32_t val);

    // Direct RGB565 LCD canvas blit (LVGL-locked, DMA-safe, byte-swapped for ST7789)
    void (*lcd_fill_rect)(int x, int y, int w, int h, uint16_t rgb565_le);
    void (*lcd_blit_rgb565)(int x, int y, int w, int h, const uint16_t *rgb565_le);

    // Read-only file & directory access on /storage
    int (*fs_list)(const char *dir, char *names_buf, int name_stride, int max_count);
    void *(*fs_open)(const char *path);
    size_t (*fs_read)(void *fp, void *buf, size_t len);
    bool (*fs_seek)(void *fp, long offset, int whence);
    long (*fs_tell)(void *fp);
    size_t (*fs_size)(void *fp);
    void (*fs_close)(void *fp);

    // Power / idle screen control (API v5+)
    void (*set_idle_mode)(uint8_t mode);
    void (*wake_screen)(void);

    // Circular progress ring (lv_arc, API v6+)
    folo_ui_obj_t (*ui_arc)(folo_ui_obj_t parent, int x, int y, int size, int width,
                            int32_t min_v, int32_t max_v, int32_t val,
                            uint32_t bg_hex, uint32_t ind_hex);
    void (*ui_arc_set_value)(folo_ui_obj_t obj, int32_t val);
    void (*ui_arc_set_color)(folo_ui_obj_t obj, uint32_t ind_hex);
} folo_host_api_t;

typedef int (*folo_app_entry_fn)(const folo_host_api_t *host);

const folo_host_api_t *folo_host_get_api(void);

#ifdef __cplusplus
}
#endif

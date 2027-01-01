#include "svc_app_runtime.h"
#include "svc_elf_loader.h"
#include "bsp_display.h"
#include "bsp_audio.h"
#include "bsp_i2c.h"
#include "svc_wifi.h"
#include "svc_ble_hid.h"
#include "svc_settings.h"
#include "svc_tts.h"
#include "ui_host.h"
#include "folo_fonts.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <dirent.h>
#include <sys/stat.h>
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "nvs.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"

static const char *TAG = "app_rt";

static QueueHandle_t s_btn_q = NULL;
static QueueHandle_t s_rem_q = NULL;
static folo_global_remote_cb_t s_global_rem_cb = NULL;
static folo_sleep_cb_t s_sleep_cb = NULL;

static lv_obj_t *s_host_scr = NULL;
static lv_obj_t *s_app_scr = NULL;
static uint8_t s_idle_mode = FOLO_IDLE_DEEP_SLEEP;

// ---- System helpers ----
static uint32_t rt_millis(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

static void rt_delay_ms(uint32_t ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

static uint32_t rt_random_u32(void)
{
    return esp_random();
}

static void rt_log_info(const char *tag, const char *msg)
{
    ESP_LOGI(tag ? tag : "elf_app", "%s", msg ? msg : "");
}

static void rt_enter_deep_sleep(void)
{
    if (s_sleep_cb) s_sleep_cb();
}

static void rt_set_idle_mode(uint8_t mode)
{
    s_idle_mode = (mode == FOLO_IDLE_SCREEN_OFF) ? FOLO_IDLE_SCREEN_OFF : FOLO_IDLE_DEEP_SLEEP;
    svc_sleep_timer_kick();
    if (s_idle_mode == FOLO_IDLE_DEEP_SLEEP && bsp_display_is_screen_off()) {
        bsp_display_set_screen_off(false);
    }
}

static void rt_wake_screen(void)
{
    svc_sleep_timer_kick();
    if (bsp_display_is_screen_off()) {
        bsp_display_set_screen_off(false);
    }
}

// ---- Unified Input Polling (3-button ADC + BLE remote) ----
static bool rt_poll_input(folo_app_input_t *out, uint32_t timeout_ms)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));

    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000LL;
    while (1) {
        folo_btn_evt_t bevt;
        if (s_btn_q && xQueueReceive(s_btn_q, &bevt, 0) == pdTRUE) {
            svc_sleep_timer_kick();
            bsp_pm_cpu_boost(1200);
            if (bsp_display_is_screen_off()) {
                bsp_display_set_screen_off(false);
                continue;
            }
            out->repeat = (bevt.type == FOLO_BTN_EVT_REPEAT);
            out->long_press = (bevt.type == FOLO_BTN_EVT_LONG_PRESS);
            if (bevt.id == FOLO_BTN_UP) {
                out->key = FOLO_IN_UP;
                return true;
            } else if (bevt.id == FOLO_BTN_DOWN) {
                out->key = FOLO_IN_DOWN;
                return true;
            } else if (bevt.id == FOLO_BTN_OK) {
                out->key = out->long_press ? FOLO_IN_BACK : FOLO_IN_OK;
                return true;
            }
        }

        folo_remote_action_t ract;
        if (s_rem_q && xQueueReceive(s_rem_q, &ract, 0) == pdTRUE) {
            svc_sleep_timer_kick();
            bsp_pm_cpu_boost(1200);
            if (bsp_display_is_screen_off()) {
                bsp_display_set_screen_off(false);
                continue;
            }
            out->from_remote = true;
            switch (ract) {
            case FOLO_REM_ACT_UP:    out->key = FOLO_IN_UP;    return true;
            case FOLO_REM_ACT_DOWN:  out->key = FOLO_IN_DOWN;  return true;
            case FOLO_REM_ACT_LEFT:  out->key = FOLO_IN_LEFT;  return true;
            case FOLO_REM_ACT_RIGHT: out->key = FOLO_IN_RIGHT; return true;
            case FOLO_REM_ACT_OK:    out->key = FOLO_IN_OK;    return true;
            case FOLO_REM_ACT_HOME:  out->key = FOLO_IN_BACK;  return true;
            case FOLO_REM_ACT_VOL_UP:
            case FOLO_REM_ACT_VOL_DOWN:
            case FOLO_REM_ACT_MUTE:
            case FOLO_REM_ACT_BRIGHT_UP:
            case FOLO_REM_ACT_BRIGHT_DOWN:
            case FOLO_REM_ACT_SLEEP:
                if (s_global_rem_cb) s_global_rem_cb(ract);
                break;
            default:
                break;
            }
        }

        if (svc_sleep_timer_expired()) {
            if (s_idle_mode == FOLO_IDLE_SCREEN_OFF) {
                if (!bsp_display_is_screen_off()) {
                    bsp_display_set_screen_off(true);
                }
            } else {
                rt_enter_deep_sleep();
            }
        }

        int64_t now = esp_timer_get_time();
        if (now >= deadline) return false;
        uint32_t rem_ms = (uint32_t)((deadline - now) / 1000LL);
        if (rem_ms > 10) rem_ms = 10;
        if (rem_ms < 1) rem_ms = 1;
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(rem_ms));
    }
}

// ---- Persistent KV (NVS) ----
static int32_t rt_kv_get_i32(const char *ns, const char *key, int32_t default_val)
{
    if (!ns || !key) return default_val;
    nvs_handle_t h;
    if (nvs_open(ns, NVS_READONLY, &h) != ESP_OK) return default_val;
    int32_t val = default_val;
    nvs_get_i32(h, key, &val);
    nvs_close(h);
    return val;
}

static bool rt_kv_set_i32(const char *ns, const char *key, int32_t val)
{
    if (!ns || !key) return false;
    nvs_handle_t h;
    if (nvs_open(ns, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t e1 = nvs_set_i32(h, key, val);
    esp_err_t e2 = (e1 == ESP_OK) ? nvs_commit(h) : e1;
    nvs_close(h);
    return (e2 == ESP_OK);
}

// ---- Host-backed LVGL UI Primitives ----
static const lv_font_t *pick_font(uint8_t px)
{
    if (px >= 32) return &folo_font_36;
    if (px >= 16) return &folo_font_16;
    if (px >= 14) return &folo_font_14;
    return &folo_font_12;
}

static bool rt_ui_lock(uint32_t timeout_ms)
{
    return lvgl_port_lock(timeout_ms);
}

static void rt_ui_unlock(void)
{
    lvgl_port_unlock();
}

static folo_ui_obj_t rt_ui_screen(void)
{
    return (folo_ui_obj_t)s_app_scr;
}

static void rt_ui_clear(uint32_t bg_hex)
{
    if (!s_app_scr) return;
    lv_obj_clean(s_app_scr);
    lv_obj_set_style_bg_color(s_app_scr, lv_color_hex(bg_hex), 0);
    lv_obj_set_style_bg_opa(s_app_scr, LV_OPA_COVER, 0);
    bsp_display_mark_lvgl_dirty();
}

static folo_ui_obj_t rt_ui_box(folo_ui_obj_t parent, int x, int y, int w, int h,
                               uint32_t bg_hex, uint32_t border_hex, int border_w, int radius)
{
    lv_obj_t *p = parent ? (lv_obj_t *)parent : s_app_scr;
    if (!p) return NULL;
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(bg_hex), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(o, lv_color_hex(border_hex), 0);
    lv_obj_set_style_border_width(o, border_w, 0);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_scrollable(o, false);
    return (folo_ui_obj_t)o;
}

static folo_ui_obj_t rt_ui_label(folo_ui_obj_t parent, int x, int y, int w,
                                 const char *text, uint8_t font_px, uint32_t color_hex, uint8_t align)
{
    lv_obj_t *p = parent ? (lv_obj_t *)parent : s_app_scr;
    if (!p) return NULL;
    lv_obj_t *lbl = lv_label_create(p);
    lv_label_set_text(lbl, text ? text : "");
    lv_obj_set_style_text_font(lbl, pick_font(font_px), 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(color_hex), 0);
    lv_obj_set_pos(lbl, x, y);
    if (w > 0) {
        lv_obj_set_width(lbl, w);
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
    }
    lv_text_align_t ta = LV_TEXT_ALIGN_LEFT;
    if (align == FOLO_ALIGN_CENTER) ta = LV_TEXT_ALIGN_CENTER;
    else if (align == FOLO_ALIGN_RIGHT) ta = LV_TEXT_ALIGN_RIGHT;
    lv_obj_set_style_text_align(lbl, ta, 0);
    return (folo_ui_obj_t)lbl;
}

static folo_ui_obj_t rt_ui_bar(folo_ui_obj_t parent, int x, int y, int w, int h,
                               int32_t min_v, int32_t max_v, int32_t val,
                               uint32_t bg_hex, uint32_t ind_hex)
{
    lv_obj_t *p = parent ? (lv_obj_t *)parent : s_app_scr;
    if (!p) return NULL;
    lv_obj_t *bar = lv_bar_create(p);
    lv_obj_set_pos(bar, x, y);
    lv_obj_set_size(bar, w, h);
    lv_bar_set_range(bar, min_v, max_v);
    lv_bar_set_value(bar, val, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(bar, lv_color_hex(bg_hex), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(bar, h / 2, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar, lv_color_hex(ind_hex), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(bar, h / 2, LV_PART_INDICATOR);
    return (folo_ui_obj_t)bar;
}

typedef struct {
    lv_image_dsc_t dsc;
    uint16_t *pixels;
    uint8_t *bits_copy;
    int w;
    int h;
    uint32_t bg_hex;
} mono_bmp_ctx_t;

static uint16_t hex_to_rgb565(uint32_t hex)
{
    uint16_t r = (uint16_t)((hex >> 16) & 0xFF);
    uint16_t g = (uint16_t)((hex >> 8) & 0xFF);
    uint16_t b = (uint16_t)(hex & 0xFF);
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static void mono_bmp_render(mono_bmp_ctx_t *ctx, uint32_t fg_hex)
{
    uint16_t fg = hex_to_rgb565(fg_hex);
    uint16_t bg = hex_to_rgb565(ctx->bg_hex);
    int row_bytes = (ctx->w + 7) / 8;
    for (int y = 0; y < ctx->h; y++) {
        for (int x = 0; x < ctx->w; x++) {
            uint8_t b = ctx->bits_copy[y * row_bytes + (x >> 3)];
            bool on = (b & (0x80U >> (x & 7))) != 0;
            ctx->pixels[y * ctx->w + x] = on ? fg : bg;
        }
    }
}

static void mono_bmp_delete_cb(lv_event_t *e)
{
    mono_bmp_ctx_t *ctx = (mono_bmp_ctx_t *)lv_event_get_user_data(e);
    if (ctx) {
        free(ctx->pixels);
        free(ctx->bits_copy);
        free(ctx);
    }
}

static folo_ui_obj_t rt_ui_mono_bitmap(folo_ui_obj_t parent, int x, int y, int w, int h,
                                       const uint8_t *bits_msb, uint32_t fg_hex, uint32_t bg_hex)
{
    lv_obj_t *p = parent ? (lv_obj_t *)parent : s_app_scr;
    if (!p || !bits_msb || w <= 0 || h <= 0 || w > 128 || h > 128) return NULL;

    size_t row_bytes = (size_t)((w + 7) / 8);
    size_t bits_len = row_bytes * (size_t)h;
    size_t pix_bytes = (size_t)w * (size_t)h * sizeof(uint16_t);

    mono_bmp_ctx_t *ctx = (mono_bmp_ctx_t *)calloc(1, sizeof(*ctx));
    uint16_t *pixels = (uint16_t *)malloc(pix_bytes);
    uint8_t *bits_copy = (uint8_t *)malloc(bits_len);
    if (!ctx || !pixels || !bits_copy) {
        free(ctx);
        free(pixels);
        free(bits_copy);
        return NULL;
    }

    memcpy(bits_copy, bits_msb, bits_len);
    ctx->pixels = pixels;
    ctx->bits_copy = bits_copy;
    ctx->w = w;
    ctx->h = h;
    ctx->bg_hex = bg_hex;
    ctx->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    ctx->dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    ctx->dsc.header.w = (uint32_t)w;
    ctx->dsc.header.h = (uint32_t)h;
    ctx->dsc.header.stride = (uint32_t)(w * 2);
    ctx->dsc.data_size = (uint32_t)pix_bytes;
    ctx->dsc.data = (const uint8_t *)pixels;

    mono_bmp_render(ctx, fg_hex);

    lv_obj_t *img = lv_image_create(p);
    lv_image_set_src(img, &ctx->dsc);
    lv_obj_set_pos(img, x, y);
    lv_obj_set_user_data(img, ctx);
    lv_obj_add_event_cb(img, mono_bmp_delete_cb, LV_EVENT_DELETE, ctx);
    return (folo_ui_obj_t)img;
}

static void rt_ui_mono_bitmap_set_fg(folo_ui_obj_t obj, uint32_t fg_hex)
{
    if (!obj) return;
    lv_obj_t *img = (lv_obj_t *)obj;
    mono_bmp_ctx_t *ctx = (mono_bmp_ctx_t *)lv_obj_get_user_data(img);
    if (!ctx) return;
    mono_bmp_render(ctx, fg_hex);
    lv_obj_invalidate(img);
}

static void rt_ui_obj_set_pos(folo_ui_obj_t obj, int x, int y)
{
    if (obj) lv_obj_set_pos((lv_obj_t *)obj, x, y);
}

static void rt_ui_obj_set_size(folo_ui_obj_t obj, int w, int h)
{
    if (obj) lv_obj_set_size((lv_obj_t *)obj, w, h);
}

static void rt_ui_obj_set_hidden(folo_ui_obj_t obj, bool hidden)
{
    if (obj) lv_obj_set_hidden((lv_obj_t *)obj, hidden);
}

static void rt_ui_obj_set_style(folo_ui_obj_t obj, uint32_t bg_hex, uint32_t border_hex, int border_w)
{
    if (!obj) return;
    lv_obj_t *o = (lv_obj_t *)obj;
    lv_obj_set_style_bg_color(o, lv_color_hex(bg_hex), 0);
    lv_obj_set_style_border_color(o, lv_color_hex(border_hex), 0);
    lv_obj_set_style_border_width(o, border_w, 0);
}

static void rt_ui_obj_clean(folo_ui_obj_t obj)
{
    if (obj) lv_obj_clean((lv_obj_t *)obj);
}

static void rt_ui_obj_delete(folo_ui_obj_t obj)
{
    if (obj) lv_obj_delete((lv_obj_t *)obj);
}

static void rt_ui_label_set_text(folo_ui_obj_t obj, const char *text)
{
    if (obj) lv_label_set_text((lv_obj_t *)obj, text ? text : "");
}

static void rt_ui_label_set_color(folo_ui_obj_t obj, uint32_t color_hex)
{
    if (obj) lv_obj_set_style_text_color((lv_obj_t *)obj, lv_color_hex(color_hex), 0);
}

static void rt_ui_bar_set_value(folo_ui_obj_t obj, int32_t val)
{
    if (obj) lv_bar_set_value((lv_obj_t *)obj, val, LV_ANIM_OFF);
}

static folo_ui_obj_t rt_ui_arc(folo_ui_obj_t parent, int x, int y, int size, int width,
                               int32_t min_v, int32_t max_v, int32_t val,
                               uint32_t bg_hex, uint32_t ind_hex)
{
    lv_obj_t *p = parent ? (lv_obj_t *)parent : s_app_scr;
    if (!p) return NULL;
    lv_obj_t *arc = lv_arc_create(p);
    lv_obj_set_pos(arc, x, y);
    lv_obj_set_size(arc, size, size);
    lv_arc_set_rotation(arc, 270);
    lv_arc_set_bg_angles(arc, 0, 360);
    lv_arc_set_range(arc, min_v, max_v);
    lv_arc_set_value(arc, val);
    lv_obj_remove_style(arc, NULL, LV_PART_KNOB);
    lv_obj_set_style_arc_width(arc, width, LV_PART_MAIN);
    lv_obj_set_style_arc_color(arc, lv_color_hex(bg_hex), LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, width, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, lv_color_hex(ind_hex), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);
    return (folo_ui_obj_t)arc;
}

static void rt_ui_arc_set_value(folo_ui_obj_t obj, int32_t val)
{
    if (obj) lv_arc_set_value((lv_obj_t *)obj, val);
}

static void rt_ui_arc_set_color(folo_ui_obj_t obj, uint32_t ind_hex)
{
    if (obj) lv_obj_set_style_arc_color((lv_obj_t *)obj, lv_color_hex(ind_hex), LV_PART_INDICATOR);
}

// ---- Read-only Storage FS Helpers for ELF Apps ----
static int rt_fs_list(const char *dir, char *names_buf, int name_stride, int max_count)
{
    if (!dir || !names_buf || name_stride < 4 || max_count <= 0) return 0;
    DIR *d = opendir(dir);
    if (!d) return 0;

    int count = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && count < max_count) {
        if (ent->d_name[0] == '.') continue;
        char *dst = names_buf + (size_t)count * (size_t)name_stride;
        snprintf(dst, (size_t)name_stride, "%s", ent->d_name);
        count++;
    }
    closedir(d);

    // Simple alphabetical sort
    for (int i = 0; i < count; i++) {
        for (int j = i + 1; j < count; j++) {
            char *a = names_buf + (size_t)i * (size_t)name_stride;
            char *b = names_buf + (size_t)j * (size_t)name_stride;
            if (strcmp(a, b) > 0) {
                for (int k = 0; k < name_stride; k++) {
                    char t = a[k];
                    a[k] = b[k];
                    b[k] = t;
                }
            }
        }
    }
    return count;
}

static void *rt_fs_open(const char *path)
{
    if (!path || !path[0]) return NULL;
    return (void *)fopen(path, "rb");
}

static size_t rt_fs_read(void *fp, void *buf, size_t len)
{
    if (!fp || !buf || len == 0) return 0;
    return fread(buf, 1, len, (FILE *)fp);
}

static bool rt_fs_seek(void *fp, long offset, int whence)
{
    if (!fp) return false;
    return fseek((FILE *)fp, offset, whence) == 0;
}

static long rt_fs_tell(void *fp)
{
    if (!fp) return -1;
    return ftell((FILE *)fp);
}

static size_t rt_fs_size(void *fp)
{
    if (!fp) return 0;
    FILE *f = (FILE *)fp;
    long cur = ftell(f);
    if (fseek(f, 0, SEEK_END) != 0) return 0;
    long sz = ftell(f);
    if (cur >= 0) fseek(f, cur, SEEK_SET);
    return sz > 0 ? (size_t)sz : 0;
}

static void rt_fs_close(void *fp)
{
    if (fp) fclose((FILE *)fp);
}

static const folo_host_api_t s_host_api = {
    .api_version             = FOLO_HOST_API_VERSION,
    .millis                  = rt_millis,
    .delay_ms                = rt_delay_ms,
    .random_u32              = rt_random_u32,
    .log_info                = rt_log_info,
    .set_brightness          = bsp_display_set_brightness,
    .get_brightness          = bsp_display_get_brightness,
    .set_volume              = bsp_audio_set_volume,
    .get_volume              = bsp_audio_get_volume,
    .get_battery             = bsp_battery_read,
    .wifi_is_connected       = svc_wifi_is_connected,
    .ble_remote_is_connected = svc_ble_hid_is_connected,
    .enter_deep_sleep        = rt_enter_deep_sleep,
    .play_tone               = bsp_audio_play_tone,
    .audio_sample_rate       = bsp_audio_get_sample_rate,
    .audio_write_pcm_mono    = bsp_audio_write_pcm_mono,
    .audio_flush_silence     = bsp_audio_flush_silence,
    .tts_is_enabled          = svc_tts_is_enabled,
    .tts_speak               = svc_tts_speak,
    .tts_spell               = svc_tts_spell,
    .tts_stop                = svc_tts_stop,
    .tts_is_speaking         = svc_tts_is_speaking,
    .poll_input              = rt_poll_input,
    .kv_get_i32              = rt_kv_get_i32,
    .kv_set_i32              = rt_kv_set_i32,
    .ui_lock                 = rt_ui_lock,
    .ui_unlock               = rt_ui_unlock,
    .ui_screen               = rt_ui_screen,
    .ui_clear                = rt_ui_clear,
    .ui_box                  = rt_ui_box,
    .ui_label                = rt_ui_label,
    .ui_bar                  = rt_ui_bar,
    .ui_mono_bitmap          = rt_ui_mono_bitmap,
    .ui_mono_bitmap_set_fg   = rt_ui_mono_bitmap_set_fg,
    .ui_obj_set_pos          = rt_ui_obj_set_pos,
    .ui_obj_set_size         = rt_ui_obj_set_size,
    .ui_obj_set_hidden       = rt_ui_obj_set_hidden,
    .ui_obj_set_style        = rt_ui_obj_set_style,
    .ui_obj_clean            = rt_ui_obj_clean,
    .ui_obj_delete           = rt_ui_obj_delete,
    .ui_label_set_text       = rt_ui_label_set_text,
    .ui_label_set_color      = rt_ui_label_set_color,
    .ui_bar_set_value        = rt_ui_bar_set_value,
    .lcd_fill_rect           = bsp_display_fill_rect,
    .lcd_blit_rgb565         = bsp_display_blit_rgb565,
    .fs_list                 = rt_fs_list,
    .fs_open                 = rt_fs_open,
    .fs_read                 = rt_fs_read,
    .fs_seek                 = rt_fs_seek,
    .fs_tell                 = rt_fs_tell,
    .fs_size                 = rt_fs_size,
    .fs_close                = rt_fs_close,
    .set_idle_mode           = rt_set_idle_mode,
    .wake_screen             = rt_wake_screen,
    .ui_arc                  = rt_ui_arc,
    .ui_arc_set_value        = rt_ui_arc_set_value,
    .ui_arc_set_color        = rt_ui_arc_set_color,
};

const folo_host_api_t *folo_host_get_api(void)
{
    return &s_host_api;
}

void svc_app_runtime_init(QueueHandle_t btn_q, QueueHandle_t rem_q,
                          folo_global_remote_cb_t global_rem_cb,
                          folo_sleep_cb_t sleep_cb)
{
    s_btn_q = btn_q;
    s_rem_q = rem_q;
    s_global_rem_cb = global_rem_cb;
    s_sleep_cb = sleep_cb;
}

esp_err_t svc_app_launch(const char *elf_path)
{
    if (!elf_path || !elf_path[0]) return ESP_ERR_INVALID_ARG;

    // Inspect ELF `.folo_meta` before launch to decide whether Wi-Fi should be suspended
    folo_app_meta_t meta;
    bool has_meta = svc_elf_read_meta(elf_path, &meta);
    bool needs_wifi = has_meta && ((meta.flags & FOLO_APP_CAP_WIFI) != 0);
    ESP_LOGI(TAG, "Launch '%s' (meta=%s, name='%s', flags=0x%02x, wifi=%s)",
             elf_path, has_meta ? "ok" : "none",
             has_meta ? meta.name : "", (unsigned)meta.flags,
             needs_wifi ? "KEEP" : "SUSPEND");

    bool wifi_suspended = false;
    if (!needs_wifi) {
        wifi_suspended = svc_wifi_suspend_for_app();
    }

    // Drain any stale queued input before starting app
    folo_btn_evt_t bevt;
    folo_remote_action_t ract;
    while (s_btn_q && xQueueReceive(s_btn_q, &bevt, 0) == pdTRUE) {}
    while (s_rem_q && xQueueReceive(s_rem_q, &ract, 0) == pdTRUE) {}

    // Create isolated pure-black app screen
    if (!lvgl_port_lock(500)) {
        if (wifi_suspended) svc_wifi_resume_from_app();
        return ESP_ERR_TIMEOUT;
    }
    s_host_scr = lv_screen_active();
    s_app_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_app_scr, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_app_scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_app_scr, false);
    lv_screen_load(s_app_scr);
    lvgl_port_unlock();

    // Boost task priority above LVGL(2)/CLI(3)/Buttons(5) while ELF runs so PCM audio never starves
    UBaseType_t orig_prio = uxTaskPriorityGet(NULL);
    vTaskPrioritySet(NULL, 6);

    int rc = 0;
    s_idle_mode = FOLO_IDLE_DEEP_SLEEP;
    bsp_display_set_screen_off(false);
    svc_tts_stop();
    esp_err_t err = svc_elf_run_file(elf_path, &s_host_api, &rc);

    s_idle_mode = FOLO_IDLE_DEEP_SLEEP;
    bsp_display_set_screen_off(false);
    svc_tts_stop();
    vTaskPrioritySet(NULL, orig_prio);

    bsp_audio_flush_silence();

    // Restore Host OS screen & free all app LVGL widgets before resuming Wi-Fi
    if (lvgl_port_lock(500)) {
        if (s_host_scr) lv_screen_load(s_host_scr);
        if (s_app_scr) {
            lv_obj_delete(s_app_scr);
            s_app_scr = NULL;
        }
        lvgl_port_unlock();
    }

    if (wifi_suspended) {
        svc_wifi_resume_from_app();
    }

    // Drain stale inputs after app exit
    while (s_btn_q && xQueueReceive(s_btn_q, &bevt, 0) == pdTRUE) {}
    while (s_rem_q && xQueueReceive(s_rem_q, &ract, 0) == pdTRUE) {}

    ui_host_request_redraw();
    ui_host_announce_view();
    ESP_LOGI(TAG, "App '%s' finished (err=%s, rc=%d)", elf_path, esp_err_to_name(err), rc);
    return err;
}

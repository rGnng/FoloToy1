#include "bsp_display.h"
#include "board_pins.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/spi_master.h"
#include "driver/ledc.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lvgl_port.h"
#include "esp_pm.h"
#include "esp_timer.h"
#include "esp_attr.h"
#include "esp_log.h"

static const char *TAG = "bsp_disp";

#define LCD_SPI_HZ          (80 * 1000 * 1000)
#define LVGL_BUF_LINES      12
#define BLIT_BUF_PIXELS     (FOLO_LCD_H_RES * 16)

static DMA_ATTR uint16_t s_blit_buf[BLIT_BUF_PIXELS];
static volatile bool s_lvgl_dirty = true;

typedef struct {
    uint8_t cmd;
    uint8_t data[16];
    uint8_t len;
    uint16_t delay_ms;
} st7789_cmd_t;

static const st7789_cmd_t s_init_cmds[] = {
    {0xB2, {0x05, 0x05, 0x00, 0x33, 0x33}, 5, 0},
    {0xB7, {0x35}, 1, 0},
    {0xBB, {0x21}, 1, 0},
    {0xC0, {0x2C}, 1, 0},
    {0xC2, {0x01}, 1, 0},
    {0xC3, {0x0B}, 1, 0},
    {0xC4, {0x20}, 1, 0},
    {0xC6, {0x0F}, 1, 0},
    {0xD0, {0xA7, 0xA1}, 2, 0},
    {0xD0, {0xA4, 0xA1}, 2, 0},
    {0xD6, {0xA1}, 1, 0},
    {0xE0, {0xD0, 0x04, 0x08, 0x0A, 0x09, 0x05, 0x2D, 0x43, 0x49, 0x09, 0x16, 0x15, 0x26, 0x2B}, 14, 0},
    {0xE1, {0xD0, 0x03, 0x09, 0x0A, 0x0A, 0x06, 0x2E, 0x44, 0x40, 0x3A, 0x15, 0x15, 0x26, 0x2A}, 14, 10},
};

static esp_lcd_panel_io_handle_t s_io = NULL;
static esp_lcd_panel_handle_t s_panel = NULL;
static lv_display_t *s_lv_disp = NULL;
static uint8_t s_brightness_pct = 75;
static bool s_screen_off = false;
#if CONFIG_PM_ENABLE
static esp_pm_lock_handle_t s_disp_pm_lock = NULL;
static bool s_disp_pm_held = false;
static esp_pm_lock_handle_t s_cpu_boost_lock = NULL;
static esp_timer_handle_t s_boost_timer = NULL;
static portMUX_TYPE s_boost_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_cpu_boost_held = false;
static int64_t s_last_boost_restart_us = 0;

static void cpu_boost_timer_cb(void *arg)
{
    (void)arg;
    bool release = false;
    portENTER_CRITICAL(&s_boost_mux);
    if (s_cpu_boost_held) {
        s_cpu_boost_held = false;
        release = true;
    }
    portEXIT_CRITICAL(&s_boost_mux);
    if (release && s_cpu_boost_lock) {
        esp_pm_lock_release(s_cpu_boost_lock);
    }
}

static void cpu_boost_release_now(void)
{
    if (s_boost_timer) esp_timer_stop(s_boost_timer);
    cpu_boost_timer_cb(NULL);
}
#endif

void bsp_pm_cpu_boost(uint32_t duration_ms)
{
#if CONFIG_PM_ENABLE
    if (!s_cpu_boost_lock || !s_boost_timer) return;
    if (duration_ms < 200) duration_ms = 200;

    bool acquire = false;
    int64_t now = esp_timer_get_time();
    bool restart_timer = false;

    portENTER_CRITICAL(&s_boost_mux);
    if (!s_cpu_boost_held) {
        s_cpu_boost_held = true;
        acquire = true;
        restart_timer = true;
        s_last_boost_restart_us = now;
    } else if (now - s_last_boost_restart_us >= 250000LL) {
        restart_timer = true;
        s_last_boost_restart_us = now;
    }
    portEXIT_CRITICAL(&s_boost_mux);

    if (acquire) {
        esp_pm_lock_acquire(s_cpu_boost_lock);
    }
    if (restart_timer) {
        esp_timer_stop(s_boost_timer);
        esp_timer_start_once(s_boost_timer, (uint64_t)duration_ms * 1000ULL);
    }
#else
    (void)duration_ms;
#endif
}

static void disp_pm_hold(bool hold)
{
#if CONFIG_PM_ENABLE
    if (!s_disp_pm_lock) return;
    if (hold && !s_disp_pm_held) {
        esp_pm_lock_acquire(s_disp_pm_lock);
        s_disp_pm_held = true;
    } else if (!hold && s_disp_pm_held) {
        esp_pm_lock_release(s_disp_pm_lock);
        s_disp_pm_held = false;
    }
#else
    (void)hold;
#endif
}

esp_err_t bsp_display_init(uint8_t initial_brightness_pct)
{
    if (s_lv_disp) return ESP_OK;

    // Release deep-sleep hold on backlight pin before reconfiguring LEDC
    gpio_hold_dis(FOLO_LCD_PIN_BL);

#if CONFIG_PM_ENABLE
    if (!s_disp_pm_lock) {
        esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "disp_bl", &s_disp_pm_lock);
    }
    if (!s_cpu_boost_lock) {
        esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "cpu_boost", &s_cpu_boost_lock);
    }
    if (!s_boost_timer) {
        esp_timer_create_args_t bargs = {
            .callback = cpu_boost_timer_cb,
            .name = "cpu_boost",
        };
        esp_timer_create(&bargs, &s_boost_timer);
    }
    disp_pm_hold(true);
    bsp_pm_cpu_boost(2500); // Keep boot snappy at 160 MHz
#endif

    // Backlight LEDC PWM (10-bit @ 5kHz, XTAL clock so DFS never changes PWM freq)
    ledc_timer_config_t bl_timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 5000,
        .clk_cfg = LEDC_USE_XTAL_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&bl_timer));

    ledc_channel_config_t bl_ch = {
        .gpio_num = FOLO_LCD_PIN_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
        .hpoint = 0,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&bl_ch));

    spi_bus_config_t buscfg = {
        .mosi_io_num = FOLO_LCD_PIN_MOSI,
        .miso_io_num = -1,
        .sclk_io_num = FOLO_LCD_PIN_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = FOLO_LCD_H_RES * LVGL_BUF_LINES * sizeof(uint16_t),
    };
    ESP_ERROR_CHECK(spi_bus_initialize(FOLO_LCD_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num = FOLO_LCD_PIN_DC,
        .cs_gpio_num = FOLO_LCD_PIN_CS,
        .pclk_hz = LCD_SPI_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 10,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)FOLO_LCD_SPI_HOST, &io_cfg, &s_io));

    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = FOLO_LCD_PIN_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(s_io, &panel_cfg, &s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, false));

    for (size_t i = 0; i < sizeof(s_init_cmds) / sizeof(s_init_cmds[0]); i++) {
        ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(s_io, s_init_cmds[i].cmd,
                                                  s_init_cmds[i].data, s_init_cmds[i].len));
        if (s_init_cmds[i].delay_ms > 0) {
            vTaskDelay(pdMS_TO_TICKS(s_init_cmds[i].delay_ms));
        }
    }
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(s_panel, true));
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(s_panel, 0, 0));

    // Initialize LVGL port with lean task stack (5KB) and single 12-line DMA draw buffer (5.76KB)
    lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    lvgl_cfg.task_stack = 5120;
    lvgl_cfg.task_priority = 4;
    ESP_ERROR_CHECK(lvgl_port_init(&lvgl_cfg));

    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = s_io,
        .panel_handle = s_panel,
        .buffer_size = FOLO_LCD_H_RES * LVGL_BUF_LINES,
        .double_buffer = false,
        .hres = FOLO_LCD_H_RES,
        .vres = FOLO_LCD_V_RES,
        .monochrome = false,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .rotation = {
            .swap_xy = false,
            .mirror_x = false,
            .mirror_y = false,
        },
        .flags = {
            .buff_dma = true,
            .swap_bytes = true,
        },
    };
    s_lv_disp = lvgl_port_add_disp(&disp_cfg);
    if (!s_lv_disp) {
        ESP_LOGE(TAG, "lvgl_port_add_disp failed");
        return ESP_FAIL;
    }

    // Set root screen pure black immediately so rounded corners disappear cleanly
    if (lvgl_port_lock(0)) {
        lv_obj_t *scr = lv_screen_active();
        lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0);
        lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
        lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
        lvgl_port_unlock();
    }

    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, true));
    bsp_display_set_brightness(initial_brightness_pct);
    ESP_LOGI(TAG, "ST7789 + LVGL 9 ready (%dx%d @ %dMHz, buf=%uB, BL=%u%%)",
             FOLO_LCD_H_RES, FOLO_LCD_V_RES, LCD_SPI_HZ / 1000000,
             (unsigned)(FOLO_LCD_H_RES * LVGL_BUF_LINES * 2), s_brightness_pct);
    return ESP_OK;
}

lv_display_t *bsp_display_get_lvgl(void)
{
    return s_lv_disp;
}

static void apply_backlight_hw(uint8_t pct)
{
    uint32_t duty = 0;
    if (pct > 0) {
        duty = 20 + ((uint32_t)pct * (uint32_t)pct * 1003) / 10000;
        if (duty > 1023) duty = 1023;
    }
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

void bsp_display_set_brightness(uint8_t pct)
{
    if (pct > 100) pct = 100;
    s_brightness_pct = pct;
    if (!s_screen_off) {
        apply_backlight_hw(pct);
    }
}

uint8_t bsp_display_get_brightness(void)
{
    return s_brightness_pct;
}

void bsp_display_set_screen_off(bool off)
{
    if (s_screen_off == off) return;
    s_screen_off = off;
    if (off) {
        apply_backlight_hw(0);
        if (s_panel && s_io && lvgl_port_lock(150)) {
            esp_lcd_panel_disp_on_off(s_panel, false);
            esp_lcd_panel_io_tx_param(s_io, 0x10, NULL, 0); // ST7789 SLPIN (<0.1mA)
            vTaskDelay(pdMS_TO_TICKS(5));
            lvgl_port_unlock();
        }
        disp_pm_hold(false); // Allow automatic light sleep while screen is blanked
#if CONFIG_PM_ENABLE
        cpu_boost_release_now();
#endif
        ESP_LOGI(TAG, "Screen blanked + SLPIN (active timer idle mode)");
    } else {
        disp_pm_hold(true);
        bsp_pm_cpu_boost(1200);
        if (s_panel && s_io && lvgl_port_lock(150)) {
            esp_lcd_panel_io_tx_param(s_io, 0x11, NULL, 0); // ST7789 SLPOUT
            vTaskDelay(pdMS_TO_TICKS(120));
            esp_lcd_panel_disp_on_off(s_panel, true);
            lvgl_port_unlock();
        }
        apply_backlight_hw(s_brightness_pct);
        ESP_LOGI(TAG, "Screen woken + SLPOUT (BL=%u%%)", s_brightness_pct);
    }
}

bool bsp_display_is_screen_off(void)
{
    return s_screen_off;
}

static inline uint16_t swap16(uint16_t v)
{
    return (uint16_t)((v >> 8) | (v << 8));
}

void bsp_display_mark_lvgl_dirty(void)
{
    s_lvgl_dirty = true;
}

static inline void flush_lvgl_if_dirty_locked(void)
{
    if (s_lvgl_dirty && s_lv_disp && s_io) {
        s_lvgl_dirty = false;
        lv_refr_now(s_lv_disp);
        esp_lcd_panel_io_tx_param(s_io, 0x00, NULL, 0);
    }
}

void bsp_display_fill_rect(int x, int y, int w, int h, uint16_t rgb565_le)
{
    if (!s_panel || !s_io || w <= 0 || h <= 0) return;
    bsp_pm_cpu_boost(1200);
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w;
    int y1 = y + h;
    if (x1 > FOLO_LCD_H_RES) x1 = FOLO_LCD_H_RES;
    if (y1 > FOLO_LCD_V_RES) y1 = FOLO_LCD_V_RES;
    int cw = x1 - x0;
    int ch = y1 - y0;
    if (cw <= 0 || ch <= 0) return;

    uint16_t be = swap16(rgb565_le);
    int max_lines = BLIT_BUF_PIXELS / cw;
    if (max_lines < 1) max_lines = 1;
    if (max_lines > ch) max_lines = ch;

    if (!lvgl_port_lock(200)) return;
    flush_lvgl_if_dirty_locked();
    int fill_px = cw * max_lines;
    for (int i = 0; i < fill_px; i++) s_blit_buf[i] = be;

    for (int cy = y0; cy < y1; cy += max_lines) {
        int lines = y1 - cy;
        if (lines > max_lines) lines = max_lines;
        esp_lcd_panel_draw_bitmap(s_panel, x0, cy, x1, cy + lines, s_blit_buf);
        // Polling NOP drains the queued DMA color transaction before reusing s_blit_buf
        esp_lcd_panel_io_tx_param(s_io, 0x00, NULL, 0);
    }
    lvgl_port_unlock();
}

void bsp_display_blit_rgb565(int x, int y, int w, int h, const uint16_t *rgb565_le)
{
    if (!s_panel || !s_io || !rgb565_le || w <= 0 || h <= 0) return;
    bsp_pm_cpu_boost(1200);
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w;
    int y1 = y + h;
    if (x1 > FOLO_LCD_H_RES) x1 = FOLO_LCD_H_RES;
    if (y1 > FOLO_LCD_V_RES) y1 = FOLO_LCD_V_RES;
    int cw = x1 - x0;
    int ch = y1 - y0;
    if (cw <= 0 || ch <= 0) return;

    int src_x0 = x0 - x;
    int src_y0 = y0 - y;
    int max_lines = BLIT_BUF_PIXELS / cw;
    if (max_lines < 1) max_lines = 1;

    if (!lvgl_port_lock(200)) return;
    flush_lvgl_if_dirty_locked();
    for (int row = 0; row < ch; row += max_lines) {
        int lines = ch - row;
        if (lines > max_lines) lines = max_lines;
        uint16_t *dst = s_blit_buf;
        for (int ly = 0; ly < lines; ly++) {
            const uint16_t *src = rgb565_le + (size_t)(src_y0 + row + ly) * (size_t)w + src_x0;
            int lx = 0;
            if ((((uintptr_t)src | (uintptr_t)dst) & 3U) == 0) {
                const uint32_t *s32 = (const uint32_t *)src;
                uint32_t *d32 = (uint32_t *)dst;
                int pairs = cw >> 1;
                for (int p = 0; p < pairs; p++) {
                    uint32_t v = s32[p];
                    d32[p] = ((v & 0x00FF00FFU) << 8) | ((v & 0xFF00FF00U) >> 8);
                }
                lx = pairs << 1;
                dst += lx;
            }
            for (; lx < cw; lx++) {
                uint16_t v = src[lx];
                *dst++ = (uint16_t)((v >> 8) | (v << 8));
            }
        }
        esp_lcd_panel_draw_bitmap(s_panel, x0, y0 + row, x1, y0 + row + lines, s_blit_buf);
        esp_lcd_panel_io_tx_param(s_io, 0x00, NULL, 0);
    }
    lvgl_port_unlock();
}

void bsp_display_sleep(void)
{
    bsp_display_set_brightness(0);
    lvgl_port_lock(100);
    if (s_panel && s_io) {
        esp_lcd_panel_disp_on_off(s_panel, false);
        esp_lcd_panel_io_tx_param(s_io, 0x10, NULL, 0); // ST7789 SLPIN
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 0);
    gpio_set_direction(FOLO_LCD_PIN_BL, GPIO_MODE_OUTPUT);
    gpio_set_level(FOLO_LCD_PIN_BL, 0);
    gpio_hold_en(FOLO_LCD_PIN_BL);
    gpio_deep_sleep_hold_en();
#if CONFIG_PM_ENABLE
    cpu_boost_release_now();
#endif
    disp_pm_hold(false);
}

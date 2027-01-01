#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "lvgl.h"

esp_err_t bsp_display_init(uint8_t initial_brightness_pct);
lv_display_t *bsp_display_get_lvgl(void);
void bsp_display_set_brightness(uint8_t pct);
uint8_t bsp_display_get_brightness(void);
void bsp_display_set_screen_off(bool off);
bool bsp_display_is_screen_off(void);
void bsp_display_fill_rect(int x, int y, int w, int h, uint16_t rgb565_le);
void bsp_display_blit_rgb565(int x, int y, int w, int h, const uint16_t *rgb565_le);
void bsp_display_mark_lvgl_dirty(void);
void bsp_pm_cpu_boost(uint32_t duration_ms);
void bsp_display_sleep(void);

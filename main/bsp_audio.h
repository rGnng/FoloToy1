#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

esp_err_t bsp_audio_init(uint8_t initial_vol_pct);
void bsp_audio_set_volume(uint8_t pct);
uint8_t bsp_audio_get_volume(void);
uint32_t bsp_audio_get_sample_rate(void);
void bsp_audio_play_tone(uint16_t freq_hz, uint16_t duration_ms);
void bsp_audio_play_startup_chime(void);
void bsp_audio_click(void);
int bsp_audio_write_pcm_mono(const int16_t *samples, size_t count);
void bsp_audio_flush_silence(void);
void bsp_audio_enter_standby_now(void);
void bsp_audio_sleep(void);

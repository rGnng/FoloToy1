#include "bsp_audio.h"
#include "bsp_i2c.h"
#include "board_pins.h"
#include <math.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "driver/i2s_std.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"

static const char *TAG = "bsp_audio";

#define AUDIO_SAMPLE_RATE       16000
#define AUDIO_MCLK_MULT         256
#define AUDIO_CHUNK_FRAMES      240   // 15 ms per DMA descriptor (8 x 15ms = 120 ms hardware FIFO)
#define AUDIO_DMA_DESCS         8
#define AUDIO_IDLE_STANDBY_US   3000000LL // Auto-suspend ES8311 + I2S after 3s idle to save ~10mA & release PM lock

typedef struct {
    uint16_t freq_hz;
    uint16_t duration_ms;
    uint16_t freq2_hz;
    uint16_t duration2_ms;
    uint16_t gap_ms;
} tone_req_t;

static i2s_chan_handle_t s_tx_chan = NULL;
static i2s_chan_handle_t s_rx_chan = NULL;
static esp_codec_dev_handle_t s_codec = NULL;
static const audio_codec_if_t *s_codec_if = NULL;
static const audio_codec_ctrl_if_t *s_ctrl_if = NULL;
static const audio_codec_data_if_t *s_data_if = NULL;
static const audio_codec_gpio_if_t *s_gpio_if = NULL;
static QueueHandle_t s_tone_queue = NULL;
static SemaphoreHandle_t s_codec_lock = NULL;
static esp_timer_handle_t s_idle_timer = NULL;
static uint8_t s_volume_pct = 65;
static bool s_audio_active = false;
static int64_t s_last_audio_us = 0;

static const esp_codec_dev_sample_info_t s_audio_fs = {
    .bits_per_sample = I2S_DATA_BIT_WIDTH_16BIT,
    .channel = 2,
    .channel_mask = 0x03,
    .sample_rate = AUDIO_SAMPLE_RATE,
};

// Precomputed 256-entry sine LUT (zero soft-float math during real-time audio!)
static int16_t s_sine_lut[256];
static int16_t s_stereo_buf[AUDIO_CHUNK_FRAMES * 2];

static void init_sine_lut(void)
{
    for (int i = 0; i < 256; i++) {
        s_sine_lut[i] = (int16_t)(12000.0f * sinf(6.2831853f * (float)i / 256.0f));
    }
}

static inline int16_t lut_interp(uint32_t phase)
{
    uint32_t idx = (phase >> 24) & 0xFFU;
    uint32_t nxt = (idx + 1U) & 0xFFU;
    int32_t frac = (int32_t)((phase >> 16) & 0xFFU);
    int32_t a = s_sine_lut[idx];
    int32_t b = s_sine_lut[nxt];
    return (int16_t)(a + (((b - a) * frac) >> 8));
}

static void write_silence_frames_locked(int frames)
{
    memset(s_stereo_buf, 0, sizeof(s_stereo_buf));
    int done = 0;
    while (done < frames) {
        int chunk = frames - done;
        if (chunk > AUDIO_CHUNK_FRAMES) chunk = AUDIO_CHUNK_FRAMES;
        esp_codec_dev_write(s_codec, s_stereo_buf, chunk * 4);
        done += chunk;
    }
}

static void play_single_tone_locked(uint16_t freq_hz, uint16_t duration_ms)
{
    if (!s_codec || freq_hz == 0 || duration_ms == 0) return;

    int total_frames = (AUDIO_SAMPLE_RATE * (int)duration_ms) / 1000;
    if (total_frames <= 0) return;

    int fade_frames = (AUDIO_SAMPLE_RATE * 6) / 1000; // 6 ms smooth quadratic fade
    if (fade_frames * 2 > total_frames) fade_frames = total_frames / 2;
    if (fade_frames < 1) fade_frames = 1;

    uint32_t phase = 0;
    uint32_t phase_inc = (uint32_t)(((uint64_t)freq_hz << 32) / AUDIO_SAMPLE_RATE);

    for (int f = 0; f < total_frames; f += AUDIO_CHUNK_FRAMES) {
        int chunk = total_frames - f;
        if (chunk > AUDIO_CHUNK_FRAMES) chunk = AUDIO_CHUNK_FRAMES;
        for (int i = 0; i < chunk; i++) {
            int idx = f + i;
            int32_t raw = lut_interp(phase);
            phase += phase_inc;
            int32_t env = 256;
            if (idx < fade_frames) {
                int32_t r = (idx * 256) / fade_frames;
                env = (r * r) >> 8;
            } else if (idx >= total_frames - fade_frames) {
                int32_t rem = total_frames - 1 - idx;
                int32_t r = (rem * 256) / fade_frames;
                env = (r * r) >> 8;
            }
            int16_t sample = (int16_t)((raw * env) >> 8);
            s_stereo_buf[2 * i]     = sample;
            s_stereo_buf[2 * i + 1] = sample;
        }
        esp_codec_dev_write(s_codec, s_stereo_buf, chunk * 4);
    }
}

static void audio_schedule_standby(void)
{
    s_last_audio_us = esp_timer_get_time();
    if (s_idle_timer) {
        esp_timer_stop(s_idle_timer);
        esp_timer_start_once(s_idle_timer, AUDIO_IDLE_STANDBY_US);
    }
}

static void audio_idle_timer_cb(void *arg)
{
    (void)arg;
    if (!s_tone_queue) return;
    // Sentinel req (freq_hz == 0) wakes audio_tone_task to enter standby cleanly
    tone_req_t sentinel = {0};
    xQueueSend(s_tone_queue, &sentinel, 0);
}

static bool audio_ensure_active_locked(void)
{
    if (!s_codec) return false;
    if (!s_audio_active) {
        esp_codec_dev_sample_info_t fs = s_audio_fs;
        if (esp_codec_dev_open(s_codec, &fs) != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "ES8311 wake reopen failed");
            return false;
        }
        esp_codec_dev_set_out_mute(s_codec, true);
        write_silence_frames_locked(AUDIO_CHUNK_FRAMES * 2); // 30 ms pop-free settle
        if (s_volume_pct == 0) {
            esp_codec_dev_set_out_mute(s_codec, true);
        } else {
            esp_codec_dev_set_out_mute(s_codec, false);
            esp_codec_dev_set_out_vol(s_codec, (int)s_volume_pct);
        }
        s_audio_active = true;
    }
    return true;
}

static void audio_enter_standby_locked(void)
{
    if (!s_codec || !s_audio_active) return;
    esp_codec_dev_set_out_mute(s_codec, true);
    write_silence_frames_locked(AUDIO_CHUNK_FRAMES * 2);
    esp_codec_dev_close(s_codec); // Suspends ES8311 & disables I2S TX (releases PM lock)
    s_audio_active = false;
    ESP_LOGD(TAG, "Audio entered idle standby");
}

static void audio_tone_task(void *arg)
{
    tone_req_t req;
    while (1) {
        if (xQueueReceive(s_tone_queue, &req, portMAX_DELAY) != pdTRUE) continue;
        if (!s_codec) continue;

        // Standby sentinel from idle one-shot timer
        if (req.freq_hz == 0 && req.duration_ms == 0) {
            if (s_audio_active && (esp_timer_get_time() - s_last_audio_us) >= (AUDIO_IDLE_STANDBY_US - 100000LL)) {
                if (xSemaphoreTake(s_codec_lock, 0) == pdTRUE) {
                    if (s_audio_active && (esp_timer_get_time() - s_last_audio_us) >= (AUDIO_IDLE_STANDBY_US - 100000LL)) {
                        audio_enter_standby_locked();
                    }
                    xSemaphoreGive(s_codec_lock);
                }
            }
            continue;
        }

        if (s_volume_pct == 0 || req.freq_hz == 0 || req.duration_ms == 0) continue;

        if (xSemaphoreTake(s_codec_lock, pdMS_TO_TICKS(300)) != pdTRUE) continue;

        if (audio_ensure_active_locked()) {
            play_single_tone_locked(req.freq_hz, req.duration_ms);
            if (req.freq2_hz > 0 && req.duration2_ms > 0) {
                if (req.gap_ms > 0) {
                    write_silence_frames_locked((AUDIO_SAMPLE_RATE * (int)req.gap_ms) / 1000);
                }
                play_single_tone_locked(req.freq2_hz, req.duration2_ms);
            }
            // Flush 45 ms of clean silence so DMA ring drains with zero residual click
            write_silence_frames_locked(AUDIO_CHUNK_FRAMES * 3);
            audio_schedule_standby();
        }

        xSemaphoreGive(s_codec_lock);
    }
}

esp_err_t bsp_audio_init(uint8_t initial_vol_pct)
{
    if (s_codec) return ESP_OK;

    i2c_master_bus_handle_t i2c_bus = bsp_i2c_get_bus();
    if (!i2c_bus) return ESP_ERR_INVALID_STATE;

    init_sine_lut();

    s_codec_lock = xSemaphoreCreateMutex();
    if (!s_codec_lock) return ESP_ERR_NO_MEM;

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(FOLO_I2S_PORT, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = AUDIO_DMA_DESCS;
    chan_cfg.dma_frame_num = AUDIO_CHUNK_FRAMES;
    chan_cfg.auto_clear = true;
    ESP_ERROR_CHECK(i2s_new_channel(&chan_cfg, &s_tx_chan, NULL));

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = FOLO_I2S_PIN_MCLK,
            .bclk = FOLO_I2S_PIN_BCLK,
            .ws   = FOLO_I2S_PIN_WS,
            .dout = FOLO_I2S_PIN_DOUT,
            .din  = I2S_GPIO_UNUSED,
            .invert_flags = {false, false, false},
        },
    };
    std_cfg.clk_cfg.mclk_multiple = AUDIO_MCLK_MULT;
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(s_tx_chan, &std_cfg));

    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = FOLO_I2C_PORT,
        .addr = ES8311_CODEC_DEFAULT_ADDR,
        .bus_handle = i2c_bus,
    };
    s_ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    if (!s_ctrl_if) return ESP_FAIL;

    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = FOLO_I2S_PORT,
        .rx_handle = NULL,
        .tx_handle = s_tx_chan,
    };
    s_data_if = audio_codec_new_i2s_data(&i2s_cfg);
    if (!s_data_if) return ESP_FAIL;

    s_gpio_if = audio_codec_new_gpio();
    es8311_codec_cfg_t es_cfg = {
        .ctrl_if = s_ctrl_if,
        .gpio_if = s_gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .master_mode = false,
        .use_mclk = true,
        .pa_pin = FOLO_AUDIO_PA_PIN,
        .pa_reverted = false,
        .hw_gain = {
            .pa_voltage = 5.0f,
            .codec_dac_voltage = 3.3f,
        },
        .mclk_div = AUDIO_MCLK_MULT,
    };
    s_codec_if = es8311_codec_new(&es_cfg);
    if (!s_codec_if) return ESP_FAIL;

    esp_codec_dev_cfg_t dev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = s_codec_if,
        .data_if = s_data_if,
    };
    s_codec = esp_codec_dev_new(&dev_cfg);
    if (!s_codec) return ESP_FAIL;
    esp_codec_set_disable_when_closed(s_codec, true);

    esp_codec_dev_sample_info_t fs = s_audio_fs;
    int ret = esp_codec_dev_open(s_codec, &fs);
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "esp_codec_dev_open failed: %d", ret);
        return ESP_FAIL;
    }
    s_audio_active = true;

    // Prime DMA ring with silence while muted so ES8311 analog stage settles pop-free
    esp_codec_dev_set_out_mute(s_codec, true);
    write_silence_frames_locked(AUDIO_CHUNK_FRAMES * 4);
    bsp_audio_set_volume(initial_vol_pct);
    write_silence_frames_locked(AUDIO_CHUNK_FRAMES * 2);

    s_tone_queue = xQueueCreate(6, sizeof(tone_req_t));
    esp_timer_create_args_t targs = {
        .callback = audio_idle_timer_cb,
        .name = "audio_idle",
    };
    if (esp_timer_create(&targs, &s_idle_timer) == ESP_OK) {
        audio_schedule_standby();
    }
    // Priority 8: above LVGL(2), CLI(3), Buttons(5), ELF apps(6); below BLE/timer
    xTaskCreate(audio_tone_task, "audio_tone", 2560, NULL, 8, NULL);

    ESP_LOGI(TAG, "ES8311 ready via esp_codec_dev (vol=%u%%, dma=%dx%d=120ms, auto-standby=3s)",
             s_volume_pct, AUDIO_DMA_DESCS, AUDIO_CHUNK_FRAMES);
    return ESP_OK;
}

void bsp_audio_set_volume(uint8_t pct)
{
    if (pct > 100) pct = 100;
    s_volume_pct = pct;
    if (!s_codec || !s_audio_active) return;
    if (pct == 0) {
        esp_codec_dev_set_out_mute(s_codec, true);
    } else {
        esp_codec_dev_set_out_mute(s_codec, false);
        esp_codec_dev_set_out_vol(s_codec, (int)pct);
    }
}

uint8_t bsp_audio_get_volume(void)
{
    return s_volume_pct;
}

uint32_t bsp_audio_get_sample_rate(void)
{
    return AUDIO_SAMPLE_RATE;
}

void bsp_audio_play_tone(uint16_t freq_hz, uint16_t duration_ms)
{
    if (!s_tone_queue || s_volume_pct == 0) return;
    tone_req_t req = {
        .freq_hz = freq_hz,
        .duration_ms = duration_ms,
        .freq2_hz = 0,
        .duration2_ms = 0,
        .gap_ms = 0,
    };
    xQueueSend(s_tone_queue, &req, 0);
}

void bsp_audio_play_startup_chime(void)
{
    if (!s_tone_queue || s_volume_pct == 0) return;
    tone_req_t req = {
        .freq_hz = 659,
        .duration_ms = 75,
        .freq2_hz = 880,
        .duration2_ms = 110,
        .gap_ms = 25,
    };
    xQueueSend(s_tone_queue, &req, 0);
}

void bsp_audio_click(void)
{
    bsp_audio_play_tone(1200, 18);
}

int bsp_audio_write_pcm_mono(const int16_t *samples, size_t count)
{
    if (!s_codec || !s_codec_lock || !samples || count == 0) return 0;
    if (s_tone_queue) xQueueReset(s_tone_queue); // Prevent queued UI clicks colliding with stream
    if (xSemaphoreTake(s_codec_lock, pdMS_TO_TICKS(400)) != pdTRUE) return -1;

    if (!audio_ensure_active_locked()) {
        xSemaphoreGive(s_codec_lock);
        return -1;
    }

    size_t sent = 0;
    while (sent < count) {
        size_t chunk = count - sent;
        if (chunk > AUDIO_CHUNK_FRAMES) chunk = AUDIO_CHUNK_FRAMES;
        for (size_t i = 0; i < chunk; i++) {
            int16_t v = samples[sent + i];
            s_stereo_buf[2 * i]     = v;
            s_stereo_buf[2 * i + 1] = v;
        }
        esp_codec_dev_write(s_codec, s_stereo_buf, (int)(chunk * 4));
        sent += chunk;
    }

    audio_schedule_standby();
    xSemaphoreGive(s_codec_lock);
    return (int)sent;
}

void bsp_audio_flush_silence(void)
{
    if (!s_codec || !s_codec_lock || !s_audio_active) return;
    if (xSemaphoreTake(s_codec_lock, pdMS_TO_TICKS(400)) != pdTRUE) return;
    if (s_audio_active) {
        write_silence_frames_locked(AUDIO_CHUNK_FRAMES * 4);
        audio_schedule_standby();
    }
    xSemaphoreGive(s_codec_lock);
}

void bsp_audio_enter_standby_now(void)
{
    if (!s_codec || !s_codec_lock) return;
    if (s_idle_timer) esp_timer_stop(s_idle_timer);
    if (xSemaphoreTake(s_codec_lock, pdMS_TO_TICKS(300)) == pdTRUE) {
        audio_enter_standby_locked();
        xSemaphoreGive(s_codec_lock);
    }
}

static bool es8311_force_sleep_verified(void)
{
    if (!s_codec) return false;
    static const struct { uint8_t reg; uint8_t val; } k_sleep_seq[] = {
        { 0x32, 0x00 }, // DAC volume 0
        { 0x17, 0x00 }, // ADC volume 0
        { 0x0E, 0xFF }, // Power down PGA / ADC / modulators
        { 0x12, 0x02 }, // Power down DAC
        { 0x14, 0x00 }, // PGA gain 0
        { 0x0D, 0xFC }, // Power down analog / VMID / VREF
        { 0x00, 0x1F }, // CSM off, reset digital
        { 0x01, 0x00 }, // Disable all internal clocks
    };
    static const struct { uint8_t reg; uint8_t expect; } k_verify[] = {
        { 0x0D, 0xFC },
        { 0x0E, 0xFF },
        { 0x12, 0x02 },
        { 0x01, 0x00 },
    };

    for (int attempt = 0; attempt < 2; attempt++) {
        for (size_t i = 0; i < sizeof(k_sleep_seq) / sizeof(k_sleep_seq[0]); i++) {
            esp_codec_dev_write_reg(s_codec, k_sleep_seq[i].reg, k_sleep_seq[i].val);
        }
        vTaskDelay(pdMS_TO_TICKS(5));
        bool ok = true;
        for (size_t i = 0; i < sizeof(k_verify) / sizeof(k_verify[0]); i++) {
            int val = -1;
            int rc = esp_codec_dev_read_reg(s_codec, k_verify[i].reg, &val);
            if (rc != ESP_CODEC_DEV_OK || (val & 0xFF) != k_verify[i].expect) {
                ESP_LOGW(TAG, "ES8311 sleep verify reg=0x%02X expect=0x%02X actual=0x%02X rc=%d",
                         k_verify[i].reg, k_verify[i].expect, val & 0xFF, rc);
                ok = false;
            }
        }
        if (ok) {
            ESP_LOGI(TAG, "ES8311 forced sleep register-verified");
            return true;
        }
    }
    return false;
}

void bsp_audio_sleep(void)
{
    if (s_idle_timer) {
        esp_timer_stop(s_idle_timer);
        esp_timer_delete(s_idle_timer);
        s_idle_timer = NULL;
    }
    if (s_codec_lock) {
        xSemaphoreTake(s_codec_lock, pdMS_TO_TICKS(300));
    }
    if (s_codec) {
        if (s_audio_active) {
            esp_codec_dev_set_out_mute(s_codec, true);
            esp_codec_dev_close(s_codec);
            s_audio_active = false;
        }
        es8311_force_sleep_verified();
    }
    if (s_tx_chan) {
        (void)i2s_channel_disable(s_tx_chan);
        i2s_del_channel(s_tx_chan);
        s_tx_chan = NULL;
    }
    if (s_rx_chan) {
        (void)i2s_channel_disable(s_rx_chan);
        i2s_del_channel(s_rx_chan);
        s_rx_chan = NULL;
    }
    gpio_reset_pin(FOLO_I2S_PIN_MCLK);
    gpio_reset_pin(FOLO_I2S_PIN_BCLK);
    gpio_reset_pin(FOLO_I2S_PIN_WS);
    gpio_reset_pin(FOLO_I2S_PIN_DOUT);
    gpio_reset_pin(FOLO_I2S_PIN_DIN);
}

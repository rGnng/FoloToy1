#include "bsp_buttons.h"
#include "board_pins.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "esp_log.h"

static const char *TAG = "bsp_btn";

static adc_oneshot_unit_handle_t s_adc = NULL;
static adc_cali_handle_t s_cali = NULL;
static QueueHandle_t s_queue = NULL;
static TaskHandle_t s_task = NULL;
static TaskHandle_t s_notify_task = NULL;
static volatile bool s_stop_task = false;
static volatile bool s_standby_mode = false;
static volatile int s_last_mv = 3000;

static folo_btn_id_t mv_to_btn(int mv)
{
    if (mv < FOLO_BTN0_MAX_MV) return FOLO_BTN_UP;
    if (mv < FOLO_BTN1_MAX_MV) return FOLO_BTN_DOWN;
    if (mv < FOLO_BTN2_MAX_MV) return FOLO_BTN_OK;
    return FOLO_BTN_NONE;
}

static int sample_mv(void)
{
    int raw = 4095;
    if (!s_adc || adc_oneshot_read(s_adc, FOLO_BTN_ADC_CH, &raw) != ESP_OK) {
        return 3000;
    }
    int mv = raw;
    if (s_cali) {
        adc_cali_raw_to_voltage(s_cali, raw, &mv);
    }
    s_last_mv = mv;
    return mv;
}

static void emit_evt(folo_btn_id_t id, folo_btn_evt_type_t type, int mv)
{
    if (!s_queue) return;
    folo_btn_evt_t evt = { .id = id, .type = type, .voltage_mv = mv };
    xQueueSend(s_queue, &evt, 0);
    if (s_notify_task) xTaskNotifyGive(s_notify_task);
}

static void button_task(void *arg)
{
    folo_btn_id_t stable_btn = FOLO_BTN_NONE;
    folo_btn_id_t raw_prev = FOLO_BTN_NONE;
    int debounce_cnt = 0;

    int64_t press_start_us = 0;
    int64_t last_repeat_us = 0;
    bool long_fired = false;

    while (!s_stop_task) {
        int mv = sample_mv();
        folo_btn_id_t cur = mv_to_btn(mv);
        int64_t now = esp_timer_get_time();

        if (cur == raw_prev) {
            if (debounce_cnt < 3) debounce_cnt++;
        } else {
            raw_prev = cur;
            debounce_cnt = 0;
        }

        if (debounce_cnt >= 2 && cur != stable_btn) {
            folo_btn_id_t prev = stable_btn;
            stable_btn = cur;

            if (cur != FOLO_BTN_NONE) {
                press_start_us = now;
                last_repeat_us = now;
                long_fired = false;
                ESP_LOGI(TAG, "BTN %d down (%d mV)", (int)cur, mv);
            } else if (prev != FOLO_BTN_NONE) {
                if (!long_fired) {
                    emit_evt(prev, FOLO_BTN_EVT_PRESS, mv);
                }
            }
        }

        // Long press & repeat while held
        if (stable_btn != FOLO_BTN_NONE) {
            int64_t held_ms = (now - press_start_us) / 1000;
            if (!long_fired && held_ms >= 650) {
                long_fired = true;
                emit_evt(stable_btn, FOLO_BTN_EVT_LONG_PRESS, mv);
                last_repeat_us = now;
            } else if (long_fired && (stable_btn == FOLO_BTN_UP || stable_btn == FOLO_BTN_DOWN)) {
                if ((now - last_repeat_us) >= 120000) {
                    last_repeat_us = now;
                    emit_evt(stable_btn, FOLO_BTN_EVT_REPEAT, mv);
                }
            }
        }

        uint32_t poll_ms = (s_standby_mode && cur == FOLO_BTN_NONE && stable_btn == FOLO_BTN_NONE) ? 80 : 15;
        vTaskDelay(pdMS_TO_TICKS(poll_ms));
    }

    s_task = NULL;
    vTaskDelete(NULL);
}

void bsp_buttons_set_notify_task(TaskHandle_t task)
{
    s_notify_task = task;
}

void bsp_buttons_set_standby_mode(bool standby)
{
    s_standby_mode = standby;
}

esp_err_t bsp_buttons_init(QueueHandle_t evt_queue)
{
    s_queue = evt_queue;
    s_stop_task = false;

    adc_oneshot_unit_init_cfg_t unit_cfg = { .unit_id = FOLO_BTN_ADC_UNIT };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit_cfg, &s_adc));

    adc_oneshot_chan_cfg_t ch_cfg = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(s_adc, FOLO_BTN_ADC_CH, &ch_cfg));

    adc_cali_curve_fitting_config_t cali_cfg = {
        .unit_id = FOLO_BTN_ADC_UNIT,
        .chan = FOLO_BTN_ADC_CH,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    if (adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_cali) != ESP_OK) {
        s_cali = NULL;
    }

    sample_mv();
    xTaskCreate(button_task, "bsp_btn", 2048, NULL, 5, &s_task);
    ESP_LOGI(TAG, "ADC buttons ready on GPIO%d (idle=%d mV)", FOLO_BTN_ADC_GPIO, s_last_mv);
    return ESP_OK;
}

int bsp_buttons_read_mv(void)
{
    return s_last_mv;
}

bool bsp_buttons_prepare_deep_sleep(void)
{
    s_stop_task = true;
    for (int i = 0; i < 20 && s_task != NULL; i++) {
        vTaskDelay(pdMS_TO_TICKS(15));
    }

    if (s_adc) {
        adc_oneshot_del_unit(s_adc);
        s_adc = NULL;
    }
    if (s_cali) {
        adc_cali_delete_scheme_curve_fitting(s_cali);
        s_cali = NULL;
    }

    gpio_config_t io_cfg = {
        .pin_bit_mask = (1ULL << FOLO_BTN_ADC_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&io_cfg) != ESP_OK) return false;
    gpio_sleep_set_direction(FOLO_BTN_ADC_GPIO, GPIO_MODE_INPUT);
    gpio_sleep_set_pull_mode(FOLO_BTN_ADC_GPIO, GPIO_PULLUP_ONLY);

    // Wait up to 1.5s for user to release button so we don't immediately re-wake
    for (int i = 0; i < 75; i++) {
        if (gpio_get_level(FOLO_BTN_ADC_GPIO) == 1) break;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (gpio_get_level(FOLO_BTN_ADC_GPIO) == 0) {
        ESP_LOGW(TAG, "GPIO%d still low, skipping deep sleep", FOLO_BTN_ADC_GPIO);
        return false;
    }

    esp_err_t err = esp_deep_sleep_enable_gpio_wakeup(1ULL << FOLO_BTN_ADC_GPIO, ESP_GPIO_WAKEUP_GPIO_LOW);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "deep sleep gpio wakeup failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

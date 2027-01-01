#include "bsp_i2c.h"
#include "board_pins.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define CW2017_REG_MODE_CONFIG  0x08
#define CW2017_MODE_NORMAL      0x00
#define CW2017_MODE_RESTART     0x30
#define CW2017_MODE_SLEEP       0xF0
#define CW2017_MODE_SLEEP_MASK  0xC0

static const char *TAG = "bsp_i2c";

static i2c_master_bus_handle_t s_i2c_bus = NULL;
static i2c_master_dev_handle_t s_cw2017_dev = NULL;
static SemaphoreHandle_t s_i2c_mutex = NULL;

esp_err_t bsp_i2c_init(void)
{
    if (s_i2c_bus) return ESP_OK;

    s_i2c_mutex = xSemaphoreCreateMutex();
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = FOLO_I2C_PORT,
        .sda_io_num = FOLO_I2C_PIN_SDA,
        .scl_io_num = FOLO_I2C_PIN_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &s_i2c_bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2c_new_master_bus failed: %s", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "I2C0 initialized (SDA=GPIO%d, SCL=GPIO%d)", FOLO_I2C_PIN_SDA, FOLO_I2C_PIN_SCL);
    return ESP_OK;
}

i2c_master_bus_handle_t bsp_i2c_get_bus(void)
{
    return s_i2c_bus;
}

static esp_err_t cw2017_read_reg(uint8_t reg, uint8_t *val)
{
    if (!s_cw2017_dev || !s_i2c_mutex || !val) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(s_i2c_mutex, pdMS_TO_TICKS(100)) != pdTRUE) return ESP_ERR_TIMEOUT;
    esp_err_t err = i2c_master_transmit_receive(s_cw2017_dev, &reg, 1, val, 1, 100);
    xSemaphoreGive(s_i2c_mutex);
    return err;
}

static esp_err_t cw2017_write_reg(uint8_t reg, uint8_t val)
{
    if (!s_cw2017_dev || !s_i2c_mutex) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(s_i2c_mutex, pdMS_TO_TICKS(100)) != pdTRUE) return ESP_ERR_TIMEOUT;
    uint8_t buf[2] = { reg, val };
    esp_err_t err = i2c_master_transmit(s_cw2017_dev, buf, sizeof(buf), 100);
    xSemaphoreGive(s_i2c_mutex);
    return err;
}

esp_err_t bsp_battery_init(void)
{
    if (!s_i2c_bus) return ESP_ERR_INVALID_STATE;
    if (s_cw2017_dev) return ESP_OK;

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = FOLO_I2C_ADDR_CW2017,
        .scl_speed_hz = FOLO_I2C_FREQ_HZ,
    };
    esp_err_t err = i2c_master_bus_add_device(s_i2c_bus, &dev_cfg, &s_cw2017_dev);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "CW2017 add device failed: %s", esp_err_to_name(err));
        return err;
    }

    // Wake CW2017 if it was put into sleep mode before deep sleep (datasheet: 0x30 -> 0x00)
    uint8_t mode = 0;
    if (cw2017_read_reg(CW2017_REG_MODE_CONFIG, &mode) == ESP_OK && (mode & CW2017_MODE_SLEEP_MASK) != 0) {
        cw2017_write_reg(CW2017_REG_MODE_CONFIG, CW2017_MODE_RESTART);
        vTaskDelay(pdMS_TO_TICKS(20));
        cw2017_write_reg(CW2017_REG_MODE_CONFIG, CW2017_MODE_NORMAL);
        vTaskDelay(pdMS_TO_TICKS(30));
        ESP_LOGI(TAG, "CW2017 woken from sleep (prev mode=0x%02X)", mode);
    }

    folo_battery_t bat = {0};
    bsp_battery_read(&bat);
    if (bat.valid) {
        ESP_LOGI(TAG, "CW2017 ready: %umV, %u%%, %.1fC", bat.voltage_mv, bat.soc_pct, bat.temp_c);
    }
    return ESP_OK;
}

void bsp_battery_read(folo_battery_t *out)
{
    if (!out) return;
    out->valid = false;
    if (!s_cw2017_dev || !s_i2c_mutex) return;

    if (xSemaphoreTake(s_i2c_mutex, pdMS_TO_TICKS(100)) != pdTRUE) return;
    uint8_t reg = 0x00;
    uint8_t regs[8] = {0};
    esp_err_t err = i2c_master_transmit_receive(s_cw2017_dev, &reg, 1, regs, sizeof(regs), 100);
    xSemaphoreGive(s_i2c_mutex);

    if (err == ESP_OK) {
        uint16_t vcell_raw = ((uint16_t)regs[2] << 8) | regs[3];
        out->voltage_mv = (uint16_t)((uint32_t)vcell_raw * 3125 / 10000);
        int soc = regs[4];
        if (soc > 100) soc = 100;
        out->soc_pct = (uint8_t)soc;
        out->temp_c = -40.0f + regs[6] / 2.0f;
        out->valid = true;
    }
}

void bsp_battery_sleep(void)
{
    if (!s_cw2017_dev || !s_i2c_mutex) return;
    for (int attempt = 0; attempt < 2; attempt++) {
        esp_err_t werr = cw2017_write_reg(CW2017_REG_MODE_CONFIG, CW2017_MODE_SLEEP);
        vTaskDelay(pdMS_TO_TICKS(5));
        uint8_t rd = 0;
        esp_err_t rerr = cw2017_read_reg(CW2017_REG_MODE_CONFIG, &rd);
        if (werr == ESP_OK && rerr == ESP_OK && (rd & CW2017_MODE_SLEEP_MASK) == CW2017_MODE_SLEEP_MASK) {
            ESP_LOGI(TAG, "CW2017 sleep verified (mode=0x%02X)", rd);
            return;
        }
        ESP_LOGW(TAG, "CW2017 sleep verify failed attempt=%d wr=%d rd=%d val=0x%02X",
                 attempt + 1, (int)werr, (int)rerr, rd);
    }
}

void bsp_i2c_deinit_for_sleep(void)
{
    if (s_cw2017_dev) {
        i2c_master_bus_rm_device(s_cw2017_dev);
        s_cw2017_dev = NULL;
    }
    if (s_i2c_bus) {
        i2c_del_master_bus(s_i2c_bus);
        s_i2c_bus = NULL;
    }
    gpio_reset_pin(FOLO_I2C_PIN_SDA);
    gpio_reset_pin(FOLO_I2C_PIN_SCL);
}

#pragma once

// FoloPlay (hw v1.0.0) - ESP32-C3 Hardware Pinout

// Display: ST7789 240x320 (SPI2, no MISO, no dedicated RST)
#define FOLO_LCD_SPI_HOST       SPI2_HOST
#define FOLO_LCD_H_RES          240
#define FOLO_LCD_V_RES          320
#define FOLO_LCD_PCLK_HZ        (80 * 1000 * 1000)
#define FOLO_LCD_PIN_SCLK       8
#define FOLO_LCD_PIN_MOSI       9
#define FOLO_LCD_PIN_CS         1
#define FOLO_LCD_PIN_DC         20
#define FOLO_LCD_PIN_RST        (-1)
#define FOLO_LCD_PIN_BL         21

// Shared I2C Bus (ES8311 + CW2017)
#define FOLO_I2C_PORT           I2C_NUM_0
#define FOLO_I2C_PIN_SDA        10
#define FOLO_I2C_PIN_SCL        7
#define FOLO_I2C_FREQ_HZ        400000
#define FOLO_I2C_ADDR_ES8311    0x18
#define FOLO_I2C_ADDR_CW2017    0x63

// Audio: ES8311 (I2S0 full-duplex, ES8311 slave)
#define FOLO_I2S_PORT           I2S_NUM_0
#define FOLO_I2S_PIN_MCLK       6
#define FOLO_I2S_PIN_BCLK       5
#define FOLO_I2S_PIN_WS         3
#define FOLO_I2S_PIN_DOUT       2
#define FOLO_I2S_PIN_DIN        4
#define FOLO_AUDIO_PA_PIN       (-1)

// Buttons: 3-key resistor ladder on ADC1_CH0 (GPIO0)
#define FOLO_BTN_ADC_GPIO       0
#define FOLO_BTN_ADC_UNIT       ADC_UNIT_1
#define FOLO_BTN_ADC_CH         ADC_CHANNEL_0
#define FOLO_BTN0_MIN_MV        0
#define FOLO_BTN0_MAX_MV        150
#define FOLO_BTN1_MIN_MV        150
#define FOLO_BTN1_MAX_MV        447
#define FOLO_BTN2_MIN_MV        447
#define FOLO_BTN2_MAX_MV        1900

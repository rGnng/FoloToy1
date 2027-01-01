# FoloPlay Custom Firmware

Custom ESP-IDF firmware development repository for **FoloPlay** (Hardware `v1.0.0`).

## Hardware Specifications

### SoC & Connectivity
| Parameter | Specification |
| :--- | :--- |
| **MCU** | Espressif ESP32-C3 (QFN32, Revision `v1.1`) |
| **CPU** | Single-core 32-bit RISC-V @ up to 160 MHz |
| **Crystal** | 40 MHz |
| **Wireless** | 2.4 GHz Wi-Fi (802.11 b/g/n), Bluetooth 5 (LE) |
| **USB Interface** | Integrated USB Serial/JTAG Controller (`VID: 0x303A`, `PID: 0x1001`) on `GPIO18`/`GPIO19` |

### Memory & Storage
| Parameter | Specification |
| :--- | :--- |
| **Flash** | 8 MB embedded SPI Flash (XMC, JEDEC ID `0x20 / 0x4017`) |
| **Flash Mode / Speed** | `DIO` @ 80 MHz |
| **SRAM** | 400 KB internal SRAM (no external PSRAM) |
| **RTC Memory** | 8 KB internal RTC memory |

### Onboard Peripherals (Hardware Verified)
| Peripheral | Part / Controller | Bus / Interface | Verified Details |
| :--- | :--- | :--- | :--- |
| **Display** | Sitronix `ST7789` | `SPI2` (write-only, up to 80 MHz) | `240 × 320`, RGB565, color inversion ON, no hardware RST pin |
| **Backlight** | LEDC PWM | `GPIO21` | Active-high PWM (5 kHz, 10-bit) |
| **Audio Codec** | Everest `ES8311` | `I2C0` (`0x18`) + `I2S0` (full-duplex) | Chip ID `0x8311` (`VER=0x01`), I2S slave mode, speaker + onboard analog mic, no dedicated PA enable GPIO |
| **Fuel Gauge** | CellWise `CW2017` | `I2C0` (`0x63`) | Chip version `0x0F`, reports cell voltage, SOC, and temperature |
| **Battery** | Li-Po | Connected to `CW2017` | `4.2 V / 520 mAh` |
| **Buttons** | 3-key resistor ladder | `ADC1_CH0` (`GPIO0`) | Idle `~2.92 V` (`12 dB` atten); active ranges: `0–150 mV`, `150–447 mV`, `447–1900 mV` |

### Complete GPIO Pinout

All usable ESP32-C3 GPIOs on this board are mapped as follows:

| GPIO | Function | Peripheral | Notes |
| :--- | :--- | :--- | :--- |
| `GPIO0` | `ADC1_CH0` | Buttons | 3-key ADC resistor ladder; wake-capable |
| `GPIO1` | `LCD_CS` | ST7789 (`SPI2`) | Chip Select |
| `GPIO2` | `I2S_DOUT` | ES8311 (`I2S0`) | Audio data out (to DAC / speaker) |
| `GPIO3` | `I2S_WS` | ES8311 (`I2S0`) | Word Select / LRCK |
| `GPIO4` | `I2S_DIN` | ES8311 (`I2S0`) | Audio data in (from ADC / mic) |
| `GPIO5` | `I2S_BCLK` | ES8311 (`I2S0`) | Bit Clock |
| `GPIO6` | `I2S_MCLK` | ES8311 (`I2S0`) | Master Clock (`256 × fs`) |
| `GPIO7` | `I2C_SCL` | Shared `I2C0` | 400 kHz, internal pull-up enabled |
| `GPIO8` | `LCD_SCLK` | ST7789 (`SPI2`) | SPI Clock |
| `GPIO9` | `LCD_MOSI` | ST7789 (`SPI2`) | SPI Data (boot strapping pin) |
| `GPIO10` | `I2C_SDA` | Shared `I2C0` | 400 kHz, internal pull-up enabled |
| `GPIO11–17` | Embedded Flash | Internal SPI Flash | Reserved (not available) |
| `GPIO18` | `USB_D-` | USB Serial/JTAG | Native USB |
| `GPIO19` | `USB_D+` | USB Serial/JTAG | Native USB |
| `GPIO20` | `LCD_DC` | ST7789 (`SPI2`) | Data / Command select |
| `GPIO21` | `LCD_BL` | Backlight | LEDC PWM (active high) |

### I2C Bus Map (`I2C0`: `SDA=GPIO10`, `SCL=GPIO7`)
| 7-bit Address | Device | Verified Response |
| :--- | :--- | :--- |
| `0x18` | `ES8311` Audio Codec | `CHIP_ID=0x8311`, `VER=0x01` |
| `0x63` | `CW2017` Battery Fuel Gauge | `VER=0x0F` |

## Build & Flash (ESP-IDF)

- **Target**: `esp32c3`
- **Flash**: `8MB`, `DIO`, `80MHz`
- **Console**: Native USB Serial/JTAG (`/dev/cu.usbmodem*`, `115200` baud)
- **Partition table**: Custom (`partitions.csv`)

```bash
idf.py set-target esp32c3
idf.py build
idf.py -p /dev/cu.usbmodem21101 flash monitor
```

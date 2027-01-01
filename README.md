# FoloToy Custom Firmware

Custom ESP-IDF (v5.5) Host OS, dynamic RISC-V ELF app loader, and standalone ELF apps for **FoloToy** (TRAE AI Passport badge hardware, `v1.0.0`).

> Looking for the original factory firmware backup and reverse-engineering notes? See [`factory_firmware/README.md`](./factory_firmware/README.md).
> Looking for the 3D-printable Belt / Backpack / MOLLE holster (`STL` / `STEP` + parametric CAD)? See [`holster/README.md`](./holster/README.md).

## Features

- **LVGL 9 Host OS**: JetBrains Mono UI (`12 / 14 / 16 / 36 px`), full-screen paged navigation, flush-right page scrollbar, unified voice navigation, and boot battery announcement.
- **Dynamic RISC-V ELF Loader**: Loads standalone position-independent `.elf` apps from `/storage` (SPIFFS) with `.folo_meta` capability metadata (automatically suspends Wi-Fi/HTTP when running offline ELFs and restores them on exit).
- **Standalone ELF Apps**:
  - `M5CODE.elf`: Morse code trainer (Koch / callsigns / custom WPM & spacing, manual double-click OK or remote readout).
  - `GALLERY.elf`: Image & animation viewer supporting PNG, JPEG, GIF, and 24 FPS MJPEG.
  - `TIMER.elf`: Countdown (with periodic voice milestones), Stopwatch, Pomodoro, and Interval timer with circular progress ring, synthesized ringtones, and screen-off counting mode.
- **Offline Neural TTS**: Pre-rendered 16 kHz IMA-ADPCM voice pack (`/storage/voice.pak`, 166 clips) with clause pauses.
- **Wireless & File Transfer**:
  - **BLE HID Host (NimBLE)**: Connects to Bluetooth remotes (e.g. `HiBy Digital RM01`) with automatic background reconnection and BLE Modem Sleep.
  - **Wi-Fi STA + Web File Manager**: Lightweight HTTP file browser/uploader/launcher when Wi-Fi is enabled.
  - **USB-Serial Uploader**: [`tools/upload.py`](./tools/upload.py) transfers ELFs and media directly to `/storage` over USB Serial/JTAG without reflashing.
- **Power Management**:
  - ESP-IDF DFS (`160 ↔ 40 MHz`), Automatic Light Sleep on battery, BLE Modem Sleep (`MAIN_XTAL`), ST7789 `SLPIN/SLPOUT`, and 3-second ES8311/I2S idle auto-standby.
  - **Two-Stage Sleep**: Configurable `Sleep Timer` (default `30m`) enters Stage 1 BLE-keepalive Light Sleep for **12 hours** (wakeable via BLE remote or side button), then transitions automatically to Stage 2 Deep Sleep (register-verified ES8311 & CW2017 shutdown, `<0.2 mA`, side-button wake).

---

## Hardware Specifications

### SoC & Connectivity
| Parameter | Specification |
| :--- | :--- |
| **MCU** | Espressif ESP32-C3 (QFN32, Revision `v1.1`) |
| **CPU** | Single-core 32-bit RISC-V @ up to 160 MHz |
| **Crystal** | 40 MHz main crystal (no external 32.768 kHz XTAL) |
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
| **Display** | Sitronix `ST7789` | `SPI2` (write-only, 80 MHz) | `240 × 320`, RGB565, color inversion ON, no hardware RST pin |
| **Backlight** | LEDC PWM | `GPIO21` | Active-high PWM (`5 kHz`, 10-bit, `XTAL` clock source) |
| **Audio Codec** | Everest `ES8311` | `I2C0` (`0x18`) + `I2S0` (full-duplex) | Chip ID `0x8311` (`VER=0x01`), I2S slave mode, speaker + onboard analog mic, no dedicated PA enable GPIO |
| **Fuel Gauge** | CellWise `CW2017` | `I2C0` (`0x63`) | Chip version `0x0F`, reports cell voltage, SOC, and temperature |
| **Battery** | Li-Po | Connected to `CW2017` | `4.2 V / 520 mAh` (charging LED is purely charger-IC controlled, not on any MCU GPIO) |
| **Buttons** | 3-key resistor ladder | `ADC1_CH0` (`GPIO0`) | Idle `~2.92 V` (`12 dB` atten); active ranges: `0–150 mV` (`UP`), `150–447 mV` (`DOWN`), `447–1900 mV` (`OK`) |

### Complete GPIO Pinout

All usable ESP32-C3 GPIOs on this board are mapped as follows:

| GPIO | Function | Peripheral | Notes |
| :--- | :--- | :--- | :--- |
| `GPIO0` | `ADC1_CH0` | Buttons | 3-key ADC resistor ladder; deep-sleep wake-capable |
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

---

## Build & Flash (ESP-IDF v5.5)

- **Target**: `esp32c3`
- **Flash**: `8MB`, `DIO`, `80MHz`
- **Console**: Native USB Serial/JTAG (`/dev/cu.usbmodem*`, `115200` baud)
- **Partition table**: Custom ([`partitions.csv`](./partitions.csv) — `3.44 MB` `factory` + `4.5 MB` SPIFFS `storage`)

```bash
# 1. Build standalone RISC-V ELF apps into storage_img/
./apps/build_apps.sh

# 2. Build Host OS firmware
idf.py set-target esp32c3
idf.py build

# 3a. Initial full flash (bootloader + partition table + Host OS + /storage image)
idf.py -p /dev/cu.usbmodemXXXX flash monitor

# 3b. Subsequent Host OS updates (preserves user files on /storage)
idf.py -p /dev/cu.usbmodemXXXX app-flash

# 4. Upload updated ELF apps or media to /storage over USB-Serial
python3 tools/upload.py -p /dev/cu.usbmodemXXXX storage_img/M5CODE.elf storage_img/GALLERY.elf storage_img/TIMER.elf
```

# FoloPlay Factory Firmware Analysis (`trae_card v1.2.2`)

This document provides a complete technical analysis of the full 8 MB SPI Flash dump [`foloplay_factory_8mb.bin`](./foloplay_factory_8mb.bin) extracted from a factory **FoloPlay** unit (ESP32-C3, Hardware `v1.0.0`), covering its partition layout, NVS contents, custom binary asset formats, software stack, built-in features, and serial AT command interface.

> [!NOTE]
> This image was dumped directly from a physical unit and contains device-specific provisioning credentials in `cardid` (`DeviceKey` / `DeviceSecret`) as well as RF calibration data (`phy`). If you flash this image onto a **different** unit, do not overwrite its `cardid` partition (`0x356000`) — on boot, the firmware verifies that `DeviceKey` matches the chip's `WIFI_STA` MAC address.

---

## 1. Image Overview & Firmware Metadata

### 1.1 Dump File Details
| Field | Value |
| :--- | :--- |
| **Filename** | `foloplay_factory_8mb.bin` |
| **Size** | `8,388,608` bytes (8 MB full SPI Flash dump) |
| **SHA256** | `0848afd25b35908cdb71f5ee7f349754f6f048718a91358dca73da441d9cc072` |
| **MD5** | `8ef593d012285ba09d2dfc8ff9792741` |
| **Target SoC** | ESP32-C3 (QFN32, single-core 32-bit RISC-V, no PSRAM) |
| **Flash Mode / Speed** | `DIO` / `80 MHz` / `8 MB` |

### 1.2 Bootloader & Application Header (`esp_app_desc_t` @ `0x010000`)
| Field | Value |
| :--- | :--- |
| **Bootloader** | `@ 0x000000`, entry `0x403cbf1a`, standard ESP-IDF 2nd-stage bootloader |
| **Project Name (`project_name`)** | `trae_card` (FoloToy × TRAE AI Passport digital badge) |
| **App Version (`version`)** | `1.2.2` |
| **Compile Time (`date` / `time`)** | `Sep 15 2026 11:35:38` |
| **ESP-IDF Version (`idf_ver`)** | `v5.5.3` |
| **App ELF SHA256** | `e1a62f0e614256247471be9ae7a81ba58b453e2571fd4b4582491bae97f46ee0` |
| **App Entry Point** | `0x403802f2` |
| **App Image Size** | `2,569,459` bytes (`~2.45 MB`, `81.7%` of the 3 MB `factory` partition) |

### 1.3 `factory` Application Segment Layout (6 Segments)
| Index | Load Address | Length (Bytes) | Memory Region | Contents |
| :---: | :---: | ---: | :--- | :--- |
| 0 | `0x3c0f0020` | `1,597,972` (`1560.5 KB`) | **DROM** | `esp_app_desc_t`, constant strings, LVGL/NimBLE tables, and ~`1.0 MB` of embedded CJK bitmap fonts and UI/pet sprites |
| 1 | `0x3fc99200` | `14,140` (`13.8 KB`) | **DRAM** | Initialized global variables |
| 2 | `0x40380000` | `26,264` (`25.6 KB`) | **IRAM** | Interrupt vectors and latency-critical routines |
| 3 | `0x42000020` | `963,704` (`941.1 KB`) | **IROM** | Main Flash XIP executable code |
| 4 | `0x40386698` | `76,624` (`74.8 KB`) | **IRAM** | Driver / BLE / RTOS IRAM code |
| 5 | `0x50000000` | `60` | **RTC FAST** | Deep-sleep retained state |

---

## 2. 8 MB Flash Partition Table (`@ 0x008000`)

The factory firmware has **no OTA slots** (single `factory` app partition). Notably, although the five asset partitions declare subtype `spiffs` in the partition table, **none of them use a SPIFFS filesystem** — the firmware accesses them directly via raw partition I/O and `esp_partition_mmap`.

| Name | Type | Declared Subtype | Offset | Size | Used | Actual Format & Purpose |
| :--- | :--- | :--- | :---: | :---: | ---: | :--- |
| `nvs` | `data` | `nvs` | `0x009000` | `0x006000` (24 KB) | `17,293 B` | RF calibration (`phy`) + user profile/settings (`trae_cfg/profile`) |
| `phy_init` | `data` | `phy` | `0x00f000` | `0x001000` (4 KB) | `0 B` | All `0xFF` (empty) |
| `factory` | `app` | `factory` | `0x010000` | `0x300000` (3072 KB) | `2,569,459 B` | Main `trae_card v1.2.2` application |
| `imgstore` | `data` | `spiffs` (raw) | `0x310000` | `0x020000` (128 KB) | `0 B` | User full-screen album photo uploaded over BLE (baseline JPEG) |
| `imgframe` | `data` | `spiffs` (raw) | `0x330000` | `0x026000` (152 KB) | `59,904 B` | **Decoded `96×156` ARGB8888 raw framebuffer** of active avatar, mmap'd directly into LVGL |
| `cardid` | `data` | `nvs` | `0x356000` | `0x004000` (16 KB) | `227 B` | Factory-provisioned device identity NVS (`folotoy-key` namespace) |
| `imguser` | `data` | `spiffs` (raw) | `0x35a000` | `0x020000` (128 KB) | `0 B` | User-uploaded custom avatar (`96×156` PNG or `96×160` baseline JPEG) |
| `audio` | `data` | `spiffs` (raw) | `0x37a000` | `0x080000` (512 KB) | `0 B` | Persisted custom **RTTTL** boot melody |
| `imgava` | `data` | `spiffs` (raw) | `0x3fa000` | `0x100000` (1024 KB) | `129,288 B` | Custom **`AVA1` binary archive** containing 8 built-in `96×156` RGBA PNG avatars |
| *(unallocated)* | — | — | `0x4fa000` | `0x306000` (3096 KB) | `0 B` | ~3 MB trailing erased (`0xFF`) space |

---

## 3. NVS Partition Contents

### 3.1 `cardid` Partition (`0x356000`, 16 KB) — Device Provisioning Identity
A dedicated NVS partition holds factory-provisioned credentials. If corrupted, the firmware intentionally refuses to auto-erase it (preserving the partition for diagnostics) and falls back to degraded mode. On startup it cross-checks `DeviceKey` against the chip's `WIFI_STA` MAC.

- **Namespace**: `folotoy-key`
| Key | Type | Value in This Dump | Description |
| :--- | :--- | :--- | :--- |
| `ProductKey` | `string` | `folotoy` | Product identifier (used for Mini Program binding and broadcast verification) |
| `DeviceKey` | `string` | `98c377f6c0bc` | Device serial number (`SN`), matching the lowercase 12-hex-digit `WIFI_STA` MAC |
| `DeviceSecret` | `string` | `KogPF7m2RM4h` | Per-device secret key (used for QR binding and gateway verification) |
| `HardwareVersion` | `string` | `v1.0.0` | Hardware revision |
| `LampVersion` | `string` | `1.1` | Legacy FoloToy factory provisioning template key |

### 3.2 `nvs` Partition (`0x009000`, 24 KB) — RF Calibration & User Profile
Contains two namespaces:

1. **`phy`** (ESP-IDF RF calibration):
   - `cal_mac`: Calibrated RF MAC address
   - `cal_version`: `1232`
   - `cal_data`: `1904`-byte calibration blob
2. **`trae_cfg`** (Application persistent configuration):
   - `profile`: **245-byte fixed binary struct** (located at file offset `0x00a100` in this dump), storing the factory default profile:

| Struct Offset | Size | Type | Default Value | Field Mapping (aligned with BLE JSON keys) |
| :---: | :---: | :--- | :--- | :--- |
| `0x00` | 1 B | `uint8_t` | `16` (`0x10`) | Struct version / magic |
| `0x01..0x30` | 48 B | `char[48]` | `"FoloToy"` | Display nickname (`nickname` / `name`) |
| `0x31..0xb0` | 128 B | `char[128]` | `"NETRUNNER"` | Title / bio (`title` / `role` / `intro` / `subtitle`) |
| `0xb1..0xb4` | 4 B | `uint32_t` LE | `82` | Cached / placeholder battery percentage (`battery`) |
| `0xb5..0xb8` | 4 B | `uint32_t` LE | `1` | Level (`level`) |
| `0xb9..0xbc` | 4 B | `uint32_t` LE | `0` | Current XP (`xp`) |
| `0xbd..0xc0` | 4 B | `uint32_t` LE | `100` | XP cap (`xp_max`) |
| `0xc1..0xc4` | 4 B | `uint32_t` LE | `1` | Online indicator (`online`) |
| `0xc5..0xc8` | 4 B | `uint32_t` LE | `0` | Token balance (`token`) |
| `0xc9..0xcc` | 4 B | `uint32_t` LE | `40000` | Token cap (`token_max`) |
| `0xcd..0xd0` | 4 B | `uint32_t` LE | `5` | Idle deep-sleep timeout in minutes (`sleep_min` / `standby_time`) |
| `0xd1..0xdc` | 12 B | `uint32_t[3]` | `0, 0, 0` | Mini-game scores (round / cumulative / best) or broadcast sequence |
| `0xdd..0xe0` | 4 B | `uint32_t` LE | `95` | Speaker volume percentage (`volume`, `0..100`) |
| `0xe1..0xe2` | 2 B | `uint8_t[2]` | `0, 0` | State flags (custom avatar flag / pet enable & type) |
| `0xe3..0xf4` | 18 B | `char[18]` | `"avatar-01"` | Active built-in avatar name (`avatar_name`) |

---

## 4. Custom Image Asset Formats

### 4.1 `imgava` Partition (`0x3fa000`) — `AVA1` Built-In Avatar Pack
`imgava` stores a compact read-only binary archive (`AVA1`) mapped into address space via `esp_partition_mmap`:

- **Header (16 bytes, offset `0x00..0x0F`, little-endian)**:
  ```c
  struct ava1_header_t {
      char     magic[4];    // "AVA1"
      uint8_t  version;     // 1
      uint8_t  count;       // 8
      uint16_t data_off;    // 0x00F0 (16 + 8 * 28 = 240)
      uint32_t total_size;  // 129288 (0x1F908)
      uint32_t index_crc32; // 0xCC7258B9 = IEEE CRC32 over index table (0x10..0xEF)
  };
  ```
- **Index Entries (28 bytes each × 8 entries, offset `0x10..0xEF`)**:
  ```c
  struct ava1_entry_t {
      char     name[16];    // NUL-padded name, e.g. "avatar-01"
      uint32_t offset;      // Byte offset relative to start of imgava partition
      uint32_t size;        // PNG payload size in bytes
      uint32_t crc32;       // IEEE CRC32 of the PNG payload (all 8 verified OK)
  };
  ```
- **Built-In Avatars** (all 8 are `96 × 156`, 8-bit RGBA `color_type=6` PNGs):

| Index | Name | Partition Offset | Size (Bytes) | CRC32 | Format |
| :---: | :--- | :---: | ---: | :---: | :--- |
| 0 | `avatar-01` | `0x000F0` | `14,980` | `0xd5bd99cf` | `96×156` 32-bit RGBA PNG |
| 1 | `avatar-02` | `0x03B74` | `14,797` | `0x26accc9c` | `96×156` 32-bit RGBA PNG |
| 2 | `avatar-03` | `0x07544` | `17,530` | `0x03455ead` | `96×156` 32-bit RGBA PNG |
| 3 | `avatar-04` | `0x0B9C0` | `17,009` | `0x7a841925` | `96×156` 32-bit RGBA PNG |
| 4 | `avatar-05` | `0x0FC34` | `15,057` | `0xf6180c71` | `96×156` 32-bit RGBA PNG |
| 5 | `avatar-06` | `0x13708` | `16,485` | `0xb9ef88ab` | `96×156` 32-bit RGBA PNG |
| 6 | `avatar-07` | `0x17770` | `16,810` | `0xe63aea97` | `96×156` 32-bit RGBA PNG |
| 7 | `avatar-08` | `0x1B91C` | `16,364` | `0x406df663` | `96×156` 32-bit RGBA PNG |

### 4.2 `imgframe` Partition (`0x330000`) — Decoded Avatar Framebuffer
Because ESP32-C3 has no external PSRAM, the firmware avoids keeping a 60 KB decoded avatar image in SRAM. Whenever the avatar is switched or uploaded, it stream-decodes the PNG (`96×156`) or baseline JPEG (`96×160`, cropped to `96×156`) directly into the `imgframe` Flash partition as raw **`96 × 156 × 4 = 59,904` bytes of ARGB8888 pixel data**, then memory-maps (`esp_partition_mmap`) the partition straight into LVGL.

### 4.3 `imgstore` (`0x310000`) & `imguser` (`0x35a000`)
- **`imgstore`**: Stores the user's full-screen album photo uploaded via BLE. Only **baseline JPEG** is accepted; a preflight parser rejects progressive, arithmetic-coded, or lossless JPEG streams.
- **`imguser`**: Stores the raw user-uploaded custom avatar image before decoding into `imgframe`.

---

## 5. Software Architecture & Linked Components

Based on embedded component paths and module log tags, the firmware is built from:

- **RTOS & Core IDF**: ESP-IDF `v5.5.3` (`freertos`, `esp_timer`, `esp_pm`, `nvs_flash`, `esp_mm`, `esp_partition`, `mbedtls`, `esp_driver_usb_serial_jtag`).
- **BLE-Only Wireless Stack (No Wi-Fi / No TCP-IP)**:
  - Links **NimBLE** (BLE 5.0 controller + GATT server + GAP advertiser/scanner).
  - **Zero Wi-Fi, LwIP, or HTTP/TLS drivers** are linked. The only Wi-Fi reference is reading the chip's `WIFI_STA` MAC as a fallback SN if `cardid` is missing.
- **Display & UI**:
  - **LVGL 9** + `espressif__esp_lvgl_port` + `lv_qrcode` (for the QR binding screen).
  - `disp_st7789` (SPI2) + `disp_bl` (LEDC PWM backlight). The panel and backlight remain off until the first complete frame is flushed to prevent white-screen flash on boot.
- **Input**:
  - `btn_adc` + `iot_button` on `ADC1_CH0` (`GPIO0`) decoding the 3-button resistor ladder (`UP`, `DOWN`, `OK`), bound to LVGL keypad navigation (`lvgl_btn`).
- **Audio**:
  - `audio_es8311` + `esp_codec_dev` (I2C control + full-duplex I2S TX/RX).
  - Includes an **RTTTL ringtone synthesizer** running in a dedicated `music` task, custom boot melody persistence in the `audio` partition, and a factory **speaker-to-microphone audio loopback test** measuring tone magnitude, peak, RMS, and DC offset against a silent baseline.
- **Fuel Gauge & Deep Sleep Power Management**:
  - `cw2017` (`I2C0 @ 0x63`): checks `UPDATE_FLAG` and loads the custom battery profile `ytl_520mah_moby5500` (`4.2v_520mah`) into register `0x10` if not already programmed, then polls SOC periodically with EMA smoothing.
  - **Clean Deep Sleep Sequence**: After `standby_time` minutes of inactivity (default `5` min, `0` = disabled), the firmware stops ADC button polling, verifies `GPIO0` is not held low, forces **CW2017** into register-verified sleep, forces **ES8311** into register-verified sleep while tri-stating I2S/I2C pins, issues **ST7789 `DISPOFF + SLPIN`** with backlight low, stops BLE advertising/scanning, and enters ESP32-C3 deep sleep. Any of the 3 buttons wakes the chip via `GPIO0` (deep-sleep wake skips the QR binding screen and boot RTTTL chime).

---

## 6. Built-In Features

1. **QR Binding & Digital Badge Home (`trae_card`)**
   - On first boot (when avatar, nickname, intro, boot audio, and album photo are all factory defaults), displays a QR binding screen encoding `https://ai-passport.folotoy.cn?s=<SN>&k=<Key>` (press any side button to enter the main UI).
   - Main badge view shows the active `96×156` avatar, nickname (`FoloToy`), title/intro (`NETRUNNER`), level/XP/token balance, clock & weekday (defaults to `2026-01-01 00:00` until synced over BLE), and battery percentage.
2. **WeChat Mini Program BLE GATT Protocol (`ble_config`)**
   - Single active connection, tiered active MTU negotiation, chunked frame reassembly with timeout reporting, notification characteristic (`...0011`, CCCD), and a **screen-capture streaming characteristic** (which toggles BLE modem sleep during transfer).
   - **JSON Config Push**: Supports `nickname`, `title`, `role`, `intro`, `subtitle`, `avatar_name`, `battery`, `level`, `xp`, `xp_max`, `token`, `token_max`, `online`, `time` (Unix epoch sync), `sleep_min`, `volume`, `game_clear`, and `img_mode` (`fullscreen` / `avatar`).
   - **Image Upload**: Chunked baseline JPEG / PNG upload to `imgstore` (Album) or `imguser` + `imgframe` (Avatar).
   - **Boot Melody Upload**: 2-byte little-endian `total_len` + chunked RTTTL string validated and saved to `audio`, then played immediately.
3. **BLE Broadcast Scanner (`ble_scan`)**
   - Passive background BLE scan receiving custom venue/gateway broadcasts:
     - **Signed Token Broadcasts**: Cryptographically verified against gateway key, supporting balance updates (`op` / `balance` / `seq`) persisted to NVS.
     - **Profile Broadcasts (v2 & v3)**: Remote updates of profile fields and built-in avatar selection (`avatar_id` / `field` / `txn`).
     - **Pet Toggle Broadcasts**: Remotely enables/disables pet mode and selects pet type.
4. **Built-In Mini-Game: `LANE RUNNER` (`GAME`)**
   - Controls: `UP / DOWN` to switch lanes, `OK` to dash (`DASH`), `OK` to retry after `GAME OVER`, hold `OK` to exit.
   - Persists per-round, cumulative, and best scores (`SCORE` / `BEST`) locally in NVS; cleared via `game_clear` after Mini Program sync.
5. **Photo Album (`ALBUM`) & Virtual Pet (`PET`)**
   - **Album**: Full-screen viewer for the JPEG stored in `imgstore`, with exit debounce and automatic avatar framebuffer restoration.
   - **Pet (`我的宠物`)**: Includes 6 built-in mascots: `TRAE宝` (TRAE-bao), `向日葵小葵` (Sunflower), `旅伴博博` (Traveler Bobo), `仙人掌刺刺` (Cactus), `泰迪熊乐乐` (Teddy Bear), and `熊猫萌萌` (Panda). Hold `OK` to exit.
6. **Hardcoded RTTTL Sound Effects**
   - `ok:d=16,o=6,b=200:c,e,g`
   - `warn:d=8,o=7,b=210:c,16p,c`
   - `coin:d=32,o=6,b=180:b5,4e6`
   - `down:d=32,o=5,b=190:e6,c6,g,e,c`
   - `die:d=16,o=4,b=180:b,f5,16p,f5,8e5,8c5`
7. **On-Device Factory Self-Test Mode**
   - **Hold `OK` while powering on** to launch interactive factory self-test, sequentially verifying `I2C` (ES8311 + CW2017), `AUDIO` (speaker-to-mic loopback tone test), `BATT` (CW2017 SOC & voltage), `BLE` (advertising & SN), `DISP` (display pattern), and `BTN` (requires pressing `UP`, `DOWN`, and `OK` twice each within 10 seconds).

---

## 7. USB-Serial Factory & Debug AT Commands

Accessible over the ESP32-C3 native **USB Serial/JTAG** interface (`115200 8N1`, `/dev/cu.usbmodem*`):

| Command | Description |
| :--- | :--- |
| `at+command=?` | List all supported serial commands |
| `at+config=?` | Print current config: `sn`, `key`, `hw`, `provisioned`, `volume`, `standby_time`, `name` |
| `at+config=common,volume,<0-100>` | Set speaker volume percentage and save to NVS |
| `at+config=common,standby_time,<sec>` | Set idle auto-sleep timeout in seconds (`0` = never sleep) |
| `at+command=restart,now` / `at+reboot` | Reboot immediately |
| `at+command=binding,reset` | Factory-reset user data (clears profile, custom audio, and images, then reboots; preserves `cardid`) |
| `AT+CARDID?` | Query `cardid` identity summary (`sn`, `hw`, `pk_fp`, `provisioned`) |
| `AT+CARDID=<params>` | Provision identity fields (`pk`, `hw`, etc.; `sn` is read-only) |
| `AT+TEST?` | Query available self-test items |
| `AT+TEST=<item>` | Run full or individual test: `SELFTEST` / `I2C` / `AUDIO` / `BATT` / `BLE` / `DISP` / `BTN` / `ID` / `INFO` |

---

## 8. Restoring Firmware & Extracting Assets

### Full Flash Restore (`esptool.py`)
Replace `/dev/cu.usbmodem2201` with your device's serial port:

```bash
esptool.py --chip esp32c3 -p /dev/cu.usbmodem2201 -b 460800 \
  write_flash 0x0 foloplay_factory_8mb.bin
```

> [!CAUTION]
> When flashing onto a **different** FoloPlay unit, back up that unit's own `cardid` partition (`0x356000`, size `0x4000`) first and restore it afterward so its original `DeviceKey` / `DeviceSecret` remain intact.

### Extract All 8 Built-In Avatar PNGs from `imgava` (`AVA1`)
```bash
python3 -c '
import struct, os
d = open("foloplay_factory_8mb.bin", "rb").read()[0x3fa000:0x4fa000]
magic, ver, cnt, doff, tot, crc = struct.unpack("<4sBBHII", d[:16])
os.makedirs("avatars", exist_ok=True)
for i in range(cnt):
    name, off, sz, _ = struct.unpack("<16sIII", d[16+i*28:16+(i+1)*28])
    fn = name.split(b"\0")[0].decode() + ".png"
    open(os.path.join("avatars", fn), "wb").write(d[off:off+sz])
    print("Extracted", fn, sz, "bytes")
'
```

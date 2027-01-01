# FoloPlay 原厂固件分析文档 (`trae_card v1.2.2`)

本文档对 FoloPlay（ESP32-C3，硬件版本 `v1.0.0`）出厂整片 8 MB SPI Flash 备份镜像 [`foloplay_factory_8mb.bin`](./foloplay_factory_8mb.bin) 的分区布局、NVS 数据、自定义资源格式、软件架构、内置功能与产测串口指令进行完整分析与归档。

> [!NOTE]
> 该镜像直接读取自单台实机设备，包含本机独有的 `cardid` 身份凭据（`DeviceKey` / `DeviceSecret`）与射频校准数据（`phy_cal`）。如需将原厂固件刷入**另一台**设备，请勿直接覆盖其 `cardid` 分区（`0x356000`），否则设备启动时会校验 `DeviceKey` 与本机 `WIFI_STA` MAC 是否匹配并报错。

---

## 1. 镜像概览与固件元信息

### 1.1 备份文件信息
| 项目 | 数值 |
| :--- | :--- |
| **文件名** | `foloplay_factory_8mb.bin` |
| **大小** | `8,388,608` 字节（8 MB 完整 Flash 转储） |
| **SHA256** | `0848afd25b35908cdb71f5ee7f349754f6f048718a91358dca73da441d9cc072` |
| **MD5** | `8ef593d012285ba09d2dfc8ff9792741` |
| **目标芯片** | ESP32-C3（QFN32，单核 RISC-V，无 PSRAM） |
| **Flash 参数** | `DIO` / `80 MHz` / `8 MB` |

### 1.2 引导程序与应用程序头 (`esp_app_desc_t` @ `0x010000`)
| 字段 | 数值 |
| :--- | :--- |
| **Bootloader** | `@ 0x000000`，入口地址 `0x403cbf1a`，ESP-IDF 二级引导 |
| **项目名 (`project_name`)** | `trae_card`（FoloToy × TRAE AI Passport 电子工牌/徽章） |
| **固件版本 (`version`)** | `1.2.2` |
| **编译时间 (`date` / `time`)** | `Sep 15 2026 11:35:38` |
| **ESP-IDF 版本 (`idf_ver`)** | `v5.5.3` |
| **App ELF SHA256** | `e1a62f0e614256247471be9ae7a81ba58b453e2571fd4b4582491bae97f46ee0` |
| **App 入口地址** | `0x403802f2` |
| **App 镜像体积** | `2,569,459` 字节（约 `2.45 MB`，占 `factory` 分区 `81.7%`） |

### 1.3 `factory` 镜像内存段布局（共 6 段）
| 段序号 | 加载地址 | 长度 (Bytes) | 归属区域 | 说明 |
| :---: | :---: | ---: | :--- | :--- |
| 0 | `0x3c0f0020` | `1,597,972` (`1560.5 KB`) | **DROM** | `esp_app_desc_t`、常量字符串、LVGL/NimBLE 表、约 `1.0 MB` 嵌入式中文点阵字库与 UI/宠物图素 |
| 1 | `0x3fc99200` | `14,140` (`13.8 KB`) | **DRAM** | 初始化全局变量 |
| 2 | `0x40380000` | `26,264` (`25.6 KB`) | **IRAM** | 中断向量与高频关键代码 |
| 3 | `0x42000020` | `963,704` (`941.1 KB`) | **IROM** | 主程序 Flash XIP 代码 |
| 4 | `0x40386698` | `76,624` (`74.8 KB`) | **IRAM** | 驱动/BLE/RTOS IRAM 代码段 |
| 5 | `0x50000000` | `60` | **RTC FAST** | 深度睡眠唤醒保留数据 |

---

## 2. 8 MB Flash 分区表 (`@ 0x008000`)

原厂固件**没有配置 OTA 分区**（仅单 `factory` 分区）。另外值得注意的是，5 个资源分区在分区表中声明的子类型均为 `spiffs`，但**实际并未挂载 SPIFFS 文件系统**，而是直接通过 `esp_partition_mmap` / 裸块读写存放原始帧缓冲或自定义二进制包。

| 分区名 | Type | Subtype (声明) | 起始偏移 | 大小 | 实际已用 | 实际数据格式与用途 |
| :--- | :--- | :--- | :---: | :---: | ---: | :--- |
| `nvs` | `data` | `nvs` | `0x009000` | `0x006000` (24 KB) | `17,293 B` | 射频校准 (`phy`) + 用户档案/配置 (`trae_cfg/profile`) |
| `phy_init` | `data` | `phy` | `0x00f000` | `0x001000` (4 KB) | `0 B` | 全 `0xFF`（空） |
| `factory` | `app` | `factory` | `0x010000` | `0x300000` (3072 KB) | `2,569,459 B` | 主固件 `trae_card v1.2.2` |
| `imgstore` | `data` | `spiffs` (裸用) | `0x310000` | `0x020000` (128 KB) | `0 B` | 用户通过小程序 BLE 上传的**全屏相册图片**（基线 JPEG） |
| `imgframe` | `data` | `spiffs` (裸用) | `0x330000` | `0x026000` (152 KB) | `59,904 B` | 当前生效头像的**已解码 `96×156` ARGB8888 原始帧缓冲**，mmap 给 LVGL 直接渲染 |
| `cardid` | `data` | `nvs` | `0x356000` | `0x004000` (16 KB) | `227 B` | 产线烧录的设备唯一身份 NVS（`folotoy-key` 命名空间） |
| `imguser` | `data` | `spiffs` (裸用) | `0x35a000` | `0x020000` (128 KB) | `0 B` | 用户通过 BLE 上传的**自定义头像原图**（`96×156` PNG 或 `96×160` 基线 JPEG） |
| `audio` | `data` | `spiffs` (裸用) | `0x37a000` | `0x080000` (512 KB) | `0 B` | 持久化保存的自定义 **RTTTL 开机音乐** |
| `imgava` | `data` | `spiffs` (裸用) | `0x3fa000` | `0x100000` (1024 KB) | `129,288 B` | 自定义 **`AVA1` 二进制资源包**，内置 8 张 `96×156` RGBA PNG 头像 |
| *(未分配)* | — | — | `0x4fa000` | `0x306000` (3096 KB) | `0 B` | 尾部约 3 MB 全 `0xFF` 擦除空间 |

---

## 3. NVS 分区内容详解

### 3.1 `cardid` 分区 (`0x356000`, 16 KB) — 设备产线身份
使用独立 NVS 分区存放出厂烧录凭据，固件启动时若检测到损坏会保留现场（不自动擦除）并降级运行，同时校验 `DeviceKey` 是否与芯片 `WIFI_STA` MAC 一致：

- **Namespace**: `folotoy-key`
| Key | 类型 | 本机实测值 | 说明 |
| :--- | :--- | :--- | :--- |
| `ProductKey` | `string` | `folotoy` | 产品标识（用于小程序绑定与广播验签） |
| `DeviceKey` | `string` | `98c377f6c0bc` | 设备序列号 SN（等于 12 位小写 `WIFI_STA` MAC） |
| `DeviceSecret` | `string` | `KogPF7m2RM4h` | 设备密钥（本机独有，用于二维码绑定与网关校验） |
| `HardwareVersion` | `string` | `v1.0.0` | 硬件版本号 |
| `LampVersion` | `string` | `1.1` | 产线通用字段（沿用 FoloToy 家族烧录模板） |

### 3.2 `nvs` 分区 (`0x009000`, 24 KB) — 系统校准与用户档案
包含两个命名空间：

1. **`phy`**（ESP-IDF 射频校准）：
   - `cal_mac`：本机射频校准 MAC
   - `cal_version`：`1232`
   - `cal_data`：`1904` 字节校准 blob
2. **`trae_cfg`**（应用持久化配置）：
   - `profile`：**245 字节固定二进制结构体**（在本镜像文件偏移 `0x00a100` 处），对应原厂出厂默认档案：

| 结构体偏移 | 长度 | 类型 | 本机默认值 | 推测/对应字段（与 BLE JSON 键一致） |
| :---: | :---: | :--- | :--- | :--- |
| `0x00` | 1 B | `uint8_t` | `16` (`0x10`) | 结构体版本 / Magic |
| `0x01..0x30` | 48 B | `char[48]` | `"FoloToy"` | 昵称 (`nickname` / `name`) |
| `0x31..0xb0` | 128 B | `char[128]` | `"NETRUNNER"` | 头衔/简介 (`title` / `role` / `intro` / `subtitle`) |
| `0xb1..0xb4` | 4 B | `uint32_t` LE | `82` | 电量缓存/默认占位 (`battery`) |
| `0xb5..0xb8` | 4 B | `uint32_t` LE | `1` | 等级 (`level`) |
| `0xb9..0xbc` | 4 B | `uint32_t` LE | `0` | 当前经验值 (`xp`) |
| `0xbd..0xc0` | 4 B | `uint32_t` LE | `100` | 经验上限 (`xp_max`) |
| `0xc1..0xc4` | 4 B | `uint32_t` LE | `1` | 在线状态标记 (`online`) |
| `0xc5..0xc8` | 4 B | `uint32_t` LE | `0` | Token 余额 (`token`) |
| `0xc9..0xcc` | 4 B | `uint32_t` LE | `40000` | Token 上限 (`token_max`) |
| `0xcd..0xd0` | 4 B | `uint32_t` LE | `5` | 自动深睡超时，单位分钟 (`sleep_min` / `standby_time`) |
| `0xd1..0xdc` | 12 B | `uint32_t[3]` | `0, 0, 0` | 游戏积分 / 累计 / 最高分或广播序号 |
| `0xdd..0xe0` | 4 B | `uint32_t` LE | `95` | 扬声器音量百分比 (`volume`, `0..100`) |
| `0xe1..0xe2` | 2 B | `uint8_t[2]` | `0, 0` | 状态标志位（自定义头像来源 / 宠物开关与类型） |
| `0xe3..0xf4` | 18 B | `char[18]` | `"avatar-01"` | 当前内置头像名 (`avatar_name`) |

---

## 4. 自定义图像资源格式

### 4.1 `imgava` 分区 (`0x3fa000`) — `AVA1` 内置头像包
`imgava` 存放一个轻量级只读二进制归档（`AVA1`），通过 `esp_partition_mmap` 直接映射访问：

- **文件头（16 字节，偏移 `0x00..0x0F`，小端序）**：
  ```c
  struct ava1_header_t {
      char     magic[4];    // "AVA1"
      uint8_t  version;     // 1
      uint8_t  count;       // 8
      uint16_t data_off;    // 0x00F0 (16 + 8 * 28 = 240)
      uint32_t total_size;  // 129288 (0x1F908)
      uint32_t index_crc32; // 0xCC7258B9 = CRC32(offset 0x10..0xEF 索引表)
  };
  ```
- **索引项（每项 28 字节，共 8 项，偏移 `0x10..0xEF`）**：
  ```c
  struct ava1_entry_t {
      char     name[16];    // NUL 填充名称，如 "avatar-01"
      uint32_t offset;      // 相对 imgava 分区起始的字节偏移
      uint32_t size;        // PNG 文件字节数
      uint32_t crc32;       // 对应 PNG 数据的 IEEE CRC32（全部校验通过）
  };
  ```
- **内置 8 张头像明细**（全部为 `96 × 156` 像素、8-bit RGBA `color_type=6` PNG）：

| 序号 | 名称 | 分区内偏移 | 大小 (Bytes) | CRC32 | 规格 |
| :---: | :--- | :---: | ---: | :---: | :--- |
| 0 | `avatar-01` | `0x000F0` | `14,980` | `0xd5bd99cf` | `96×156` 32-bit RGBA PNG |
| 1 | `avatar-02` | `0x03B74` | `14,797` | `0x26accc9c` | `96×156` 32-bit RGBA PNG |
| 2 | `avatar-03` | `0x07544` | `17,530` | `0x03455ead` | `96×156` 32-bit RGBA PNG |
| 3 | `avatar-04` | `0x0B9C0` | `17,009` | `0x7a841925` | `96×156` 32-bit RGBA PNG |
| 4 | `avatar-05` | `0x0FC34` | `15,057` | `0xf6180c71` | `96×156` 32-bit RGBA PNG |
| 5 | `avatar-06` | `0x13708` | `16,485` | `0xb9ef88ab` | `96×156` 32-bit RGBA PNG |
| 6 | `avatar-07` | `0x17770` | `16,810` | `0xe63aea97` | `96×156` 32-bit RGBA PNG |
| 7 | `avatar-08` | `0x1B91C` | `16,364` | `0x406df663` | `96×156` 32-bit RGBA PNG |

### 4.2 `imgframe` 分区 (`0x330000`) — 解码后头像帧缓冲
由于 ESP32-C3 没有外部 PSRAM，原厂固件采用了一个很巧妙的省内存设计：切换或上传头像时，先流式解码 PNG（`96×156`）或基线 JPEG（`96×160` 裁切至 `96×156`），直接将解码后的 **`96 × 156 × 4 = 59,904` 字节 ARGB8888 原始像素**写入 `imgframe` Flash 分区，再通过 Flash `mmap` 直接作为 LVGL 图像数据源渲染，完全不占用 RAM 帧缓冲。

### 4.3 `imgstore` (`0x310000`) 与 `imguser` (`0x35a000`)
- **`imgstore`**：存放小程序下发的全屏相册图片（仅支持**基线 JPEG**，会预检拒绝渐进式/算术编码/无损 JPEG）。
- **`imguser`**：存放小程序下发的用户自定义头像原图，解码后同步写入 `imgframe`。

---

## 5. 软件架构与驱动组件

通过分析固件内链接的 ESP-IDF 组件路径与模块日志标签，原厂固件的软件栈构成如下：

- **RTOS 与核心框架**：ESP-IDF `v5.5.3`（FreeRTOS、`esp_timer`、`esp_pm`、`nvs_flash`、`esp_mm`、`esp_partition`、`mbedtls`、`usb_serial_jtag`）
- **纯蓝牙架构（无 Wi-Fi / 无 TCP-IP）**：
  - 链接了 **NimBLE**（BLE 5.0 控制器 + GATT Server + GAP 广播/扫描器）。
  - **完全未链接** Wi-Fi 驱动、LwIP、HTTP/TLS 网络栈（仅在 `cardid` 缺失时读取芯片 `WIFI_STA` MAC 作为默认 SN）。
- **图形界面**：
  - **LVGL 9** + `espressif__esp_lvgl_port` + `lv_qrcode`（生成扫码绑定页二维码）。
  - 屏幕驱动 `disp_st7789`（SPI2）+ `disp_bl`（LEDC PWM 背光），首帧渲染完毕后才开启面板与背光以避免白屏闪烁。
- **输入按键**：
  - `btn_adc` + `iot_button`（单 ADC 通道 `GPIO0` 电阻分压识别 `UP`、`DOWN`、`OK` 3 键），接入 LVGL 焦点导航（`lvgl_btn`）。
- **音频系统**：
  - `audio_es8311` + `esp_codec_dev`（I2C 控制 + I2S 全双工 TX/RX）。
  - 支持 **RTTTL 乐谱合成播放**（独立 `music` 任务），支持开机音乐持久化到 `audio` 分区，以及产测 1 kHz 左右扬声器→麦克风**音频回环检测**。
- **电量计与电源管理**：
  - `cw2017`（I2C 地址 `0x63`）：支持检测 `UPDATE_FLAG`，首次写入定制电池模型 `ytl_520mah_moby5500`（`4.2v_520mah`）至寄存器 `0x10`，后台周期采样并做 EMA 平滑防跳变。
  - **低功耗深度睡眠**：空闲达到 `standby_time`（默认 `5` 分钟，`0` 为永不）后，依次停止按键采样、校验 `GPIO0` 非低电平、执行 **CW2017 寄存器校验休眠**、**ES8311 寄存器校验强制休眠 + I2S/I2C 引脚高阻**、**ST7789 `DISPOFF + SLPIN` + 背光拉低**、停止 BLE 广播/扫描，最后进入 ESP32-C3 Deep Sleep；按任意功能键通过 `GPIO0` 唤醒（深睡唤醒会跳过扫码页与开机 RTTTL 音乐）。

---

## 6. 原厂功能清单

1. **扫码绑定与电子工牌主页 (`trae_card`)**
   - 当检测到头像、姓名、简介、音频、全屏照片均为出厂默认值时，开机显示扫码绑定页（二维码内容：`https://ai-passport.folotoy.cn?s=<SN>&k=<Key>`，提示“扫码开启配置 / 也可扫描背面二维码 / 点击右侧任意按键进入界面”）。
   - 主页展示当前头像（`96×156`）、昵称（默认 `FoloToy`）、头衔/简介（默认 `NETRUNNER`）、等级/经验/Token 余额、时间/星期（默认起点 `2026-01-01 00:00`，BLE 对时后覆盖）与电池电量。
2. **微信小程序 BLE GATT 协议 (`ble_config`)**
   - 支持单连接、主动阶梯 MTU 协商、分片帧重组（含超时丢弃与状态回报）及 `...0011` 通知特征（CCCD 订阅）与**屏幕截图回传特征**（传输截图时动态控制 BLE modem sleep）。
   - **JSON 配置下发**：支持 `nickname`、`title`、`role`、`intro`、`subtitle`、`avatar_name`、`battery`、`level`、`xp`、`xp_max`、`token`、`token_max`、`online`、`time`（epoch 对时）、`sleep_min`、`volume`、`game_clear`、`img_mode`（`fullscreen` / `avatar`）等字段。
   - **图片传输**：分片上传基线 JPEG / PNG，写入 `imgstore`（全屏相册 `ALBUM`）或 `imguser` + `imgframe`（头像）。
   - **开机音乐传输**：2 字节小端 `total_len` + 分片 RTTTL 文本，校验格式后写入 `audio` 分区并立即试播。
3. **BLE 广播扫描接收 (`ble_scan`)**
   - 后台被动扫描来自网关/会场基站的自定义 BLE 广播包：
     - **Token 余额广播**：带网关签名校验，支持增量/设定操作（`op` / `balance` / `seq`）并落盘 NVS。
     - **档案广播（v2 / v3）**：支持远程推送更新用户档案字段与内置头像（`avatar_id` / `field` / `txn`）。
     - **宠物开关广播**：远程开关宠物功能及切换宠物类型。
4. **内置小游戏：`LANE RUNNER` (`GAME`)**
   - 三键玩法：`UP / DOWN` 切换跑道、`OK` 冲刺（`DASH`）、游戏结束后 `OK` 重试、长按退出。
   - 本地持久化记录单局得分、累计得分与最高分（`SCORE` / `BEST`），与小程序同步后可通过 `game_clear` 清零。
5. **电子相册 (`ALBUM`) 与我的宠物 (`PET`)**
   - **相册**：全屏展示 `imgstore` 中上传的图片，退出带防误触去抖并恢复主页头像。
   - **我的宠物**：内置 6 个中文宠物/吉祥物角色：`TRAE宝`、`向日葵小葵`、`旅伴博博`、`仙人掌刺刺`、`泰迪熊乐乐`、`熊猫萌萌`（长按确定键退出）。
6. **内置 RTTTL 音效**
   - 音效/游戏提示音硬编码在固件中：
     - `ok:d=16,o=6,b=200:c,e,g`
     - `warn:d=8,o=7,b=210:c,16p,c`
     - `coin:d=32,o=6,b=180:b5,4e6`
     - `down:d=32,o=5,b=190:e6,c6,g,e,c`
     - `die:d=16,o=4,b=180:b,f5,16p,f5,8e5,8c5`
7. **产测自检模式**
   - **上电时按住确定键 (`OK`)** 可直接进入屏幕交互式产测自检，自动依次检测 `I2C`（ES8311 + CW2017）、`AUDIO`（扬声器发声 + 麦克风回环频谱检测）、`BATT`（CW2017 电量与电压）、`BLE`（广播启动与 SN）、`DISP`（彩条/显示测试）、`BTN`（要求在 10 秒内将 上/下/确定 各按两下）。

---

## 7. USB 串口产线 / 调试 AT 指令参考

设备通过 ESP32-C3 原生 **USB Serial/JTAG**（`115200 8N1`，`/dev/cu.usbmodem*`）提供命令行交互接口（不区分部分指令大小写）：

| 指令 | 功能说明 |
| :--- | :--- |
| `at+command=?` | 列出所有支持的串口指令 |
| `at+config=?` | 查看当前配置：`sn`, `key`, `hw`, `provisioned`, `volume`, `standby_time`, `name` |
| `at+config=common,volume,<0-100>` | 设置扬声器音量并保存到 NVS |
| `at+config=common,standby_time,<秒>` | 设置空闲自动深睡时间（秒，`0` 表示永不深睡） |
| `at+command=restart,now` 或 `at+reboot` | 立即重启设备 |
| `at+command=binding,reset` | 重置用户绑定数据（清除档案、自定义音乐与图片并重启，不清除 `cardid`） |
| `AT+CARDID?` | 查询 `cardid` 分区身份摘要（`sn`, `hw`, `pk_fp`, `provisioned`） |
| `AT+CARDID=<参数>` | 写入产线身份字段（`pk`, `hw` 等，`sn` 只读） |
| `AT+TEST?` | 查询可用产测项目 |
| `AT+TEST=<项>` | 单项或全量产测：`SELFTEST` / `I2C` / `AUDIO` / `BATT` / `BLE` / `DISP` / `BTN` / `ID` / `INFO` |

---

## 8. 恢复刷写原厂固件

如需将设备恢复至出厂状态，可通过 `esptool.py` 整片回刷（请将串口路径替换为实际设备端口）：

```bash
# 完整恢复 8 MB Flash（含本机 cardid 与 nvs）
esptool.py --chip esp32c3 -p /dev/cu.usbmodem2201 -b 460800 \
  write_flash 0x0 foloplay_factory_8mb.bin
```

> [!CAUTION]
> 如果刷写目标为**另一台** FoloPlay 设备，建议先备份目标机自己的 `cardid` 分区（`0x356000`，长度 `0x4000`），刷完原厂镜像后再把目标机原有的 `cardid` 回刷回去，以保留其原始 `DeviceKey` / `DeviceSecret`。

```bash
# 仅提取 8 张内置头像 PNG（示例：Python 快速解包 imgava）
python3 -c '
import struct, os
d = open("foloplay_factory_8mb.bin","rb").read()[0x3fa000:0x4fa000]
magic, ver, cnt, doff, tot, crc = struct.unpack("<4sBBHII", d[:16])
os.makedirs("avatars", exist_ok=True)
for i in range(cnt):
    name, off, sz, _ = struct.unpack("<16sIII", d[16+i*28:16+(i+1)*28])
    fn = name.split(b"\0")[0].decode() + ".png"
    open(os.path.join("avatars", fn), "wb").write(d[off:off+sz])
    print("Extracted", fn, sz, "bytes")
'
```

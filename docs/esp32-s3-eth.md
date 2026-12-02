# ESP32-S3-ETH 引脚整理

> **来源**：[esp32-s3-eth.png](esp32-s3-eth.png)（Waveshare ESP32-S3-ETH 板载 40 pin 排针引脚图）
> **整理日期**：2026-12-02
> **说明**：§1～§4 只整理图片里画出来的内容；§5 是与本项目 `boards/esp32s3_eth/config.h` 的对照，**不是图片信息**，单独列出以免混淆。

![ESP32-S3-ETH 引脚图](esp32-s3-eth.png)

---

## 1. 图例（颜色 → 类别）

| 颜色 | 图中色值 | 类别 | 含义 |
|:---:|:---:|---|---|
| 红 | `#BF302D` | **Power** | 电源 |
| 黑 | `#292A2F` | **Ground** | 地 |
| 绿 | `#7ABD4A` | **GPIO** | 通用输入输出 |
| 浅绿 | `#C3E2A5` | **GPIO (Used)** | 已被板载资源占用 |
| 灰 | `#939693` | **USB** | USB |
| 粉 | `#E19E9E` | **System Control** | 系统控制 |
| 棕 | `#7E412A` | **SD Card** | SD 卡 |
| 蓝 | `#4586D5` | **ETH** | 以太网 |
| 紫 | `#7A66BC` | *（图例未列）* | UART0 RX / TX 标注框 |

> 色值是对图中色块取中位数得到的，可用于与原图核对。

---

## 2. 40 pin 排针总表（左右两列，与图片布局一致）

USB 口朝上时，**右列为 pin 1～20（从上到下），左列为 pin 40～21（从上到下）**；同一行左右两脚编号之和恒为 41。

| 左侧 | 名称 | 类别 | 右侧 | 名称 | 类别 |
| ---: | --- | --- | ---: | --- | --- |
| 40 | VBUS | 电源（红） | 1 | GPIO20 | GPIO（绿）· 旁注 **D.P**（USB D+） |
| 39 | VSYS | 电源（红） | 2 | GPIO19 | GPIO（绿）· 旁注 **D.N**（USB D−） |
| 38 | GND | 地（黑） | 3 | GND | 地（黑） |
| 37 | 3V3_EN | 系统控制（粉） | 4 | GPIO48 | GPIO（绿） |
| 36 | 3V3 | 电源（红） | 5 | GPIO47 | GPIO（绿） |
| 35 | GPIO21 | GPIO（绿） | 6 | GPIO46 | GPIO（绿） |
| 34 | GPIO17 | GPIO（绿） | 7 | GPIO45 | GPIO（绿） |
| 33 | GND | 地（黑） | 8 | GND | 地（黑） |
| 32 | GPIO16 | GPIO（绿） | 9 | GPIO42 | GPIO（绿） |
| 31 | GPIO18 | GPIO（绿） | 10 | GPIO41 | GPIO（绿） |
| 30 | CHIP_UP | 系统控制（粉） | 11 | GPIO40 | GPIO（绿） |
| 29 | GPIO15 | GPIO（绿） | 12 | GPIO39 | GPIO（绿） |
| 28 | GND | 地（黑） | 13 | GND | 地（黑） |
| 27 | GPIO3 | GPIO（绿） | 14 | GPIO38 | GPIO（绿） |
| 26 | GPIO2 | GPIO（绿） | 15 | GPIO37 | GPIO（绿） |
| 25 | GPIO1 | GPIO（绿） | 16 | GPIO36 | GPIO（绿） |
| 24 | GPIO0 | GPIO（绿） | 17 | GPIO35 | GPIO（绿） |
| 23 | GND | 地（黑） | 18 | GND | 地（黑） |
| 22 | GPIO44 | GPIO（绿）· 旁注 **UART0 RX**（紫） | 19 | GPIO34 | GPIO（绿） |
| 21 | GPIO43 | GPIO（绿）· 旁注 **UART0 TX**（紫） | 20 | GPIO33 | GPIO（绿） |

---

## 3. 按类别汇总

### 3.1 电源（红）— 3 脚

| 引脚 | 名称 |
| ---: | --- |
| 40 | VBUS（USB 供电） |
| 39 | VSYS（系统电源） |
| 36 | 3V3 |

### 3.2 地（黑）— 8 脚

左列：**38 · 33 · 28 · 23**　右列：**3 · 8 · 13 · 18**

### 3.3 系统控制（粉）— 2 脚

| 引脚 | 名称 |
| ---: | --- |
| 37 | 3V3_EN（3.3 V 使能） |
| 30 | CHIP_UP（芯片使能 / 复位） |

### 3.4 GPIO（绿）— 27 脚

图中**全部 27 个 GPIO 都标为同一绿色「GPIO」**，没有任何一个标成浅绿「GPIO (Used)」（已逐框取色核对，27 框色值均落在 `#7ABD4A` 附近，偏差 ≤ 7）。

| 位置 | 引脚 |
| --- | --- |
| 左列（11 个） | 35 **G21** · 34 **G17** · 32 **G16** · 31 **G18** · 29 **G15** · 27 **G3** · 26 **G2** · 25 **G1** · 24 **G0** · 22 **G44** · 21 **G43** |
| 右列（16 个） | 1 **G20** · 2 **G19** · 4 **G48** · 5 **G47** · 6 **G46** · 7 **G45** · 9 **G42** · 10 **G41** · 11 **G40** · 12 **G39** · 14 **G38** · 15 **G37** · 16 **G36** · 17 **G35** · 19 **G34** · 20 **G33** |

带附加旁注的 GPIO：

| GPIO | 引脚 | 旁注 | 含义 |
| --- | ---: | --- | --- |
| GPIO20 | 1 | D.P | 原生 USB D+（灰框） |
| GPIO19 | 2 | D.N | 原生 USB D−（灰框） |
| GPIO44 | 22 | UART0 RX | 串口控制台接收（紫框） |
| GPIO43 | 21 | UART0 TX | 串口控制台发送（紫框） |

### 3.5 图例里有、排针上没有的类别

| 类别 | 排针上出现次数 | 结论 |
| --- |:---:| --- |
| GPIO (Used)（浅绿） | 0 | 图中没有把任何排针标为"已占用"（见 §3.4 说明） |
| USB（灰） | 0（仅 D.P / D.N 旁注框） | USB 数据脚本体仍标为 GPIO 绿色，灰色只用于旁注 |
| SD Card（棕） | 0 | **板载 TF 卡座的引脚不在排针上**（板内直连） |
| ETH（蓝） | 0 | **板载 W5500 的引脚不在排针上**（板内直连） |

> ⚠ 这张图**不告诉你哪些 GPIO 已被 Flash / PSRAM / strapping / 板载 LED 占用**——它把 G33～G37、G45/G46、G0/G3、G21 等也一律画成普通「GPIO」。哪些脚真的能用，要以 §5 的板级配置为准。

---

## 4. 板载控件与标注（非排针）

| 图中位置 | 标注 | 说明 |
| --- | --- | --- |
| 顶部中央 | **USB** | USB Type-C 接口 |
| 顶部左 | **BOOT** | BOOT 按钮（下载模式） |
| 顶部右 | **RESET** | 复位按钮 |
| 板中部（USB 口下方） | **POE Power Port** | PoE 供电口（5 pin 小座） |
| 板上部右侧 | **RGB** | 板载 RGB LED |
| 板中央 | **ESP32-S3-ETH** | 板名丝印 |

---

## 5. 与本项目 S3-ETH 板级配置的对照

> 来源：`main/boards/esp32s3_eth/config.h`（**非图片信息**）。
> 排针上 27 个 GPIO 中，本项目认定**只有 13 个可当普通功能脚**（G21 板载 WS2812 仅观感、2026-12-02 起给 TOF SCL），
> 其余 14 个被 strapping / USB / UART0 / PSRAM 占死；板载 TF 卡座与 W5500 的引脚**根本不在排针上**（板内直连）。

### 5.1 本项目已分配的 GPIO（2026-12-02 起含 TOF）

| GPIO | 排针脚 | 本项目用途 | 宏 |
| --- | ---: | --- | --- |
| G1 | 25 | 打印机 TX（UART2） | `PRINTER_TX_PIN` |
| G2 | 26 | 打印机 RX（UART2） | `PRINTER_RX_PIN` |
| G15 | 29 | **TOF I2C SCL**（实测接模块 SCL；原红外接收预留） | `TOF_I2C_SCL_GPIO` |
| G16 | 32 | DMX512 DE（485 方向控制） | `DMX512_DE_PIN` |
| G17 | 34 | DMX512 TX（UART1） | `DMX512_TX_PIN` |
| G18 | 31 | DMX512 RX（UART1，固件从未分配） | `DMX512_RX_PIN` |
| G21 | 35 | **TOF I2C SDA**（实测接模块 SDA；板载 WS2812 脚，固件不驱动，I2C 翻转可能让 RGB 闪，仅观感） | `TOF_I2C_SDA_GPIO` |
| G38 | 14 | **TOF 中断 INT**（原打印机 CTS，本板流控置 `-1`） | `TOF_INT_GPIO` |
| G39 | 12 | 抽奖按钮（按下为低） | `BUTTON_MODULE_GPIO` |
| G40 | 11 | 恢复默认配置按钮（长按 5 s） | `RESET_BUTTON_GPIO` |
| G41 | 10 | 喇叭 I2S BCLK | `SPEAKER_I2S_BCLK_PIN` |
| G42 | 9 | 喇叭 I2S LRCK | `SPEAKER_I2S_LRCK_PIN` |
| G47 | 5 | 喇叭 I2S DOUT | `SPEAKER_I2S_DOUT_PIN` |
| G48 | 4 | 红外避障计数（未真机验证） | `IR_OBSTACLE_GPIO` |

### 5.2 排针上有、但不可用的 13 个 GPIO

| GPIO（排针脚） | 占用原因 |
| --- | --- |
| G0 (24) · G3 (27) · G45 (7) · G46 (6) | strapping 脚 |
| G19 (2) · G20 (1) | 原生 USB D−/D+ |
| G43 (21) · G44 (22) | UART0 控制台 |
| G33 (20) · G34 (19) · G35 (17) · G36 (16) · G37 (15) | Octal PSRAM（Flash 脚 G26~G32 不在排针上，见 §5.3） |

### 5.3 不在排针上的板载资源

| 资源 | GPIO | 说明 |
| --- | --- | --- |
| 板载 TF 卡座 | G4 (CS) · G5 (MISO) · G6 (MOSI) · G7 (SCK) | SPI3；对应图例「SD Card」 |
| 摄像头电源门控 | G8 | 不在排针上，不能当按钮 |
| 板载 W5500 | G9 (RST) · G10 (INT) · G11 (MOSI) · G12 (MISO) · G13 (SCLK) · G14 (CS) | SPI2，20 MHz；对应图例「ETH」 |
| 打印机 CTS | 无（`PRINTER_FLOW_PIN = -1`） | 2026-12-02 起 G38 让给 TOF 中断；流控默认 off，`pflow` 在无流控脚时拒绝非 off |
| Flash | G26 ~ G32 | 配置中与 G33~G37 合称「Flash / Octal PSRAM」；G26~G32 接模组内 Flash，不引出 |

> 合计：排针 27 + 板载资源 11 + Flash 7 = **45 个物理 GPIO**（ESP32-S3 无 GPIO22~25）。

> 换功能脚前先核对 `config.h` 里的 `S3ETH_RESERVED_PIN` / `BOARD_PRINTER_PIN_OK`，编译期 `static_assert` 会拒绝落在上述任一脚上。

---

## 6. 板级功能对照（原理图 / Waveshare 走线表）与核对

> 来源：原理图 [ESP32-S3-ETH-Schematic.pdf](ESP32-S3-ETH-Schematic.pdf)（2024-12-21，**U1 = ESP32-S3R8**）；
> 走线表 ![esp32-s3-eth-functions](esp32-s3-eth-functions.webp)（Waveshare wiki「引脚对照表」，原样印在原理图页上）。
> 走线表的 "POE" 列实为板载 **W5500** 的 SPI 接口（RSTn/INTn/MOSI/MISO/SCLK/SCSn），与 PoE 供电无关。

| GPIO | 板载功能 | 排针 | 本项目用途（`config.h`） | 核对 |
|---:|---|---:|---|:---:|
| G0 | — | 24 | 禁用（strapping） | ✓ |
| G1 | OV2640 VSYNC | 25 | 打印机 TX | ✓ |
| G2 | OV2640 HREF | 26 | 打印机 RX | ✓ |
| G3 | OV2640 XCLK | 27 | 禁用（strapping） | ✓ |
| G4 | SD_CS（板载 TF 座） | — | 板载 TF CS | ✓ |
| G5 | SD_MISO | — | 板载 TF MISO | ✓ |
| G6 | SD_MOSI | — | 板载 TF MOSI | ✓ |
| G7 | SD_CLK | — | 板载 TF SCK | ✓ |
| G8 | Power_CAM（摄像头电源门控） | — | 禁用 | ✓ |
| G9 | W5500 RSTn | — | W5500 RST | ✓ |
| G10 | W5500 INTn | — | W5500 INT | ✓ |
| G11 | W5500 MOSI | — | W5500 MOSI | ✓ |
| G12 | W5500 MISO | — | W5500 MISO | ✓ |
| G13 | W5500 SCLK | — | W5500 SCLK | ✓ |
| G14 | W5500 SCSn | — | W5500 CS | ✓ |
| G15 | OV2640 D6 | 29 | 红外接收（预留未用） | ✓ |
| G16 | —（**纯 OUT**） | 32 | DMX DE | ✓ |
| G17 | —（**纯 OUT**） | 34 | DMX TX | ✓ |
| G18 | OV2640 D7 | 31 | DMX RX（未用） | ✓ |
| G19 | USB_N | 2 | 禁用（USB） | ✓ |
| G20 | USB_P | 1 | 禁用（USB） | ✓ |
| G21 | RGB（板载 WS2812） | 35 | 禁用（固件不驱动） | ✓ |
| G26～G32 | 外置 16 MB Flash（SPI0/1） | — | Flash | ✓ |
| **G33～G37** | 走线表只写 OUT；**片内接 Octal PSRAM**（见下） | 20/19/15/16/17 | 禁用 | ⚠ 表中无此信息 |
| G38 | OV2640 D5 | 14 | 打印机 CTS | ✓ |
| G39 | OV2640 PCLK | 12 | 抽奖按钮 | ✓ |
| G40 | OV2640 D4 | 11 | 恢复按钮 | ✓ |
| G41 | OV2640 D0 | 10 | 喇叭 BCLK | ✓ |
| G42 | OV2640 D3 | 9 | 喇叭 LRCK | ✓ |
| G43 | UART0 U0TXD | 21 | 禁用（UART0） | ✓ |
| G44 | UART0 U0RXD | 22 | 禁用（UART0） | ✓ |
| G45 | OV2640 D1 | 7 | 禁用（strapping） | ✓ |
| G46 | OV2640 D2 | 6 | 禁用（strapping） | ✓ |
| G47 | OV2640 SIO_CLK | 5 | 喇叭 DOUT | ✓ |
| G48 | OV2640 SIO_DAT | 4 | 红外避障 | ✓ |

**核对结论**

1. 板级走线 45 个 GPIO 与 `config.h`、本文 §2～§5 **完全一致，0 处冲突**。
2. 走线表和原理图里 G33～G37 只标 "GPIO33～37 → 排针"，**不标 PSRAM**：ESP32-S3R8 的 8 MB PSRAM 在封装内（叠片），
   占用 SPIIO4～7 / SPIDQS，与 GPIO33～37 **共用焊盘**；原理图符号沿用通用名 "GPIO33"，PCB 上没有走线可画。
   这是 Waveshare 文档的盲区，**不是它们空闲的证据**。
3. 新信息：**OV2640 摄像头座与排针共用 14 个 GPIO**（G1/2/3/15/18/38～42/45～48）——不插摄像头无影响，插了就与排针外设冲突。
   G16 / G17 是全板唯一**无任何板载复用**的两个脚。

**G33～G37 = Octal PSRAM 的证据链**

| # | 来源 | 原文 / 事实 |
|---|---|---|
| 1 | 原理图 | U1 = `ESP32-S3R8`；GPIO33～37（封装脚 38～42）只到排针；Flash 为独立器件（G26～32）；无 PSRAM 器件 |
| 2 | [Waveshare Wiki](https://www.waveshare.com/wiki/ESP32-S3-ETH) | "designed based on ESP32-S3R8 … built-in **8MB PSRAM** and 16MB Flash"；Espressif 命名：**R8 = Octal PSRAM**，R2 = Quad |
| 3 | [ESP-IDF v6.0.1 GPIO 文档](https://docs.espressif.com/projects/esp-idf/en/v6.0.1/esp32s3/api-reference/peripherals/gpio.html) | "When using Octal Flash or Octal PSRAM or both, GPIO33~37 are connected to SPIIO4 ~ SPIIO7 and SPIDQS. Therefore, on boards embedded with ESP32-S3R8 / ESP32-S3R8V chip, GPIO33~37 are also not recommended for other uses." |
| 4 | 本项目 | `sdkconfig.defaults`：`CONFIG_SPIRAM=y` + `CONFIG_SPIRAM_MODE_OCT=y`；评审 44 真机回归通过（PSRAM 在用） |

设备上自检：串口 `netcfg` 的 PSRAM 余量行（开机日志的 `esp_psram` 行会写 SPIRAM mode，但 USB-JTAG 开机日志会丢行，以 `netcfg` 为准）。

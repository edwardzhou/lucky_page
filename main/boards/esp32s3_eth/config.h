#ifndef _ESP32S3_ETH_CONFIG_H_
#define _ESP32S3_ETH_CONFIG_H_

#include <driver/gpio.h>
#include <driver/spi_master.h>
#include <driver/uart.h>

// ============================================================================
// Waveshare ESP32-S3-ETH 板级配置（ESP32-S3R8 + 板载 W5500 以太网）
// 引脚事实来源：Waveshare 官方 wiki / espboards.dev 引脚图（specs/2026-11-28-s3-eth.md）
//
// 排针上**只有 13 个可用 GPIO**：G1、G2、G15~G18、G38~G42、G47、G48。
// 其余全部被板载资源占死（下面的 static_assert 会拒绝任何功能脚落在这些脚上）：
//   G0/3/45/46  strapping；G19/20 原生 USB；G43/44 UART0 控制台
//   G4~G7       板载 TF 卡座（本固件把它当 SD 卡用，SPI 模式）
//   G8          摄像头电源门控（不在排针上，**不能当按钮**）
//   G9~G14      板载 W5500（SPI2）
//   G21         板载 WS2812
//   G26~G37     Flash / Octal PSRAM
// ============================================================================

// ===== 板载 W5500 以太网（SPI2，20MHz，固定不可改）=====
#define ETH_SPI_HOST          SPI2_HOST
#define ETH_SPI_MOSI_GPIO     GPIO_NUM_11
#define ETH_SPI_MISO_GPIO     GPIO_NUM_12
#define ETH_SPI_SCLK_GPIO     GPIO_NUM_13
#define ETH_SPI_CS_GPIO       GPIO_NUM_14
#define ETH_PHY_RST_GPIO      GPIO_NUM_9
#define ETH_SPI_INT_GPIO      GPIO_NUM_10
#define ETH_SPI_CLOCK_HZ      (20 * 1000 * 1000)

// ===== 板载 TF 卡座（SPI 模式；与 W5500 引脚不同，必须用另一个 SPI 主机）=====
#define SD_SPI_HOST          SPI3_HOST
#define SD_PIN_CS            GPIO_NUM_4
#define SD_PIN_MISO          GPIO_NUM_5
#define SD_PIN_MOSI          GPIO_NUM_6
#define SD_PIN_SCK           GPIO_NUM_7

// ===== DMX512 翻页机输出（UART1 + TTL485；与 esp32-dmx-relay 的 S3-ETH 接线一致）=====
// 2026-12-03 用户要求取消 DMX：开关 CONFIG_LUCKY_DMX_ENABLE（默认 n）。关闭 = 三脚置 -1：
// 不装 UART1 驱动、DE 不拉高、Dmx512Service 不启动（Application::InitMotion）；代码保留在 dmx512/。
// 开启时引脚为 TX=G17 / RX=G18 / DE=G16。
// ⚠ 关闭后 G18 已给红外避障 —— 重新开启 DMX 前必须先把 IR_OBSTACLE_GPIO 挪走（下方去重断言会拦）。
// 历史：2026-12-02 实测 G18 **不是自由脚**——它是板上 485 收发器的 RO 输出（推挽驱动，固件驱高后回读仍为 0，
// 且 gpio 报 conflict）。DMX 关闭、485 模块拔掉后该脚才可用作红外避障。
#if CONFIG_LUCKY_DMX_ENABLE
#define DMX512_UART_NUM      UART_NUM_1
#define DMX512_TX_PIN        GPIO_NUM_17
#define DMX512_RX_PIN        GPIO_NUM_18   // DMX 纯发送、RX 从未分配（uart_set_pin 传 UART_PIN_NO_CHANGE）
#define DMX512_DE_PIN        GPIO_NUM_16   // TTL485 DE/RE 方向控制（G4 被板载 TF 占）
#else
#define DMX512_UART_NUM      UART_NUM_1
#define DMX512_TX_PIN        (-1)
#define DMX512_RX_PIN        (-1)
#define DMX512_DE_PIN        (-1)
#endif

// ===== TTL 热敏打印机（UART2）=====
// G9/G10/G11 是 lucky 板的打印机脚，但本板 G9~G14 全被 W5500 占 → 排针左侧安全脚
#define PRINTER_UART_NUM     UART_NUM_2
// ===== 打印机（2026-12-02 用户要求：本板先不接打印机，端口释放给 TOF XSHUT）=====
// 置 -1 = 本板不启用打印服务（Application::InitPrinter 直接跳过，抽奖不受影响）；
// 恢复打印时把 TX/RX 改回 G1/G2、XSHUT 改回 -1 即可。
#define PRINTER_TX_PIN       (-1)
#define PRINTER_RX_PIN       (-1)
// 2026-12-02：原 G38 让给 VL53L0X 的中断脚（见下方 TOF 块）。本板打印机**不接 CTS**——流控默认 off，
// 驱动在 off 下从不分配 flow 脚；-1 = 本板无流控脚（ResolvePrinterPins 支持 cfg_flow<0；`pflow cts` 会被拒绝）
#define PRINTER_FLOW_PIN     (-1)

// ===== 抽奖按钮（低电平触发；G8 是摄像头电源门控，不可用）=====
#define BUTTON_MODULE_GPIO           GPIO_NUM_39

// ===== 红外接收（保留未用；G3 是 strapping）=====
// 2026-12-02：原 G15 让给 VL53L0X 的 I2C SDA。遥控接收从未实现，本板不再保留该脚。
#define IR_RECEIVER_GPIO     (-1)

// ===== 红外避障模块（物体经过计数，2026-11-28）=====
// 2026-12-03 用户要求取消 DMX、引脚让给红外避障：改接 **G18**（原 DMX RX 占位；用户选定，不用重新接线）。
// 此前 G18 被板上 485 的 RO 推挽驱动 → 前提是 **485 模块已拔掉**（或其 DE/RE 外部上拉为发送态），
// 否则 RO 与模块 OUT 对冲：现象是 `ir` 恒「畅通」或恒「遮挡」、不计数。
// 极性/最短遮挡/合并窗口见 board_common.h。历史：初值 G48（未真机验证）。
#define IR_OBSTACLE_GPIO     GPIO_NUM_18

// ===== 恢复默认配置按钮（G5 被板载 TF 占）=====
#define RESET_BUTTON_GPIO      GPIO_NUM_40

// ===== VL53L0X TOF 落体检测（GY-VL53L0X V2，中断阈值法；2026-12-02 用户确认"按建议"）=====
// 模块板载 I2C 电平转换 + 上拉，SDA/SCL/GPIO1 直连；XSHUT 悬空（板载 47 kΩ 上拉，传感器常开）。
// ⚠ 用户原指定 G35～38：G35～37 是 ESP32-S3R8 的 Octal PSRAM（SPIIO4～7/SPIDQS）。原理图 U1=ESP32-S3R8，
//   引脚图/走线表把它们画成 OUT 只是因为芯片把焊盘引出了 —— 不可用。证据链：docs/esp32-s3-eth.md §6。
//   G38 来自用户指定的范围：原打印机 CTS（流控默认 off，已置 -1）；**前提：打印机的 CTS 线不接**。
// ⚠ 2026-12-02 真机实测（`tof scan`）：模块的实际 SDA 在 **G21**、SCL 在 **G15**（与最初"G15=SDA"相反；
//   模块丝印顺序是 VIN/GND/SCL/SDA/GPIO1/XSHUT，SCL 在前，容易接反）。交换 SDA/SCL 后 0x29 立即应答。
//   配置按**实测接线**写：SDA=G21、SCL=G15。若把两根线对调成 G15=SDA/G21=SCL，把这两行换回来即可。
// G21 同时是板载 WS2812（固件不驱动）；I2C 翻转可能让 RGB 闪，仅观感。
#define TOF_I2C_SDA_GPIO     GPIO_NUM_21   // 排针 35（实测接模块 SDA）
#define TOF_I2C_SCL_GPIO     GPIO_NUM_15   // 排针 29（实测接模块 SCL）
#define TOF_INT_GPIO         GPIO_NUM_38   // 排针 14；GPIO1 开漏低有效 → ESP32 下降沿触发
// XSHUT 接 **G2（原打印机 RX 脚）**：2026-12-02 用户要求本板先不接打印机，把端口让给 TOF 的硬复位。
// G2 驱动 XSHUT：Start() 里拉低 10 ms → 释放 → 等 3 ms，可把卡死的传感器复位（否则只能拔 VIN）。
// 恢复打印时：PRINTER_TX/RX 改回 G1/G2、本行改回 -1（G2 不能同时给两用）。
#define TOF_XSHUT_GPIO       GPIO_NUM_2

// ===== 喇叭（I2S → MAX98357A；G7 被板载 TF 占）=====
#define SPEAKER_I2S_BCLK_PIN   GPIO_NUM_41
#define SPEAKER_I2S_LRCK_PIN   GPIO_NUM_42
#define SPEAKER_I2S_DOUT_PIN   GPIO_NUM_47

// ---------------------------------------------------------------------------
// 护栏：功能脚（打印机/DMX/按钮/红外/喇叭）绝不能落在板载资源或系统脚上
// ---------------------------------------------------------------------------
#define S3ETH_RESERVED_PIN(p)                                                        \
    ((p) == GPIO_NUM_0 || (p) == GPIO_NUM_3 || (p) == GPIO_NUM_45 ||                \
     (p) == GPIO_NUM_46 ||                      /* strapping */                     \
     ((p) >= GPIO_NUM_4 && (p) <= GPIO_NUM_14) || /* TF 卡座 G4~7 / 摄像头门控 G8 / W5500 G9~14 */ \
     (p) == GPIO_NUM_19 || (p) == GPIO_NUM_20 ||  /* USB D-/D+ */                    \
     (p) == GPIO_NUM_21 ||                      /* 板载 WS2812 */                   \
     ((p) >= GPIO_NUM_26 && (p) <= GPIO_NUM_37) || /* Flash / Octal PSRAM */         \
     (p) == GPIO_NUM_43 || (p) == GPIO_NUM_44)    /* UART0 控制台 */

#define S3ETH_FUNC_PIN_OK(p) (!S3ETH_RESERVED_PIN(p))

static_assert(S3ETH_FUNC_PIN_OK(PRINTER_TX_PIN) && S3ETH_FUNC_PIN_OK(PRINTER_RX_PIN) &&
                  S3ETH_FUNC_PIN_OK(PRINTER_FLOW_PIN),
              "打印机三脚不能占用板载资源/系统脚（TF G4~7、W5500 G9~14、G8、USB、PSRAM、UART0…）");
static_assert(PRINTER_TX_PIN < 0 || PRINTER_TX_PIN != PRINTER_RX_PIN, "打印机 TX/RX 不能同脚（本板未接打印机时为 -1）");
static_assert(S3ETH_FUNC_PIN_OK(DMX512_TX_PIN) && S3ETH_FUNC_PIN_OK(DMX512_RX_PIN) &&
                  S3ETH_FUNC_PIN_OK(DMX512_DE_PIN),
              "DMX512 三脚不能占用板载资源/系统脚");
static_assert(S3ETH_FUNC_PIN_OK(BUTTON_MODULE_GPIO), "抽奖按钮不能占用板载资源/系统脚（G8 是摄像头电源门控）");
static_assert(S3ETH_FUNC_PIN_OK(RESET_BUTTON_GPIO), "恢复按钮不能占用板载资源/系统脚");
static_assert(S3ETH_FUNC_PIN_OK(IR_RECEIVER_GPIO), "红外接收脚不能占用板载资源/系统脚");
static_assert(S3ETH_FUNC_PIN_OK(IR_OBSTACLE_GPIO), "红外避障脚不能占用板载资源/系统脚");

// TOF 三脚护栏：不落在本板任何已有功能脚上；S3ETH_RESERVED_PIN 保持原样（含 G21 板载 WS2812），
// 这里只对 G21 显式放行 —— 固件从不驱动 WS2812，I2C 翻转最多让板载 RGB 闪一下，仅观感。G33～37 护栏**不放开**。
#define TOF_PINS_OK(p)                                                                       \
    ((!S3ETH_RESERVED_PIN(p) || (p) == GPIO_NUM_21) && (p) != DMX512_TX_PIN &&              \
     (p) != DMX512_RX_PIN && (p) != DMX512_DE_PIN && (p) != PRINTER_TX_PIN &&                \
     (p) != PRINTER_RX_PIN && (p) != BUTTON_MODULE_GPIO && (p) != RESET_BUTTON_GPIO &&      \
     (p) != IR_OBSTACLE_GPIO && (p) != SPEAKER_I2S_BCLK_PIN && (p) != SPEAKER_I2S_LRCK_PIN && \
     (p) != SPEAKER_I2S_DOUT_PIN)
static_assert(TOF_PINS_OK(TOF_I2C_SDA_GPIO), "TOF SDA 与本板外设/禁用脚冲突（G33～37 是 Octal PSRAM）");
static_assert(TOF_PINS_OK(TOF_I2C_SCL_GPIO), "TOF SCL 与本板外设/禁用脚冲突（G33～37 是 Octal PSRAM）");
static_assert(TOF_PINS_OK(TOF_INT_GPIO), "TOF INT 与本板外设/禁用脚冲突（G33～37 是 Octal PSRAM）");
// XSHUT 目前未接（-1）。若将来接上，必须是可用脚且与 SDA/SCL/INT 不同 —— G18 是红外避障脚，不可用
static_assert(TOF_XSHUT_GPIO < 0 || (S3ETH_FUNC_PIN_OK(TOF_XSHUT_GPIO) && TOF_XSHUT_GPIO != TOF_I2C_SDA_GPIO &&
                                     TOF_XSHUT_GPIO != TOF_I2C_SCL_GPIO && TOF_XSHUT_GPIO != TOF_INT_GPIO),
              "TOF XSHUT 若接了必须是本板可用脚且与 SDA/SCL/INT 不同（G18 是红外避障脚，不可用）");
static_assert(S3ETH_FUNC_PIN_OK(SPEAKER_I2S_BCLK_PIN) && S3ETH_FUNC_PIN_OK(SPEAKER_I2S_LRCK_PIN) &&
                  S3ETH_FUNC_PIN_OK(SPEAKER_I2S_DOUT_PIN),
              "喇叭三个 I2S 脚不能占用板载资源/系统脚");

// 板载硬件脚必须与原理图一致（改了就等于换了板子）
static_assert(ETH_SPI_MOSI_GPIO == GPIO_NUM_11 && ETH_SPI_MISO_GPIO == GPIO_NUM_12 &&
                  ETH_SPI_SCLK_GPIO == GPIO_NUM_13 && ETH_SPI_CS_GPIO == GPIO_NUM_14 &&
                  ETH_PHY_RST_GPIO == GPIO_NUM_9 && ETH_SPI_INT_GPIO == GPIO_NUM_10,
              "W5500 引脚是板载固定的（MOSI 11 / MISO 12 / SCLK 13 / CS 14 / RST 9 / INT 10）");
static_assert(SD_PIN_CS == GPIO_NUM_4 && SD_PIN_MISO == GPIO_NUM_5 && SD_PIN_MOSI == GPIO_NUM_6 &&
                  SD_PIN_SCK == GPIO_NUM_7,
              "板载 TF 卡座引脚固定（CS 4 / MISO 5 / MOSI 6 / SCK 7）");
// TF 与 W5500 的 SPI 引脚不同 → 不能共用同一个 SPI 主机
static_assert(ETH_SPI_HOST != SD_SPI_HOST, "板载 TF 与 W5500 引脚不同，SD 必须用另一个 SPI 主机（SPI3）");

// 所有功能脚 + SD 脚两两不同（排针脚少，最容易接错/写重）
// 2026-12-02：PRINTER_FLOW_PIN / IR_RECEIVER_GPIO 已置 -1（G38/G15 让给 TOF），不再参与去重；TOF 三脚加入
#define S3ETH_FUNC_PINS \
    DMX512_TX_PIN, DMX512_RX_PIN, DMX512_DE_PIN, PRINTER_TX_PIN, PRINTER_RX_PIN, \
    BUTTON_MODULE_GPIO, RESET_BUTTON_GPIO, IR_OBSTACLE_GPIO, \
    SPEAKER_I2S_BCLK_PIN, SPEAKER_I2S_LRCK_PIN, SPEAKER_I2S_DOUT_PIN, \
    TOF_I2C_SDA_GPIO, TOF_I2C_SCL_GPIO, TOF_INT_GPIO
constexpr int kS3EthPins[] = {S3ETH_FUNC_PINS};
constexpr bool S3EthPinsDistinct() {
    for (size_t i = 0; i < sizeof(kS3EthPins) / sizeof(kS3EthPins[0]); ++i) {
        if (kS3EthPins[i] < 0) continue;   // -1 = 本板不用该脚（如打印机未接、XSHUT 未接）
        for (size_t j = i + 1; j < sizeof(kS3EthPins) / sizeof(kS3EthPins[0]); ++j) {
            if (kS3EthPins[j] < 0) continue;
            if (kS3EthPins[i] == kS3EthPins[j]) return false;
        }
    }
    return true;
}
static_assert(S3EthPinsDistinct(), "S3-ETH 功能脚有重复（排针只有 13 个可用 GPIO，检查 config.h）");

// ---- 运行期打印机引脚护栏：NVS 里可存的打印机脚只能落在排针空闲脚上 ----
// 本板 G9/G10/G11 是 W5500 的 RST/INT/MOSI —— 任何从 lucky 板 NVS 继承来的 9/10/11 都必须被拒
#define BOARD_PRINTER_PIN_OK(p) \
    (!S3ETH_RESERVED_PIN(p) && (p) != DMX512_TX_PIN && (p) != DMX512_RX_PIN && \
     (p) != DMX512_DE_PIN && (p) != BUTTON_MODULE_GPIO && (p) != RESET_BUTTON_GPIO && \
     (p) != IR_OBSTACLE_GPIO && \
     (p) != SPEAKER_I2S_BCLK_PIN && (p) != SPEAKER_I2S_LRCK_PIN && (p) != SPEAKER_I2S_DOUT_PIN && \
     (p) != TOF_I2C_SDA_GPIO && (p) != TOF_I2C_SCL_GPIO && (p) != TOF_INT_GPIO)
// pscan 候选：G1/G2 已从打印机释放（G2 给了 TOF XSHUT）
// 2026-12-03：G18 改为红外避障脚，从候选移除（pscan 会对候选脚 gpio_reset_pin → 把红外中断打掉）；
//   DMX 关闭后释放的 G16/G17 列入候选（空闲、不在任何功能脚上）
constexpr int kBoardScanCandidates[] = {1, 16, 17};

// pscan 候选护栏（2026-12-03 评审 dmx-disable）：pscan 会对候选脚做 gpio_reset_pin，
// 任何功能脚（按钮/恢复/红外避障/喇叭/TOF/启用中的 DMX）都不能出现在候选表里。
constexpr bool S3EthScanCandidateOk(int p) {
    return S3ETH_FUNC_PIN_OK(p) && p != BUTTON_MODULE_GPIO && p != RESET_BUTTON_GPIO &&
           p != IR_OBSTACLE_GPIO && p != SPEAKER_I2S_BCLK_PIN && p != SPEAKER_I2S_LRCK_PIN &&
           p != SPEAKER_I2S_DOUT_PIN && p != TOF_I2C_SDA_GPIO && p != TOF_I2C_SCL_GPIO &&
           p != TOF_INT_GPIO && p != TOF_XSHUT_GPIO && p != DMX512_TX_PIN && p != DMX512_RX_PIN &&
           p != DMX512_DE_PIN;
}
constexpr bool S3EthScanCandidatesAllOk() {
    for (size_t i = 0; i < sizeof(kBoardScanCandidates) / sizeof(kBoardScanCandidates[0]); ++i) {
        if (!S3EthScanCandidateOk(kBoardScanCandidates[i])) return false;
    }
    return true;
}
static_assert(S3EthScanCandidatesAllOk(),
              "pscan 候选脚不能落在功能脚上（gpio_reset_pin 会打断该外设；检查 kBoardScanCandidates）");

// 与板型无关的外设参数 + 打印机引脚解析器（必须在引脚宏与 BOARD_PRINTER_PIN_OK 定义之后）
#include "boards/common/board_common.h"

#endif  // _ESP32S3_ETH_CONFIG_H_

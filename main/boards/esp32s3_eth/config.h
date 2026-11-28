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
#define DMX512_UART_NUM      UART_NUM_1
#define DMX512_TX_PIN        GPIO_NUM_17
#define DMX512_RX_PIN        GPIO_NUM_18
#define DMX512_DE_PIN        GPIO_NUM_16   // TTL485 DE/RE 方向控制（G4 被板载 TF 占）

// ===== TTL 热敏打印机（UART2）=====
// G9/G10/G11 是 lucky 板的打印机脚，但本板 G9~G14 全被 W5500 占 → 排针左侧安全脚
#define PRINTER_UART_NUM     UART_NUM_2
#define PRINTER_TX_PIN       GPIO_NUM_1
#define PRINTER_RX_PIN       GPIO_NUM_2
#define PRINTER_FLOW_PIN     GPIO_NUM_38   // 打印机 CTS

// ===== 抽奖按钮（低电平触发；G8 是摄像头电源门控，不可用）=====
#define BUTTON_MODULE_GPIO           GPIO_NUM_39

// ===== 红外接收（保留未用；G3 是 strapping）=====
#define IR_RECEIVER_GPIO     GPIO_NUM_15

// ===== 红外避障模块（物体经过计数，2026-11-28）=====
// lucky 板用的是 G2，但本板 G2 是打印机 RX → 取排针空闲脚 G48（**未真机验证**，接线前请核对）。
// 极性/最短遮挡/合并窗口见 board_common.h。
#define IR_OBSTACLE_GPIO     GPIO_NUM_48

// ===== 恢复默认配置按钮（G5 被板载 TF 占）=====
#define RESET_BUTTON_GPIO      GPIO_NUM_40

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
static_assert(PRINTER_TX_PIN != PRINTER_RX_PIN, "打印机 TX/RX 不能同脚");
static_assert(S3ETH_FUNC_PIN_OK(DMX512_TX_PIN) && S3ETH_FUNC_PIN_OK(DMX512_RX_PIN) &&
                  S3ETH_FUNC_PIN_OK(DMX512_DE_PIN),
              "DMX512 三脚不能占用板载资源/系统脚");
static_assert(S3ETH_FUNC_PIN_OK(BUTTON_MODULE_GPIO), "抽奖按钮不能占用板载资源/系统脚（G8 是摄像头电源门控）");
static_assert(S3ETH_FUNC_PIN_OK(RESET_BUTTON_GPIO), "恢复按钮不能占用板载资源/系统脚");
static_assert(S3ETH_FUNC_PIN_OK(IR_RECEIVER_GPIO), "红外接收脚不能占用板载资源/系统脚");
static_assert(S3ETH_FUNC_PIN_OK(IR_OBSTACLE_GPIO), "红外避障脚不能占用板载资源/系统脚");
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
#define S3ETH_FUNC_PINS \
    DMX512_TX_PIN, DMX512_RX_PIN, DMX512_DE_PIN, PRINTER_TX_PIN, PRINTER_RX_PIN, \
    PRINTER_FLOW_PIN, BUTTON_MODULE_GPIO, RESET_BUTTON_GPIO, IR_RECEIVER_GPIO, IR_OBSTACLE_GPIO, \
    SPEAKER_I2S_BCLK_PIN, SPEAKER_I2S_LRCK_PIN, SPEAKER_I2S_DOUT_PIN
constexpr int kS3EthPins[] = {S3ETH_FUNC_PINS};
constexpr bool S3EthPinsDistinct() {
    for (size_t i = 0; i < sizeof(kS3EthPins) / sizeof(kS3EthPins[0]); ++i) {
        for (size_t j = i + 1; j < sizeof(kS3EthPins) / sizeof(kS3EthPins[0]); ++j) {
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
     (p) != SPEAKER_I2S_BCLK_PIN && (p) != SPEAKER_I2S_LRCK_PIN && (p) != SPEAKER_I2S_DOUT_PIN)
// pscan 候选：本板真正空闲的脚（G15 红外接收未用 / G21 板载 WS2812；G48 已给红外避障，移出）
constexpr int kBoardScanCandidates[] = {15, 21};

// 与板型无关的外设参数 + 打印机引脚解析器（必须在引脚宏与 BOARD_PRINTER_PIN_OK 定义之后）
#include "boards/common/board_common.h"

#endif  // _ESP32S3_ETH_CONFIG_H_

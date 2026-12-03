#ifndef _ESP32S3_LUCKY_CONFIG_H_
#define _ESP32S3_LUCKY_CONFIG_H_

#include <driver/gpio.h>
#include <driver/uart.h>

// ============================================================================
// lucky-page 板级配置（ESP32-S3-N16R8，实物照片 docs/ESP32S3-PIN.png 为准，D19）
//
// ⚠️ 本板 G43/G44 = TX0/RX0，接板载 USB-UART 桥，禁止占用（设计 D18）。
// ⚠️ 19/20 是 USB D−/D+ 系统脚（不是 strapping）；strapping 脚为 0/3/45/46。
// ============================================================================

// ===== DMX512 翻页机输出（UART1 + TTL485）=====
// 2026-12-03 用户要求取消 DMX：开关 CONFIG_LUCKY_DMX_ENABLE（默认 n）。关闭 = 三脚置 -1：
// 不装 UART1 驱动、DE 不拉高、Dmx512Service 不启动（Application::InitMotion）；代码保留在 dmx512/。
// 本板红外避障仍在 G18（2026-11-28 起与 DMX RX 共脚；DMX 关闭后 G17/G4 空闲）。
#if CONFIG_LUCKY_DMX_ENABLE
#define DMX512_UART_NUM      UART_NUM_1
#define DMX512_TX_PIN        GPIO_NUM_17
#define DMX512_RX_PIN        GPIO_NUM_18
#define DMX512_DE_PIN        GPIO_NUM_4   // TTL485 DE/RE 方向控制
#else
#define DMX512_UART_NUM      UART_NUM_1
#define DMX512_TX_PIN        (-1)
#define DMX512_RX_PIN        (-1)
#define DMX512_DE_PIN        (-1)
#endif

// ===== TTL 热敏打印机（UART2） =====
// 接线（用户实测提供，2026-09-29 变更）：
//   打印机 TX  → GPIO9   （= ESP32 的 RX）
//   打印机 RX  → GPIO10  （= ESP32 的 TX）
//   打印机 CTS → GPIO11  （流控方向见下）
//
// 历史教训：
//   ① G43/G44 = TX0/RX0，接板载 USB-UART 桥，绝对禁止占用。
//   ② 原先照抄 tft_displaye 的 G47/G48 是错的 —— 那个工程是 ESP32-**P4**，
//      在 P4 上只有 47/48 可用；而本板是 S3，G48 多数 S3 板还兼板载 RGB LED。
//   ③ 流控两个方向都叫 "CTS"，接反的表现是「一个字节都不打」：
//        RTS 方向：ESP32 RTS 输出 → 打印机 CTS 输入（打印方向；参考工程推荐）
//        CTS 方向：打印机 RTS 输出 → ESP32 CTS 输入（仅状态回读有意义）
//      故默认关闭流控，用串口命令 `pflow off|cts|rts|both` 现场试出正确方向，
//      避免两个输出端同时驱动一根线。
#define PRINTER_UART_NUM     UART_NUM_2
#define PRINTER_TX_PIN       GPIO_NUM_9
#define PRINTER_RX_PIN       GPIO_NUM_10
#define PRINTER_FLOW_PIN     GPIO_NUM_11   // 打印机 CTS

// D18 编译期断言：禁占用 USB-UART 桥脚与 USB D±，且 TX/RX 不可同脚
static_assert(PRINTER_TX_PIN != GPIO_NUM_43 && PRINTER_TX_PIN != GPIO_NUM_44,
              "打印机 TX 禁止占用 G43/G44（板载 USB-UART 桥 TX0/RX0）");
static_assert(PRINTER_RX_PIN != GPIO_NUM_43 && PRINTER_RX_PIN != GPIO_NUM_44,
              "打印机 RX 禁止占用 G43/G44（板载 USB-UART 桥 TX0/RX0）");
static_assert(PRINTER_TX_PIN != GPIO_NUM_19 && PRINTER_TX_PIN != GPIO_NUM_20,
              "打印机 TX 禁止占用 G19/G20（USB D-/D+）");
static_assert(PRINTER_RX_PIN != GPIO_NUM_19 && PRINTER_RX_PIN != GPIO_NUM_20,
              "打印机 RX 禁止占用 G19/G20（USB D-/D+）");
static_assert(PRINTER_TX_PIN != PRINTER_RX_PIN, "打印机 TX/RX 不能同脚");

// ===== 抽奖按钮（**低电平触发**：内部上拉 + 按下接地）=====
// 用户确认接线为低电平触发；早期注释写的 active_high 是错的（已更正）。
#define BUTTON_MODULE_GPIO           GPIO_NUM_8

// ===== 红外接收（保留，RMT） =====
#define IR_RECEIVER_GPIO     GPIO_NUM_3

// ===== 红外避障模块（物体经过计数，2026-11-28；用户指定接线）=====
// LM393 比较器数字输出：检测到遮挡拉低（极性/最短遮挡/合并窗口见 board_common.h）。
// 与上面的 IR_RECEIVER_GPIO（G3，遥控接收"预留"、从未实现）不是一回事，不要合并。
//
// 引脚变更史：
//   2026-11-28 初版 GPIO2：真机一开机就有 24~38 kHz 边沿风暴（评审 46），原因在电气侧（悬浮/未供电/
//     比较器振荡/邻脚串扰）。用户要求**改接 GPIO18 试试** → 现值 GPIO18。要改回只需改这一行。
//   为什么 G18 可以用：本固件 DMX512 是**纯发送** —— uart_dmx_output.cc 的 uart_set_pin() 对 RX 传
//     UART_PIN_NO_CHANGE（从未分配）、从不读 RX；DMX512_RX_PIN 只出现在护栏宏里。DE=G4 初始化后恒为高，
//     TTL485 收发器一直在发送态 → 其 RO 输出为高阻，不会与模块 OUT 对冲。
//   ⚠ 电气前提（仅当桌上真的接了 485 模块）：必须是 **DE/RE 短接** 的手动换向模块（RO 才高阻）。
//     "自动换向"模块接收器常开、RO 被推挽驱动 → 与模块 OUT 对冲：现象是 `ir` 恒"畅通"、遮挡不计数。
//   非 strapping、无 Flash/PSRAM 复用。
#define IR_OBSTACLE_GPIO     GPIO_NUM_18
// （冲突断言放在恢复按钮定义之后 —— 断言里要用到 RESET_BUTTON_GPIO）

// ===== 恢复默认配置按钮（2026-10-10）=====
// 上拉输入、按下为低电平、**长按 5 秒**触发"恢复网络默认配置"（AP 名/AP 密码/已保存网络/IP 模式）。
// 选 GPIO5 的理由：非 strapping（避开 G0/G3/G45/G46）、无板上外设、无 USB/Flash/PSRAM 复用
// （N16R8 的 Flash/PSRAM 占 26..37）。
// ⚠ 曾考虑 GPIO4，但它已是 DMX512 的 DE（发送使能）—— 不可复用。
#define RESET_BUTTON_GPIO      GPIO_NUM_5
// 长按阈值 / 开机守卫在 board_common.h

static_assert(RESET_BUTTON_GPIO != BUTTON_MODULE_GPIO, "恢复按钮不能与抽奖按钮同脚");
static_assert(RESET_BUTTON_GPIO != IR_RECEIVER_GPIO, "恢复按钮不能与红外接收同脚");
static_assert(RESET_BUTTON_GPIO != PRINTER_TX_PIN && RESET_BUTTON_GPIO != PRINTER_RX_PIN &&
              RESET_BUTTON_GPIO != PRINTER_FLOW_PIN, "恢复按钮不能与打印机三脚冲突");
static_assert(RESET_BUTTON_GPIO != DMX512_TX_PIN && RESET_BUTTON_GPIO != DMX512_RX_PIN &&
              RESET_BUTTON_GPIO != DMX512_DE_PIN, "恢复按钮不能与 DMX512（含 DE=G4）冲突");
static_assert(RESET_BUTTON_GPIO != GPIO_NUM_19 && RESET_BUTTON_GPIO != GPIO_NUM_20,
              "恢复按钮禁止占用 G19/G20（USB D-/D+）");
static_assert(RESET_BUTTON_GPIO != GPIO_NUM_43 && RESET_BUTTON_GPIO != GPIO_NUM_44,
              "恢复按钮禁止占用 G43/G44（板载 USB-UART 桥）");

// 红外避障脚冲突护栏：喇叭/SD 的 xxx_PINS_OK 与 BOARD_PRINTER_PIN_OK 也都已把它列入
static_assert(IR_OBSTACLE_GPIO != IR_RECEIVER_GPIO && IR_OBSTACLE_GPIO != BUTTON_MODULE_GPIO &&
              IR_OBSTACLE_GPIO != RESET_BUTTON_GPIO,
              "红外避障脚不能与红外接收/抽奖按钮/恢复按钮同脚");
static_assert(IR_OBSTACLE_GPIO != PRINTER_TX_PIN && IR_OBSTACLE_GPIO != PRINTER_RX_PIN &&
              IR_OBSTACLE_GPIO != PRINTER_FLOW_PIN,
              "红外避障脚不能与打印机三脚冲突");
// DMX：TX/DE 绝不可共用；RX（G18）允许 —— 本固件 DMX 纯发送、RX 从未分配（见上方引脚变更史的电气前提）
static_assert(IR_OBSTACLE_GPIO != DMX512_TX_PIN && IR_OBSTACLE_GPIO != DMX512_DE_PIN,
              "红外避障脚不能与 DMX512 的 TX/DE 冲突");
static_assert(IR_OBSTACLE_GPIO != GPIO_NUM_19 && IR_OBSTACLE_GPIO != GPIO_NUM_20 &&
              IR_OBSTACLE_GPIO != GPIO_NUM_43 && IR_OBSTACLE_GPIO != GPIO_NUM_44,
              "红外避障脚禁止占用 USB D± / 板载 USB-UART 桥");

// （SD 卡引脚块已删除：lucky-page 从未实现 SD，logo/奖池走 SPIFFS；
//   且原 10/11/9/12 与现在的打印机 9/10/11 冲突）

// ===== VL53L0X TOF 落体检测（GY-VL53L0X V2，中断阈值法；2026-12-02）=====
// 模块板载 I2C 电平转换 + 上拉，SDA/SCL/GPIO1 直连；XSHUT 悬空（板载 47 kΩ 上拉，传感器常开）。
// 本板空闲脚充足，取三个不在任何护栏里的脚；G33～37（Octal PSRAM）与 strapping 脚一律不碰。
#define TOF_I2C_SDA_GPIO     GPIO_NUM_6
#define TOF_I2C_SCL_GPIO     GPIO_NUM_12
#define TOF_INT_GPIO         GPIO_NUM_39
#define TOF_XSHUT_GPIO       (-1)          // 未接

// ===== 欢迎音喇叭（I2S → MAX98357A 数字功放，2026-10-25）=====
// 引脚对齐 xiaozhi-esp32 小智 S3（bread-compact-wifi）喇叭配置（specs/2026-10-25）：
//   ESP32 BCLK=G15 → 功放 BCLK；LRCK=G16 → 功放 LRC；DOUT=G7 → 功放 DIN
//   功放 SD 脚悬空 = (L+R)/2 单声道输出，3V3/GND 供电
// 格式：16kHz / 16bit / 单声道（素材 main/assets/welcome.wav，tools/make_welcome_wav.sh）
#define SPEAKER_I2S_BCLK_PIN   GPIO_NUM_15
#define SPEAKER_I2S_LRCK_PIN   GPIO_NUM_16
#define SPEAKER_I2S_DOUT_PIN   GPIO_NUM_7

// 喇叭三脚冲突护栏（新增功能脚必须核对全表，规则见 §1.5/§1.7）
#define SPEAKER_PINS_OK(p) \
    ((p) != PRINTER_TX_PIN && (p) != PRINTER_RX_PIN && (p) != PRINTER_FLOW_PIN && \
     (p) != DMX512_TX_PIN && (p) != DMX512_RX_PIN && (p) != DMX512_DE_PIN && \
     (p) != BUTTON_MODULE_GPIO && (p) != RESET_BUTTON_GPIO && (p) != IR_RECEIVER_GPIO && \
     (p) != IR_OBSTACLE_GPIO && \
     (p) != TOF_I2C_SDA_GPIO && (p) != TOF_I2C_SCL_GPIO && (p) != TOF_INT_GPIO && \
     (p) != GPIO_NUM_19 && (p) != GPIO_NUM_20 && (p) != GPIO_NUM_43 && (p) != GPIO_NUM_44)
static_assert(SPEAKER_PINS_OK(SPEAKER_I2S_BCLK_PIN), "喇叭 BCLK 与现有外设/禁用脚冲突");
static_assert(SPEAKER_PINS_OK(SPEAKER_I2S_LRCK_PIN), "喇叭 LRCK 与现有外设/禁用脚冲突");
static_assert(SPEAKER_PINS_OK(SPEAKER_I2S_DOUT_PIN), "喇叭 DOUT 与现有外设/禁用脚冲突");
static_assert(SPEAKER_I2S_BCLK_PIN != SPEAKER_I2S_LRCK_PIN &&
              SPEAKER_I2S_BCLK_PIN != SPEAKER_I2S_DOUT_PIN &&
              SPEAKER_I2S_LRCK_PIN != SPEAKER_I2S_DOUT_PIN,
              "喇叭三个 I2S 脚不能互相同脚");

// ===== SD 卡（SPI 模式，2026-10-28 从 dms-pager 移植）=====
// 用户指定接线：模块 MISO→G13、SCK→G14、MOSI→G21、CS→G47
// 选 SPI 而不用 SDMMC：S3 空闲脚不成组，SPI 可任意映射且外接模块最常见。
#define SD_SPI_HOST          SPI2_HOST
#define SD_PIN_MISO          GPIO_NUM_13
#define SD_PIN_SCK           GPIO_NUM_14
#define SD_PIN_MOSI          GPIO_NUM_21
#define SD_PIN_CS            GPIO_NUM_47

#define SD_PINS_OK(p) \
    ((p) != PRINTER_TX_PIN && (p) != PRINTER_RX_PIN && (p) != PRINTER_FLOW_PIN && \
     (p) != DMX512_TX_PIN && (p) != DMX512_RX_PIN && (p) != DMX512_DE_PIN && \
     (p) != BUTTON_MODULE_GPIO && (p) != RESET_BUTTON_GPIO && (p) != IR_RECEIVER_GPIO && \
     (p) != IR_OBSTACLE_GPIO && \
     (p) != SPEAKER_I2S_BCLK_PIN && (p) != SPEAKER_I2S_LRCK_PIN && (p) != SPEAKER_I2S_DOUT_PIN && \
     (p) != TOF_I2C_SDA_GPIO && (p) != TOF_I2C_SCL_GPIO && (p) != TOF_INT_GPIO && \
     (p) != GPIO_NUM_19 && (p) != GPIO_NUM_20 && (p) != GPIO_NUM_43 && (p) != GPIO_NUM_44)
static_assert(SD_PINS_OK(SD_PIN_MISO), "SD MISO 与现有外设/禁用脚冲突");
static_assert(SD_PINS_OK(SD_PIN_SCK), "SD SCK 与现有外设/禁用脚冲突");
static_assert(SD_PINS_OK(SD_PIN_MOSI), "SD MOSI 与现有外设/禁用脚冲突");
static_assert(SD_PINS_OK(SD_PIN_CS), "SD CS 与现有外设/禁用脚冲突");
static_assert(SD_PIN_MISO != SD_PIN_SCK && SD_PIN_MISO != SD_PIN_MOSI &&
              SD_PIN_MISO != SD_PIN_CS && SD_PIN_SCK != SD_PIN_MOSI &&
              SD_PIN_SCK != SD_PIN_CS && SD_PIN_MOSI != SD_PIN_CS,
              "SD 四个脚不能互相同脚");

// TOF 三脚护栏：不落在本板任何已有功能脚、Flash/PSRAM（G26～37）、strapping（G0/G3/G45/G46）、USB/UART0 上
#define TOF_PINS_OK(p) \
    ((p) != PRINTER_TX_PIN && (p) != PRINTER_RX_PIN && (p) != PRINTER_FLOW_PIN && \
     (p) != DMX512_TX_PIN && (p) != DMX512_RX_PIN && (p) != DMX512_DE_PIN && \
     (p) != BUTTON_MODULE_GPIO && (p) != RESET_BUTTON_GPIO && (p) != IR_RECEIVER_GPIO && \
     (p) != IR_OBSTACLE_GPIO && \
     (p) != SPEAKER_I2S_BCLK_PIN && (p) != SPEAKER_I2S_LRCK_PIN && (p) != SPEAKER_I2S_DOUT_PIN && \
     (p) != SD_PIN_MISO && (p) != SD_PIN_SCK && (p) != SD_PIN_MOSI && (p) != SD_PIN_CS && \
     !((p) >= GPIO_NUM_26 && (p) <= GPIO_NUM_37) && \
     (p) != GPIO_NUM_0 && (p) != GPIO_NUM_45 && (p) != GPIO_NUM_46 && \
     (p) != GPIO_NUM_19 && (p) != GPIO_NUM_20 && (p) != GPIO_NUM_43 && (p) != GPIO_NUM_44)
static_assert(TOF_PINS_OK(TOF_I2C_SDA_GPIO), "TOF SDA 与现有外设/禁用脚冲突");
static_assert(TOF_PINS_OK(TOF_I2C_SCL_GPIO), "TOF SCL 与现有外设/禁用脚冲突");
static_assert(TOF_PINS_OK(TOF_INT_GPIO), "TOF INT 与现有外设/禁用脚冲突");

// ---- 运行期打印机引脚护栏（pswap/pscan 可改并持久化；不许碰系统脚与其它外设）----
#define BOARD_PRINTER_PIN_OK(p)                                          \
    ((p) != GPIO_NUM_19 && (p) != GPIO_NUM_20 && (p) != GPIO_NUM_43 && \
     (p) != GPIO_NUM_44 && (p) != DMX512_TX_PIN && (p) != DMX512_RX_PIN && \
     (p) != DMX512_DE_PIN && (p) != BUTTON_MODULE_GPIO && (p) != RESET_BUTTON_GPIO && \
     (p) != IR_RECEIVER_GPIO && (p) != IR_OBSTACLE_GPIO && (p) != SPEAKER_I2S_BCLK_PIN && \
     (p) != SPEAKER_I2S_LRCK_PIN && (p) != SPEAKER_I2S_DOUT_PIN && \
     (p) != SD_PIN_MISO && (p) != SD_PIN_SCK && (p) != SD_PIN_MOSI && (p) != SD_PIN_CS && \
     (p) != TOF_I2C_SDA_GPIO && (p) != TOF_I2C_SCL_GPIO && (p) != TOF_INT_GPIO)
// pscan 候选：本板安全空闲脚（原 console_cmd.cc 写死的表已过时 —— 含被 SD 占用的 13/14/21/47、恢复键 G5
// 与红外避障 G2：pscan 会对候选脚做 gpio_reset_pin，把在用的外设脚列进来会被打断）
// 2026-12-02：6/12/39 给了 TOF，移出
constexpr int kBoardScanCandidates[] = {1, 9, 10, 11, 40, 41, 42, 48};

// 与板型无关的外设参数 + 打印机引脚解析器（必须在引脚宏与 BOARD_PRINTER_PIN_OK 定义之后）
#include "boards/common/board_common.h"

#endif  // _ESP32S3_LUCKY_CONFIG_H_

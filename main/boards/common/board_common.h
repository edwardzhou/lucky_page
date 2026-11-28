#ifndef _BOARDS_COMMON_BOARD_COMMON_H_
#define _BOARDS_COMMON_BOARD_COMMON_H_

// ============================================================================
// 与板型无关的外设参数（两块板共用；引脚在各自 boards/<板>/config.h）
// 放在一起是为了防止两份 config.h 各写一套后悄悄漂移。
// ⚠ 本头文件必须在 config.h 定义完引脚宏与 BOARD_PRINTER_PIN_OK(p) **之后**再 include。
// ============================================================================

// ---- 运行期打印机引脚护栏 ----
// 打印机 TX/RX/CTS 允许用串口 pswap/pscan 改并持久化到 NVS（lucky 板找接线的现场手段），
// 但 NVS 里的值可能来自**别的板型/别的固件**（本机真踩到：S3-ETH 板沿用了 lucky 板的
// 9/10/11 —— 那是 W5500 的 RST/INT/MOSI）。所以取用时必须过本板护栏，不在允许范围就回
// 板级默认并告警。BOARD_PRINTER_PIN_OK(p) 由各板 config.h 定义。
struct PrinterPins {
    int tx;
    int rx;
    int flow;
    bool overridden;   // true = NVS 值在本板不可用，已回落到板级默认
};

inline PrinterPins ResolvePrinterPins(int cfg_tx, int cfg_rx, int cfg_flow) {
    const bool ok = BOARD_PRINTER_PIN_OK(cfg_tx) && BOARD_PRINTER_PIN_OK(cfg_rx) &&
                    (cfg_flow < 0 || BOARD_PRINTER_PIN_OK(cfg_flow)) && cfg_tx != cfg_rx && cfg_tx >= 0;
    if (ok) return PrinterPins{cfg_tx, cfg_rx, cfg_flow, false};
    return PrinterPins{(int)PRINTER_TX_PIN, (int)PRINTER_RX_PIN, (int)PRINTER_FLOW_PIN, true};
}

// pscan 的候选脚（找打印机实际接在哪）：**必须**是本板真正空闲的脚 —— 在 S3-ETH 上
// 对 G9~G14 做 gpio_reset_pin 会把 W5500 复位。kBoardScanCandidates[] 由各板 config.h 定义。

// ===== DMX512 翻页机输出 =====
#define DMX512_CHANNEL_COUNT 512
#define DMX512_UART_COUNT    1            // 单路纯输出

// ===== TTL 热敏打印机（UART2）=====
#define PRINTER_BAUDRATE     115200

// ===== 抽奖按钮（低电平触发：内部上拉 + 按下接地）=====
#define BUTTON_MODULE_ACTIVE_LEVEL   0      // 0 = 按下为低（上拉/接地）
#define BUTTON_MODULE_DEBOUNCE_MS    30     // 软件去抖窗口：窗口内的抖动全部吞掉
#define BUTTON_MODULE_COOLDOWN_MS    1000   // 触发限流：**1 秒内只接受一次**（用户要求）

// ===== 恢复默认配置按钮（长按 5 秒）=====
#define RESET_BUTTON_LONG_MS         5000
// 开机守卫：复位会清掉已保存 WiFi 凭据，代价高 → 开机后这段时间内忽略该按键
// （防止上电瞬间电平不稳被驱动判定为"持续按住"而误清配置）
#define RESET_BUTTON_BOOT_GUARD_MS   30000

// ===== 喇叭 =====
// 格式：24kHz / 16bit / 单声道（素材 main/assets/welcome.wav）
#define SPEAKER_SAMPLE_RATE 24000

// ===== SD 卡（SPI 模式）=====
#define SD_MOUNT_POINT       "/sdcard"
#define SD_FREQ_KHZ          20000

// ===== 红外避障模块（物体经过计数，2026-11-28；设计 specs/2026-11-28-ir-pass-counter.md）=====
// 模块固定位置，检测快速经过的物体（自由落体遮光仅几毫秒）→ 每个物体计数 +1。
#define IR_OBSTACLE_BLOCKED_LEVEL    0          // 遮挡时模块输出电平（用户确认：常见 LM393 避障模块检测到障碍拉低）
#define IR_MIN_BLOCK_US              1000       // 最短有效遮挡（µs）：短于此的脉冲视为电子毛刺，不计（1 cm 物体 1 m 落下 ≈ 2.3 ms）
#define IR_GAP_MERGE_US              1000000    // 空隙合并窗口（µs）：畅通不足 1 s 再次遮挡 = 同一物体
#define IR_MIN_OBJECT_INTERVAL_US    2000000    // 用户约束：不同物体间隔 ≥ 2 s（只用于断言与文档，不参与逻辑）

// ---- 与板型无关的参数护栏（两块板都生效）----
static_assert(BUTTON_MODULE_ACTIVE_LEVEL == 0 || BUTTON_MODULE_ACTIVE_LEVEL == 1,
              "按钮触发电平只能是 0 或 1");
static_assert(BUTTON_MODULE_DEBOUNCE_MS >= 1 && BUTTON_MODULE_DEBOUNCE_MS < BUTTON_MODULE_COOLDOWN_MS,
              "去抖窗口必须 ≥1ms 且小于限流间隔");
static_assert(BUTTON_MODULE_COOLDOWN_MS == 1000, "抽奖按钮限流按需求固定为 1 秒");
static_assert(RESET_BUTTON_LONG_MS == 5000, "恢复按钮长按阈值按需求固定为 5 秒");
static_assert(SPEAKER_SAMPLE_RATE == 24000, "采样率须与 welcome.wav 素材一致（24kHz，对齐小智）");
static_assert(IR_OBSTACLE_BLOCKED_LEVEL == 0 || IR_OBSTACLE_BLOCKED_LEVEL == 1,
              "红外避障「遮挡电平」只能是 0 或 1");
static_assert(IR_MIN_BLOCK_US >= 0 && IR_MIN_BLOCK_US < IR_GAP_MERGE_US,
              "红外避障最短有效遮挡必须 ≥ 0 且小于空隙合并窗口");
// 合并窗口若 ≥ 物体最小间隔，相邻两个物体会被并成一个（少计）—— 这是本功能最关键的量纲
static_assert(IR_GAP_MERGE_US < IR_MIN_OBJECT_INTERVAL_US,
              "红外避障空隙合并窗口必须小于物体最小间隔（2 秒）");

#endif  // _BOARDS_COMMON_BOARD_COMMON_H_

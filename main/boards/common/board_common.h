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
#define IR_COOLDOWN_US               2000000    // 计数冷却（µs，2026-12-04）：上一次经过开始后 2 s 内的新经过不计数（网页/串口/接口可调 0~60 s）
#define IR_MIN_OBJECT_INTERVAL_US    2000000    // 用户约束：不同物体间隔 ≥ 2 s（只用于断言与文档，不参与逻辑）

// ===== VL53L0X TOF 落体检测（**软件距离窗口**，2026-12-02；设计 specs/2026-12-02-vl53l0x-tof.md）=====
// 传感器顺着下落路径看；High-speed profile 20 ms 一帧；**GPIO1 每帧中断**（NEW_MEASURE_READY），
// 每帧读回距离，由 TofFallFilter 判断"落在 [TOF_NEAR_MM, TOF_THRESHOLD_MM] 窗口"且连续 N 帧 → 一次下落。
// ⚠ 不用硬件阈值中断：ST API 的阈值上限 255 mm（超了会整表覆盖 20 ms 时序预算）。
// 引脚 TOF_I2C_SDA_GPIO / TOF_I2C_SCL_GPIO / TOF_INT_GPIO / TOF_XSHUT_GPIO 由各板 config.h 定义；
// XSHUT 为 -1 时未接（模块板载 47 kΩ 上拉，传感器常开）。
// 手册上限 400 kHz，但 2026-12-02 真机实测：400 kHz 型号寄存器读回 0x56（应为 0xEE）；100 kHz 能读对，
// 但 PerformRefSpadManagement（长序列）偶发 CONTROL_INTERFACE 失败 → 取 50 kHz 换余量。
// 每帧 ~16 字节 ≈ 2.8 ms，50 Hz 也只占 14% 总线时间。
#define TOF_I2C_HZ              50000
#define TOF_I2C_ADDR            0x29     // 出厂默认地址；不做多传感器改址
// 时序预算：用户 2026-12-03 定 33 ms（手册《VL53L0X.pdf》§2.6.2 的默认值：init/ranging/housekeeping 共 33 ms，
// 其中实际测量 23 ms；手册 §2.7：预算越长精度越高、测距越远）。API 硬下限 20 ms、上限 5 s。
// 代价：每帧 33 ms → 约 30 fps（此前 20 ms 约 43 fps），快速落体穿窗的帧数会略少（confirm_frames=1 已最敏感）。
#define TOF_TIMING_BUDGET_US    33000
#define TOF_MODEL_ID            0xEE     // 寄存器 0xC0 期望值
// 出厂窗口 10~20 cm（用户 2026-12-03 定；此前试过 20~50 cm 与 5~10 cm）
#define TOF_NEAR_MM             100      // 窗口内边界（近）：≥ 此值才算在区内
#define TOF_THRESHOLD_MM        200      // 窗口外边界（远）：≤ 此值才算在区内
#define TOF_CONFIRM_FRAMES      2        // 出厂连续确认帧数（真实落体每次只 1~2 帧有效）
#define TOF_COOLDOWN_MS         2000     // 出厂冷却
// 空隙合并窗口（用户规则 2026-12-02）：距最后一个窗内帧 ≥ 1 s 才算物体离开；1 s 内断断续续看到 = 同一个物体，只计一次
#define TOF_GAP_MERGE_MS        1000
// 回波门限（单位 0.01 Mcps）：帧回波低于它 = "没看到"。芯片「有效」只表示回波 ≥ 0.1 Mcps，内部串扰
// 0.10~0.29 会被标成有效并配随机距离（2026-12-03 真机：面前无物每分钟误计 1 次）。出厂 1.00 Mcps。
#define TOF_MIN_SIG_X100        100
#define TOF_TRIGGER_DEFAULT     0        // 出厂不触发抽奖（误触发 = 翻页 + 出票）
// 有效量程窗口：VL53L0X 在**无目标/超量程**时返回 0 mm（状态位仍是 0=有效）或 8190/8191。
// 若不按量程过滤，"0 mm < 窗口" 会被当成"物体一直在区内" → 每 N 帧抖动就确认一次假落体
//（2026-12-02 真机：清空视场后 16 s 数出 49 次假落体）。无效帧按"畅通"喂给过滤器。
// 判定统一走纯函数 TofFrameTrusted()（tof_fall_filter.h）；这里的宏与它的常量由 static_assert 锁死一致
#define TOF_RANGE_MIN_VALID_MM  20
#define TOF_RANGE_MAX_VALID_MM  8000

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
static_assert(IR_COOLDOWN_US >= 0 && IR_COOLDOWN_US <= 60000000, "红外避障出厂冷却须在 0～60000 ms");
static_assert(TOF_I2C_HZ <= 400000, "VL53L0X I2C 上限 400 kHz（手册 §3）");
static_assert(TOF_TIMING_BUDGET_US >= 20000, "VL53L0X timing budget 下限 20 ms（ST API 硬限）");
static_assert(TOF_THRESHOLD_MM >= 50 && TOF_THRESHOLD_MM <= TOF_RANGE_MAX_VALID_MM,
              "TOF 窗口外边界须在 50～8000 mm（软件窗口，不再受硬件阈值 255 mm 限制）");
static_assert(TOF_NEAR_MM >= 0 && TOF_NEAR_MM < TOF_THRESHOLD_MM, "TOF 窗口内边界须 ≥0 且小于外边界");
static_assert(TOF_CONFIRM_FRAMES >= 1 && TOF_CONFIRM_FRAMES <= 10, "TOF 出厂确认帧数须在 1～10");
static_assert(TOF_COOLDOWN_MS >= 0 && TOF_COOLDOWN_MS <= 10000, "TOF 出厂冷却须在 0～10000 ms");
static_assert(TOF_GAP_MERGE_MS >= 100 && TOF_GAP_MERGE_MS <= 10000, "TOF 出厂合并窗口须在 100～10000 ms");
static_assert(TOF_MIN_SIG_X100 >= 0 && TOF_MIN_SIG_X100 <= 2000, "TOF 出厂回波门限须在 0～20.00 Mcps");
static_assert(TOF_I2C_SDA_GPIO != TOF_I2C_SCL_GPIO && TOF_I2C_SDA_GPIO != TOF_INT_GPIO &&
                  TOF_I2C_SCL_GPIO != TOF_INT_GPIO && TOF_INT_GPIO >= 0,
              "TOF 的 SDA/SCL/INT 三脚不能互相同脚；INT 必须配置");

#endif  // _BOARDS_COMMON_BOARD_COMMON_H_

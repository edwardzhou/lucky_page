#ifndef _IR_IR_SENSOR_H_
#define _IR_IR_SENSOR_H_

#include <atomic>
#include <cstdint>

#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "boards/board_config.h"   // IR_OBSTACLE_GPIO / IR_MIN_BLOCK_US / IR_GAP_MERGE_US（驱动层只 include 它）
#include "ir_chatter_filter.h"
#include "ir_level_stats.h"
#include "ir_pass_counter.h"

/// 红外避障模块驱动：GPIO 双沿中断 → 微秒时间戳 → 队列 → 专属任务喂 `IrPassCounter`。
///
/// 分层：**判定逻辑全部在 `IrPassCounter`（纯逻辑，可单测）**；本类只负责硬件与线程：
/// - 为什么用中断不用轮询：自由落体遮光仅几毫秒（1 cm 物体 1 m 落下 ≈ 2.3 ms），
///   10 ms 轮询会整段漏掉；中断空闲零开销、微秒级精度。
/// - ISR 里只做「打时间戳 + 读电平 + 入队」，不做判定、不打日志。
/// - 任务：先清空队列逐个喂状态机；队列溢出则重读当前电平自愈（同电平重复事件是空操作）；
///   到期时刻已到立即 tick，否则按到期时刻等队列（到期由状态机 `NextDeadlineUs()` 给出）。
///
/// 降级原则（规则 7）：`Start()` 任一步失败只打 W 日志并置为未就绪，**绝不 abort**，不影响抽奖/打印。
class IrSensor {
public:
    /// 串口 `ir` / `GET /api/ir` 用的完整状态 = 参数 + 纯逻辑快照 + 驱动层计数
    struct IrStatus {
        IrPassSnapshot pass;
        int64_t min_block_us = 0;        ///< 当前生效的最短有效遮挡
        int64_t gap_merge_us = 0;        ///< 当前生效的空隙合并窗口
        int64_t cooldown_us = 0;         ///< 当前生效的计数冷却（0 = 关闭）
        int pin = -1;                    ///< 引脚（-1 = 未就绪）
        int blocked_level = -1;          ///< 遮挡电平
        bool ready = false;
        int raw_level = -1;              ///< 引脚原始电平（-1 = 未就绪）
        int64_t raw_edges = 0;           ///< ISR 看到的边沿总数（异常增长 = 比较器抖动/干扰）
        int64_t edge_rate = 0;           ///< 近 1 秒边沿率（畅通时应接近 0）
        bool noisy = false;              ///< 边沿率持续 ≥ 500/s：输入悬浮/模块未供电/比较器振荡
        int64_t storms = 0;              ///< 抖动进入轮询跟踪的次数（物体边缘/干扰都会触发；2026-12-03 起不再关中断退避）
        bool polling = false;            ///< 当前处于轮询跟踪模式（线路在抖；空闲时为中断模式）
        int64_t poll_cbs = 0;            ///< 轮询回调累计次数（诊断：>0 说明轮询真的在跑）
        int64_t poll_exits = 0;          ///< 轮询退出次数（诊断）
        int64_t poll_start_errs = 0;     ///< 轮询定时器启动失败次数（诊断；应恒为 0）
        int64_t queue_overflow = 0;      ///< 队列满而丢弃的事件数（>0 说明任务被卡）
        unsigned stack_high_water = 0;   ///< 任务栈历史最低余量（字节）
    };

    IrSensor() = default;
    ~IrSensor();
    IrSensor(const IrSensor&) = delete;
    IrSensor& operator=(const IrSensor&) = delete;

    /// 日志 TAG（串口 `ir debug on|off` 用它切换明细日志级别）
    static constexpr const char* kLogTag = "IrPass";
    /// 出厂参数（board_common.h 的宏；串口 irsim 自检与网页「恢复默认」都用它）
    static constexpr IrPassParams kDefaults{IR_MIN_BLOCK_US, IR_GAP_MERGE_US, IR_COOLDOWN_US};
    /// 7 项检测参数的出厂值（网页「恢复默认」/ GET defaults 用）；须与下方常量一致（有 static_assert）
    static constexpr IrDetectParams kDetectDefaults{};

    /// 启动；失败只降级。重复调用无效果（已就绪直接返回 true）。
    /// @param params 初始 7 项参数（调用方从 Settings 读出；这里再过一次 IrAllParamsCheck，非法则回落出厂并告警）
    bool Start(const IrDetectParams& params = IrDetectParams{});
    bool ready() const { return ready_.load(); }

    /// 运行期改计数器 3 项参数（任意线程）：先过校验，失败返回 false 且不改；成功立即生效。
    /// @param cooldown_us 计数冷却（0 = 关闭）；**没有默认值** —— 保存/还原必须三参一起（irsim）
    bool ApplyParams(int64_t min_block_us, int64_t gap_merge_us, int64_t cooldown_us);
    /// 当前生效的计数器参数（线程安全）
    IrPassParams Params() const;

    /// 7 项检测参数（线程安全快照）：计数器 3 项（含冷却）+ 轮询 2 项 + 抖动门限 + 异常时长
    IrDetectParams DetectParams() const;
    /// 运行期改 7 项参数：先过 `IrAllParamsCheck`，失败返回 false 且**不改**；成功立即生效（线程安全）。
    bool ApplyDetectParams(const IrDetectParams& p);

    /// 线程安全的状态快照（控制台任务调用）
    IrStatus Status() const;

    /// 引脚电平高速采样统计（串口 `ir mon` 用）：在调用任务里忙等采样 `duration_ms` 毫秒，
    /// 每个样本间隔约 `period_us`。期间中断/状态机照常运行（不受影响）。
    /// 用途：把「线上真在抖」与「读数/判定问题」分开 —— 万用表只看平均值。
    /// @return 未就绪时 `samples == 0`
    IrLevelStats Monitor(int duration_ms, int period_us = 50) const;

    /// 计数与统计清零（不打断进行中的经过）
    void ResetCounter();

    /// 注入一个电平（`irsim` 自检用）：走**与 ISR 同一条队列**，因此自检与真实路径同代码。
    /// @return false = 队列满/未就绪，注入失败
    bool InjectLevel(bool blocked);

    /// 自检开始：**暂停真实中断**并让状态机从"畅通"重新起步（计数保留）—— 这样即使输入脚有噪声，
    /// `irsim` 也能确定性地验证逻辑。必须与 `EndInjection()` 成对调用。
    bool BeginInjection();
    /// 自检结束：恢复中断并重读一次真实电平（同电平重复事件是空操作）
    void EndInjection();

private:
    struct Edge {
        int64_t t_us;
        uint8_t blocked;
    };

    static void IRAM_ATTR Isr(void* arg);
    static void TaskEntry(void* arg);
    static void PollCb(void* arg);        // 抖动轮询（esp_timer 任务上下文；1 ms 周期）
    void TaskLoop();
    void Handle(const Edge& e);          // 喂状态机（加锁）
    void Tick();                          // 到期检查（加锁）
    void SampleEdgeRate();                // 每秒一次：边沿率 + 噪声判定（任务上下文）
    void Log(const IrPassEvent& ev);      // 事件 → 中文日志（状态机回调，持有锁时被调）
    bool LevelBlocked() const;
    bool PollingLocked() const;         // 当前是否处于抖动轮询跟踪（线程安全）
    void Teardown();

    static constexpr int kQueueLen = 32;
    static constexpr int kTaskStack = 4096;
    static constexpr int kTaskPrio = 5;   // 高于主循环(4)：边缘处理不被抽奖期间的主线程挡住

    // ---- 输入"边沿过密"→ 切 1 ms 轮询跟踪（specs/2026-12-03-ir-chatter-poll.md）----
    // ISR 里 kStormWindowUs 窗口内 ≥ kStormWindowEdges 个沿 → 判为线路在抖：关该脚**边沿中断**、
    // 启动 1 ms 周期轮询（PollCb），用 IrChatterFilter 把忽低忽高归纳成确定的遮挡/畅通。
    // ⚠ 2026-12-03 之前是"关中断退避 20~200 ms"—— 真机：真实物体边缘同样会让 LM393 在阈值附近振荡，
    //   手扫 10 s、33 个真实遮挡段、计数 0（退避窗口把整段遮挡吞了）。所以抖动时**不能丢事件**，只能换采样方式。
    static constexpr int64_t kStormWindowUs = 10000;
    static constexpr uint32_t kStormWindowEdges = 150;     // 出厂值；运行期用 chatter_edges_（网页可改）
    static constexpr uint64_t kPollPeriodUs = 1000;        // 轮询周期（不开放：改大漏快速落体，改小吃 CPU）
    static constexpr int64_t kClearConfirmUs = 3000;       // 连续高 ≥3 ms 才确认畅通（抖动空隙实测 ≤0.5 ms）
    static constexpr int64_t kQuietExitUs = 20000;         // 连续畅通 ≥20 ms → 退出轮询、回到中断模式
    /// 轮询中这么久没有一次"确认畅通" → 判"输入异常"（真悬浮脚永远不会有 3 ms 高；真物体不会 5 s 不畅通）
    static constexpr int64_t kNoisyPollUs = 5000000;
    // 出厂值单一来源守卫：kDetectDefaults（IrDetectParams 的默认成员）与上面的常量不许漂移
    static_assert(kDetectDefaults.min_block_us == IR_MIN_BLOCK_US && kDetectDefaults.gap_merge_us == IR_GAP_MERGE_US &&
                  kDetectDefaults.clear_confirm_us == kClearConfirmUs && kDetectDefaults.quiet_exit_us == kQuietExitUs &&
                  kDetectDefaults.chatter_edges == (int64_t)kStormWindowEdges && kDetectDefaults.noisy_poll_us == kNoisyPollUs &&
                  kDetectDefaults.cooldown_us == IR_COOLDOWN_US,
                  "IrDetectParams 出厂值与 IrSensor 常量不一致（改了一边要同时改另一边）");
    /// 中断模式下边沿率连续 3 秒 ≥ 此值 → 判"输入异常"（告警 + ir 显示）
    static constexpr int64_t kNoisyEdgeRate = 500;
    static_assert(kStormWindowEdges * 1000000 / kStormWindowUs >= 10000,
                  "风暴判定门限不应低于 10 kHz：正常物体最短遮挡 1 ms，两沿间隔 ≥ 1000 µs");

    IrPassCounter counter_{kDefaults};
    QueueHandle_t queue_ = nullptr;
    TaskHandle_t task_ = nullptr;
    SemaphoreHandle_t mutex_ = nullptr;
    esp_timer_handle_t poll_timer_ = nullptr;   // 1 ms 周期；抖动时启动、quiet 时停止
    IrChatterFilter filter_{kClearConfirmUs, kQuietExitUs};   // 仅在 mutex_ 内访问
    std::atomic<uint32_t> chatter_edges_{kStormWindowEdges};            // 抖动判定门限（ISR 读）
    std::atomic<int64_t> noisy_poll_us_{kNoisyPollUs};                  // 输入异常判定时长（PollCb 读）
    bool polling_ = false;                    // 仅在 mutex_ 内访问
    std::atomic<uint32_t> poll_cbs_{0};         // 诊断计数
    std::atomic<uint32_t> poll_exits_{0};
    std::atomic<uint32_t> poll_start_errs_{0};
    bool handler_added_ = false;      ///< 中断已注册（回收时才需要 remove）
    std::atomic<bool> ready_{false};
    std::atomic<bool> injecting_{false};
    std::atomic<uint32_t> raw_edges_{0};
    std::atomic<uint32_t> overflow_{0};
    std::atomic<uint32_t> storms_{0};
    std::atomic<int64_t> edge_rate_{0};
    std::atomic<bool> noisy_{false};
    int64_t win_start_us_ = 0;       ///< 仅 ISR 读写（风暴窗口）
    uint32_t win_edges_ = 0;         ///< 仅 ISR 读写
    int64_t rate_last_us_ = 0;       ///< 仅 IR 任务读写
    int64_t rate_last_edges_ = 0;    ///< 仅 IR 任务读写
    int noisy_cnt_ = 0;              ///< 仅 IR 任务读写
};

#endif  // _IR_IR_SENSOR_H_

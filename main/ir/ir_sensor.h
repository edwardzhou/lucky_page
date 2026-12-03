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
        int pin = -1;                    ///< 引脚（-1 = 未就绪）
        int blocked_level = -1;          ///< 遮挡电平
        bool ready = false;
        int raw_level = -1;              ///< 引脚原始电平（-1 = 未就绪）
        int64_t raw_edges = 0;           ///< ISR 看到的边沿总数（异常增长 = 比较器抖动/干扰）
        int64_t edge_rate = 0;           ///< 近 1 秒边沿率（畅通时应接近 0）
        bool noisy = false;              ///< 边沿率持续 ≥ 500/s：输入悬浮/模块未供电/比较器振荡
        int64_t storms = 0;              ///< 边沿风暴次数（每次暂停该脚中断 20~200 ms 退避）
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
    static constexpr IrPassParams kDefaults{IR_MIN_BLOCK_US, IR_GAP_MERGE_US};

    /// 启动；失败只降级。重复调用无效果（已就绪直接返回 true）。
    /// @param params 初始参数（调用方从 Settings 读出；这里再过一次 IrParamsCheck，非法则回落板级默认并告警）
    bool Start(const IrPassParams& params = IrPassParams{});
    bool ready() const { return ready_.load(); }

    /// 运行期改参数（任意线程）：先过校验，失败返回 false 且不改；成功立即生效。
    bool ApplyParams(int64_t min_block_us, int64_t gap_merge_us);
    /// 当前生效参数（线程安全）
    IrPassParams Params() const;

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
    static void StormReenable(void* arg);   // 风暴退避到期（esp_timer 任务上下文）
    void TaskLoop();
    void Handle(const Edge& e);          // 喂状态机（加锁）
    void Tick();                          // 到期检查（加锁）
    void SampleEdgeRate();                // 每秒一次：边沿率 + 噪声判定（任务上下文）
    void Log(const IrPassEvent& ev);      // 事件 → 中文日志（状态机回调，持有锁时被调）
    bool LevelBlocked() const;
    void Teardown();

    static constexpr int kQueueLen = 32;
    static constexpr int kTaskStack = 4096;
    static constexpr int kTaskPrio = 5;   // 高于主循环(4)：边缘处理不被抽奖期间的主线程挡住

    // ---- 输入信号风暴保护（真机：悬浮/振荡的输入脚可产生 24~38 kHz 边沿，白耗 ~20% CPU）----
    // ISR 里 kStormWindowUs 窗口内 ≥ kStormWindowEdges 个沿 → 判为风暴：关该脚中断 kStormBlankMs，
    // 到期再开并重读电平。风暴连续发生则时长翻倍（上限 kStormBlankMaxMs），安静 ≥2 s 回到起点。
    // 正常物体不可能触发：最短真遮挡 1 ms，其两沿间隔 ≥ 1000 µs；15 kHz 持续 10 ms 只有坏掉的输入才有。
    static constexpr int64_t kStormWindowUs = 10000;
    static constexpr uint32_t kStormWindowEdges = 150;
    static constexpr uint32_t kStormBlankMinMs = 20;
    static constexpr uint32_t kStormBlankMaxMs = 200;
    static constexpr uint32_t kStormQuietMs = 2000;
    /// 边沿率连续 3 秒 ≥ 此值 → 判"输入异常"（告警 + ir 显示）
    static constexpr int64_t kNoisyEdgeRate = 500;
    static_assert(kStormWindowEdges * 1000000 / kStormWindowUs >= 10000,
                  "风暴判定门限不应低于 10 kHz：正常物体最短遮挡 1 ms，两沿间隔 ≥ 1000 µs");

    IrPassCounter counter_{kDefaults};
    QueueHandle_t queue_ = nullptr;
    TaskHandle_t task_ = nullptr;
    SemaphoreHandle_t mutex_ = nullptr;
    esp_timer_handle_t storm_timer_ = nullptr;
    bool handler_added_ = false;      ///< 中断已注册（回收时才需要 remove）
    std::atomic<bool> ready_{false};
    std::atomic<bool> injecting_{false};
    std::atomic<uint32_t> raw_edges_{0};
    std::atomic<uint32_t> overflow_{0};
    std::atomic<uint32_t> storms_{0};
    std::atomic<uint32_t> storm_ms_{0};      ///< 最近一次风暴时刻（开机 ms）
    std::atomic<uint32_t> blank_ms_{kStormBlankMinMs};
    std::atomic<int64_t> edge_rate_{0};
    std::atomic<bool> noisy_{false};
    int64_t win_start_us_ = 0;       ///< 仅 ISR 读写（风暴窗口）
    uint32_t win_edges_ = 0;         ///< 仅 ISR 读写
    int64_t rate_last_us_ = 0;       ///< 仅 IR 任务读写
    int64_t rate_last_edges_ = 0;    ///< 仅 IR 任务读写
    uint32_t rate_last_storms_ = 0;  ///< 仅 IR 任务读写
    int noisy_cnt_ = 0;              ///< 仅 IR 任务读写
};

#endif  // _IR_IR_SENSOR_H_

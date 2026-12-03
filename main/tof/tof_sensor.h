#ifndef _TOF_TOF_SENSOR_H_
#define _TOF_TOF_SENSOR_H_

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "boards/board_config.h"   // TOF_I2C_SDA_GPIO / SCL / INT / 参数宏（驱动层只 include 它）
#include "tof_fall_filter.h"
#include "tof_stall_watch.h"

/// VL53L0X TOF 落体检测驱动：ST 官方 API（tof/vl53l0x_api）+ 连续测距 + 阈值中断 → GPIO 下降沿 → 队列 → 专属任务。
///
/// 分层：**判定逻辑全部在 `TofFallFilter`（纯逻辑，可单测）**；本类只负责硬件与线程：
/// - 传感器每帧（High-speed 20 ms）硬件比较 距离 < 阈值 → GPIO1 拉低（开漏，板载 47 kΩ 上拉）→ ESP32 下降沿中断
///   打 µs 时间戳入队；任务读结果 + 清中断 + 喂过滤器。每个沿 = 一帧（传感器每帧最多触发一次，清中断后下一帧才会再触发）。
/// - "离开"由过滤器按静默超时判定（阈值模式下不会有 above 帧），所以不需要 OUT 模式。
/// - 流式模式（`tof stream`）：把 GPIO 功能切到 NEW_MEASURE_READY，每帧都触发，任务逐帧打日志 —— 真机标定用，
///   期间 `want_trigger` 强制为 false。
///
/// 降级原则（规则 7）：`Start()` 任一步失败只打 W 日志并置为未就绪，**绝不 abort**，不影响抽奖/打印；
/// 运行期 I2C 连续失败 ≥5 → `Degrade()`：关中断、停止测距、`ready=false`，任务空转（零 CPU），设备其它功能照常。
class TofSensor {
public:
    /// 串口 `tof` / `GET /api/tof` 用的完整状态
    struct TofStatus {
        bool ready = false;          ///< 已就绪（传感器在位、测距中）
        bool degraded = false;       ///< 就绪后因 I2C 连续失败降级
        int sda = -1, scl = -1, pin_int = -1;
        uint8_t model_id = 0;        ///< 寄存器 0xC0（期望 0xEE）
        uint8_t rev_major = 0, rev_minor = 0;
        TofFallParams params;        ///< 当前生效参数
        TofFallSnapshot pass;        ///< 过滤器快照
        /// 对外报出的距离（串口 `tof` / `GET /api/tof`）：**无效帧（无目标/超量程）= 0**（用户要求"没探测到就为零"），
    /// 原始的 0/8190/8191 只留在 `tof stream` 诊断日志里。是否有效看 last_valid。
    int last_mm = 0;
        int last_status = -1;        ///< 最近一帧 RangeStatus（0 有效；-1 未读过）
        float last_sig_mcps = 0;     ///< 最近一帧回波信号率（Mcps）
        float last_amb_mcps = 0;     ///< 最近一帧环境光率（Mcps）
        int last_spads = 0;          ///< 最近一帧有效 SPAD 数
        bool last_valid = false;     ///< 最近一帧是否有效（无目标时 0 mm 也算无效）
        int64_t interrupts = 0;      ///< ISR 看到的沿数
        int64_t frames = 0;          ///< 喂给过滤器的帧数（含注入）
        int64_t i2c_errors = 0;      ///< I2C 事务失败累计（3 次重试都失败才算；tof_i2c_bus 计数）
        int64_t i2c_retries = 0;     ///< 被事务级重试吸收的毛刺累计（>0 = 总线临界）
        int64_t queue_overflow = 0;  ///< 队列满而丢弃的事件数
        int64_t last_frame_age_ms = -1;  ///< 距最近一帧的毫秒数（-1 = 还没有帧）—— 停滞诊断
        uint32_t stalls = 0;         ///< 判为「静默停滞」并触发自愈的次数（运行期累计）
        uint32_t recover_fails = 0;  ///< 连续自愈失败次数（>0 = 正在退避重试；成功归零）
        int fail_reason = 0;        ///< 未就绪的归因（TofFailReason 的整数值；0 = 正常，见 tof_fail_reason.h）
        bool cal_fallback = false;   ///< ⚠ 参考校准失败、用默认校准值继续（精度可能略降；环境探针日志有原因）
        bool stream = false;         ///< 流式模式
        bool injecting = false;      ///< tofsim 自检中（真实中断已暂停）
        int int_level = -1;          ///< INT 脚当前电平（最近一次中断时的采样）
        unsigned stack_high_water = 0;  ///< 任务栈历史最低余量（字节）
        int queue_waiting = -1;      ///< 队列里待处理的沿数（-1=队列不存在）→ 判断任务是否在消费
        int task_state = -1;         ///< eTaskGetState：0=Running 1=Ready 2=Blocked 3=Suspended 4=Deleted（-1=无任务）
    };

    static constexpr const char* kLogTag = "TofFall";
    /// 出厂参数（board_common.h 宏；串口 tofsim 自检与网页「恢复默认」都用它）
    /// ⚠ TofFallParams 的字段顺序是 threshold/confirm/cooldown/trigger/near/gap_merge/**min_sig** —— 新字段必须显式给，
    ///   否则会落到结构体默认（2026-12-02 真机：GET /api/tof 的 defaults.near_mm 返回 0，
    ///   "恢复默认"把窗口变成 0~500 mm）。.cc 里有 static_assert 锁死它与板级宏一致。
    static constexpr TofFallParams kDefaults{TOF_THRESHOLD_MM, TOF_CONFIRM_FRAMES, TOF_COOLDOWN_MS,
                                             TOF_TRIGGER_DEFAULT != 0, TOF_NEAR_MM, TOF_GAP_MERGE_MS,
                                             TOF_MIN_SIG_X100};

    // ⚠ 构造/析构都只在头文件声明、在 .cc 定义：Impl 是不完整类型（pimpl），默认构造函数若在头文件 = default，
    //   实例化它的翻译单元要生成"成员构造失败时的清理路径"，会要求 Impl 完整（真机编译踩到）
    TofSensor();
    ~TofSensor();
    TofSensor(const TofSensor&) = delete;
    TofSensor& operator=(const TofSensor&) = delete;

    /// 启动：I2C 总线 → ST API 初始化链 → 连续测距 → GPIO 中断 → 任务。失败只降级。重复调用幂等。
    /// @param params 初始参数（调用方从 Settings 读出；这里再过 TofParamsCheck，非法回落板级默认并告警）
    bool Start(const TofFallParams& params = TofFallParams{});

    /// 用 XSHUT 硬复位传感器（拉低 10 ms → 释放 → 等 3 ms）。TOF_XSHUT_GPIO < 0 时空操作。
    /// 真机踩到：模块卡死（I2C 失败暴涨、DataInit/SPAD 全报 -20）后只能靠它恢复，重启 ESP32 无效。
    void HardwareReset();
    /// 校准失败时的诊断：单次测距并打印距离/回波/环境光/SPAD（ST 类型不进头文件，用 void* 传 VL53L0X_DEV）
    void EnvironmentProbe(void* dev);
    bool ready() const { return ready_.load(); }

    /// 运行期改参数（任意线程）：先过校验，失败返回 false 且不改；成功 → 阈值写寄存器 + 过滤器参数立即生效。
    /// 未就绪时只更新过滤器/状态（无寄存器可写），仍返回 true。
    bool ApplyParams(const TofFallParams& p);
    /// 当前生效参数（线程安全）
    TofFallParams Params() const;
    /// 线程安全的状态快照（控制台任务 / HTTP handler 调用）
    TofStatus Status() const;
    /// 计数与统计清零（不打断进行中的下落）
    void ResetCounter();
    /// 流式模式开关：切 GPIO 功能 NEW_MEASURE_READY（每帧一帧日志）/ 回 THRESHOLD_CROSSED_LOW。未就绪返回 false
    bool SetStream(bool on);

    /// 自检：主动停止测距（`tof simstall`）。用于验证"1.5 s 无帧 → 判停滞 → 3 s 自愈"整条链路。
    /// @return false = 未就绪/取锁失败
    bool StopRangingForTest();

    /// 注入一帧（`tofsim` 自检用）：走**与 ISR 同一条队列**，自检与真实路径同代码。@return false = 队列满/未就绪
    bool InjectFrame(int mm, bool valid);
    /// 自检开始：**暂停真实中断**并让过滤器从"畅通"重新起步（计数保留）。必须与 EndInjection() 成对调用
    bool BeginInjection();
    /// 自检结束：恢复中断
    void EndInjection();

    /// 事件转发（Application 注入）。⚠ 在 TOF 任务上下文、持有内部锁时被调 —— 接收方必须 Schedule 到主线程，
    /// 不得回调本类方法。流式模式 / 自检中转发时 `want_trigger` 恒为 false。
    void SetFallCallback(std::function<void(const TofFallEvent&)> cb) { fall_cb_ = std::move(cb); }

private:
    struct Edge {
        int64_t t_us;
        uint8_t kind;   ///< 0 = ISR 沿，1 = 注入帧
        int mm;
        uint8_t valid;
    };
    struct Impl;   ///< ST API 的 VL53L0X_Dev_t + I2C 设备句柄（定义在 .cc，头文件不暴露 ST 类型）

    static void IRAM_ATTR Isr(void* arg);
    static void TaskEntry(void* arg);
    void TaskLoop();
    static void WatchEntry(void* arg);           ///< 无帧监督任务（与 TOF 任务分离：任务本身卡住也能兜底）
    void WatchLoop();
    void OnStall(int64_t age_ms);                ///< 判为静默停滞：标记降级 + 请求恢复（**不取锁**）
    void RequestRecoverTask(uint32_t delay_ms = 3000);   ///< 创建恢复任务（Teardown + Start）；失败按退避再排
    void ReadFrame(int64_t t_us);                 ///< I2C 读结果 + 清中断 + 喂过滤器
    void FeedFrame(int64_t t_us, int mm, bool valid);  ///< 喂过滤器 + 记录（持锁）
    void Tick();
    void OnFilterEvent(const TofFallEvent& ev);  ///< 日志 + 转发（过滤器回调，持锁、任务上下文）
    void Degrade(const char* why);
    static void RecoverEntry(void* arg);   ///< 降级后自愈：3 s → Teardown + Start（Start 先拉 XSHUT 硬复位）
    void Teardown();
    // ⚠ 未启动/启动失败时 mutex_ 为空：必须降级为空操作（真机踩到：tof 命令在未就绪时调 Lock → assert 重启）
    bool Lock() const {
        return mutex_ != nullptr && xSemaphoreTakeRecursive(mutex_, portMAX_DELAY) == pdTRUE;
    }
    void Unlock() const {
        if (mutex_ != nullptr) xSemaphoreGiveRecursive(mutex_);
    }

    static constexpr int kQueueLen = 32;
    static constexpr int kTaskStack = 4096;
    static constexpr int kWatchStack = 3072;   ///< 监督任务只做时间比较与日志，栈需求小
    static constexpr int kTaskPrio = 5;      ///< 高于主循环(4)：边沿处理不被抽奖期间的主线程挡住
    static constexpr int kMaxI2cFailStreak = 5;  ///< 连续 I2C 失败 ≥5 → 降级
    /// 启动后等首帧（GPIO1 拉低）的上限：20 ms 预算 × 若干倍。超时 = 芯片不测距 → **不宣布就绪**并归因
    /// （2026-12-03 真机：旧的固定等 60 ms + "读不到按畅通起步"会让不测距的芯片先"就绪"再被看门狗打回"降级"）
    static constexpr int kBootFirstFrameTimeoutMs = 400;
    /// 两次真实「测量就绪」的间隔不可能小于时序预算（20 ms）→ 距上次读开始不足此值的 ISR 沿一定是毛刺。
    /// 取 预算 − 2 ms：一次 ST API 读帧的 I2C 总时长 ≈ 14 ms，读完瞬间耦合出的毛刺落在 ~14~16 ms，
    /// 而真实的下一次就绪 ≥ 21 ms（预算 + 开销）—— 15 ms 的闸门真机实测挡不住（仍 70 fps 自持）。
    static constexpr int64_t kTofMinReadGapUs = TOF_TIMING_BUDGET_US - 2000;

    std::unique_ptr<Impl> impl_;
    TofFallFilter filter_{kDefaults};
    bool filter_inited_ = false;   ///< 只首次 Start 构造过滤器：自愈重启时保留计数/统计（真机日志曾谎称"计数保留"）
    std::function<void(const TofFallEvent&)> fall_cb_;
    QueueHandle_t queue_ = nullptr;
    TaskHandle_t task_ = nullptr;
    TaskHandle_t watch_task_ = nullptr;   ///< 无帧监督任务
    SemaphoreHandle_t mutex_ = nullptr;   ///< 递归锁：串行化 ST API 访问与过滤器/状态读写
    bool handler_added_ = false;
    std::atomic<bool> ready_{false};
    std::atomic<bool> degraded_{false};
    std::atomic<bool> injecting_{false};
    std::atomic<bool> stream_{false};
    std::atomic<int> int_level_{-1};
    std::atomic<uint32_t> interrupts_{0};
    std::atomic<uint32_t> frames_{0};
    std::atomic<uint32_t> overflow_{0};
    std::atomic<uint32_t> i2c_fail_streak_{0};
    std::atomic<uint32_t> stalls_{0};      ///< 静默停滞判定的次数（运行期累计，跨自愈保留）
    std::atomic<int64_t> last_frame_us_{0};   ///< 最近一次喂帧时刻（µs）；任务自愈与监督任务共用
    std::atomic<int64_t> read_gate_us_{0};       ///< 早于此时刻的 ISR 沿忽略（= 上次读开始 + kTofMinReadGapUs）
    std::atomic<int64_t> ready_since_us_{0};  ///< 本次就绪时刻（µs）：停滞判定的守卫起点
    std::atomic<bool> recover_requested_{false};   ///< 降级自愈任务已在跑（避免重复创建）
    std::atomic<uint32_t> recover_delay_ms_{3000};  ///< 本次恢复任务的延迟（自愈失败按退避加大）
    std::atomic<uint32_t> recover_fails_{0};        ///< 连续自愈失败次数（成功归零；进 Status 供排障）
    std::atomic<bool> cal_fallback_{false};         ///< ⚠ 本次启动参考校准失败、用默认校准值继续（精度可能略降）
    std::atomic<int> fail_reason_{0};            ///< 最近一次启动失败的归因（TofFailReason；就绪时归零）
    // 以下只在持锁时读写
    TofFallParams params_{kDefaults};
    int last_mm_ = 0;
    int last_status_ = -1;
    bool last_valid_ = false;   ///< 最近一帧是否有效（状态 0 且距离在量程窗口内）
    float last_sig_ = 0, last_amb_ = 0;
    int last_spads_ = 0;
    uint8_t model_id_ = 0, rev_major_ = 0, rev_minor_ = 0;
};

#endif  // _TOF_TOF_SENSOR_H_

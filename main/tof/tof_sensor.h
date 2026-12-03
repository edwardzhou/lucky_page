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
#include "tof_link.h"
#include "tof_stall_watch.h"

/// VL53L0X TOF 落体检测驱动（2026-12-03 重写：单任务轮询状态机，**不再依赖 GPIO 中断**）。
///
/// 为什么重写（评审 2026-12-03-tof-stability）：旧实现是「GPIO1 每帧下降沿 → 队列 → 任务读帧」，
/// 真机暴露了三类不稳定，全部来自"把一帧的到达唯一地依赖中断"：
///   ① 读帧失败时清不掉中断 → INT 常低 → 不再有新沿 → 帧流静默停住（页面"已 N 秒没有新帧"）；
///   ② 每次 I2C 事务都会在 INT 线上耦合毛刺沿 → 需要"读闸门"打补丁，仍会 70 fps 自持；
///   ③ 中断丢失/竞态只能靠"INT 常低 50 ms 兜底读"打补丁。
/// 现在：任务每 10 ms 轮询一次 `RESULT__INTERRUPT_STATUS`（这一字节 ~0.5 ms），有数据就读，
/// 与 INT 引脚**彻底解耦**（INT 只作诊断电平读回）。帧流不再可能"没有沿就停"。
///
/// 稳定性设计：
/// - **单任务所有权**：所有芯片 I2C 只在本任务里做；控制台/HTTP 只改原子标志、读 Status，不碰 I2C。
/// - **原地恢复**：不再 Teardown/重建任务。停滞或连续读失败 → 先 `i2c_master_bus_reset`，仍不行就
///   XSHUT 硬复位 + 重新初始化（带 2/5/10/30/60 s 退避），成功后计数保留；日志每次恢复一行，不刷屏。
/// - **断流重基线**：帧流中断 > 300 ms 后恢复时，过滤器按"开机基线"重新起步（当前在窗口内的物体
///   记为序号 0，不计数）——否则每次 I2C 断流都会被算成"物体离开又回来"，产生假计数/假抽奖。
/// - **有界初始化**：初始化链带 2.5 s 截止时间，坏总线不会把任务/调用方长时间挂住。
/// - **协议加固**：I2C 设备句柄 `scl_wait_us = 20 ms`（模块可能在读窗口期间拉低 SCL 做内部更新，
///   IDF 默认 2 ms 会直接报 "transaction timeout"）；每帧读结果 + 清中断都用**最少事务**。
///
/// 判定逻辑仍在纯逻辑 `TofFallFilter`；本类只管硬件、状态机与线程。
class TofSensor {
public:
    /// 串口 `tof` / `GET /api/tof` 用的完整状态
    struct TofStatus {
        bool ready = false;          ///< 已就绪（传感器在位、测距中）
        bool degraded = false;       ///< 就绪过但现在未就绪（正在/曾经恢复失败）——页面对应"降级"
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
        int64_t interrupts = 0;      ///< 兼容旧字段：**数据就绪命中次数**（轮询到 ready 的次数）
        int64_t frames = 0;          ///< 喂给过滤器的帧数（含注入）
        int64_t i2c_errors = 0;      ///< I2C 事务失败累计（3 次重试都失败才算；tof_i2c_bus 计数）
        int64_t i2c_retries = 0;     ///< 被事务级重试吸收的毛刺累计（>0 = 总线临界）
        int64_t queue_overflow = 0;  ///< 注入队列满而丢弃的帧数
        int64_t last_frame_age_ms = -1;  ///< 距最近一帧的毫秒数（-1 = 还没有帧）—— 停滞诊断
        uint32_t stalls = 0;         ///< 判为「静默停滞」的次数（运行期累计）
        uint32_t recover_fails = 0;  ///< 连续恢复失败次数（>0 = 正在退避重试；成功归零）
        int fail_reason = 0;        ///< 未就绪的归因（TofFailReason 的整数值；0 = 正常，见 tof_fail_reason.h）
        bool cal_fallback = false;   ///< ⚠ 参考校准失败、用默认校准值继续（精度可能略降）
        bool stream = false;         ///< 流式模式（每帧打一行日志，触发强制关闭）
        bool injecting = false;      ///< tofsim 自检中（真实读帧已暂停）
        int int_level = -1;          ///< INT 脚当前电平（诊断：低 = 模块认为有数据/被清不掉）
        unsigned stack_high_water = 0;  ///< 任务栈历史最低余量（字节）
        int queue_waiting = -1;      ///< 注入队列待处理帧数（-1 = 队列不存在）
        int task_state = -1;         ///< eTaskGetState：0=Running 1=Ready 2=Blocked 3=Suspended 4=Deleted（-1=无任务）
        uint32_t recoveries = 0;     ///< 成功原地恢复次数
        uint32_t outages = 0;        ///< 断流次数（>300 ms 无帧后恢复）
        int64_t read_fails = 0;      ///< 读帧事务失败次数（含重试吸收后的最终失败）
    };

    static constexpr const char* kLogTag = "TofFall";
    /// 出厂参数（board_common.h 宏；串口 tofsim 自检与网页「恢复默认」都用它）
    /// ⚠ TofFallParams 的字段顺序是 threshold/confirm/cooldown/trigger/near/gap_merge/**min_sig** —— 新字段必须显式给。
    static constexpr TofFallParams kDefaults{TOF_THRESHOLD_MM, TOF_CONFIRM_FRAMES, TOF_COOLDOWN_MS,
                                             TOF_TRIGGER_DEFAULT != 0, TOF_NEAR_MM, TOF_GAP_MERGE_MS,
                                             TOF_MIN_SIG_X100};

    // ⚠ 构造/析构都只在头文件声明、在 .cc 定义：Impl 是不完整类型（pimpl）
    TofSensor();
    ~TofSensor();
    TofSensor(const TofSensor&) = delete;
    TofSensor& operator=(const TofSensor&) = delete;

    /// 启动：I2C 总线 → 初始化链（≤2.5 s）→ 轮询任务。失败只降级（任务会按退避自动重试）。
    /// 重复调用幂等。
    bool Start(const TofFallParams& params = TofFallParams{});

    /// 用 XSHUT 硬复位传感器（拉低 10 ms → 释放 → 等 3 ms）。TOF_XSHUT_GPIO < 0 时空操作。
    void HardwareReset();
    /// 校准失败时的诊断：单次测距并打印距离/回波/环境光/SPAD（ST 类型不进头文件，用 void* 传 VL53L0X_DEV）
    void EnvironmentProbe(void* dev);
    bool ready() const { return ready_.load(); }

    /// 运行期改参数（任意线程）：先过校验，失败返回 false 且不改；成功 → 过滤器参数立即生效。
    bool ApplyParams(const TofFallParams& p);
    TofFallParams Params() const;
    TofStatus Status() const;
    /// 手动重启：XSHUT 硬复位 + 重新初始化（同步执行，≤2.5 s）。计数保留。
    bool Restart();
    /// 诊断占用（串口 `tof diag` 用）：暂停任务里的 I2C 并**持住 I/O 锁**（等当前事务结束）。
    /// 成功后调用方可在同一条总线上用 `tof_i2c::AddDevice/RemoveDevice` 直接操作芯片；必须成对调用 DiagEnd()。
    /// @return false = 已有诊断在跑 / 驱动未启动
    bool DiagBegin();
    void DiagEnd();
    /// 消费者（HTTP）取一条消息：**非阻塞**；取不到返回 false。
    /// 不碰 I2C、不取驱动锁 —— HTTP 与传感器通过这条队列解耦（传感器只写，消费者只读）。
    bool DrainMessage(TofMsg* out);
    /// 投递控制命令（HTTP 改参数/清零只投递，不直接调驱动）：非阻塞，队列满返回 false（命令不丢）
    bool PostCommand(const TofCmd& cmd);
    /// 计数与统计清零（不打断进行中的下落）
    void ResetCounter();
    /// 流式模式：每帧打一行日志、触发强制关闭（读帧本来就是逐帧轮询，这里只切日志/触发开关）
    bool SetStream(bool on);

    /// 自检：主动停止测距（`tof simstall`）。期望 ~1.5 s 后判停滞并原地恢复。
    bool StopRangingForTest();

    /// 注入一帧（`tofsim` 自检用）：走**与真实帧同一条 FeedFrame 路径**。@return false = 队列满/未启动
    bool InjectFrame(int mm, bool valid);
    /// 自检开始：暂停真实读帧、过滤器从"畅通"重新起步（计数保留）。必须与 EndInjection() 成对调用
    bool BeginInjection();
    /// 自检结束：恢复真实读帧
    void EndInjection();

    /// 事件转发（Application 注入）。⚠ 在 TOF 任务上下文、持有内部锁时被调 —— 接收方必须 Schedule 到主线程，
    /// 不得回调本类方法。流式模式 / 自检中转发时 `want_trigger` 恒为 false。
    void SetFallCallback(std::function<void(const TofFallEvent&)> cb) { fall_cb_ = std::move(cb); }

private:
    struct Edge {          ///< 注入帧（真实帧不再走队列）
        int64_t t_us;
        uint8_t kind;      ///< 1 = 注入帧
        int mm;
        uint8_t valid;
    };
    struct Impl;           ///< ST API 的 VL53L0X_Dev_t + I2C 设备句柄（定义在 .cc，头文件不暴露 ST 类型）

    static void TaskEntry(void* arg);
    void TaskLoop();                       ///< 单任务主循环（10 ms 节拍）
    bool InitChip(int64_t deadline_us);    ///< XSHUT + 初始化链 + 启动测距 + 首帧验收（持 init_busy_）
    void ServiceRun();                     ///< 就绪态：查数据就绪 → 读帧 / 健康检查
    bool ReadDataReady();                  ///< 读 0x13 判断是否有新帧（顺带做断流重基线判定）
    bool ReadOneFrame(int64_t now_us);     ///< 读结果 + 清中断 + 喂过滤器
    void OnFrameIoFail(const char* what);  ///< 读帧/清中断失败：连败计数/总线复位/触发恢复
    void CheckHealth();                    ///< 停滞判据（1.5 s 无帧）→ 原地恢复
    void RecoverChip(const char* why);     ///< 原地重新初始化（带退避；不拆任务）
    void MaybeRetry();                     ///< 到点了就再试一次恢复
    void RebaselineAfterOutage(int64_t now_us, int64_t outage_us, bool below);   ///< 断流恢复后按开机基线重新起步
    void Publish(const TofMsg& m);                    ///< 生产者：写消息队列（满则丢最旧，计 msg_drops）
    void PublishState();                              ///< 发布就绪/未就绪快照
    void PublishStatus();                             ///< 发布周期状态快照（参数 + 统计）
    void FeedFrame(int64_t t_us, int mm, bool valid);
    void Tick();
    void OnFilterEvent(const TofFallEvent& ev);
    void Teardown();
    bool IoLock() const {
        return io_mutex_ != nullptr && xSemaphoreTakeRecursive(io_mutex_, portMAX_DELAY) == pdTRUE;
    }
    void IoUnlock() const {
        if (io_mutex_ != nullptr) xSemaphoreGiveRecursive(io_mutex_);
    }
    bool Lock() const {
        return mutex_ != nullptr && xSemaphoreTakeRecursive(mutex_, portMAX_DELAY) == pdTRUE;
    }
    void Unlock() const {
        if (mutex_ != nullptr) xSemaphoreGiveRecursive(mutex_);
    }

    static constexpr int kQueueLen = 32;        ///< 注入队列（tofsim 一次性推几十帧）
    static constexpr int kMsgQueueLen = 32;     ///< 消息队列上限：满了丢最旧（drop-oldest）→ 消费者拿到的永远是最新状态
    static constexpr int kCmdQueueLen = 8;      ///< 命令队列上限：满了拒绝（命令不能悄悄丢）
    static constexpr int kTaskStack = 5120;     ///< 含 ST API 初始化链与诊断（旧值 4096 偏紧）
    static constexpr int kTaskPrio = 5;         ///< 高于主循环(4)
    static constexpr int kPollPeriodMs = 20;    ///< 轮询节拍（用户 2026-12-03 定为 20 ms）：与测量预算同量级，别超过它
    static constexpr int64_t kStallUs = 1500 * 1000;          ///< 健康检查：1.5 s 无帧 = 停滞
    static constexpr int64_t kOutageRebaselineUs = 300 * 1000; ///< 断流 >300 ms 后恢复 → 重新基线（不计数）
    static constexpr int kFailStreakBusReset = 3;   ///< 连续读失败 3 次 → 总线复位
    static constexpr int kFailStreakRecover = 8;    ///< 连续读失败 8 次 → 芯片重新初始化
    static constexpr int kInitDeadlineMs = 2500;    ///< 初始化链硬截止（坏总线不长时间挂住）
    static constexpr int kFirstFrameTimeoutMs = 400; ///< 首帧验收：GPIO1/0x13 必须在此时间内就绪
    static constexpr uint32_t kBackoffMs[] = {2000, 5000, 10000, 30000, 60000, 60000, 60000, 60000};
    static constexpr int kBackoffN = static_cast<int>(sizeof(kBackoffMs) / sizeof(kBackoffMs[0]));

    std::unique_ptr<Impl> impl_;
    TofFallFilter filter_{kDefaults};
    bool filter_inited_ = false;   ///< 只首次构造过滤器：恢复时保留计数/统计
    std::function<void(const TofFallEvent&)> fall_cb_;
    QueueHandle_t queue_ = nullptr;      ///< 注入帧队列（tofsim）
    QueueHandle_t msg_q_ = nullptr;      ///< **传感器 → 消费者**消息队列（HTTP 只读它；满则丢最旧）
    QueueHandle_t cmd_q_ = nullptr;      ///< **消费者 → 传感器**命令队列（满则拒绝，不丢命令）
    TaskHandle_t task_ = nullptr;
    SemaphoreHandle_t mutex_ = nullptr;     ///< 状态/过滤器锁（**不长持**：绝不跨 I2C 事务，HTTP 读 Status 不会被初始化卡住）
    SemaphoreHandle_t io_mutex_ = nullptr;  ///< I2C 互斥：任务、控制台重启、诊断共用；递归（InitChip 内部会再进）
    std::atomic<bool> ready_{false};
    std::atomic<bool> degraded_{false};
    std::atomic<int> state_{0};          ///< 0 = 未就绪/恢复中，1 = 测距中
    std::atomic<bool> injecting_{false};
    std::atomic<bool> stream_{false};
    std::atomic<int> int_level_{-1};
    std::atomic<uint32_t> ready_hits_{0};
    std::atomic<uint32_t> frames_{0};
    std::atomic<uint32_t> overflow_{0};
    std::atomic<uint32_t> stalls_{0};
    std::atomic<uint32_t> recoveries_{0};
    std::atomic<uint32_t> outages_{0};
    std::atomic<uint32_t> read_fails_{0};
    std::atomic<int> fail_streak_{0};
    std::atomic<int> recover_streak_{0};          ///< 连续恢复失败次数（成功归零；进 Status.recover_fails）
    std::atomic<int64_t> last_frame_us_{0};       ///< 最近一帧（喂过滤器）的 µs
    std::atomic<int64_t> last_ok_io_us_{0};       ///< 最近一次"读帧/清中断成功"的 µs（健康判据用）
    std::atomic<int64_t> next_retry_us_{0};       ///< 下一次恢复尝试时刻
    std::atomic<bool> init_busy_{false};          ///< 初始化/恢复进行中（Start、Restart、任务恢复互斥）
    std::atomic<bool> force_recover_{false};      ///< 外部请求恢复（tof restart / 自检）
    std::atomic<bool> diag_hold_{false};          ///< 诊断占用中：任务跳过所有 I2C（tof diag）
    std::atomic<uint32_t> msg_drops_{0};          ///< 消息队列满而丢弃的最旧消息数（drop-oldest）
    int64_t last_pub_frame_us_ = 0;               ///< 帧消息节流（~10 Hz）基准
    int64_t last_pub_status_us_ = 0;              ///< 状态消息节流（500 ms）基准
    std::atomic<bool> test_stopped_{false};       ///< 自检主动停止测距（等健康检查触发恢复）
    std::atomic<bool> cal_fallback_{false};
    std::atomic<int> fail_reason_{0};
    std::atomic<int64_t> last_log_us_{0};
    std::atomic<int64_t> last_recover_log_us_{0};
    // 以下只在持锁时读写
    TofFallParams params_{kDefaults};
    int last_mm_ = 0;
    int last_status_ = -1;
    bool last_valid_ = false;
    float last_sig_ = 0, last_amb_ = 0;
    int last_spads_ = 0;
    uint8_t model_id_ = 0, rev_major_ = 0, rev_minor_ = 0;
};

#endif  // _TOF_TOF_SENSOR_H_

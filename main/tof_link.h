// tof_link.h —— 红外测距（TOF）与"消费者"之间的**消息契约**（2026-12-03，用户要求解耦）
//
// 用户要求：「红外测距的一切，和 http 解耦：传感器只管往消息队列写，http 只管消费有的消息」。
//
// 因此这里定义：
//   · TofMsg   —— 传感器 → 任何消费者 的固定大小消息（帧/落体事件/就绪变化/周期状态）；
//   · TofView  —— 消费者侧"最新视图"（由消息累积出来的纯数据）；
//   · TofTelemetry —— **纯逻辑**：Apply(消息) → View()，可上片上单测。
//
// 关键约束（与评审 2026-12-03-tof-http-decouple 对应）：
//   1. 消息是**值语义、定长**，不走动态分配；**队列有长度上限，满了自动丢弃最旧的一条**（drop-oldest），
//      消费者读到的永远是最新状态；丢弃次数进 msg_drops 供排障（命令队列不同：满了直接拒绝，不能悄悄丢命令）；
//   2. 消费者（HTTP）**只读队列 + 本地视图**，绝不调用驱动、绝不碰 I2C、绝不持驱动锁；
//   3. 视图里没有的东西（默认值/取值范围这类常量）由消费者自己从宏/常量算，不从驱动取。
#pragma once

#include <cstdint>

#include "tof_fall_filter.h"

/// 消息种类
enum class TofMsgKind : uint8_t {
    kFrame = 0,    ///< 一帧样本（**节流到 ~10 Hz**：页面 200 ms 轮询，不需要 50 Hz 全量）
    kFallStart,    ///< 落体确认（计数已 +1；pass_index = 新计数）
    kFallEnd,      ///< 下落结束
    kGlitch,       ///< 待确认链断（毛刺）
    kSuppressed,   ///< 冷却期内：只计数不触发
    kState,        ///< 就绪/未就绪变化（ready/degraded/fail_reason/cal_fallback/型号）
    kStatus,       ///< 周期快照（参数 + 统计 + 过滤器状态；每 500 ms 一条，没帧也会来）
};

/// 消息标志位
enum TofMsgFlag : uint8_t {
    kTofFlagReady = 1u << 0,
    kTofFlagValid = 1u << 1,
    kTofFlagBelow = 1u << 2,
    kTofFlagDegraded = 1u << 3,
    kTofFlagCalFallback = 1u << 4,
    kTofFlagWantTrigger = 1u << 5,
    kTofFlagStream = 1u << 6,      ///< 流式日志模式（每帧打一行）
};

/// 传感器 → 消费者 的定长消息（约 120 字节；队列深度 32 → ≈3.8 KB 内部堆）
struct TofMsg {
    uint8_t kind = 0;      ///< TofMsgKind
    uint8_t flags = 0;     ///< TofMsgFlag 组合
    uint8_t state = 0;     ///< TofFallState（kStatus/事件）
    uint8_t reserved = 0;
    int16_t pass_index = 0;
    int16_t frames_in_fall = 0;
    int16_t min_mm = 0;
    int16_t first_mm = 0;
    int16_t model_id = 0;
    int16_t rev_major = 0;
    int16_t rev_minor = 0;
    int32_t last_spads = 0;       ///< ST 的 EffectiveSpadRtnCount 是 uint16 **8.8 格式**（如 50180 = 196 个 SPAD），不能塞 int16
    int32_t mm = 0;
    int32_t sig_x100 = 0;
    int32_t amb_x100 = 0;
    int32_t range_status = -1;
    int32_t count = 0;
    int32_t passes_ended = 0;
    int32_t glitches = 0;
    int32_t suppressed = 0;
    int32_t frames_total = 0;
    int32_t confirm_seen = 0;
    int32_t fail_reason = 0;
    int64_t t_us = 0;             ///< 采样/事件时刻（µs）
    int64_t last_start_us = -1;   ///< kStatus：上次已结束下落的首帧时刻
    int64_t last_duration_us = 0; ///< kStatus：上次下落时长
    int32_t i2c_errors = 0;
    int32_t i2c_retries = 0;
    int32_t queue_overflow = 0;
    int32_t stalls = 0;
    int32_t recover_fails = 0;
    int32_t recoveries = 0;
    int32_t ready_hits = 0;
    int32_t msg_drops = 0;        ///< 因队列满被丢弃的最旧消息数（drop-oldest）
    TofFallParams params{};       ///< kStatus / kState：当前生效参数
};

/// 消费者 → 传感器 的控制命令（HTTP/串口只投递，不直接调驱动）
enum class TofCmdKind : uint8_t {
    kApplyParams = 0,   ///< 改参数（已通过 TofParamsCheck 校验）
    kResetCount,        ///< 计数清零
    kSetStream,         ///< 流式日志开关
    kStopRangeTest,     ///< 自检：主动停止测距
    kRestart,           ///< 立即重启传感器（XSHUT + 原地重初始化；页面「重启传感器」按钮投递）
};

struct TofCmd {
    uint8_t kind = 0;               ///< TofCmdKind
    uint8_t on = 0;                 ///< kSetStream 用
    uint8_t reserved[2] = {};
    TofFallParams params{};         ///< kApplyParams 用
};

/// 消费者侧"最新视图"（全部来自消息，纯数据）
struct TofView {
    bool ready = false;
    bool stream = false;
    bool degraded = false;
    bool cal_fallback = false;
    int model_id = 0, rev_major = 0, rev_minor = 0;
    TofFallParams params{};
    int last_mm = 0;            ///< 对外口径：无效帧 = 0（用户要求"没探测到就为零"）
    int last_status = -1;
    int last_sig_x100 = 0;
    int last_amb_x100 = 0;
    int last_spads = 0;
    bool last_valid = false;
    bool last_below = false;
    int64_t last_frame_us = 0;  ///< 0 = 还没有帧
    TofFallState state = TofFallState::kIdle;
    int64_t count = 0;
    int64_t passes_ended = 0;
    int64_t glitches = 0;
    int64_t suppressed = 0;
    int64_t frames_total = 0;
    int64_t confirm_seen = 0;
    int64_t last_start_us = -1;
    int64_t last_end_us = -1;
    int64_t last_duration_us = 0;
    int last_first_mm = 0, last_min_mm = 0, last_frames = 0;
    int64_t i2c_errors = 0;
    int64_t i2c_retries = 0;
    int64_t queue_overflow = 0;
    int64_t stalls = 0;
    int64_t recover_fails = 0;
    int64_t recoveries = 0;
    int64_t ready_hits = 0;
    int64_t msg_drops = 0;
    int fail_reason = 0;
};

/// 消息 → 视图（**纯逻辑**：不含锁、不含时间源、不含 I/O）
class TofTelemetry {
public:
    /// 应用一条消息。不认识的 kind 直接忽略（便于将来加消息类型）
    void Apply(const TofMsg& m);

    /// 最新视图（值拷贝；调用方保证不并发写）
    const TofView& View() const { return v_; }

    /// 距最近一帧的毫秒数：<0 = 还没有帧
    static int64_t FrameAgeMs(const TofView& v, int64_t now_us);

private:
    TofView v_{};
};

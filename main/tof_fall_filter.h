#ifndef _TOF_FALL_FILTER_H_
#define _TOF_FALL_FILTER_H_

#include <cstdint>
#include <functional>

/// VL53L0X 落体检测「逐帧样本 → 一次下落」**纯逻辑**（不碰硬件，可上单测宿主）
///
/// 输入是阈值中断/流式采样读到的一帧：距离 mm + 是否有效（RangeStatus==0）；
//  输出是一次下落事件：计数 + 是否触发抽奖（`want_trigger`）。
///
/// 与 IrPassCounter 的区别：那边吃的是**电平沿**（遮挡=一个瞬时事实），这边吃的是**帧**
//  （传感器 20 ms 一帧，一帧 below 只说明"这一帧看到物体"，要连续几帧才算数），
/// 所以不能复用它的 min_block/gap_merge 语义。
///
/// 规则（只有这几条；2026-12-02 晚用户确认空隙合并语义）：
///   1. **计数时机** = 连续 `confirm_frames` 帧（有效 && 在窗口 [near, threshold] 内）成立的瞬间（前沿计数）。
///   2. 待确认链里出现**无效帧或窗外帧** → 链断，记一次 `kGlitch`。（这是**噪声门限**，链断前没有计数）
///   3. **空隙合并**：一次下落在「距最后一个窗内帧 ≥ `gap_merge_ms`（出厂 1000）」时结束；期间出现的无效帧、
///      窗外帧都只是"这一帧没看到"，不立即结束。tick 晚到时若窗内帧距上一帧已 ≥ gap → 先在边界处结束上一次，
///      再把这一帧当新物体。结束后第一个被确认的窗内帧 = 新的一次下落。
///   4. `kFallStart` 距上一次 < `cooldown_ms` → 仍计数，但 `want_trigger=false` 并记 `kSuppressedCooldown`。
///   5. 开机守卫 kTofBootGuardUs 内的 `kFallStart`：计数，`want_trigger=false`。
///   6. 开机时已在区内（SyncInitial(below=true)）→ 序号 0 的下落，**不计数**。
///   7. 时间单调保护：倒退的 now 按上一时刻处理。
///
/// 时间单位一律微秒（设备上直接用 `esp_timer_get_time()`）。
enum class TofFallState {
    kIdle = 0,     ///< 畅通，等待落体
    kConfirming,   ///< 已见窗内帧，尚未凑够 confirm_frames
    kInFall,       ///< 已确认为一次下落，持续收到窗内帧
};

struct TofFallParams {
    int threshold_mm = 250;    ///< **窗口外边界（远）**：mm ≤ 此值且在区内算"看到落体"（2026-12-02 起为软件窗口，不再受 255 mm 限制）
    int confirm_frames = 2;    ///< [1, 10]：连续多少帧在区内才计数
    int cooldown_ms = 2000;    ///< [0, 10000]：两次 kFallStart 的最小间隔（期间仍计数但不触发）
    bool trigger = false;      ///< kFallStart 是否携带"触发抽奖"（出厂关）
    int near_mm = 0;           ///< **窗口内边界（近）**：mm ≥ 此值才算在区内（0 = 不设下限）。落在 [near, threshold] 才算命中
    int gap_merge_ms = 1000;   ///< [100, 10000]：**空隙合并窗口**：距最后一个窗内帧 ≥ 此值才算物体离开（出厂 1000）
    int min_sig_x100 = 100;    ///< [0, 2000]：**回波门限**（单位 0.01 Mcps）：帧回波 < 此值 = "没看到"（出厂 100 = 1.00 Mcps；0 = 关闭）
};

// ---- 范围常量（接口/页面/单测共用）----
constexpr int kTofThresholdMinMm = 50;
constexpr int kTofThresholdMaxMm = 2000;   ///< 软件窗口（不再靠硬件阈值），上限取量程
constexpr int kTofNearMinMm = 0;
constexpr int kTofNearMaxMm = 2000;
constexpr int kTofConfirmMin = 1;
constexpr int kTofConfirmMax = 10;
constexpr int kTofCooldownMinMs = 0;
constexpr int kTofCooldownMaxMs = 10000;
constexpr int kTofGapMergeMinMs = 100;
constexpr int kTofGapMergeMaxMs = 10000;
constexpr int kTofMinSigMinX100 = 0;       ///< 0 = 关闭门限（只看状态/量程）
constexpr int kTofMinSigMaxX100 = 2000;    ///< 20.00 Mcps
/// 有效量程窗口：VL53L0X 在**无目标/超量程**时返回 0 mm（状态位仍是 0）或 8190/8191，必须按量程过滤
constexpr int kTofRangeMinValidMm = 20;
constexpr int kTofRangeMaxValidMm = 8000;
/// 开机守卫：期间 kFallStart 不带触发位（避免上电/初始化噪声触发抽奖）
constexpr int64_t kTofBootGuardUs = 3000000;

enum class TofParamIssue {
    kOk = 0,
    kThresholdRange,   ///< threshold_mm 不在 [kTofThresholdMinMm, kTofThresholdMaxMm]
    kConfirmRange,     ///< confirm_frames 不在 [kTofConfirmMin, kTofConfirmMax]
    kCooldownRange,    ///< cooldown_ms 不在 [kTofCooldownMinMs, kTofCooldownMaxMs]
    kNearRange,        ///< near_mm 不在 [kTofNearMinMm, kTofNearMaxMm] 或 near >= threshold
    kGapRange,         ///< gap_merge_ms 不在 [kTofGapMergeMinMs, kTofGapMergeMaxMs]
    kSigRange,         ///< min_sig_x100 不在 [kTofMinSigMinX100, kTofMinSigMaxX100]
};
/// 按顺序返回**首个**问题
TofParamIssue TofParamsCheck(const TofFallParams& p);
/// 问题的中文说明（接口/页面共用，不回空串）
const char* TofParamIssueText(TofParamIssue issue);
/// 状态的中文说明（串口 `tof` 与 `GET /api/tof` 共用口径，不回空串）
const char* TofFallStateName(TofFallState state);

/// 一帧是否「可信 = 看到了物体」（**纯逻辑**，驱动 ReadFrame 与开机基线共用）：
///   芯片状态 0 **且** 距离在量程窗口 **且** 回波 ≥ 门限（门限 0 = 关闭）。
/// 为什么需要回波门限（2026-12-03 真机）：芯片的「有效」只表示回波 ≥ 0.1 Mcps，模块内部串扰
/// （0.10~0.29 Mcps）会被标成有效并配一个随机距离（20~160 mm），偶尔落进窗口就误计一次；
/// 而真实目标在 5~10 cm 回波 ≥ 12 Mcps，1.00 Mcps 的门限把两者分得很开。
/// @param range_status  RangeStatus（0 有效）
/// @param mm            RangeMilliMeter 原始值
/// @param sig_x100      SignalRateRtn（单位 0.01 Mcps）
/// @param min_sig_x100  回波门限（单位 0.01 Mcps；0 = 关闭）
bool TofFrameTrusted(int range_status, int mm, int sig_x100, int min_sig_x100);

struct TofFallEvent {
    enum class Kind {
        kNone = 0,
        kFallStart,          ///< 落体确认（已计数）
        kGlitch,             ///< 待确认链断（无效帧 / above 帧 / 静默过期），已忽略
        kFallEnd,            ///< 下落结束（静默超时或流式 above 帧）
        kSuppressedCooldown, ///< 紧跟在同一次 kFallStart 之后：冷却期内，触发被抑制
    };
    Kind kind = Kind::kNone;
    int64_t now_us = 0;             ///< 事件判定时刻
    int64_t pass_index = 0;         ///< 落体序号（从 1 起；开机前已在区内的为 0）
    int64_t duration_us = 0;        ///< kFallStart：首帧→确认帧；kFallEnd：首帧→末帧
    int first_mm = 0;               ///< 首个 below 帧的距离
    int min_mm = 0;                 ///< 本次下落中的最小距离
    int frames = 0;                 ///< 累计 below 帧数
    bool want_trigger = false;      ///< 是否应触发抽奖（trigger 开 && 过守卫 && 不在冷却）
};

struct TofFallSnapshot {
    int64_t count = 0;                  ///< 计数器（不含序号 0）
    TofFallState state = TofFallState::kIdle;
    int64_t in_fall_frames = 0;         ///< 本次下落累计 below 帧
    int confirm_seen = 0;               ///< 待确认链已累计帧数
    int last_mm = 0;                   ///< 最近一帧距离（无效帧也记录原始值）
    bool last_valid = false;           ///< 最近一帧是否有效
    bool last_below = false;           ///< 最近一帧是否 below（有效 && < 阈值）
    int64_t passes_ended = 0;          ///< 已结束的下落次数（不含序号 0）
    int64_t last_start_us = -1;        ///< 上次已结束下落：首帧时刻（-1 = 尚无）
    int64_t last_end_us = -1;          ///< 上次已结束下落：末帧时刻
    int64_t last_duration_us = 0;
    int last_first_mm = 0;
    int last_min_mm = 0;
    int last_frames = 0;
    int64_t glitches = 0;              ///< 被忽略的待确认链断次数
    int64_t suppressed = 0;            ///< 冷却期内的 kFallStart 次数
    int64_t frames_total = 0;          ///< 上电以来收到的帧总数（含 above/无效）
    int64_t boot_guard_until_us = -1;  ///< 开机守卫截止时刻
};

class TofFallFilter {
public:
    explicit TofFallFilter(const TofFallParams& params);

    /// 开机基线。below=true：此刻已有物体在区内 → 记为序号 0 的下落（不计数），结束即回 Idle。
    void SyncInitial(int64_t now_us, bool below);

    /// 一帧样本。任意时刻可调；无效帧在 kIdle/kConfirming 里视为"链断"，在 kInFall 里忽略。
    void OnFrame(int64_t now_us, int mm, bool valid);

    /// 到期检查（由驱动在 `NextDeadlineUs()` 时刻调用）；早到 = 空操作
    void OnTick(int64_t now_us);

    /// 下一个需要 OnTick 的时刻；-1 = 无
    int64_t NextDeadlineUs() const { return deadline_us_; }

    /// 运行期改参数：先过 `TofParamsCheck`，失败返回 false 且**不改**；成功立即生效
    bool SetParams(const TofFallParams& p);

    /// 清零计数与统计；**不打断**进行中的下落（状态与到期时刻不变）
    void Reset();

    TofFallSnapshot Snapshot() const;

    /// 事件回调（按发生顺序逐个调用；未设置则丢弃事件）
    void SetEventCallback(std::function<void(const TofFallEvent&)> cb) { cb_ = std::move(cb); }

    const TofFallParams& params() const { return params_; }
    int64_t gap_merge_us() const { return static_cast<int64_t>(params_.gap_merge_ms) * 1000; }

private:
    int64_t ClampNow(int64_t now_us);
    int64_t GapUs() const { return gap_merge_us(); }
    bool IsBelow(int mm, bool valid) const {
        return valid && mm >= params_.near_mm && mm <= params_.threshold_mm;
    }
    TofFallEvent MakeEvent(TofFallEvent::Kind k, int64_t now_us) const;
    void Emit(const TofFallEvent& e) { if (cb_) cb_(e); }
    void StartChain(int64_t now_us, int mm);      ///< Idle / 刚在 gap 边界结束：开一条新的待确认链
    void ConfirmFall(int64_t now_us);          ///< 凑够 confirm_frames → kFallStart（+ 冷却期则再发 kSuppressedCooldown）
    void EndFall(int64_t now_us);              ///< 结束本次下落 → kFallEnd
    void BreakConfirming(int64_t now_us);      ///< 待确认链断 → kGlitch

    TofFallParams params_;

    TofFallState state_ = TofFallState::kIdle;
    int64_t last_now_us_ = 0;
    int64_t deadline_us_ = -1;
    int64_t boot_guard_until_us_ = -1;

    // 进行中的下落 / 待确认链
    int64_t pass_index_ = 0;        ///< 0 = 开机前已在区内（不计数）
    int64_t fall_start_us_ = 0;     ///< 首个 below 帧
    int64_t last_frame_us_ = 0;     ///< 末次 below 帧
    int64_t in_fall_frames_ = 0;
    int confirm_seen_ = 0;
    int first_mm_ = 0;
    int min_mm_ = 0;
    int64_t prev_start_us_ = -1;    ///< 上一次 kFallStart 时刻（冷却基准）

    // 统计
    int64_t count_ = 0;
    int64_t passes_ended_ = 0;
    int64_t glitches_ = 0;
    int64_t suppressed_ = 0;
    int64_t frames_total_ = 0;
    int last_mm_ = 0;
    bool last_valid_ = false;
    bool last_below_ = false;
    int64_t last_start_us_ = -1;
    int64_t last_end_us_ = -1;
    TofFallEvent last_;             ///< 上次已结束下落的明细

    std::function<void(const TofFallEvent&)> cb_;
};

#endif  // _TOF_FALL_FILTER_H_

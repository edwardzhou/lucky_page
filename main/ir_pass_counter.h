#ifndef _IR_PASS_COUNTER_H_
#define _IR_PASS_COUNTER_H_

#include <cstdint>
#include <functional>

/// 红外避障模块「物体经过计数」**纯逻辑状态机**（不碰硬件，可上单测宿主）
///
/// 需求（用户 2026-11-28）：模块固定位置检测快速经过的物体（自由落体）；每经过一个物体计数 +1；
/// 物体上的空隙/比较器抖动不能导致重复计数；快慢物体都要跟得住；不同物体间隔 ≥ 2 秒。
///
/// 核心规则（只有这一条）：
///   **光束畅通持续不足 `gap_merge` 又被遮挡 → 同一物体（空隙）；畅通持续 ≥ `gap_merge` → 本次经过结束。**
///   另加 **最短有效遮挡 `min_block`**：短于它的脉冲视为电子毛刺，不计。
///
/// 计数时机 = 首个真遮挡被确认的瞬间（前沿计数，延迟最低）。确认有两条等价路径：
///   ① 清除沿到来时实测时长 ≥ min_block；② 仍遮挡且到期 tick 触发 —— tick 晚到不会漏判。
/// 「结束」同样不依赖 tick：Clearing 中来的遮挡沿若发现窗口已过 → 先结束、再当作新物体。
///
/// 时间单位一律微秒（设备上直接用 `esp_timer_get_time()`）。
enum class IrPassState {
    kIdle = 0,     ///< 畅通，等待物体
    kPending,      ///< 刚出现遮挡，尚未确认是"真遮挡"还是毛刺
    kBlocked,      ///< 已确认为一次经过，光束被遮挡（持续遮挡不限时）
    kClearing,     ///< 光束刚恢复，判断是空隙还是结束
};

struct IrPassParams {
    int64_t min_block_us = 1000;        ///< 最短有效遮挡（µs）；非法（<0）按 0 兜底
    int64_t gap_merge_us = 1000000;     ///< 空隙合并窗口（µs）；非法（<1）按 1 兜底
    int64_t cooldown_us = 2000000;      ///< 计数冷却（µs，specs/2026-12-04-ir-cooldown.md）；非法（<0）按 0 兜底，0 = 关闭
};

// ---- 参数可配置（设计 specs/2026-11-28-ir-params-ui.md §1）：范围与关系校验（纯函数）----
constexpr int64_t kIrMinBlockMinUs = 0;         // 0 = 不滤毛刺
constexpr int64_t kIrMinBlockMaxUs = 100000;    // 100 ms
constexpr int64_t kIrGapMergeMinUs = 100000;    // 100 ms
constexpr int64_t kIrGapMergeMaxUs = 10000000;  // 10 s
// ⚠ 用户约束"不同物体间隔 ≥ 2 s"不再用断言锁死（要可配置），改为页面在 gap ≥ 2 s 时提示；后端放行到 10 s。

enum class IrParamIssue {
    kOk = 0,
    kMinBlockRange,   ///< min_block_us 不在 [kIrMinBlockMinUs, kIrMinBlockMaxUs]
    kGapRange,        ///< gap_merge_us 不在 [kIrGapMergeMinUs, kIrGapMergeMaxUs]
    kMinNotLess,      ///< min_block_us ≥ gap_merge_us（否则"确认"永远晚于"结束"）
};
/// 按顺序返回**首个**问题（范围先于关系）
IrParamIssue IrParamsCheck(int64_t min_block_us, int64_t gap_merge_us);
/// 问题的中文说明（接口/页面共用，不回空串）
const char* IrParamIssueText(IrParamIssue issue);

// ---- 全部检测参数（7 项：6 项见 specs/2026-12-03-ir-all-params.md，冷却见 specs/2026-12-04-ir-cooldown.md）：网页「检测参数」/ PUT /api/ir / 驱动共用 ----
struct IrDetectParams {
    int64_t min_block_us = 1000;        ///< 最短有效遮挡（短于此 = 毛刺）
    int64_t gap_merge_us = 1000000;     ///< 空隙合并窗口
    int64_t clear_confirm_us = 3000;    ///< 抖动轮询：从首个高样本起连续 ≥ 此值才确认畅通
    int64_t quiet_exit_us = 20000;      ///< 抖动轮询：连续畅通 ≥ 此值退出轮询、回到中断模式
    int64_t chatter_edges = 150;        ///< 10 ms 窗口内边沿 ≥ 此值 → 判线路在抖、切轮询（150 = 15 kHz）
    int64_t noisy_poll_us = 5000000;    ///< 轮询中无一次确认畅通 ≥ 此值 → 判输入异常（noisy）
    int64_t cooldown_us = 2000000;      ///< 计数冷却（第 7 项）：冷却内的新经过不计数（放最后：不破坏既有聚合初始化顺序）
};
constexpr int64_t kIrClearConfirmMinUs = 1000, kIrClearConfirmMaxUs = 50000;
constexpr int64_t kIrQuietExitMinUs = 5000, kIrQuietExitMaxUs = 1000000;
constexpr int64_t kIrChatterEdgesMin = 20, kIrChatterEdgesMax = 2000;
constexpr int64_t kIrNoisyPollMinUs = 1000000, kIrNoisyPollMaxUs = 60000000;
constexpr int64_t kIrCooldownMinUs = 0, kIrCooldownMaxUs = 60000000;   // 0 = 关闭冷却

enum class IrAllParamIssue {
    kOk = 0,
    kMinBlockRange,     ///< 同 IrParamIssue
    kGapRange,
    kClearConfirmRange, ///< clear_confirm_us 不在 [1 ms, 50 ms]
    kQuietExitRange,    ///< quiet_exit_us 不在 [5 ms, 1 s]
    kChatterEdgesRange, ///< chatter_edges 不在 [20, 2000]
    kNoisyPollRange,    ///< noisy_poll_us 不在 [1 s, 60 s]
    kCooldownRange,     ///< cooldown_us 不在 [0, 60 s]
    kMinNotLess,        ///< min_block_us ≥ gap_merge_us
    kClearNotLessGap,   ///< clear_confirm_us ≥ gap_merge_us（否则每个空隙都会结束经过）
    kQuietNotLessClear, ///< quiet_exit_us < clear_confirm_us（否则永远到不了 quiet）
};
/// 7 项参数整体校验：范围先于关系，字段按结构体顺序，返回**首个**问题
IrAllParamIssue IrAllParamsCheck(const IrDetectParams& p);
/// 问题的中文说明（不回空串）
const char* IrAllParamIssueText(IrAllParamIssue issue);

/// 状态的中文说明（串口 `ir` 与 `GET /api/ir` 共用口径，不回空串）
const char* IrStateName(IrPassState state);

struct IrPassEvent {
    enum class Kind {
        kNone = 0,
        kPassStart,   ///< 物体确认（已计数）
        kReblock,     ///< 窗口内再次遮挡 → 判为同一物体的空隙
        kGlitch,      ///< 短于 min_block 的脉冲，已忽略
        kSuppressed,  ///< 冷却期内的新经过：不计数（序号 0），冷却基准已续期（specs/2026-12-04-ir-cooldown.md）
        kPassEnd,     ///< 畅通满窗口，本次经过结束
    };
    Kind kind = Kind::kNone;
    int64_t now_us = 0;             ///< 事件判定时刻
    int64_t pass_index = 0;         ///< 物体序号（计数物体从 1 起；开机前已遮挡的"经过"为 0）
    int64_t duration_us = 0;        ///< kPassEnd：首次遮挡 → 末次遮挡结束
    int64_t blocked_total_us = 0;   ///< kPassEnd：累计遮挡时长
    int64_t gap_us = 0;             ///< kReblock：刚被合并的空隙时长
    int64_t max_gap_us = 0;         ///< 本次经过中最大的空隙
    int gaps = 0;                   ///< 空隙序号 / 总数
};

struct IrPassSnapshot {
    int64_t count = 0;                  ///< 计数器
    IrPassState state = IrPassState::kIdle;
    bool level_blocked = false;         ///< 最近一次见到的电平是否为"遮挡"
    int64_t passes_ended = 0;           ///< 已结束的经过次数（不含开机前已遮挡的那次）
    int64_t last_start_us = -1;         ///< 上次经过：首次遮挡时刻（-1 = 尚无）
    int64_t last_end_us = -1;           ///< 上次经过：末次遮挡结束时刻
    int64_t last_duration_us = 0;
    int64_t last_blocked_us = 0;
    int64_t last_max_gap_us = 0;
    int last_gaps = 0;
    int64_t longest_pass_us = 0;        ///< 最长 / 最短经过（调参用）
    int64_t shortest_pass_us = 0;
    int64_t glitches = 0;               ///< 被忽略的毛刺数
    int64_t suppressed = 0;             ///< 冷却期内被抑制（不计数）的新经过数
};

class IrPassCounter {
public:
    explicit IrPassCounter(const IrPassParams& params);

    /// 开机基线：若此刻光束已被挡住，记为一次**不计数**的经过（序号 0），恢复畅通即结束
    void SyncInitial(int64_t now_us, bool blocked);

    /// 电平事件。同电平的重复事件在四个状态里都是空操作（驱动层可随时"重读当前电平"自愈）。
    void OnEdge(int64_t now_us, bool blocked);

    /// 到期检查（由驱动在 `NextDeadlineUs()` 时刻调用）；早到 = 空操作
    void OnTick(int64_t now_us);

    /// 下一个需要 OnTick 的时刻；-1 = 无
    int64_t NextDeadlineUs() const;

    /// 事件回调（按发生顺序逐个调用；未设置则丢弃事件）
    void SetEventCallback(std::function<void(const IrPassEvent&)> cb) { cb_ = std::move(cb); }

    IrPassSnapshot Snapshot() const;

    /// 清零计数与统计；**不打断**进行中的经过（状态与到期时刻不变）
    void Reset();

    /// 运行期改参数：先过 `IrParamsCheck`，失败返回 false 且**不改**；成功立即生效
    /// （进行中的经过，其"结束"到期时刻按新窗口重算）。任意时刻可调。
    bool SetParams(int64_t min_block_us, int64_t gap_merge_us);

    /// 运行期改冷却：范围 [0, 60 s]，失败返回 false 且**不改**；成功立即生效，冷却基准不变
    bool SetCooldownUs(int64_t cooldown_us);

    int64_t min_block_us() const { return min_block_us_; }
    int64_t gap_merge_us() const { return gap_merge_us_; }
    int64_t cooldown_us() const { return cooldown_us_; }

private:
    int64_t ClampNow(int64_t now_us);                       ///< 时间单调保护
    void BeginPending(int64_t now_us, bool from_pass);
    IrPassEvent ConfirmPending(int64_t now_us, bool still_blocked);
    IrPassEvent EndPass(int64_t now_us);
    void Emit(const IrPassEvent& ev) { if (cb_) cb_(ev); }

    int64_t min_block_us_;   ///< 可运行期修改（SetParams）
    int64_t gap_merge_us_;
    int64_t cooldown_us_;  ///< 可运行期修改（SetCooldownUs）
    int64_t cool_base_us_ = -1;   ///< 最近一次被确认的新经过（计数或抑制）的首次遮挡时刻；-1 = 无基准

    IrPassState state_ = IrPassState::kIdle;
    bool level_blocked_ = false;
    int64_t last_now_ = 0;

    // 进行中的经过
    int64_t pass_index_ = 0;        ///< 0 = 开机前已遮挡（不计数）
    int64_t pass_start_us_ = 0;     ///< 首次遮挡
    int64_t block_start_us_ = 0;    ///< 当前这段遮挡的开始
    int64_t last_block_end_us_ = 0; ///< 末段遮挡结束
    int64_t blocked_total_us_ = 0;
    int64_t gaps_ = 0;
    int64_t max_gap_us_ = 0;

    // 待确认 / 清除窗口
    int64_t pend_start_us_ = 0;
    bool pend_from_pass_ = false;
    int64_t clear_since_us_ = -1;

    // 统计
    int64_t count_ = 0;
    int64_t passes_ended_ = 0;
    int64_t glitches_ = 0;
    int64_t suppressed_ = 0;
    int64_t longest_pass_us_ = 0;
    int64_t shortest_pass_us_ = 0;
    IrPassSnapshot last_;           ///< 上次已结束经过的明细

    std::function<void(const IrPassEvent&)> cb_;
};

#endif  // _IR_PASS_COUNTER_H_

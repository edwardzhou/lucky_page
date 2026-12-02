// TofFallFilter 单测：VL53L0X 落体检测「逐帧样本 → 一次下落」纯逻辑
//
// 输入是阈值中断读到的单帧（mm / 是否有效），输出是一次下落事件（计数 + 是否触发抽奖）。
// 这些时序边界（连续确认帧数、静默超时、冷却、开机守卫、无效帧）在真机上很难精确复现，
// 所以把逻辑抽成纯类，用构造的帧序列逐条锁定。期望值按设计 specs/2026-12-02-vl53l0x-tof.md §8 手推。
// 帧周期按 High-speed 20 ms 构造；helper 默认合并窗口 100 ms（合法下限）。
#include <string>
#include <vector>

#include "lucky_test.h"
#include "tof_fall_filter.h"

namespace {
constexpr int64_t kUs = 1;
constexpr int64_t kMs = 1000 * kUs;
constexpr int64_t kSec = 1000 * kMs;
constexpr int64_t kGapUs = 100 * kMs;        // helper 默认 gap：既有用例的到期时刻 = 末帧 + kGapUs

using Kind = TofFallEvent::Kind;
using State = TofFallState;

/// 记录过滤器按序发出的事件
class Recorder {
public:
    explicit Recorder(TofFallFilter& f) {
        f.SetEventCallback([this](const TofFallEvent& e) { events_.push_back(e); });
    }
    size_t Count(Kind k) const {
        size_t n = 0;
        for (const auto& e : events_) n += (e.kind == k) ? 1 : 0;
        return n;
    }
    const TofFallEvent& At(size_t i) const { return events_[i]; }
    size_t size() const { return events_.size(); }

private:
    std::vector<TofFallEvent> events_;
};

/// 默认参数：窗口 [0,250]（不设近边界）/ 连续 2 帧 / 冷却 2 s / 触发开 / 合并窗口 60 ms
/// （100 ms = 合法下限，让既有用例时序最接近旧值；用户规则是出厂 1000 ms，见下方 GapMerge* 用例）
/// ⚠ 不能用 60：低于下限会被 TofFallFilter 构造函数按"非法回落出厂"整组换成默认，时序全错（真机踩到）
TofFallParams P(int thr = 250, int confirm = 2, int cool_ms = 2000, bool trig = true, int gap_ms = 100) {
    TofFallParams p;
    p.threshold_mm = thr;
    p.confirm_frames = confirm;
    p.cooldown_ms = cool_ms;
    p.trigger = trig;
    p.gap_merge_ms = gap_ms;
    return p;
}

/// 带近边界的窗口参数：[near, far]
TofFallParams W(int near, int far, int confirm = 2, int cool_ms = 2000, bool trig = true, int gap_ms = 100) {
    TofFallParams p;
    p.near_mm = near;
    p.threshold_mm = far;
    p.confirm_frames = confirm;
    p.cooldown_ms = cool_ms;
    p.trigger = trig;
    p.gap_merge_ms = gap_ms;
    return p;
}

int St(const TofFallFilter& f) { return static_cast<int>(f.Snapshot().state); }
}  // namespace

// ---- 1. 单帧 below 后 above → 毛刺，不计数 ----
TEST(TofFallFilter, SingleBelowFrameIsGlitch) {
    TofFallFilter f(P());
    Recorder r(f);
    f.SyncInitial(0, false);
    EXPECT_EQ(static_cast<int>(State::kIdle), St(f));
    EXPECT_EQ(-1, f.NextDeadlineUs());

    f.OnFrame(100 * kMs, 120, true);                  // 第 1 帧 below：待确认
    EXPECT_EQ(static_cast<int>(State::kConfirming), St(f));
    EXPECT_EQ(1, f.Snapshot().confirm_seen);
    EXPECT_EQ(100 * kMs + kGapUs, f.NextDeadlineUs());
    EXPECT_EQ(0, f.Snapshot().count);
    EXPECT_EQ(0, (int)r.size());

    f.OnFrame(120 * kMs, 400, true);                  // 第 2 帧 above：确认链断
    EXPECT_EQ(static_cast<int>(State::kIdle), St(f));
    EXPECT_EQ(-1, f.NextDeadlineUs());
    EXPECT_EQ(1, f.Snapshot().glitches);
    EXPECT_EQ(0, f.Snapshot().count);
    EXPECT_EQ(1, (int)r.size());
    EXPECT_EQ(static_cast<int>(Kind::kGlitch), static_cast<int>(r.At(0).kind));
}

// ---- 2. 连续 confirm_frames 帧 → 计一次，事件明细正确 ----
TEST(TofFallFilter, ConsecutiveBelowFramesCountOnce) {
    TofFallFilter f(P());
    Recorder r(f);
    f.SyncInitial(0, false);

    f.OnFrame(5000 * kMs, 120, true);
    f.OnFrame(5020 * kMs, 110, true);                 // 第 2 帧：达到 confirm_frames=2
    EXPECT_EQ(1, f.Snapshot().count);
    EXPECT_EQ(static_cast<int>(State::kInFall), St(f));
    EXPECT_EQ(2, f.Snapshot().in_fall_frames);
    EXPECT_EQ(5020 * kMs + kGapUs, f.NextDeadlineUs());

    EXPECT_EQ(1, (int)r.size());
    const auto& e = r.At(0);
    EXPECT_EQ(static_cast<int>(Kind::kFallStart), static_cast<int>(e.kind));
    EXPECT_EQ(1, e.pass_index);
    EXPECT_EQ(120, e.first_mm);
    EXPECT_EQ(110, e.min_mm);
    EXPECT_EQ(2, e.frames);
    EXPECT_EQ(20 * kMs, e.duration_us);
    EXPECT_TRUE(e.want_trigger);                      // 已过开机守卫、无前次下落、trigger=true
}

// ---- 2b. confirm_frames=1：首帧 below 立即计数（现场推荐值；真实落体常只有 1 帧在窗口内）
//      旧实现只在 kConfirming 分支检查帧数 → confirm=1 实际要 2 帧，单帧落体永远数不到（真机踩到）
TEST(TofFallFilter, ConfirmFramesOneCountsOnFirstFrame) {
    TofFallFilter f(W(200, 500, 1, 2000, true));
    Recorder r(f);
    f.SyncInitial(0, false);

    f.OnFrame(5000 * kMs, 300, true);                 // 窗口内首帧
    EXPECT_EQ(1, f.Snapshot().count);
    EXPECT_EQ(static_cast<int>(State::kInFall), St(f));
    EXPECT_EQ(1, f.Snapshot().in_fall_frames);
    EXPECT_EQ(1, (int)r.size());
    EXPECT_EQ(static_cast<int>(Kind::kFallStart), static_cast<int>(r.At(0).kind));
    EXPECT_EQ(300, r.At(0).first_mm);

    f.OnTick(5000 * kMs + kGapUs);             // 单帧后静默满 → 结束
    EXPECT_EQ(1, f.Snapshot().count);
    EXPECT_EQ(1, f.Snapshot().passes_ended);
}

// ---- 3. 持续 6 帧 below 只计 1 次；静默满 60 ms → 结束，duration = 末帧 − 首帧 ----
TEST(TofFallFilter, SustainedBelowCountsOnceAndEndsOnSilence) {
    TofFallFilter f(P());
    Recorder r(f);
    f.SyncInitial(0, false);
    const int mm[] = {200, 180, 150, 140, 130, 120};
    for (int i = 0; i < 6; ++i) f.OnFrame((5000 + 20 * i) * kMs, mm[i], true);
    EXPECT_EQ(1, f.Snapshot().count);
    EXPECT_EQ(6, f.Snapshot().in_fall_frames);
    EXPECT_EQ(1, (int)r.size());

    f.OnTick(5100 * kMs + kGapUs - 1);         // 早到 1 µs：不动
    EXPECT_EQ(static_cast<int>(State::kInFall), St(f));
    EXPECT_EQ(1, (int)r.size());
    f.OnTick(5100 * kMs + kGapUs);             // 静默满 → 结束
    EXPECT_EQ(static_cast<int>(State::kIdle), St(f));
    EXPECT_EQ(-1, f.NextDeadlineUs());
    EXPECT_EQ(1, f.Snapshot().count);
    EXPECT_EQ(1, f.Snapshot().passes_ended);
    EXPECT_EQ(100 * kMs, f.Snapshot().last_duration_us);
    EXPECT_EQ(120, f.Snapshot().last_min_mm);
    EXPECT_EQ(6, f.Snapshot().last_frames);
    EXPECT_EQ(2, (int)r.size());
    EXPECT_EQ(static_cast<int>(Kind::kFallEnd), static_cast<int>(r.At(1).kind));
    EXPECT_EQ(1, r.At(1).pass_index);
    EXPECT_EQ(100 * kMs, r.At(1).duration_us);
}

// ---- 4. 无效帧打断确认：below, invalid, below, below → 第 4 帧才计数 ----
TEST(TofFallFilter, InvalidFrameBreaksConfirmation) {
    TofFallFilter f(P());
    Recorder r(f);
    f.SyncInitial(0, false);
    f.OnFrame(5000 * kMs, 100, true);
    f.OnFrame(5020 * kMs, 100, false);                // 无效帧：链断 → 毛刺
    EXPECT_EQ(static_cast<int>(State::kIdle), St(f));
    EXPECT_EQ(1, f.Snapshot().glitches);
    EXPECT_EQ(0, f.Snapshot().count);
    f.OnFrame(5040 * kMs, 100, true);
    EXPECT_EQ(static_cast<int>(State::kConfirming), St(f));
    EXPECT_EQ(1, f.Snapshot().confirm_seen);
    f.OnFrame(5060 * kMs, 100, true);
    EXPECT_EQ(1, f.Snapshot().count);
    EXPECT_EQ(2, (int)r.size());
    EXPECT_EQ(static_cast<int>(Kind::kGlitch), static_cast<int>(r.At(0).kind));
    EXPECT_EQ(static_cast<int>(Kind::kFallStart), static_cast<int>(r.At(1).kind));
    EXPECT_EQ(5040 * kMs, r.At(1).now_us - 20 * kMs);  // 首帧时刻
}

// ---- 5. 冷却内的第二次下落：仍计数、不触发、记抑制；刚好满冷却 → 放行 ----
TEST(TofFallFilter, CooldownSuppressesTriggerButStillCounts) {
    TofFallFilter f(P());
    Recorder r(f);
    f.SyncInitial(0, false);

    f.OnFrame(5000 * kMs, 120, true);
    f.OnFrame(5020 * kMs, 110, true);                 // 下落 A：kFallStart @5020，触发
    f.OnTick(5020 * kMs + kGapUs);                     // 结束 A（末帧 + gap）

    f.OnFrame(6000 * kMs, 120, true);
    f.OnFrame(6020 * kMs, 110, true);                 // 下落 B：距 A 1000 ms < 2000 → 抑制
    EXPECT_EQ(2, f.Snapshot().count);
    EXPECT_FALSE(r.At(2).want_trigger);
    EXPECT_EQ(static_cast<int>(Kind::kFallStart), static_cast<int>(r.At(2).kind));
    EXPECT_EQ(static_cast<int>(Kind::kSuppressedCooldown), static_cast<int>(r.At(3).kind));
    EXPECT_EQ(1, f.Snapshot().suppressed);
    f.OnTick(6020 * kMs + kGapUs);                     // 结束 B

    f.OnFrame(8000 * kMs, 120, true);
    f.OnFrame(8020 * kMs, 110, true);                 // 下落 C：距 B 2000 ms = 冷却 → 放行
    EXPECT_EQ(3, f.Snapshot().count);
    EXPECT_TRUE(r.At(5).want_trigger);
    EXPECT_EQ(1, f.Snapshot().suppressed);
    EXPECT_EQ(1, (int)r.Count(Kind::kSuppressedCooldown));
    EXPECT_EQ(3, (int)r.Count(Kind::kFallStart));
    EXPECT_EQ(2, (int)r.Count(Kind::kFallEnd));
}

// ---- 6. 开机已在区内：序号 0 不计数、不计 passes_ended，下一次才计 1 ----
TEST(TofFallFilter, InitialBelowIsNotCounted) {
    TofFallFilter f(P());
    Recorder r(f);
    f.SyncInitial(1000 * kMs, true);
    EXPECT_EQ(static_cast<int>(State::kInFall), St(f));
    EXPECT_EQ(0, f.Snapshot().count);
    f.OnFrame(1020 * kMs, 100, true);
    EXPECT_EQ(2, f.Snapshot().in_fall_frames);
    EXPECT_EQ(0, f.Snapshot().count);
    EXPECT_EQ(0, (int)r.size());
    f.OnTick(1020 * kMs + kGapUs);
    EXPECT_EQ(0, f.Snapshot().passes_ended);
    EXPECT_EQ(static_cast<int>(Kind::kFallEnd), static_cast<int>(r.At(0).kind));
    EXPECT_EQ(0, r.At(0).pass_index);
    EXPECT_FALSE(r.At(0).want_trigger);

    f.OnFrame(5000 * kMs, 120, true);
    f.OnFrame(5020 * kMs, 110, true);
    EXPECT_EQ(1, f.Snapshot().count);
    EXPECT_EQ(1, r.At(1).pass_index);
    EXPECT_EQ(static_cast<int>(Kind::kFallStart), static_cast<int>(r.At(1).kind));
}

// ---- 7. 开机守卫 3 s 内：计数但不触发，且不算"冷却抑制" ----
TEST(TofFallFilter, BootGuardBlocksTriggerButCounts) {
    TofFallFilter f(P());
    Recorder r(f);
    f.SyncInitial(0, false);
    f.OnFrame(1000 * kMs, 120, true);
    f.OnFrame(1020 * kMs, 110, true);
    EXPECT_EQ(1, f.Snapshot().count);
    EXPECT_FALSE(r.At(0).want_trigger);
    EXPECT_EQ(0, f.Snapshot().suppressed);
    f.OnTick(1020 * kMs + kGapUs);

    f.OnFrame(4000 * kMs, 120, true);
    f.OnFrame(4020 * kMs, 110, true);                 // 距上次 3000 ms ≥ 冷却，且已过守卫
    EXPECT_EQ(2, f.Snapshot().count);
    EXPECT_TRUE(r.At(2).want_trigger);
    EXPECT_EQ(0, f.Snapshot().suppressed);
}

// ---- 8. 参数校验：范围、顺序、文案非空 ----
TEST(TofFallFilter, ParamsCheck) {
    EXPECT_EQ(static_cast<int>(TofParamIssue::kOk), static_cast<int>(TofParamsCheck(P())));
    EXPECT_EQ(static_cast<int>(TofParamIssue::kThresholdRange), static_cast<int>(TofParamsCheck(P(49))));
    EXPECT_EQ(static_cast<int>(TofParamIssue::kThresholdRange), static_cast<int>(TofParamsCheck(P(2001))));
    EXPECT_EQ(static_cast<int>(TofParamIssue::kOk), static_cast<int>(TofParamsCheck(P(255))));
    EXPECT_EQ(static_cast<int>(TofParamIssue::kOk), static_cast<int>(TofParamsCheck(P(500))));   // 软件窗口可到 50 cm
    // 近边界：须 ≥0、≤2000 且小于外边界
    EXPECT_EQ(static_cast<int>(TofParamIssue::kOk), static_cast<int>(TofParamsCheck(W(200, 500))));
    EXPECT_EQ(static_cast<int>(TofParamIssue::kNearRange), static_cast<int>(TofParamsCheck(W(-1, 500))));
    EXPECT_EQ(static_cast<int>(TofParamIssue::kNearRange), static_cast<int>(TofParamsCheck(W(500, 500))));
    EXPECT_EQ(static_cast<int>(TofParamIssue::kNearRange), static_cast<int>(TofParamsCheck(W(600, 500))));
    EXPECT_EQ(static_cast<int>(TofParamIssue::kConfirmRange), static_cast<int>(TofParamsCheck(P(250, 0))));
    EXPECT_EQ(static_cast<int>(TofParamIssue::kConfirmRange), static_cast<int>(TofParamsCheck(P(250, 11))));
    EXPECT_EQ(static_cast<int>(TofParamIssue::kCooldownRange), static_cast<int>(TofParamsCheck(P(250, 2, -1))));
    EXPECT_EQ(static_cast<int>(TofParamIssue::kCooldownRange), static_cast<int>(TofParamsCheck(P(250, 2, 10001))));
    EXPECT_EQ(static_cast<int>(TofParamIssue::kThresholdRange),
              static_cast<int>(TofParamsCheck(P(49, 0, -1))));  // 按顺序返回首个问题
    for (int i = 0; i <= 5; ++i) {
        const char* t = TofParamIssueText(static_cast<TofParamIssue>(i));
        EXPECT_TRUE(t != nullptr);
        EXPECT_TRUE(std::string(t).size() > 0);
    }
    EXPECT_TRUE(std::string(TofParamIssueText(TofParamIssue::kOk)) !=
                std::string(TofParamIssueText(TofParamIssue::kThresholdRange)));
    EXPECT_TRUE(std::string(TofFallStateName(State::kIdle)).size() > 0);
    EXPECT_TRUE(std::string(TofFallStateName(State::kConfirming)).size() > 0);
    EXPECT_TRUE(std::string(TofFallStateName(State::kInFall)).size() > 0);
}

// ---- 9. SetParams 非法不改；Reset 清计数不打断进行中的下落；新参数立即生效 ----
TEST(TofFallFilter, SetParamsAndResetSemantics) {
    TofFallFilter f(P());
    Recorder r(f);
    f.SyncInitial(0, false);
    f.OnFrame(5000 * kMs, 120, true);
    f.OnFrame(5020 * kMs, 110, true);
    EXPECT_EQ(static_cast<int>(State::kInFall), St(f));

    EXPECT_FALSE(f.SetParams(P(2001)));               // 2001 > 2000 → 拒绝
    EXPECT_EQ(250, f.params().threshold_mm);
    EXPECT_TRUE(f.SetParams(P(200, 3, 1000, false)));  // 生效
    EXPECT_EQ(200, f.params().threshold_mm);
    EXPECT_EQ(3, f.params().confirm_frames);
    EXPECT_EQ(1000, f.params().cooldown_ms);
    EXPECT_FALSE(f.params().trigger);

    f.Reset();                                        // 清计数，状态与到期不变
    EXPECT_EQ(0, f.Snapshot().count);
    EXPECT_EQ(static_cast<int>(State::kInFall), St(f));
    EXPECT_EQ(5020 * kMs + kGapUs, f.NextDeadlineUs());
    f.OnTick(5020 * kMs + kGapUs);
    EXPECT_EQ(static_cast<int>(State::kIdle), St(f));

    f.OnFrame(6000 * kMs, 220, true);                 // 220 ≥ 新阈值 200 → 不算 below
    EXPECT_EQ(static_cast<int>(State::kIdle), St(f));
    f.OnFrame(6020 * kMs, 150, true);
    f.OnFrame(6040 * kMs, 150, true);                 // seen=2 < 3
    EXPECT_EQ(static_cast<int>(State::kConfirming), St(f));
    EXPECT_EQ(0, f.Snapshot().count);
    f.OnFrame(6060 * kMs, 150, true);                 // seen=3 → 计数；trigger=false → 不触发
    EXPECT_EQ(1, f.Snapshot().count);
    EXPECT_FALSE(r.At(1).want_trigger);
}

// ---- 10. 时间倒退被钳住（以最后一次时刻处理） ----
TEST(TofFallFilter, TimeClamp) {
    TofFallFilter f(P());
    Recorder r(f);
    f.SyncInitial(5000 * kMs, false);
    f.OnFrame(5000 * kMs, 120, true);
    f.OnFrame(4900 * kMs, 110, true);                 // 倒退 → 按 5000 处理
    EXPECT_EQ(1, f.Snapshot().count);
    EXPECT_EQ(5000 * kMs, r.At(0).now_us);
    EXPECT_EQ(0, r.At(0).duration_us);
    EXPECT_EQ(5000 * kMs + kGapUs, f.NextDeadlineUs());
}

// ---- 11. NextDeadlineUs：Idle=-1；Confirming/InFall = 末帧 + gap；结束后 -1 ----
TEST(TofFallFilter, Deadlines) {
    TofFallFilter f(P(250, 3));
    Recorder r(f);
    f.SyncInitial(0, false);
    EXPECT_EQ(-1, f.NextDeadlineUs());
    f.OnFrame(5000 * kMs, 120, true);
    EXPECT_EQ(5000 * kMs + kGapUs, f.NextDeadlineUs());
    f.OnFrame(5020 * kMs, 120, true);
    EXPECT_EQ(5020 * kMs + kGapUs, f.NextDeadlineUs());
    f.OnFrame(5040 * kMs, 120, true);                 // confirm=3 → InFall
    EXPECT_EQ(static_cast<int>(State::kInFall), St(f));
    f.OnFrame(5060 * kMs, 120, true);
    EXPECT_EQ(5060 * kMs + kGapUs, f.NextDeadlineUs());
    f.OnTick(5060 * kMs + kGapUs);
    EXPECT_EQ(-1, f.NextDeadlineUs());
}

// ---- 12. trigger=false 时永不触发 ----
TEST(TofFallFilter, TriggerFalseNeverWantsTrigger) {
    TofFallFilter f(P(250, 2, 2000, false));
    Recorder r(f);
    f.SyncInitial(0, false);
    f.OnFrame(5000 * kMs, 120, true);
    f.OnFrame(5020 * kMs, 110, true);
    EXPECT_EQ(1, f.Snapshot().count);
    EXPECT_FALSE(r.At(0).want_trigger);
    EXPECT_EQ(0, f.Snapshot().suppressed);
}

// ---- 13. 窗外有效帧**不再**立即结束（用户规则 2026-12-02：只有 ≥ gap 没看到才结束）----
//      旧实现"流式模式下有效 above 帧立即结束"与"1 秒内持续探测到视为同一个"矛盾，已删除。
TEST(TofFallFilter, ValidAboveFrameDoesNotEndFallBeforeGap) {
    TofFallFilter f(P());
    Recorder r(f);
    f.SyncInitial(0, false);
    f.OnFrame(5000 * kMs, 120, true);
    f.OnFrame(5020 * kMs, 110, true);
    f.OnFrame(5040 * kMs, 130, true);
    f.OnFrame(5050 * kMs, 400, true);                 // 窗外：只是"这帧没看到"，不结束
    EXPECT_EQ(static_cast<int>(State::kInFall), St(f));
    EXPECT_EQ(5040 * kMs + kGapUs, f.NextDeadlineUs()); // 仍以末个窗内帧 5040 为基
    EXPECT_EQ(1, (int)r.size());
    f.OnTick(5040 * kMs + kGapUs);                     // 距末个窗内帧满 gap → 结束
    EXPECT_EQ(static_cast<int>(State::kIdle), St(f));
    EXPECT_EQ(static_cast<int>(Kind::kFallEnd), static_cast<int>(r.At(1).kind));
    EXPECT_EQ(40 * kMs, r.At(1).duration_us);         // 5040 − 5000
    EXPECT_EQ(3, f.Snapshot().last_frames);
}

// ---- 14. InFall 中的无效帧：忽略（不结束、不计数、不延长期限），静默到期再结束 ----
TEST(TofFallFilter, InvalidFrameInFallIsIgnored) {
    TofFallFilter f(P());
    Recorder r(f);
    f.SyncInitial(0, false);
    f.OnFrame(5000 * kMs, 120, true);
    f.OnFrame(5020 * kMs, 110, true);
    f.OnFrame(5040 * kMs, 0, false);                  // 无效：忽略
    EXPECT_EQ(static_cast<int>(State::kInFall), St(f));
    EXPECT_EQ(2, f.Snapshot().in_fall_frames);
    EXPECT_EQ(5020 * kMs + kGapUs, f.NextDeadlineUs()); // 仍以 5020 为基
    f.OnTick(5020 * kMs + kGapUs);
    EXPECT_EQ(static_cast<int>(State::kIdle), St(f));
    EXPECT_EQ(20 * kMs, r.At(1).duration_us);         // 5020 − 5000
    EXPECT_EQ(2, f.Snapshot().last_frames);
    EXPECT_EQ(1, (int)r.Count(Kind::kFallEnd));
}

// ---- 15. 待确认链断于静默超时（不是被 above 帧打断）→ 也是毛刺 ----
TEST(TofFallFilter, ConfirmingExpiresBySilenceAsGlitch) {
    TofFallFilter f(P());
    Recorder r(f);
    f.SyncInitial(0, false);
    f.OnFrame(5000 * kMs, 120, true);
    f.OnTick(5000 * kMs + kGapUs - 1);
    EXPECT_EQ(static_cast<int>(State::kConfirming), St(f));
    f.OnTick(5000 * kMs + kGapUs);
    EXPECT_EQ(static_cast<int>(State::kIdle), St(f));
    EXPECT_EQ(1, f.Snapshot().glitches);
    EXPECT_EQ(1, (int)r.Count(Kind::kGlitch));
    EXPECT_EQ(0, f.Snapshot().count);
}

// ---- 16. 距离窗口：只有落在 [near, far] 才算在区内（现场要求 20~50 cm）----
TEST(TofFallFilter, WindowOnlyCountsInsideBand) {
    TofFallFilter f(W(200, 500, 2));
    f.SyncInitial(0, false);
    // 太远（1000 / 900 mm > 外边界 500）→ 不计
    f.OnFrame(4000 * kMs, 1000, true);
    f.OnFrame(4020 * kMs, 900, true);
    f.OnTick(4200 * kMs);
    EXPECT_EQ(0, f.Snapshot().count);
    // 太近（150 / 140 mm < 内边界 200）→ 不计
    f.OnFrame(4500 * kMs, 150, true);
    f.OnFrame(4520 * kMs, 140, true);
    f.OnTick(4700 * kMs);
    EXPECT_EQ(0, f.Snapshot().count);
    // 窗口内（300 → 250 mm）→ 计一次
    f.OnFrame(5000 * kMs, 300, true);
    f.OnFrame(5020 * kMs, 250, true);
    EXPECT_EQ(1, f.Snapshot().count);
    EXPECT_EQ(static_cast<int>(State::kInFall), St(f));
    // 内边界本身也算（200 mm）
    f.OnTick(5020 * kMs + kGapUs);
    f.OnFrame(5200 * kMs, 200, true);
    f.OnFrame(5220 * kMs, 200, true);
    EXPECT_EQ(2, f.Snapshot().count);
}

// ============================================================================
// 用户规则（2026-12-02）：间隔不超过 gap 的探测视为同一个物体，只计一次；
// 超过 gap 没看到后，首次探测到算新的。出厂 gap = 1000 ms。
// ============================================================================

// ---- 17. 1 秒内断断续续看到（中间夹着无效帧/窗外帧）→ 同一个物体，只计 1 次 ----
TEST(TofFallFilter, GapMergeWithinWindowIsOneObject) {
    TofFallFilter f(W(200, 500, 1, 2000, true, 1000));
    Recorder r(f);
    f.SyncInitial(0, false);
    f.OnFrame(5000 * kMs, 300, true);                 // 首帧即确认
    f.OnFrame(5200 * kMs, 8191, false);               // 无效（无目标）：只是没看到
    f.OnFrame(5500 * kMs, 450, true);                 // 300 ms 后又看到 → 同一物体
    f.OnFrame(5800 * kMs, 600, true);                 // 窗外有效：同样只是没看到
    f.OnFrame(5900 * kMs, 420, true);
    EXPECT_EQ(1, f.Snapshot().count);
    EXPECT_EQ(static_cast<int>(State::kInFall), St(f));
    EXPECT_EQ(3, f.Snapshot().in_fall_frames);        // 只有窗内帧计入
    EXPECT_EQ(6900 * kMs, f.NextDeadlineUs());        // 末个窗内帧 5900 + 1000
    EXPECT_EQ(1, (int)r.Count(Kind::kFallStart));
    f.OnTick(6900 * kMs);                             // 满足 gap → 结束
    EXPECT_EQ(1, f.Snapshot().count);
    EXPECT_EQ(1, f.Snapshot().passes_ended);
    EXPECT_EQ(900 * kMs, r.At(1).duration_us);        // 5900 − 5000
}

// ---- 18. 超过 gap 没看到 → 下一次看到算新物体；gap 边界：恰好等于 gap 算结束 ----
TEST(TofFallFilter, AfterGapNextDetectionIsNewObject) {
    TofFallFilter f(W(200, 500, 1, 0, true, 1000));   // 冷却 0：只看计数
    Recorder r(f);
    f.SyncInitial(0, false);
    f.OnFrame(5000 * kMs, 300, true);
    EXPECT_EQ(1, f.Snapshot().count);
    f.OnTick(5999 * kMs);                             // 差 1 µs 满 gap：仍在上一次里
    EXPECT_EQ(static_cast<int>(State::kInFall), St(f));
    f.OnTick(6000 * kMs);                             // 恰好满 gap → 结束
    EXPECT_EQ(static_cast<int>(State::kIdle), St(f));
    f.OnFrame(6001 * kMs, 300, true);                 // 新物体
    EXPECT_EQ(2, f.Snapshot().count);
    EXPECT_EQ(2, (int)r.Count(Kind::kFallStart));
    EXPECT_EQ(1, (int)r.Count(Kind::kFallEnd));
}

// ---- 19. tick 晚到：InFall 中来了窗内帧但距上一帧已 ≥ gap → 先结束上一次，再当新物体 ----
TEST(TofFallFilter, LateTickSplitsAtGapBoundary) {
    TofFallFilter f(W(200, 500, 1, 0, true, 1000));
    Recorder r(f);
    f.SyncInitial(0, false);
    f.OnFrame(5000 * kMs, 300, true);
    f.OnFrame(6500 * kMs, 320, true);                 // 中间没有 tick，但已距 1500 ms ≥ gap
    EXPECT_EQ(2, f.Snapshot().count);
    EXPECT_EQ(3, (int)r.size());
    EXPECT_EQ(static_cast<int>(Kind::kFallStart), static_cast<int>(r.At(0).kind));
    EXPECT_EQ(static_cast<int>(Kind::kFallEnd), static_cast<int>(r.At(1).kind));
    EXPECT_EQ(static_cast<int>(Kind::kFallStart), static_cast<int>(r.At(2).kind));
    EXPECT_EQ(6000 * kMs, r.At(1).now_us);            // 结束时刻 = 上一帧 + gap，不是 6500
    EXPECT_EQ(1, r.At(1).pass_index);
    EXPECT_EQ(2, r.At(2).pass_index);
    // 距上一帧 < gap 的晚到帧仍属同一次（不能一律当新物体）
    f.OnFrame(7000 * kMs, 330, true);
    EXPECT_EQ(2, f.Snapshot().count);
}

// ---- 20. 待确认链的到期也是 gap：链首帧 + gap 仍未凑够 → 毛刺 ----
TEST(TofFallFilter, ConfirmingDeadlineIsGap) {
    TofFallFilter f(W(200, 500, 2, 0, true, 1000));
    Recorder r(f);
    f.SyncInitial(0, false);
    f.OnFrame(5000 * kMs, 300, true);                 // seen=1 < 2
    EXPECT_EQ(6000 * kMs, f.NextDeadlineUs());        // 链首帧 + gap
    f.OnTick(5999 * kMs);
    EXPECT_EQ(static_cast<int>(State::kConfirming), St(f));
    f.OnTick(6000 * kMs);
    EXPECT_EQ(static_cast<int>(State::kIdle), St(f));
    EXPECT_EQ(1, f.Snapshot().glitches);
    EXPECT_EQ(0, f.Snapshot().count);
}

// ---- 21. gap_merge_ms 范围 100 ~ 10000；出厂 1000 合法 ----
TEST(TofFallFilter, ParamsCheckGapRange) {
    EXPECT_EQ(static_cast<int>(TofParamIssue::kGapRange), static_cast<int>(TofParamsCheck(P(250, 2, 2000, true, 99))));
    EXPECT_EQ(static_cast<int>(TofParamIssue::kGapRange),
              static_cast<int>(TofParamsCheck(P(250, 2, 2000, true, 10001))));
    EXPECT_EQ(static_cast<int>(TofParamIssue::kOk), static_cast<int>(TofParamsCheck(P(250, 2, 2000, true, 100))));
    EXPECT_EQ(static_cast<int>(TofParamIssue::kOk), static_cast<int>(TofParamsCheck(P(250, 2, 2000, true, 10000))));
    EXPECT_EQ(static_cast<int>(TofParamIssue::kOk), static_cast<int>(TofParamsCheck(P(250, 2, 2000, true, 1000))));
    // 范围先于关系：gap 越界时即便别的也越界，按顺序返回首个（threshold 在前）
    EXPECT_EQ(static_cast<int>(TofParamIssue::kThresholdRange),
              static_cast<int>(TofParamsCheck(P(49, 2, 2000, true, 99))));
    EXPECT_TRUE(std::string(TofParamIssueText(TofParamIssue::kGapRange)).size() > 0);
    // 出厂默认对象必须带 gap=1000（防再次漏初始化字段）
    EXPECT_EQ(1000, TofFallParams{}.gap_merge_ms);
}

// ============================================================================
// 回波门限（2026-12-03）：芯片的「有效」只表示回波 ≥ 0.1 Mcps，内部串扰（0.1~0.3）会被标成
// 有效并配随机距离 → 真机面前无物每分钟误计 1 次。帧必须再过一道 sig ≥ min_sig_x100。
// ============================================================================

// ---- 22. TofFrameTrusted：状态 / 量程 / 回波 三条都要满足 ----
TEST(TofFallFilter, FrameTrustedRequiresStatusRangeAndSignal) {
    // 状态非 0（SIG_FAIL 等）→ 不可信，哪怕 sig 很高
    EXPECT_FALSE(TofFrameTrusted(1, 300, 2000, 100));
    EXPECT_FALSE(TofFrameTrusted(4, 300, 2000, 100));
    EXPECT_TRUE(TofFrameTrusted(0, 300, 2000, 100));
    // 量程：20 mm 以下（含无目标的 0）与 8000 以上（8190/8191）→ 不可信
    EXPECT_FALSE(TofFrameTrusted(0, 0, 2000, 100));
    EXPECT_FALSE(TofFrameTrusted(0, 19, 2000, 100));
    EXPECT_TRUE(TofFrameTrusted(0, 20, 2000, 100));
    EXPECT_TRUE(TofFrameTrusted(0, 8000, 2000, 100));
    EXPECT_FALSE(TofFrameTrusted(0, 8001, 2000, 100));
    EXPECT_FALSE(TofFrameTrusted(0, 8191, 2000, 100));
}

// ---- 23. 回波门限边界：等于门限算可信；差 1 不算；门限 0 = 关闭（只看状态/量程） ----
TEST(TofFallFilter, FrameTrustedSignalThreshold) {
    EXPECT_TRUE(TofFrameTrusted(0, 300, 100, 100));    // 等于门限
    EXPECT_FALSE(TofFrameTrusted(0, 300, 99, 100));    // 差 1
    EXPECT_FALSE(TofFrameTrusted(0, 300, 29, 100));    // 真机噪声上限 0.29 Mcps
    EXPECT_TRUE(TofFrameTrusted(0, 300, 1300, 100));   // 真机瓶子 @5~10 cm ≈ 13 Mcps
    EXPECT_TRUE(TofFrameTrusted(0, 300, 0, 0));        // 门限关闭：sig=0 也算（只看状态/量程）
    EXPECT_FALSE(TofFrameTrusted(0, 8191, 5000, 0));   // 门限关闭也不能把超量程放过
}

// ---- 24. min_sig_x100 范围 0 ~ 2000（0.00 ~ 20.00 Mcps）；出厂 100 合法 ----
TEST(TofFallFilter, ParamsCheckSignalRange) {
    TofFallParams p = P();
    p.min_sig_x100 = -1;
    EXPECT_EQ(static_cast<int>(TofParamIssue::kSigRange), static_cast<int>(TofParamsCheck(p)));
    p.min_sig_x100 = 2001;
    EXPECT_EQ(static_cast<int>(TofParamIssue::kSigRange), static_cast<int>(TofParamsCheck(p)));
    p.min_sig_x100 = 0;
    EXPECT_EQ(static_cast<int>(TofParamIssue::kOk), static_cast<int>(TofParamsCheck(p)));
    p.min_sig_x100 = 2000;
    EXPECT_EQ(static_cast<int>(TofParamIssue::kOk), static_cast<int>(TofParamsCheck(p)));
    EXPECT_EQ(static_cast<int>(TofParamIssue::kOk), static_cast<int>(TofParamsCheck(TofFallParams{})));
    EXPECT_EQ(100, TofFallParams{}.min_sig_x100);
    EXPECT_TRUE(std::string(TofParamIssueText(TofParamIssue::kSigRange)).size() > 0);
}

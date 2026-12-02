// TofFallFilter 单测：VL53L0X 落体检测「逐帧样本 → 一次下落」纯逻辑
//
// 输入是阈值中断读到的单帧（mm / 是否有效），输出是一次下落事件（计数 + 是否触发抽奖）。
// 这些时序边界（连续确认帧数、静默超时、冷却、开机守卫、无效帧）在真机上很难精确复现，
// 所以把逻辑抽成纯类，用构造的帧序列逐条锁定。期望值按设计 specs/2026-12-02-vl53l0x-tof.md §8 手推。
// 帧周期按 High-speed 20 ms 构造；静默超时 kTofSilenceUs = 60 ms（3 帧）。
#include <string>
#include <vector>

#include "lucky_test.h"
#include "tof_fall_filter.h"

namespace {
constexpr int64_t kUs = 1;
constexpr int64_t kMs = 1000 * kUs;
constexpr int64_t kSec = 1000 * kMs;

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

/// 默认参数：窗口 [0,250]（不设近边界）/ 连续 2 帧 / 冷却 2 s / 触发开
TofFallParams P(int thr = 250, int confirm = 2, int cool_ms = 2000, bool trig = true) {
    TofFallParams p;
    p.threshold_mm = thr;
    p.confirm_frames = confirm;
    p.cooldown_ms = cool_ms;
    p.trigger = trig;
    return p;
}

/// 带近边界的窗口参数：[near, far]
TofFallParams W(int near, int far, int confirm = 2, int cool_ms = 2000, bool trig = true) {
    TofFallParams p;
    p.near_mm = near;
    p.threshold_mm = far;
    p.confirm_frames = confirm;
    p.cooldown_ms = cool_ms;
    p.trigger = trig;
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
    EXPECT_EQ(100 * kMs + kTofSilenceUs, f.NextDeadlineUs());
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
    EXPECT_EQ(5020 * kMs + kTofSilenceUs, f.NextDeadlineUs());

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

    f.OnTick(5000 * kMs + kTofSilenceUs);             // 单帧后静默满 → 结束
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

    f.OnTick(5100 * kMs + kTofSilenceUs - 1);         // 早到 1 µs：不动
    EXPECT_EQ(static_cast<int>(State::kInFall), St(f));
    EXPECT_EQ(1, (int)r.size());
    f.OnTick(5100 * kMs + kTofSilenceUs);             // 静默满 → 结束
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
    f.OnTick(5100 * kMs);                             // 结束 A（deadline 5080）

    f.OnFrame(6000 * kMs, 120, true);
    f.OnFrame(6020 * kMs, 110, true);                 // 下落 B：距 A 1000 ms < 2000 → 抑制
    EXPECT_EQ(2, f.Snapshot().count);
    EXPECT_FALSE(r.At(2).want_trigger);
    EXPECT_EQ(static_cast<int>(Kind::kFallStart), static_cast<int>(r.At(2).kind));
    EXPECT_EQ(static_cast<int>(Kind::kSuppressedCooldown), static_cast<int>(r.At(3).kind));
    EXPECT_EQ(1, f.Snapshot().suppressed);
    f.OnTick(6100 * kMs);                             // 结束 B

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
    f.OnTick(1080 * kMs);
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
    f.OnTick(1100 * kMs);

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
    for (int i = 0; i <= 3; ++i) {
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
    EXPECT_EQ(5020 * kMs + kTofSilenceUs, f.NextDeadlineUs());
    f.OnTick(5080 * kMs);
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
    EXPECT_EQ(5000 * kMs + kTofSilenceUs, f.NextDeadlineUs());
}

// ---- 11. NextDeadlineUs：Idle=-1；Confirming/InFall = 末帧 + 60 ms；结束后 -1 ----
TEST(TofFallFilter, Deadlines) {
    TofFallFilter f(P(250, 3));
    Recorder r(f);
    f.SyncInitial(0, false);
    EXPECT_EQ(-1, f.NextDeadlineUs());
    f.OnFrame(5000 * kMs, 120, true);
    EXPECT_EQ(5060 * kMs, f.NextDeadlineUs());
    f.OnFrame(5020 * kMs, 120, true);
    EXPECT_EQ(5080 * kMs, f.NextDeadlineUs());
    f.OnFrame(5040 * kMs, 120, true);                 // confirm=3 → InFall
    EXPECT_EQ(static_cast<int>(State::kInFall), St(f));
    f.OnFrame(5060 * kMs, 120, true);
    EXPECT_EQ(5120 * kMs, f.NextDeadlineUs());
    f.OnTick(5120 * kMs);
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

// ---- 13. 流式模式：InFall 中的有效 above 帧立即结束（不等静默） ----
TEST(TofFallFilter, ValidAboveFrameEndsFallImmediately) {
    TofFallFilter f(P());
    Recorder r(f);
    f.SyncInitial(0, false);
    f.OnFrame(5000 * kMs, 120, true);
    f.OnFrame(5020 * kMs, 110, true);
    f.OnFrame(5040 * kMs, 130, true);
    f.OnFrame(5060 * kMs, 400, true);                 // 背景 → 立即结束
    EXPECT_EQ(static_cast<int>(State::kIdle), St(f));
    EXPECT_EQ(-1, f.NextDeadlineUs());
    EXPECT_EQ(2, (int)r.size());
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
    EXPECT_EQ(5080 * kMs, f.NextDeadlineUs());        // 仍以 5020 为基
    f.OnTick(5080 * kMs);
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
    f.OnTick(5059 * kMs);
    EXPECT_EQ(static_cast<int>(State::kConfirming), St(f));
    f.OnTick(5060 * kMs);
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
    f.OnTick(5100 * kMs);
    f.OnFrame(5200 * kMs, 200, true);
    f.OnFrame(5220 * kMs, 200, true);
    EXPECT_EQ(2, f.Snapshot().count);
}

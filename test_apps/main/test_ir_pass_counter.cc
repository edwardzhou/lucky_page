// IrPassCounter 单测：红外避障模块「物体经过计数」纯逻辑
//
// 用户需求：① 快速经过（自由落体，遮光仅几毫秒）不能漏；② 一个物体经过中因空隙/抖动引起的
// 信号变化不能重复计数；③ 慢速经过（持续遮挡数秒）也要跟得住；④ 不同物体间隔 ≥ 2 秒。
// 这些时序边界（窗口 ±1 µs、tick 晚到、边缘抖动）在真机上很难精确复现，
// 所以把逻辑抽成纯类，用构造的时间序列逐条锁定。期望值均按设计 §4 手推。
#include <vector>

#include "ir_pass_counter.h"
#include "lucky_test.h"

namespace {
constexpr int64_t kUs = 1;
constexpr int64_t kMs = 1000;
constexpr int64_t kSec = 1000 * kMs;
constexpr int64_t kMinBlock = 1000 * kUs;   // 最短有效遮挡 1 ms
constexpr int64_t kGapMerge = 1000 * kMs;   // 空隙合并窗口 1 s

using Kind = IrPassEvent::Kind;

/// 记录状态机按序发出的事件
class Recorder {
public:
    explicit Recorder(IrPassCounter& c) {
        c.SetEventCallback([this](const IrPassEvent& e) { events_.push_back(e); });
    }
    size_t Count(Kind k) const {
        size_t n = 0;
        for (const auto& e : events_) n += (e.kind == k) ? 1 : 0;
        return n;
    }
    const IrPassEvent& At(size_t i) const { return events_[i]; }
    size_t size() const { return events_.size(); }

private:
    std::vector<IrPassEvent> events_;
};
}  // namespace

// 一次经过：遮挡沿 → tick 确认 → 清除沿 → 到期结束
TEST(IrPassCounter, FastObject3msCountsOnce) {
    IrPassCounter c({kMinBlock, kGapMerge});
    Recorder r(c);
    c.SyncInitial(0, false);
    EXPECT_EQ(static_cast<int>(IrPassState::kIdle), static_cast<int>(c.Snapshot().state));
    EXPECT_EQ(-1, c.NextDeadlineUs());

    c.OnEdge(10 * kMs, true);                       // 前沿：待确认
    EXPECT_EQ(static_cast<int>(IrPassState::kPending), static_cast<int>(c.Snapshot().state));
    EXPECT_EQ(11 * kMs, c.NextDeadlineUs());
    c.OnTick(11 * kMs - 1);                         // 早到 1 µs：不动
    EXPECT_EQ(0, (int)r.size());
    EXPECT_EQ(static_cast<int>(IrPassState::kPending), static_cast<int>(c.Snapshot().state));
    c.OnTick(11 * kMs);                             // 仍遮挡且 ≥ 1 ms → 确认，立即计数
    EXPECT_EQ(1, c.Snapshot().count);
    EXPECT_EQ(static_cast<int>(IrPassState::kBlocked), static_cast<int>(c.Snapshot().state));
    EXPECT_EQ(-1, c.NextDeadlineUs());              // 持续遮挡不设到期

    c.OnEdge(13 * kMs, false);                      // 清除沿：3 ms 后离开
    EXPECT_EQ(13 * kMs + kGapMerge, c.NextDeadlineUs());
    c.OnTick(13 * kMs + kGapMerge - 1);
    EXPECT_EQ(1, (int)r.size());
    c.OnTick(13 * kMs + kGapMerge);                 // 畅通满 1 s → 结束
    EXPECT_EQ(1, c.Snapshot().count);
    EXPECT_EQ(1, c.Snapshot().passes_ended);
    EXPECT_EQ(static_cast<int>(IrPassState::kIdle), static_cast<int>(c.Snapshot().state));
    EXPECT_EQ(3000, c.Snapshot().last_duration_us);
    EXPECT_EQ(3000, c.Snapshot().last_blocked_us);
    EXPECT_EQ(0, c.Snapshot().last_gaps);

    EXPECT_EQ(2, (int)r.size());
    EXPECT_EQ(static_cast<int>(Kind::kPassStart), static_cast<int>(r.At(0).kind));
    EXPECT_EQ(1, r.At(0).pass_index);
    EXPECT_EQ(static_cast<int>(Kind::kPassEnd), static_cast<int>(r.At(1).kind));
    EXPECT_EQ(1, r.At(1).pass_index);
}

TEST(IrPassCounter, GapsWithinWindowAreMergedIntoOnePass) {
    // 一个物体带两个空隙：10 ms 遮挡 / 20 ms 空 / 10 ms 遮挡 / 40 ms 空 / 15 ms 遮挡
    IrPassCounter c({kMinBlock, kGapMerge});
    Recorder r(c);
    c.SyncInitial(0, false);
    c.OnEdge(0, true);
    c.OnTick(kMinBlock);                            // Start#1
    c.OnEdge(10 * kMs, false);
    c.OnEdge(30 * kMs, true);                       // 20 ms 后再次遮挡 → 空隙 1
    c.OnTick(31 * kMs);
    c.OnEdge(40 * kMs, false);
    c.OnEdge(80 * kMs, true);                       // 40 ms 后再次遮挡 → 空隙 2
    c.OnTick(81 * kMs);
    c.OnEdge(95 * kMs, false);
    c.OnTick(95 * kMs + kGapMerge);                 // 结束
    EXPECT_EQ(1, c.Snapshot().count);
    EXPECT_EQ(2, c.Snapshot().last_gaps);
    EXPECT_EQ(40000, c.Snapshot().last_max_gap_us);
    EXPECT_EQ(95000, c.Snapshot().last_duration_us);   // 首次遮挡 → 末次遮挡结束
    EXPECT_EQ(35000, c.Snapshot().last_blocked_us);    // 10 + 10 + 15 ms
    EXPECT_EQ(4, (int)r.size());
    EXPECT_EQ(2, (int)r.Count(Kind::kReblock));
    EXPECT_EQ(20000, r.At(1).gap_us);
    EXPECT_EQ(1, r.At(1).gaps);
    EXPECT_EQ(40000, r.At(2).gap_us);
    EXPECT_EQ(2, r.At(2).gaps);
    EXPECT_EQ(2, r.At(3).gaps);                     // 结束事件携带空隙总数
}

TEST(IrPassCounter, SubMinBlockPulseIsGlitchNotCount) {
    IrPassCounter c({kMinBlock, kGapMerge});
    Recorder r(c);
    c.SyncInitial(0, false);
    c.OnEdge(0, true);
    c.OnEdge(300, false);                           // 0.3 ms < 1 ms → 毛刺
    EXPECT_EQ(0, c.Snapshot().count);
    EXPECT_EQ(1, c.Snapshot().glitches);
    EXPECT_EQ(static_cast<int>(IrPassState::kIdle), static_cast<int>(c.Snapshot().state));
    EXPECT_EQ(-1, c.NextDeadlineUs());
    // 毛刺之后的真物体照常计数（这条走"清除沿实测时长 ≥ min_block"的确认路径，不靠 tick）
    c.OnEdge(1 * kMs, true);
    c.OnEdge(4 * kMs, false);
    EXPECT_EQ(1, c.Snapshot().count);
    EXPECT_EQ(static_cast<int>(IrPassState::kClearing), static_cast<int>(c.Snapshot().state));
    c.OnTick(4 * kMs + kGapMerge);                   // 结束后才写入"上次经过"明细
    EXPECT_EQ(3000, c.Snapshot().last_blocked_us);
    EXPECT_EQ(1, (int)r.Count(Kind::kGlitch));
    EXPECT_EQ(1, (int)r.Count(Kind::kPassStart));
    EXPECT_EQ(1, (int)r.Count(Kind::kPassEnd));
}

TEST(IrPassCounter, ChatterAtClearEdgeIsNeitherGapNorExtension) {
    // 比较器在光束边缘抖动：清除沿后 0.2 ms 又"遮挡" 0.2 ms —— 不是空隙，也不能把结束时刻往后推
    IrPassCounter c({kMinBlock, kGapMerge});
    Recorder r(c);
    c.SyncInitial(0, false);
    c.OnEdge(0, true);
    c.OnTick(kMinBlock);
    c.OnEdge(5 * kMs, false);
    EXPECT_EQ(5 * kMs + kGapMerge, c.NextDeadlineUs());
    c.OnEdge(5200, true);                           // 抖动：进入待确认
    EXPECT_EQ(6200, c.NextDeadlineUs());
    c.OnEdge(5400, false);                          // 200 µs < 1 ms → 毛刺
    EXPECT_EQ(5 * kMs + kGapMerge, c.NextDeadlineUs());   // ⚠ 结束时刻**不变**
    EXPECT_EQ(static_cast<int>(IrPassState::kClearing), static_cast<int>(c.Snapshot().state));
    c.OnTick(5 * kMs + kGapMerge);
    EXPECT_EQ(1, c.Snapshot().count);
    EXPECT_EQ(0, c.Snapshot().last_gaps);
    EXPECT_EQ(5000, c.Snapshot().last_duration_us);
    EXPECT_EQ(1, c.Snapshot().glitches);
    EXPECT_EQ(0, (int)r.Count(Kind::kReblock));
}

TEST(IrPassCounter, SlowObjectWithHoleCountsOnce) {
    // 慢速：600 ms 遮挡 / 300 ms 空 / 400 ms 遮挡（经过 1.3 s）→ 仍是 1 个物体
    IrPassCounter c({kMinBlock, kGapMerge});
    c.SyncInitial(0, false);
    c.OnEdge(0, true);
    c.OnTick(kMinBlock);
    c.OnEdge(600 * kMs, false);
    c.OnEdge(900 * kMs, true);
    c.OnTick(901 * kMs);
    c.OnEdge(1300 * kMs, false);
    c.OnTick(1300 * kMs + kGapMerge);
    EXPECT_EQ(1, c.Snapshot().count);
    EXPECT_EQ(1300000, c.Snapshot().last_duration_us);
    EXPECT_EQ(1000000, c.Snapshot().last_blocked_us);
    EXPECT_EQ(1, c.Snapshot().last_gaps);
    EXPECT_EQ(300000, c.Snapshot().last_max_gap_us);
}

TEST(IrPassCounter, TwoObjectsTwoAndHalfSecondsApartCountTwice) {
    IrPassCounter c({kMinBlock, kGapMerge});
    Recorder r(c);
    c.SyncInitial(0, false);
    c.OnEdge(0, true);
    c.OnTick(kMinBlock);
    c.OnEdge(5 * kMs, false);
    c.OnTick(5 * kMs + kGapMerge);                  // 物体 1 结束（+1.005 s）
    c.OnEdge(2500 * kMs, true);                     // 2.5 s 后第二个物体
    c.OnTick(2501 * kMs);
    c.OnEdge(2800 * kMs, false);
    c.OnTick(2800 * kMs + kGapMerge);
    EXPECT_EQ(2, c.Snapshot().count);
    EXPECT_EQ(2, c.Snapshot().passes_ended);
    EXPECT_EQ(2500000, c.Snapshot().last_start_us);
    EXPECT_EQ(2800000, c.Snapshot().last_end_us);
    EXPECT_EQ(300000, c.Snapshot().last_duration_us);
    EXPECT_EQ(5000, c.Snapshot().shortest_pass_us);
    EXPECT_EQ(300000, c.Snapshot().longest_pass_us);
    EXPECT_EQ(2, (int)r.Count(Kind::kPassStart));
    EXPECT_EQ(2, (int)r.Count(Kind::kPassEnd));
    EXPECT_EQ(1, r.At(0).pass_index);
    EXPECT_EQ(2, r.At(2).pass_index);
}

TEST(IrPassCounter, GapBoundaryIsDecidedByEdgeNotByTickTiming) {
    // ⚠ 本用例只验证"合并窗口边界"这一个性质，故显式关闭冷却（{min, gap, 0}）：
    //   2026-12-04 起出厂冷却 2 s，下面两个物体只隔 1.0 s，按新需求第二个必然被抑制（见 ③）。
    // ① 窗口差 1 µs 未到 → 同一物体（空隙）
    {
        IrPassCounter c({kMinBlock, kGapMerge, 0});
        Recorder r(c);
        c.SyncInitial(0, false);
        c.OnEdge(0, true);
        c.OnTick(kMinBlock);
        c.OnEdge(10 * kMs, false);
        c.OnEdge(10 * kMs + kGapMerge - 1, true);  // tick 一直没来，沿先到
        EXPECT_EQ(1, c.Snapshot().count);
        c.OnTick(10 * kMs + kGapMerge + kMinBlock);
        EXPECT_EQ(1, c.Snapshot().count);          // 仍是同一个物体
        EXPECT_EQ(1, (int)r.Count(Kind::kReblock));   // 被判为空隙
        EXPECT_EQ(999999, r.At(1).gap_us);
        EXPECT_EQ(0, (int)r.Count(Kind::kPassEnd));
    }
    // ② 恰好到窗口 → 先结束再开始（与 tick 是否先到无关）
    {
        IrPassCounter c({kMinBlock, kGapMerge, 0});
        Recorder r(c);
        c.SyncInitial(0, false);
        c.OnEdge(0, true);
        c.OnTick(kMinBlock);
        c.OnEdge(10 * kMs, false);
        c.OnEdge(10 * kMs + kGapMerge, true);      // tick 一直没来
        EXPECT_EQ(1, (int)r.Count(Kind::kPassEnd));
        EXPECT_EQ(0, (int)r.Count(Kind::kReblock));
        EXPECT_EQ(static_cast<int>(IrPassState::kPending), static_cast<int>(c.Snapshot().state));
        EXPECT_EQ(1, (int)r.Count(Kind::kPassStart));   // 第二个物体尚未确认
        c.OnTick(10 * kMs + kGapMerge + kMinBlock);
        EXPECT_EQ(2, c.Snapshot().count);
        EXPECT_EQ(2, (int)r.Count(Kind::kPassStart));
    }
    // ③ 同一序列、出厂冷却（2 s）：上一次"结束"照发，但新经过在冷却内 → 不计数、只抑制
    {
        IrPassCounter c({kMinBlock, kGapMerge});
        Recorder r(c);
        c.SyncInitial(0, false);
        c.OnEdge(0, true);
        c.OnTick(kMinBlock);
        c.OnEdge(10 * kMs, false);
        c.OnEdge(10 * kMs + kGapMerge, true);
        EXPECT_EQ(1, (int)r.Count(Kind::kPassEnd));
        c.OnTick(10 * kMs + kGapMerge + kMinBlock);
        EXPECT_EQ(1, c.Snapshot().count);
        EXPECT_EQ(1, c.Snapshot().suppressed);
        EXPECT_EQ(1, (int)r.Count(Kind::kPassStart));
        EXPECT_EQ(1, (int)r.Count(Kind::kSuppressed));
    }
}

TEST(IrPassCounter, LongOcclusionIsOnePassAndNeverTimesOut) {
    // 物体在光束里停 3 秒：只能算 1 个，且不能"超时"把它切断
    IrPassCounter c({kMinBlock, kGapMerge});
    c.SyncInitial(0, false);
    c.OnEdge(0, true);
    c.OnTick(kMinBlock);
    EXPECT_EQ(-1, c.NextDeadlineUs());              // 持续遮挡没有到期时刻
    c.OnTick(3 * kSec);                             // 任何 tick 都是空操作
    EXPECT_EQ(1, c.Snapshot().count);
    EXPECT_EQ(static_cast<int>(IrPassState::kBlocked), static_cast<int>(c.Snapshot().state));
    c.OnEdge(3 * kSec, false);
    c.OnTick(3 * kSec + kGapMerge);
    EXPECT_EQ(1, c.Snapshot().count);
    EXPECT_EQ(3000000, c.Snapshot().last_duration_us);
    EXPECT_EQ(3000000, c.Snapshot().last_blocked_us);
}

TEST(IrPassCounter, BlockedAtBootIsNotCounted) {
    IrPassCounter c({kMinBlock, kGapMerge});
    Recorder r(c);
    c.SyncInitial(5 * kMs, true);                   // 开机时光束已被挡住
    EXPECT_EQ(static_cast<int>(IrPassState::kBlocked), static_cast<int>(c.Snapshot().state));
    c.OnEdge(100 * kMs, false);
    c.OnTick(100 * kMs + kGapMerge);                // 恢复畅通 → "结束"但不计数
    EXPECT_EQ(0, c.Snapshot().count);
    EXPECT_EQ(0, c.Snapshot().passes_ended);
    EXPECT_EQ(0, r.At(0).pass_index);
    // 之后的物体正常（⚠ 必须晚于上一次"结束"的 tick 1.1 s，否则时间倒流会被钳位）
    c.OnEdge(1200 * kMs, true);
    c.OnTick(1201 * kMs);
    c.OnEdge(1205 * kMs, false);
    c.OnTick(1205 * kMs + kGapMerge);
    EXPECT_EQ(1, c.Snapshot().count);
    EXPECT_EQ(1, c.Snapshot().passes_ended);
    EXPECT_EQ(5000, c.Snapshot().last_duration_us);
    EXPECT_EQ(1200000, c.Snapshot().last_start_us);
    // 开机遮挡期间的再次遮挡也只是"空隙"，不计数
    IrPassCounter d({kMinBlock, kGapMerge});
    d.SyncInitial(0, true);
    d.OnEdge(1 * kSec, false);
    d.OnEdge(1100 * kMs, true);
    d.OnTick(1100 * kMs + kMinBlock);
    EXPECT_EQ(0, d.Snapshot().count);
}

TEST(IrPassCounter, DuplicateSameLevelEventsAreNoops) {
    // 漏掉中间某个沿、或驱动重同步"再读一次当前电平"：同电平重复事件在任何状态都不得改变结果
    IrPassCounter c({kMinBlock, kGapMerge});
    Recorder r(c);
    c.SyncInitial(0, false);
    c.OnEdge(0, false);                             // 空闲 + 畅通：无事
    c.OnEdge(0, true);
    c.OnEdge(100, true);                            // 重复遮挡
    EXPECT_EQ(static_cast<int>(IrPassState::kPending), static_cast<int>(c.Snapshot().state));
    c.OnTick(kMinBlock);
    c.OnEdge(1500, true);                           // Blocked + 重复遮挡
    EXPECT_EQ(static_cast<int>(IrPassState::kBlocked), static_cast<int>(c.Snapshot().state));
    c.OnEdge(5 * kMs, false);
    c.OnEdge(6 * kMs, false);                       // Clearing + 重复畅通：结束时刻不变
    EXPECT_EQ(5 * kMs + kGapMerge, c.NextDeadlineUs());
    c.OnEdge(6 * kMs, true);
    c.OnEdge(6500, true);                           // Pending + 重复遮挡
    c.OnEdge(6800, false);                          // 300 µs → 毛刺
    EXPECT_EQ(static_cast<int>(IrPassState::kClearing), static_cast<int>(c.Snapshot().state));
    EXPECT_EQ(5 * kMs + kGapMerge, c.NextDeadlineUs());
    c.OnTick(5 * kMs + kGapMerge);
    EXPECT_EQ(1, c.Snapshot().count);
    EXPECT_EQ(5000, c.Snapshot().last_duration_us);
    EXPECT_EQ(0, c.Snapshot().last_gaps);
    EXPECT_EQ(3, (int)r.size());                    // Start / Glitch / End
}

TEST(IrPassCounter, InvalidParamsFallBackToSafeValues) {
    // 冷却显式给 0：本用例的两个"物体"只隔 3 µs，测的是兜底不是冷却（出厂冷却 2 s 下第二个必被抑制）
    IrPassCounter c({0, 0, 0});
    EXPECT_EQ(0, c.min_block_us());
    EXPECT_EQ(1, c.gap_merge_us());
    IrPassCounter d({-5, -7, -9});
    EXPECT_EQ(0, d.min_block_us());
    EXPECT_EQ(1, d.gap_merge_us());
    EXPECT_EQ(0, d.cooldown_us());                    // 负数冷却兜底为 0（关闭）
    // 不应"每次都被吞"：0 µs 的遮挡立即确认；1 µs 后再遮挡就是新物体
    c.SyncInitial(0, false);
    c.OnEdge(0, true);
    c.OnEdge(1, false);                             // ≥ 0 → 确认 Start#1
    EXPECT_EQ(1, c.Snapshot().count);
    c.OnEdge(3, true);                              // 畅通 2 µs ≥ 1 µs → End#1，再 Pending
    EXPECT_EQ(1, c.Snapshot().count);
    c.OnTick(4);
    EXPECT_EQ(2, c.Snapshot().count);
}

TEST(IrPassCounter, NextDeadlineFollowsState) {
    IrPassCounter c({kMinBlock, kGapMerge});
    c.SyncInitial(0, false);
    EXPECT_EQ(-1, c.NextDeadlineUs());              // Idle
    c.OnEdge(0, true);
    EXPECT_EQ(kMinBlock, c.NextDeadlineUs());       // Pending
    c.OnTick(kMinBlock);
    EXPECT_EQ(-1, c.NextDeadlineUs());              // Blocked
    c.OnEdge(2000, false);
    EXPECT_EQ(2000 + kGapMerge, c.NextDeadlineUs());   // Clearing
    c.OnTick(2000 + kGapMerge);
    EXPECT_EQ(-1, c.NextDeadlineUs());              // 回到 Idle
}

TEST(IrPassCounter, EarlyTickInPendingIsNoop) {
    IrPassCounter c({kMinBlock, kGapMerge});
    Recorder r(c);
    c.SyncInitial(0, false);
    c.OnEdge(0, true);
    c.OnTick(kMinBlock - 1);                        // 早到 1 µs
    EXPECT_EQ(0, (int)r.size());
    EXPECT_EQ(0, c.Snapshot().count);
    EXPECT_EQ(static_cast<int>(IrPassState::kPending), static_cast<int>(c.Snapshot().state));
    c.OnTick(kMinBlock);                            // 恰好到点
    EXPECT_EQ(1, (int)r.size());
    EXPECT_EQ(1, c.Snapshot().count);
}

TEST(IrPassCounter, TimeGoingBackwardIsClampedToLastTime) {
    // 多来源时间戳（ISR / 控制台注入 / tick）交错时可能出现"倒流"：按上次时刻处理，不能产生负时长
    IrPassCounter c({kMinBlock, kGapMerge});
    Recorder r(c);
    c.SyncInitial(0, false);
    c.OnEdge(10 * kMs, true);
    c.OnEdge(9 * kMs, false);                       // 倒流 → 视作 10 ms：时长 0 → 毛刺
    EXPECT_EQ(1, c.Snapshot().glitches);
    EXPECT_EQ(static_cast<int>(IrPassState::kIdle), static_cast<int>(c.Snapshot().state));
    c.OnEdge(9500, true);                           // 倒流 → 视作 10 ms 开始
    c.OnTick(11 * kMs);
    EXPECT_EQ(1, c.Snapshot().count);
    EXPECT_EQ(static_cast<int>(Kind::kPassStart), static_cast<int>(r.At(1).kind));
    c.OnEdge(12 * kMs, false);
    c.OnTick(12 * kMs + kGapMerge);
    EXPECT_EQ(10000, c.Snapshot().last_start_us);   // 开始时刻 = 10 ms（倒流被钳到上次时刻）
    EXPECT_EQ(2000, c.Snapshot().last_duration_us); // 不得出现负时长
}

TEST(IrPassCounter, ResetClearsCountAndStatsButKeepsState) {
    IrPassCounter c({kMinBlock, kGapMerge});
    c.SyncInitial(0, false);
    c.OnEdge(0, true);
    c.OnTick(kMinBlock);
    c.OnEdge(5 * kMs, false);                       // Clearing 中
    c.Reset();
    EXPECT_EQ(0, c.Snapshot().count);
    EXPECT_EQ(0, c.Snapshot().passes_ended);
    EXPECT_EQ(0, c.Snapshot().longest_pass_us);
    EXPECT_EQ(static_cast<int>(IrPassState::kClearing), static_cast<int>(c.Snapshot().state));
    EXPECT_EQ(5 * kMs + kGapMerge, c.NextDeadlineUs());   // 进行中的经过照常收尾
    c.OnTick(5 * kMs + kGapMerge);
    EXPECT_EQ(0, c.Snapshot().count);
    EXPECT_EQ(1, c.Snapshot().passes_ended);
    c.OnEdge(2 * kSec, true);
    c.OnTick(2 * kSec + kMinBlock);
    EXPECT_EQ(1, c.Snapshot().count);               // 清零后重新从 1 计
}

TEST(IrPassCounter, WorksWithoutCallback) {
    IrPassCounter c({kMinBlock, kGapMerge});
    c.SyncInitial(0, false);
    c.OnEdge(0, true);
    c.OnTick(kMinBlock);
    c.OnEdge(20 * kMs, false);
    c.OnTick(20 * kMs + kGapMerge);
    EXPECT_EQ(1, c.Snapshot().count);
    EXPECT_EQ(static_cast<int>(IrPassState::kIdle), static_cast<int>(c.Snapshot().state));
}

// ============================================================================
// 参数可配置（设计 specs/2026-11-28-ir-params-ui.md §1）
// ============================================================================
TEST(IrPassCounter, ParamCheckBounds) {
    // 闭区间边界
    EXPECT_EQ(static_cast<int>(IrParamIssue::kOk), static_cast<int>(IrParamsCheck(0, 100000)));
    EXPECT_EQ(static_cast<int>(IrParamIssue::kOk), static_cast<int>(IrParamsCheck(100000, 10000000)));
    EXPECT_EQ(static_cast<int>(IrParamIssue::kOk), static_cast<int>(IrParamsCheck(1000, 1000000)));
    // 范围：先查 min_block，再查 gap_merge
    EXPECT_EQ(static_cast<int>(IrParamIssue::kMinBlockRange), static_cast<int>(IrParamsCheck(-1, 1000000)));
    EXPECT_EQ(static_cast<int>(IrParamIssue::kMinBlockRange), static_cast<int>(IrParamsCheck(100001, 1000000)));
    EXPECT_EQ(static_cast<int>(IrParamIssue::kGapRange), static_cast<int>(IrParamsCheck(1000, 99999)));
    EXPECT_EQ(static_cast<int>(IrParamIssue::kGapRange), static_cast<int>(IrParamsCheck(1000, 10000001)));
    // 关系：min 必须 < gap（相等也不行：否则"确认"永远晚于"结束"）。
    // 两者都在范围内时，唯一能违反关系的点就是上边界相等（min 上限 == gap 下限 == 100 ms）
    EXPECT_EQ(static_cast<int>(IrParamIssue::kMinNotLess), static_cast<int>(IrParamsCheck(100000, 100000)));
    // 范围先于关系：gap 本身越界时先报范围（哪怕 min 也 ≥ gap）
    EXPECT_EQ(static_cast<int>(IrParamIssue::kGapRange), static_cast<int>(IrParamsCheck(2000, 1000)));
    EXPECT_EQ(static_cast<int>(IrParamIssue::kGapRange), static_cast<int>(IrParamsCheck(5000, 3000)));
    EXPECT_EQ(static_cast<int>(IrParamIssue::kMinBlockRange), static_cast<int>(IrParamsCheck(-1, 10)));
    // 文本非空
    for (int i = 0; i <= static_cast<int>(IrParamIssue::kMinNotLess); ++i) {
        const char* t = IrParamIssueText(static_cast<IrParamIssue>(i));
        EXPECT_TRUE(t != nullptr && t[0] != '\0');
    }
    for (int i = 0; i <= static_cast<int>(IrPassState::kClearing); ++i) {
        const char* t = IrStateName(static_cast<IrPassState>(i));
        EXPECT_TRUE(t != nullptr && t[0] != '\0');
    }
}

TEST(IrPassCounter, SetParamsAppliesImmediately) {
    IrPassCounter c({kMinBlock, kGapMerge, 0});        // 冷却关闭：本用例测 SetParams 即时生效（第二次经过在 400 ms）
    EXPECT_EQ(kMinBlock, c.min_block_us());
    EXPECT_EQ(kGapMerge, c.gap_merge_us());
    EXPECT_EQ(0, c.cooldown_us());
    c.SyncInitial(0, false);
    c.OnEdge(0, true);
    c.OnTick(kMinBlock);                 // Start#1
    c.OnEdge(5 * kMs, false);            // Clearing
    EXPECT_EQ(5 * kMs + kGapMerge, c.NextDeadlineUs());
    // 窗口改成 300 ms：进行中的经过按新窗口结束
    EXPECT_TRUE(c.SetParams(kMinBlock, 300 * kMs));
    EXPECT_EQ(300 * kMs, c.gap_merge_us());
    EXPECT_EQ(5 * kMs + 300 * kMs, c.NextDeadlineUs());
    c.OnTick(5 * kMs + 300 * kMs);
    EXPECT_EQ(1, c.Snapshot().count);
    EXPECT_EQ(1, c.Snapshot().passes_ended);
    EXPECT_EQ(static_cast<int>(IrPassState::kIdle), static_cast<int>(c.Snapshot().state));
    // 最短有效遮挡改成 200 µs：0.5 ms 的脉冲从"毛刺"变成"真遮挡"
    EXPECT_TRUE(c.SetParams(200, 300 * kMs));
    EXPECT_EQ(200, c.min_block_us());
    c.OnEdge(400 * kMs, true);
    c.OnEdge(400 * kMs + 500, false);    // 500 µs ≥ 200 → Start#2
    EXPECT_EQ(2, c.Snapshot().count);
}

TEST(IrPassCounter, SetParamsRejectsInvalidAndKeepsOld) {
    IrPassCounter c({kMinBlock, kGapMerge});
    EXPECT_FALSE(c.SetParams(kMinBlock, 3000));             // 窗口低于下限
    EXPECT_FALSE(c.SetParams(-1, kGapMerge));               // 最短遮挡为负
    EXPECT_FALSE(c.SetParams(2000000, 3000000));            // 最短遮挡超上限
    EXPECT_FALSE(c.SetParams(300 * kMs, 300 * kMs));        // min == gap
    EXPECT_FALSE(c.SetParams(400 * kMs, 300 * kMs));        // min > gap
    EXPECT_EQ(kMinBlock, c.min_block_us());                 // 一个都没改成
    EXPECT_EQ(kGapMerge, c.gap_merge_us());
}

// ============================================================================
// 冷却（specs/2026-12-04-ir-cooldown.md）：上一次被确认的新经过开始后 cooldown 内的
// 新经过不计数、只累加 suppressed，并以它为新的冷却基准。
// ============================================================================
namespace {
constexpr int64_t kCooldown = 2 * kSec;   // 出厂冷却 2 s

/// 一次 5 ms 的经过：返回首次遮挡时刻
int64_t Pass(IrPassCounter& c, int64_t t0) {
    c.OnEdge(t0, true);
    c.OnTick(t0 + 5 * kMs);        // 仍遮挡且 ≥ min_block → 确认
    c.OnEdge(t0 + 5 * kMs, false);
    c.OnTick(t0 + 5 * kMs + kGapMerge);   // 畅通满窗口 → 结束
    return t0;
}
}  // namespace

TEST(IrPassCounter, FactoryCooldownIsTwoSeconds) {
    IrPassCounter c({kMinBlock, kGapMerge});
    EXPECT_EQ(2000000, c.cooldown_us());
    EXPECT_EQ(2000000, IrDetectParams{}.cooldown_us);
    EXPECT_EQ(0, c.Snapshot().suppressed);
}

TEST(IrPassCounter, PassInsideCooldownIsSuppressedAndRenewsBase) {
    IrPassCounter c({kMinBlock, kGapMerge, kCooldown});
    Recorder r(c);
    c.SyncInitial(0, false);
    Pass(c, 10 * kMs);
    EXPECT_EQ(1, c.Snapshot().count);

    // 1.5 s 后：在冷却内（距上次开始 1.5 s < 2 s）→ 不计数、抑制 +1、发 kSuppressed
    Pass(c, 1510 * kMs);
    EXPECT_EQ(1, c.Snapshot().count);
    EXPECT_EQ(1, c.Snapshot().suppressed);
    EXPECT_EQ(1, (int)r.Count(Kind::kSuppressed));
    // 事件序列：Start#1 / End#1 / Suppressed / End(序号 0)
    EXPECT_EQ(4, (int)r.size());
    EXPECT_EQ(Kind::kSuppressed, r.At(2).kind);
    EXPECT_EQ(0, r.At(2).pass_index);                       // 与"开机前已遮挡"同样序号 0
    EXPECT_EQ(5000, r.At(2).duration_us);
    EXPECT_EQ(0, r.At(3).pass_index);                       // 被抑制经过的结束事件序号也是 0
    EXPECT_EQ(1, c.Snapshot().passes_ended);                // 被抑制的不进经过统计
    EXPECT_EQ(5000, c.Snapshot().last_duration_us);        // last_ 仍是上次**被计数**的经过（5 ms）

    // 基准已续到 1510 ms：再过 1.5 s（距第一次 3.0 s > 2 s）仍在冷却 → 再抑制
    Pass(c, 3010 * kMs);
    EXPECT_EQ(1, c.Snapshot().count);
    EXPECT_EQ(2, c.Snapshot().suppressed);
    EXPECT_EQ(2, (int)r.Count(Kind::kSuppressed));
}

TEST(IrPassCounter, PassAfterCooldownCountsAgain) {
    IrPassCounter c({kMinBlock, kGapMerge, kCooldown});
    Recorder r(c);
    Pass(c, 0);                                               // 结束 tick 在 1005 ms
    Pass(c, 1100 * kMs);                                      // 抑制，基准 = 1100 ms
    EXPECT_EQ(1, c.Snapshot().suppressed);
    Pass(c, 1100 * kMs + kCooldown - 1);                      // 差 1 µs 到期 → 仍抑制，基准 = 3099 ms
    EXPECT_EQ(1, c.Snapshot().count);
    EXPECT_EQ(2, c.Snapshot().suppressed);
    Pass(c, 1100 * kMs + 2 * kCooldown - 1);                  // 距上一个基准恰好 2 s → 计数
    EXPECT_EQ(2, c.Snapshot().count);
    EXPECT_EQ(2, c.Snapshot().passes_ended);
    EXPECT_EQ(2, (int)r.Count(Kind::kSuppressed));          // 第 2、3 次被抑制
    EXPECT_EQ(2, (int)r.Count(Kind::kPassStart));
    EXPECT_EQ(2, r.At(6).pass_index);                       // 第 2 个 kPassStart 序号 2（Start/End/Supp/End/Supp/End/Start）
}

TEST(IrPassCounter, ZeroCooldownNeverSuppresses) {
    IrPassCounter c({kMinBlock, kGapMerge, 0});
    Recorder r(c);
    Pass(c, 0);
    Pass(c, 1100 * kMs);                                    // 冷却 0 → 照常计数（旧行为）
    Pass(c, 2200 * kMs);
    EXPECT_EQ(3, c.Snapshot().count);
    EXPECT_EQ(0, c.Snapshot().suppressed);
    EXPECT_EQ(0, (int)r.Count(Kind::kSuppressed));
    // 负数兜底为 0
    IrPassCounter n({kMinBlock, kGapMerge, -5});
    EXPECT_EQ(0, n.cooldown_us());
}

TEST(IrPassCounter, GapInsideSuppressedPassIsNotANewPass) {
    IrPassCounter c({kMinBlock, kGapMerge, kCooldown});
    Recorder r(c);
    Pass(c, 0);
    c.OnEdge(1100 * kMs, true);                            // 须在上一次结束 tick（1005 ms）之后
    c.OnTick(1105 * kMs);                                   // 抑制（基准 1100 ms）
    c.OnEdge(1105 * kMs, false);
    c.OnEdge(1120 * kMs, true);                             // 15 ms 空隙：同一经过
    c.OnTick(1125 * kMs);
    c.OnEdge(1125 * kMs, false);
    c.OnTick(1125 * kMs + kGapMerge);
    EXPECT_EQ(1, c.Snapshot().count);
    EXPECT_EQ(1, c.Snapshot().suppressed);
    EXPECT_EQ(1, (int)r.Count(Kind::kSuppressed));          // 空隙里的再次遮挡不会再判一次冷却
    EXPECT_EQ(1, (int)r.Count(Kind::kReblock));             // 空隙照常发事件，不受冷却影响
    EXPECT_EQ(2, (int)r.Count(Kind::kPassEnd));             // 两次经过各结束一次（被抑制的也结束，序号 0）
}

TEST(IrPassCounter, ResetKeepsCooldownBaseAndClearsSuppressed) {
    IrPassCounter c({kMinBlock, kGapMerge, kCooldown});
    Pass(c, 0);
    Pass(c, 1100 * kMs);                                     // 抑制，基准 = 1100 ms（上一次结束 tick 在 1005 ms，须在其后）
    EXPECT_EQ(1, c.Snapshot().suppressed);
    c.Reset();
    EXPECT_EQ(0, c.Snapshot().count);
    EXPECT_EQ(0, c.Snapshot().suppressed);
    Pass(c, 2400 * kMs);                                    // 基准（1100 ms）保留：1.3 s < 2 s → 仍抑制
    EXPECT_EQ(0, c.Snapshot().count);
    EXPECT_EQ(1, c.Snapshot().suppressed);
    // SyncInitial 清空基准
    c.SyncInitial(2450 * kMs, false);
    Pass(c, 2500 * kMs);
    EXPECT_EQ(1, c.Snapshot().count);
}

TEST(IrPassCounter, SetCooldownAppliesImmediatelyAndRejectsInvalid) {
    IrPassCounter c({kMinBlock, kGapMerge, 0});
    EXPECT_FALSE(c.SetCooldownUs(-1));
    EXPECT_FALSE(c.SetCooldownUs(60000001));
    EXPECT_EQ(0, c.cooldown_us());
    Pass(c, 0);
    EXPECT_TRUE(c.SetCooldownUs(10 * kSec));                // 基准是 0：之后都算冷却内
    Pass(c, 1100 * kMs);                                     // 基准是 0：在 10 s 冷却内 → 抑制
    EXPECT_EQ(1, c.Snapshot().count);
    EXPECT_EQ(1, c.Snapshot().suppressed);
}

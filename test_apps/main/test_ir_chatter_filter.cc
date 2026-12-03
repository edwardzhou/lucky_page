// IrChatterFilter 单测：红外"抖动轮询跟踪"纯逻辑（驱动 PollCb 用）。
//
// 背景（specs/2026-12-03-ir-chatter-poll.md）：真实物体边缘让 LM393 比较器在阈值附近振荡，
// 旧方案"关中断退避"把整段真实遮挡丢掉（真机：手扫 10 s、33 个真实遮挡段、计数 0）。
// 新方案：抖动期间 1 ms 轮询 —— 任意遮挡样本=遮挡；从首个高样本起连续 ≥3 ms 高才确认畅通
// （1 ms 轮询下 = 4 个连续高样本，距最后一个低样本 4 ms）；连续畅通 ≥20 ms = quiet。
#include <utility>
#include <vector>

#include "ir_chatter_filter.h"
#include "lucky_test.h"

namespace {
constexpr int64_t kMs = 1000;
constexpr int64_t kClearConfirm = 3 * kMs;
constexpr int64_t kQuiet = 20 * kMs;

using Seq = std::vector<std::pair<bool, int>>;   // (遮挡?, 毫秒数)，按 1 ms 步进展开

struct Trace {
    std::vector<bool> blocked;
    std::vector<bool> quiet;
    std::vector<bool> clear_confirmed;
    std::vector<int64_t> t;
};

Trace Run(const Seq& seq) {
    Trace tr;
    IrChatterFilter f(kClearConfirm, kQuiet);
    f.Reset(0);
    int64_t t = 0;
    for (const auto& p : seq) {
        for (int i = 0; i < p.second; ++i) {
            const IrChatterFilter::Out o = f.OnSample(p.first, t * kMs);   // t 以 ms 计，传入换算成 µs
            tr.blocked.push_back(o.blocked);
            tr.quiet.push_back(o.quiet);
            tr.clear_confirmed.push_back(o.clear_confirmed);
            tr.t.push_back(t * kMs);
            EXPECT_EQ(o.blocked ? 1 : 0, f.blocked() ? 1 : 0);   // 输出与查询一致
            ++t;
        }
    }
    return tr;
}
int FirstIdx(const std::vector<bool>& v) {
    for (size_t i = 0; i < v.size(); ++i) if (v[i]) return (int)i;
    return -1;
}
int Count(const std::vector<bool>& v) {
    int n = 0;
    for (size_t i = 0; i < v.size(); ++i) n += v[i] ? 1 : 0;
    return n;
}
}  // namespace

TEST(IrChatterFilter, IdleLineGoesQuietAfter20ms) {
    const Trace tr = Run({{false, 25}});
    EXPECT_EQ(-1, FirstIdx(tr.blocked));
    EXPECT_EQ(-1, FirstIdx(tr.clear_confirmed));     // 本来就畅通：不产生"确认畅通"事件
    EXPECT_EQ(20, FirstIdx(tr.quiet));               // 首个高样本 t=0 → t=20 ms 起 quiet
    EXPECT_EQ(20 * kMs, static_cast<int>(tr.t[20]));
}

TEST(IrChatterFilter, SingleLowSampleMeansBlockedThenClears3msAfterFirstHigh) {
    // 畅通 5 → 遮挡 1 个样本 → 畅通
    const Trace tr = Run({{false, 5}, {true, 1}, {false, 30}});
    EXPECT_EQ(5, FirstIdx(tr.blocked));              // t=5 的低样本立即判遮挡
    EXPECT_EQ(9, FirstIdx(tr.clear_confirmed));      // 首个高样本 t=6 → t-6 ≥ 3 → t=9 确认畅通
    EXPECT_EQ(0, static_cast<int>(tr.blocked[9]));
    // 遮挡段 t=5 → t=9 共 4 ms ≥ 最短遮挡 1 ms（状态机按真遮挡处理，不当毛刺）
    EXPECT_EQ(4 * kMs, static_cast<int>(tr.t[9] - tr.t[5]));
    EXPECT_EQ(26, FirstIdx(tr.quiet));               // 6 + 20 = 26
}

TEST(IrChatterFilter, ChatterEveryOtherSampleStaysBlocked) {
    // 低/高交替 30 个周期（每周期 2 ms）：整体是一段连续遮挡，从未确认畅通
    Seq s;
    for (int i = 0; i < 30; ++i) { s.push_back({true, 1}); s.push_back({false, 1}); }
    s.push_back({false, 30});
    const Trace tr = Run(s);
    EXPECT_EQ(0, FirstIdx(tr.blocked));
    for (int i = 0; i < 60; ++i) EXPECT_EQ(1, static_cast<int>(tr.blocked[i]));   // 交替期间恒遮挡
    EXPECT_EQ(62, FirstIdx(tr.clear_confirmed));      // 最后一个低 t=58；高从 t=59 → t=62 确认
    EXPECT_EQ(0, static_cast<int>(tr.clear_confirmed[59]) + static_cast<int>(tr.clear_confirmed[60]) +
                 static_cast<int>(tr.clear_confirmed[61]));
    EXPECT_EQ(79, FirstIdx(tr.quiet));               // 59 + 20
}

TEST(IrChatterFilter, ThreeHighSamplesDoNotClearButFourDo) {
    // 遮挡 1 / 高 3（距首高仅 2 ms，不够）/ 遮挡 1 / 高 4（距首高 3 ms，够）/ 遮挡 1 / 畅通
    // 时间轴：低 t=0；高 t=1,2,3；低 t=4；高 t=5..8；低 t=9；高 t=10..39
    const Trace tr = Run({{true, 1}, {false, 3}, {true, 1}, {false, 4}, {true, 1}, {false, 30}});
    EXPECT_EQ(2, Count(tr.clear_confirmed));         // t=8 与 t=13 各一次
    EXPECT_EQ(8, FirstIdx(tr.clear_confirmed));
    EXPECT_EQ(1, static_cast<int>(tr.blocked[7]));   // t=7：距首高(5) 2 ms，仍遮挡
    EXPECT_EQ(0, static_cast<int>(tr.blocked[8]));   // t=8：满 3 ms，确认畅通
    EXPECT_EQ(1, static_cast<int>(tr.blocked[9]));   // t=9 又低 → 立即遮挡
    EXPECT_EQ(30, FirstIdx(tr.quiet));               // 末段高从 t=10 → +20
}

TEST(IrChatterFilter, TwoBurstsSeparatedBy4msHighAreTwoBlockedRuns) {
    // 抖动 4 ms → 高 4 ms → 抖动 4 ms → 畅通
    const Trace tr = Run({{true, 4}, {false, 4}, {true, 4}, {false, 30}});
    EXPECT_EQ(2, Count(tr.clear_confirmed));         // 中间一次（t=7）、结尾一次（t=15）
    EXPECT_EQ(7, FirstIdx(tr.clear_confirmed));
    EXPECT_EQ(1, static_cast<int>(tr.blocked[6]));
    EXPECT_EQ(0, static_cast<int>(tr.blocked[7]));
    EXPECT_EQ(1, static_cast<int>(tr.blocked[8]));   // t=8 再次低 → 立即判遮挡
    EXPECT_EQ(32, FirstIdx(tr.quiet));               // 末段高从 t=12 → +20
}

TEST(IrChatterFilter, LastClearDoesNotAdvanceDuringChatter) {
    IrChatterFilter f(kClearConfirm, kQuiet);
    const int64_t t0 = 1000 * kMs;
    f.Reset(t0);
    EXPECT_EQ(1000 * kMs, static_cast<int>(f.last_clear_us()));
    int64_t t = t0;
    for (int i = 0; i < 6001; ++i, t += kMs) {       // 抖动 6 s（6001 个样本：以"低"结尾，连续高从之后起算）
        f.OnSample((i % 2) == 0, t);
        EXPECT_EQ(1000 * kMs, static_cast<int>(f.last_clear_us()));
    }
    for (int i = 0; i < 3; ++i, t += kMs) f.OnSample(false, t);   // 3 个高：距首高 2 ms，不够
    EXPECT_EQ(1000 * kMs, static_cast<int>(f.last_clear_us()));
    f.OnSample(false, t);                            // 第 4 个高：确认畅通
    EXPECT_EQ(static_cast<int>(t), static_cast<int>(f.last_clear_us()));
    EXPECT_EQ(0, f.blocked() ? 1 : 0);
}

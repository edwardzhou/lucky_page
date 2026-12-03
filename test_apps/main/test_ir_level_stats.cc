// IrLevelStats 单测：红外引脚高速采样的电平统计纯逻辑（串口 `ir mon` 用）。
//
// 用途：把「线上真在抖」和「ESP32 读错」分开 —— 万用表只看平均值（3.1 V 里夹着 2% 的窄低脉冲它看不出来），
// 这里按固定周期采样后给出：低电平占比 / 跳变次数 / 最长低、高 / 低脉冲宽度分桶 / 结束时是否仍为低。
#include <vector>

#include "ir_level_stats.h"
#include "lucky_test.h"

namespace {
constexpr int64_t kPeriodUs = 50;   // 20 kHz

IrLevelStats Run(const std::vector<int>& seq) {   // 1 = 遮挡电平，0 = 畅通
    IrLevelStatsAccum a(kPeriodUs);
    for (int v : seq) a.Feed(v != 0);
    return a.Finish();
}
std::vector<int> Rep(int n, int v) { return std::vector<int>((size_t)n, v); }
std::vector<int> Cat(const std::vector<int>& a, const std::vector<int>& b) {
    std::vector<int> r = a;
    r.insert(r.end(), b.begin(), b.end());
    return r;
}
}  // namespace

TEST(IrLevelStats, AllClearHasNoEdges) {
    const IrLevelStats s = Run(Rep(100, 0));
    EXPECT_EQ(100, static_cast<int>(s.samples));
    EXPECT_EQ(0, static_cast<int>(s.low_samples));
    EXPECT_EQ(0, static_cast<int>(s.transitions));
    EXPECT_EQ(0, static_cast<int>(s.low_pulses));
    EXPECT_EQ(100 * kPeriodUs, static_cast<int>(s.longest_high_us));
    EXPECT_EQ(0, static_cast<int>(s.longest_low_us));
    EXPECT_EQ(0, static_cast<int>(s.open_low_us));
}

TEST(IrLevelStats, CleanBlockCountsOnePulseInItsBin) {
    // 畅通 40 → 遮挡 20（= 1000 µs）→ 畅通 40
    const IrLevelStats s = Run(Cat(Cat(Rep(40, 0), Rep(20, 1)), Rep(40, 0)));
    EXPECT_EQ(100, static_cast<int>(s.samples));
    EXPECT_EQ(20, static_cast<int>(s.low_samples));
    EXPECT_EQ(2, static_cast<int>(s.transitions));
    EXPECT_EQ(1, static_cast<int>(s.low_pulses));
    EXPECT_EQ(20 * kPeriodUs, static_cast<int>(s.longest_low_us));
    EXPECT_EQ(40 * kPeriodUs, static_cast<int>(s.longest_high_us));
    EXPECT_EQ(0, static_cast<int>(s.open_low_us));
    EXPECT_EQ(0, static_cast<int>(s.bins[0]));   // ≤100 µs
    EXPECT_EQ(0, static_cast<int>(s.bins[1]));   // ≤500 µs
    EXPECT_EQ(1, static_cast<int>(s.bins[2]));   // ≤2 ms  ← 1000 µs 落这里
    EXPECT_EQ(0, static_cast<int>(s.bins[3]));
}

TEST(IrLevelStats, ChatterIsHalfLowManyNarrowPulses) {
    // 1/1 交替 50 个周期：比较器振荡的典型形态
    std::vector<int> seq;
    for (int i = 0; i < 50; ++i) { seq.push_back(1); seq.push_back(0); }
    const IrLevelStats s = Run(seq);
    EXPECT_EQ(100, static_cast<int>(s.samples));
    EXPECT_EQ(50, static_cast<int>(s.low_samples));
    EXPECT_EQ(99, static_cast<int>(s.transitions));
    EXPECT_EQ(50, static_cast<int>(s.low_pulses));
    EXPECT_EQ(kPeriodUs, static_cast<int>(s.longest_low_us));
    EXPECT_EQ(50, static_cast<int>(s.bins[0]));   // 每个 50 µs → ≤100 µs 桶
}

TEST(IrLevelStats, MixedWidthsGoToTheirOwnBins) {
    // 毛刺 1 样本(50µs) / 遮挡 30 样本(1.5ms) / 遮挡 400 样本(20ms)，之间各隔 10 个畅通样本
    std::vector<int> seq = Cat(Rep(10, 0), Rep(1, 1));
    seq = Cat(Cat(seq, Rep(10, 0)), Rep(30, 1));
    seq = Cat(Cat(seq, Rep(10, 0)), Rep(400, 1));
    seq = Cat(seq, Rep(10, 0));
    const IrLevelStats s = Run(seq);
    EXPECT_EQ(3, static_cast<int>(s.low_pulses));
    EXPECT_EQ(6, static_cast<int>(s.transitions));
    EXPECT_EQ(1, static_cast<int>(s.bins[0]));   // 50 µs
    EXPECT_EQ(1, static_cast<int>(s.bins[2]));   // 1.5 ms ≤ 2 ms
    EXPECT_EQ(1, static_cast<int>(s.bins[4]));   // 20 ms ≤ 100 ms
    EXPECT_EQ(400 * kPeriodUs, static_cast<int>(s.longest_low_us));
}

TEST(IrLevelStats, EndWhileBlockedReportsOpenSegment) {
    const IrLevelStats s = Run(Cat(Rep(10, 0), Rep(12, 1)));
    EXPECT_EQ(0, static_cast<int>(s.low_pulses));      // 未闭合的段不计入脉冲/分桶
    EXPECT_EQ(1, static_cast<int>(s.transitions));
    EXPECT_EQ(12 * kPeriodUs, static_cast<int>(s.open_low_us));
    EXPECT_EQ(12 * kPeriodUs, static_cast<int>(s.longest_low_us));   // 但"最长低"要如实反映
}

TEST(IrLevelStats, LongestHighSpansAcrossGaps) {
    // 畅通 5 / 遮挡 1 / 畅通 30 / 遮挡 1 / 畅通 7
    std::vector<int> seq = Cat(Cat(Cat(Cat(Rep(5, 0), Rep(1, 1)), Rep(30, 0)), Rep(1, 1)), Rep(7, 0));
    const IrLevelStats s = Run(seq);
    EXPECT_EQ(30 * kPeriodUs, static_cast<int>(s.longest_high_us));
    EXPECT_EQ(0, static_cast<int>(s.open_low_us));
}

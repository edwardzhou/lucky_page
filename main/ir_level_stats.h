#ifndef _IR_LEVEL_STATS_H_
#define _IR_LEVEL_STATS_H_

#include <cstdint>

/// 红外引脚高速采样的电平统计（纯逻辑，串口 `ir mon` 用）。
///
/// 目的：把「线上真在抖」和「读数/判定问题」分开。万用表只看平均值 —— 3.1 V 里夹着
/// 2% 的窄低脉冲它显示不出来；状态机又有最短遮挡过滤。这里对一串按固定周期的采样点
/// 直接统计：遮挡电平占比 / 跳变次数 / 最长遮挡、最长畅通 / 已结束遮挡段的宽度分桶 /
/// 结束时是否仍处在遮挡段。
/// 宽度分桶（宽度 > 上限则进下一桶）：≤0.1 / ≤0.5 / ≤2 / ≤10 / ≤100 / ≤1000 ms / >1000 ms
constexpr int kIrLevelBinCount = 7;
constexpr int64_t kInt64MaxUs = 0x7fffffffffffffffLL;
constexpr int64_t kIrLevelBinUpperUs[kIrLevelBinCount] = {100, 500, 2000, 10000, 100000, 1000000, kInt64MaxUs};

struct IrLevelStats {
    int64_t samples = 0;          ///< 采样点总数
    int64_t low_samples = 0;  ///< 遮挡电平的采样点数（占比 = low_samples / samples）
    int64_t transitions = 0;      ///< 电平变化次数（畅通时应为 0）
    int64_t low_pulses = 0;   ///< 已结束的遮挡段数
    int64_t longest_low_us = 0;   ///< 最长一次遮挡（含未闭合段）
    int64_t longest_high_us = 0;     ///< 最长一次畅通
    int64_t open_low_us = 0;      ///< 结束时仍在遮挡的段长度（0 = 结束时畅通；该段不计入 low_pulses/分桶）
    int64_t bins[kIrLevelBinCount] = {};
};

/// 逐点累加器：每个采样点调用一次 `Feed`，最后 `Finish`。
class IrLevelStatsAccum {
public:
    explicit IrLevelStatsAccum(int64_t period_us) : period_us_(period_us) {}

    void Feed(bool blocked);

    IrLevelStats Finish() const;

private:
    void CloseLow(int64_t len_us);
    void CloseHigh(int64_t len_us);

    int64_t period_us_;
    IrLevelStats st_;
    bool have_prev_ = false;
    bool prev_low_ = false;
    int64_t run_ = 0;  ///< 当前连续同电平的样本数
};

#endif  // _IR_LEVEL_STATS_H_

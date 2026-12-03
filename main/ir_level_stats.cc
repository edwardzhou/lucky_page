#include "ir_level_stats.h"

void IrLevelStatsAccum::CloseLow(int64_t len_us) {
    ++st_.low_pulses;
    for (int i = 0; i < kIrLevelBinCount; ++i) {
        if (len_us <= kIrLevelBinUpperUs[i]) {
            ++st_.bins[i];
            return;
        }
    }
    ++st_.bins[kIrLevelBinCount - 1];   // 理论上到不了（末桶上限是 INT64_MAX），兜底
}

void IrLevelStatsAccum::CloseHigh(int64_t len_us) {
    if (len_us > st_.longest_high_us) st_.longest_high_us = len_us;
}

void IrLevelStatsAccum::Feed(bool blocked) {
    ++st_.samples;
    if (blocked) ++st_.low_samples;
    if (!have_prev_) {
        have_prev_ = true;
        prev_low_ = blocked;
        run_ = 1;
        return;
    }
    if (blocked == prev_low_) {
        ++run_;
        return;
    }
    // 电平变化：闭合上一段
    const int64_t len = run_ * period_us_;
    if (prev_low_) {
        if (len > st_.longest_low_us) st_.longest_low_us = len;
        CloseLow(len);
    } else {
        CloseHigh(len);
    }
    ++st_.transitions;
    prev_low_ = blocked;
    run_ = 1;
}

IrLevelStats IrLevelStatsAccum::Finish() const {
    IrLevelStats s = st_;
    if (!have_prev_) return s;
    const int64_t len = run_ * period_us_;
    if (prev_low_) {
        if (len > s.longest_low_us) s.longest_low_us = len;
        s.open_low_us = len;     // 未闭合：不计入 low_pulses / 分桶
    } else {
        if (len > s.longest_high_us) s.longest_high_us = len;
    }
    return s;
}

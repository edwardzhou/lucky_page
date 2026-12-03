#include "ir_chatter_filter.h"

IrChatterFilter::Out IrChatterFilter::OnSample(bool level_blocked, int64_t now_us) {
    Out o{false, false, false};
    if (level_blocked) {
        // 任意低样本 = 遮挡（抖动期间线路大部分时间可能是高，但"出现过低"就说明物体在光束里）
        blocked_ = true;
        high_since_us_ = -1;
        o.blocked = true;
        return o;
    }
    if (high_since_us_ < 0) high_since_us_ = now_us;   // 高段首个样本
    const int64_t high_for = now_us - high_since_us_;
    if (blocked_ && high_for >= clear_confirm_us_) {
        blocked_ = false;
        last_clear_us_ = now_us;
        o.clear_confirmed = true;
    }
    o.blocked = blocked_;
    o.quiet = !blocked_ && high_for >= quiet_us_;
    return o;
}

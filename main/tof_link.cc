// tof_link.cc —— 见 tof_link.h。这里只有"消息 → 视图"的纯逻辑，不含锁/时间源/I/O。
#include "tof_link.h"

void TofTelemetry::Apply(const TofMsg& m) {
    const auto kind = static_cast<TofMsgKind>(m.kind);
    switch (kind) {
        case TofMsgKind::kFrame:
            v_.last_valid = (m.flags & kTofFlagValid) != 0;
            v_.last_mm = v_.last_valid ? m.mm : 0;   // 对外口径：无目标/超量程 = 0
            v_.last_status = m.range_status;
            v_.last_sig_x100 = m.sig_x100;
            v_.last_amb_x100 = m.amb_x100;
            v_.last_spads = m.last_spads;
            v_.last_below = (m.flags & kTofFlagBelow) != 0;
            v_.last_frame_us = m.t_us;
            break;

        case TofMsgKind::kFallStart:
            // ConfirmFall 里 count 与 pass_index 同步 +1 → 事件里的 pass_index 就是新计数
            v_.count = m.count;
            v_.state = static_cast<TofFallState>(m.state);
            v_.last_start_us = m.t_us;
            v_.last_first_mm = m.first_mm;
            v_.last_min_mm = m.min_mm;
            v_.last_frames = m.frames_in_fall;
            break;

        case TofMsgKind::kFallEnd:
            v_.state = TofFallState::kIdle;
            v_.passes_ended = m.passes_ended;
            v_.last_end_us = m.t_us;
            v_.last_duration_us = m.last_duration_us;
            v_.last_first_mm = m.first_mm;
            v_.last_min_mm = m.min_mm;
            v_.last_frames = m.frames_in_fall;
            break;

        case TofMsgKind::kGlitch:
            v_.glitches = m.glitches;
            break;

        case TofMsgKind::kSuppressed:
            v_.suppressed = m.suppressed;
            break;

        case TofMsgKind::kState:
        case TofMsgKind::kStatus:
            v_.ready = (m.flags & kTofFlagReady) != 0;
            v_.stream = (m.flags & kTofFlagStream) != 0;
            v_.degraded = (m.flags & kTofFlagDegraded) != 0;
            v_.cal_fallback = (m.flags & kTofFlagCalFallback) != 0;
            v_.fail_reason = m.fail_reason;
            v_.model_id = m.model_id;
            v_.rev_major = m.rev_major;
            v_.rev_minor = m.rev_minor;
            v_.params = m.params;
            if (kind == TofMsgKind::kStatus) {
                v_.state = static_cast<TofFallState>(m.state);
                v_.count = m.count;
                v_.passes_ended = m.passes_ended;
                v_.glitches = m.glitches;
                v_.suppressed = m.suppressed;
                v_.frames_total = m.frames_total;
                v_.confirm_seen = m.confirm_seen;
                v_.last_start_us = m.last_start_us;
                v_.last_duration_us = m.last_duration_us;
                v_.last_first_mm = m.first_mm;
                v_.last_min_mm = m.min_mm;
                v_.last_frames = m.frames_in_fall;
                v_.i2c_errors = m.i2c_errors;
                v_.i2c_retries = m.i2c_retries;
                v_.queue_overflow = m.queue_overflow;
                v_.stalls = m.stalls;
                v_.recover_fails = m.recover_fails;
                v_.recoveries = m.recoveries;
                v_.ready_hits = m.ready_hits;
                v_.msg_drops = m.msg_drops;
            }
            break;
    }
}

int64_t TofTelemetry::FrameAgeMs(const TofView& v, int64_t now_us) {
    if (v.last_frame_us <= 0) return -1;
    if (now_us <= v.last_frame_us) return 0;
    return (now_us - v.last_frame_us) / 1000;
}

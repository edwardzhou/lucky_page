// TofFallFilter 实现 —— 见 tof_fall_filter.h 的规则 1～7；期望值由 test_tof_fall_filter.cc 锁定
#include "tof_fall_filter.h"

TofParamIssue TofParamsCheck(const TofFallParams& p) {
    if (p.threshold_mm < kTofThresholdMinMm || p.threshold_mm > kTofThresholdMaxMm)
        return TofParamIssue::kThresholdRange;
    if (p.near_mm < kTofNearMinMm || p.near_mm > kTofNearMaxMm || p.near_mm >= p.threshold_mm)
        return TofParamIssue::kNearRange;
    if (p.confirm_frames < kTofConfirmMin || p.confirm_frames > kTofConfirmMax)
        return TofParamIssue::kConfirmRange;
    if (p.cooldown_ms < kTofCooldownMinMs || p.cooldown_ms > kTofCooldownMaxMs)
        return TofParamIssue::kCooldownRange;
    if (p.gap_merge_ms < kTofGapMergeMinMs || p.gap_merge_ms > kTofGapMergeMaxMs)
        return TofParamIssue::kGapRange;
    if (p.min_sig_x100 < kTofMinSigMinX100 || p.min_sig_x100 > kTofMinSigMaxX100)
        return TofParamIssue::kSigRange;
    return TofParamIssue::kOk;
}

const char* TofParamIssueText(TofParamIssue issue) {
    switch (issue) {
        case TofParamIssue::kOk:
            return "参数合法";
        case TofParamIssue::kThresholdRange:
            return "外边界（远）须在 50～2000 mm";
        case TofParamIssue::kNearRange:
            return "内边界（近）须在 0～2000 mm 且小于外边界";
        case TofParamIssue::kConfirmRange:
            return "确认帧数须在 1～10";
        case TofParamIssue::kCooldownRange:
            return "冷却时间须在 0～10000 ms";
        case TofParamIssue::kGapRange:
            return "合并窗口须在 100～10000 ms";
        case TofParamIssue::kSigRange:
            return "回波门限须在 0～20.00 Mcps";
    }
    return "未知问题";
}

bool TofFrameTrusted(int range_status, int mm, int sig_x100, int min_sig_x100) {
    if (range_status != 0) return false;
    if (mm < kTofRangeMinValidMm || mm > kTofRangeMaxValidMm) return false;
    if (min_sig_x100 > 0 && sig_x100 < min_sig_x100) return false;
    return true;
}

const char* TofFallStateName(TofFallState state) {
    switch (state) {
        case TofFallState::kIdle:
            return "畅通";
        case TofFallState::kConfirming:
            return "待确认";
        case TofFallState::kInFall:
            return "下落中";
    }
    return "未知";
}

TofFallFilter::TofFallFilter(const TofFallParams& params) : params_(params) {
    // 驱动层已校验过，这里再兜一次：非法参数回落出厂（与 IrSensor::Start 同款纪律）
    if (TofParamsCheck(params_) != TofParamIssue::kOk) params_ = TofFallParams{};
}

int64_t TofFallFilter::ClampNow(int64_t now_us) {
    if (now_us < last_now_us_) now_us = last_now_us_;
    last_now_us_ = now_us;
    return now_us;
}

void TofFallFilter::SyncInitial(int64_t now_us, bool below) {
    const int64_t now = ClampNow(now_us);
    boot_guard_until_us_ = now + kTofBootGuardUs;
    pass_index_ = 0;
    confirm_seen_ = 0;
    in_fall_frames_ = 0;
    first_mm_ = min_mm_ = 0;
    prev_start_us_ = -1;
    fall_start_us_ = last_frame_us_ = now;
    last_mm_ = 0;
    last_valid_ = false;
    last_below_ = below;
    if (below) {
        state_ = TofFallState::kInFall;   // 序号 0：开机前已在区内，结束即回 Idle，不计数
        in_fall_frames_ = 1;
        deadline_us_ = now + GapUs();
    } else {
        state_ = TofFallState::kIdle;
        deadline_us_ = -1;
    }
}

/// 开一条新的待确认链（Idle 或"上一次刚在 gap 边界结束"都用它）；confirm=1 时首帧即确认
void TofFallFilter::StartChain(int64_t now, int mm) {
    state_ = TofFallState::kConfirming;
    confirm_seen_ = 1;
    fall_start_us_ = last_frame_us_ = now;
    first_mm_ = min_mm_ = mm;
    deadline_us_ = now + GapUs();
    // confirm_frames == 1（现场推荐值，真实落体常只有 1 帧在窗口内）→ **首帧即确认**。
    // 旧实现只在 kConfirming 分支检查帧数，等于把 confirm=1 变成了 2：单帧落体永远数不到
    // （2026-12-02 真机 tofsim drop 首跑 计数 +0，暴露的就是这条路径）。
    if (confirm_seen_ >= params_.confirm_frames) ConfirmFall(now);
}

void TofFallFilter::OnFrame(int64_t now_us, int mm, bool valid) {
    const int64_t now = ClampNow(now_us);
    ++frames_total_;
    last_mm_ = mm;
    last_valid_ = valid;
    const bool below = IsBelow(mm, valid);
    last_below_ = below;

    switch (state_) {
        case TofFallState::kIdle:
            if (below) StartChain(now, mm);
            break;

        case TofFallState::kConfirming:
            if (below) {
                ++confirm_seen_;
                last_frame_us_ = now;
                if (mm < min_mm_) min_mm_ = mm;
                deadline_us_ = now + GapUs();
                if (confirm_seen_ >= params_.confirm_frames) ConfirmFall(now);
            } else {
                BreakConfirming(now);   // 噪声门限：无效帧或窗外帧都算链断（链断前没有计数，不会重复计）
            }
            break;

        case TofFallState::kInFall:
            if (below) {
                if (now - last_frame_us_ >= GapUs()) {
                    // tick 晚到也要对：距上一个窗内帧已 ≥ gap → 上一次在边界处结束，这一帧是新物体
                    // （与 IrPassCounter 的 Clearing 处理同款）
                    EndFall(last_frame_us_ + GapUs());
                    StartChain(now, mm);
                    break;
                }
                ++in_fall_frames_;
                last_frame_us_ = now;
                if (mm < min_mm_) min_mm_ = mm;
                deadline_us_ = now + GapUs();
            }
            // 无效帧 / 窗外帧：只是"这一帧没看到"，不结束、不计数、不延期 ——
            //   用户规则（2026-12-02）：只有 ≥ gap 持续没看到才算物体离开
            break;
    }
}

void TofFallFilter::OnTick(int64_t now_us) {
    const int64_t now = ClampNow(now_us);
    if (deadline_us_ < 0 || now < deadline_us_) return;   // 早到 = 空操作
    if (state_ == TofFallState::kInFall) {
        EndFall(now);                 // 规则 3：静默满 → 结束
    } else if (state_ == TofFallState::kConfirming) {
        BreakConfirming(now);         // 凑不够帧数就静默 → 毛刺
    } else {
        deadline_us_ = -1;
    }
}

bool TofFallFilter::SetParams(const TofFallParams& p) {
    if (TofParamsCheck(p) != TofParamIssue::kOk) return false;
    params_ = p;
    return true;
}

void TofFallFilter::Reset() {
    count_ = 0;
    passes_ended_ = 0;
    glitches_ = 0;
    suppressed_ = 0;
    frames_total_ = 0;
    last_start_us_ = -1;
    last_end_us_ = -1;
    last_ = TofFallEvent{};
    // state_ / deadline_us_ / pass_index_ / prev_start_us_ 不动：不打断进行中的下落，冷却基准保留
}

TofFallSnapshot TofFallFilter::Snapshot() const {
    TofFallSnapshot s;
    s.count = count_;
    s.state = state_;
    s.in_fall_frames = in_fall_frames_;
    s.confirm_seen = confirm_seen_;
    s.last_mm = last_mm_;
    s.last_valid = last_valid_;
    s.last_below = last_below_;
    s.passes_ended = passes_ended_;
    s.last_start_us = last_start_us_;
    s.last_end_us = last_end_us_;
    s.last_duration_us = last_.duration_us;
    s.last_first_mm = last_.first_mm;
    s.last_min_mm = last_.min_mm;
    s.last_frames = last_.frames;
    s.glitches = glitches_;
    s.suppressed = suppressed_;
    s.frames_total = frames_total_;
    s.boot_guard_until_us = boot_guard_until_us_;
    return s;
}

// ---- 私有：三条事件路径 ----

void TofFallFilter::ConfirmFall(int64_t now) {
    state_ = TofFallState::kInFall;
    in_fall_frames_ = confirm_seen_;
    ++pass_index_;
    ++count_;

    const int64_t cooldown_us = static_cast<int64_t>(params_.cooldown_ms) * 1000;
    const bool in_cooldown = prev_start_us_ >= 0 && (now - prev_start_us_) < cooldown_us;
    const bool past_guard = now >= boot_guard_until_us_;

    TofFallEvent e;
    e.kind = TofFallEvent::Kind::kFallStart;
    e.now_us = now;
    e.pass_index = pass_index_;
    e.duration_us = last_frame_us_ - fall_start_us_;
    e.first_mm = first_mm_;
    e.min_mm = min_mm_;
    e.frames = static_cast<int>(in_fall_frames_);
    e.want_trigger = params_.trigger && past_guard && !in_cooldown;   // 规则 4、5
    prev_start_us_ = now;
    Emit(e);

    if (in_cooldown) {
        ++suppressed_;
        TofFallEvent s;
        s.kind = TofFallEvent::Kind::kSuppressedCooldown;
        s.now_us = now;
        s.pass_index = pass_index_;
        s.frames = e.frames;
        Emit(s);
    }
}

void TofFallFilter::EndFall(int64_t now) {
    TofFallEvent e;
    e.kind = TofFallEvent::Kind::kFallEnd;
    e.now_us = now;
    e.pass_index = pass_index_;
    e.duration_us = last_frame_us_ - fall_start_us_;
    e.first_mm = first_mm_;
    e.min_mm = min_mm_;
    e.frames = static_cast<int>(in_fall_frames_);
    if (pass_index_ > 0) {   // 序号 0（开机前已在区内）不计入"已结束"
        ++passes_ended_;
        last_start_us_ = fall_start_us_;
        last_end_us_ = last_frame_us_;
        last_.duration_us = e.duration_us;
        last_.first_mm = e.first_mm;
        last_.min_mm = e.min_mm;
        last_.frames = e.frames;
    }
    state_ = TofFallState::kIdle;
    confirm_seen_ = 0;
    deadline_us_ = -1;
    Emit(e);
}

void TofFallFilter::BreakConfirming(int64_t now) {
    TofFallEvent e;
    e.kind = TofFallEvent::Kind::kGlitch;
    e.now_us = now;
    e.pass_index = pass_index_;
    e.duration_us = last_frame_us_ - fall_start_us_;
    e.first_mm = first_mm_;
    e.min_mm = min_mm_;
    e.frames = confirm_seen_;
    ++glitches_;
    state_ = TofFallState::kIdle;
    confirm_seen_ = 0;
    deadline_us_ = -1;
    Emit(e);
}

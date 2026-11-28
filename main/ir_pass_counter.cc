#include "ir_pass_counter.h"

IrPassCounter::IrPassCounter(const IrPassParams& params)
    : min_block_us_(params.min_block_us < 0 ? 0 : params.min_block_us),
      gap_merge_us_(params.gap_merge_us < 1 ? 1 : params.gap_merge_us) {}

IrParamIssue IrParamsCheck(int64_t min_block_us, int64_t gap_merge_us) {
    if (min_block_us < kIrMinBlockMinUs || min_block_us > kIrMinBlockMaxUs) {
        return IrParamIssue::kMinBlockRange;
    }
    if (gap_merge_us < kIrGapMergeMinUs || gap_merge_us > kIrGapMergeMaxUs) {
        return IrParamIssue::kGapRange;
    }
    if (min_block_us >= gap_merge_us) return IrParamIssue::kMinNotLess;
    return IrParamIssue::kOk;
}

const char* IrParamIssueText(IrParamIssue issue) {
    switch (issue) {
        case IrParamIssue::kOk:
            return "参数合法";
        case IrParamIssue::kMinBlockRange:
            return "最短有效遮挡必须在 0 ~ 100 毫秒之间";
        case IrParamIssue::kGapRange:
            return "空隙合并窗口必须在 100 毫秒 ~ 10 秒之间";
        case IrParamIssue::kMinNotLess:
            return "最短有效遮挡必须小于空隙合并窗口";
    }
    return "参数非法";
}

const char* IrStateName(IrPassState state) {
    switch (state) {
        case IrPassState::kIdle: return "畅通（等待物体）";
        case IrPassState::kPending: return "出现遮挡，待确认";
        case IrPassState::kBlocked: return "遮挡中（已计数）";
        case IrPassState::kClearing: return "刚恢复畅通，判断空隙/结束";
    }
    return "?";
}

bool IrPassCounter::SetParams(int64_t min_block_us, int64_t gap_merge_us) {
    if (IrParamsCheck(min_block_us, gap_merge_us) != IrParamIssue::kOk) return false;
    min_block_us_ = min_block_us;
    gap_merge_us_ = gap_merge_us;
    return true;   // 到期时刻由 NextDeadlineUs() 按新参数现算，进行中的经过自然按新窗口结束
}

// ============================================================================
// 时间单调保护：多来源时间戳（ISR / 控制台注入 / tick）交错时可能"倒流"，
// 按上次时刻处理即可 —— 否则会出现负时长并误判成毛刺或空隙。
// ============================================================================
int64_t IrPassCounter::ClampNow(int64_t now_us) {
    if (now_us < last_now_) now_us = last_now_;
    last_now_ = now_us;
    return now_us;
}

void IrPassCounter::SyncInitial(int64_t now_us, bool blocked) {
    last_now_ = now_us;
    level_blocked_ = blocked;
    if (blocked) {
        // 开机时光束已被挡住：不知道它挡了多久，不能当新物体 → 序号 0，不计
        state_ = IrPassState::kBlocked;
        pass_index_ = 0;
        pass_start_us_ = now_us;
        block_start_us_ = now_us;
        blocked_total_us_ = 0;
        gaps_ = 0;
        max_gap_us_ = 0;
    } else {
        state_ = IrPassState::kIdle;
        clear_since_us_ = -1;
    }
}

void IrPassCounter::BeginPending(int64_t now_us, bool from_pass) {
    state_ = IrPassState::kPending;
    pend_start_us_ = now_us;
    pend_from_pass_ = from_pass;
}

void IrPassCounter::OnEdge(int64_t now_us, bool blocked) {
    now_us = ClampNow(now_us);
    level_blocked_ = blocked;

    switch (state_) {
        case IrPassState::kIdle:
            if (blocked) BeginPending(now_us, false);   // 前沿：待确认
            return;

        case IrPassState::kPending:
            if (blocked) return;                        // 仍在遮挡，等 tick
            if (now_us - pend_start_us_ >= min_block_us_) {
                // 清除沿实测：遮挡够长 → 确认（不依赖 tick）
                Emit(ConfirmPending(now_us, false));
            } else {
                // 毛刺：丢弃。若本来在一次经过的清除窗口里，窗口起点**不变**
                ++glitches_;
                state_ = pend_from_pass_ ? IrPassState::kClearing : IrPassState::kIdle;
                IrPassEvent ev;
                ev.kind = IrPassEvent::Kind::kGlitch;
                ev.now_us = now_us;
                ev.pass_index = pend_from_pass_ ? pass_index_ : 0;
                ev.duration_us = now_us - pend_start_us_;
                Emit(ev);
            }
            return;

        case IrPassState::kBlocked:
            if (blocked) return;
            blocked_total_us_ += now_us - block_start_us_;
            last_block_end_us_ = now_us;
            state_ = IrPassState::kClearing;
            clear_since_us_ = now_us;
            return;

        case IrPassState::kClearing:
            if (!blocked) return;                       // 重复的畅通事件
            if (now_us - clear_since_us_ >= gap_merge_us_) {
                // 窗口已过（tick 还没来得及）：先结束上一次经过，这个沿就是新物体
                Emit(EndPass(clear_since_us_ + gap_merge_us_));
                BeginPending(now_us, false);
            } else {
                BeginPending(now_us, true);             // 窗口内 → 很可能是同一物体的空隙
            }
            return;
    }
}

void IrPassCounter::OnTick(int64_t now_us) {
    now_us = ClampNow(now_us);
    if (state_ == IrPassState::kPending && now_us - pend_start_us_ >= min_block_us_) {
        Emit(ConfirmPending(now_us, true));             // 仍遮挡且够长 → 确认
        return;
    }
    if (state_ == IrPassState::kClearing && now_us - clear_since_us_ >= gap_merge_us_) {
        Emit(EndPass(now_us));                          // 畅通满窗口 → 结束
    }
}

IrPassEvent IrPassCounter::ConfirmPending(int64_t now_us, bool still_blocked) {
    const int64_t dur = now_us - pend_start_us_;
    IrPassEvent ev;
    ev.now_us = now_us;
    if (!pend_from_pass_) {
        // 新物体：此刻计数
        ++count_;
        pass_index_ = count_;
        pass_start_us_ = pend_start_us_;
        blocked_total_us_ = 0;
        gaps_ = 0;
        max_gap_us_ = 0;
        ev.kind = IrPassEvent::Kind::kPassStart;
        ev.pass_index = pass_index_;
    } else {
        ev.kind = IrPassEvent::Kind::kReblock;
        ev.pass_index = pass_index_;
        ev.gap_us = pend_start_us_ - last_block_end_us_;
        ++gaps_;
        if (ev.gap_us > max_gap_us_) max_gap_us_ = ev.gap_us;
        ev.gaps = gaps_;
        ev.max_gap_us = max_gap_us_;
    }
    if (still_blocked) {
        state_ = IrPassState::kBlocked;
        block_start_us_ = pend_start_us_;   // 这段遮挡还在继续，结束时再累计
    } else {
        blocked_total_us_ += dur;
        last_block_end_us_ = now_us;
        state_ = IrPassState::kClearing;
        clear_since_us_ = now_us;
    }
    ev.blocked_total_us = blocked_total_us_;
    return ev;
}

IrPassEvent IrPassCounter::EndPass(int64_t now_us) {
    IrPassEvent ev;
    ev.kind = IrPassEvent::Kind::kPassEnd;
    ev.now_us = now_us;
    ev.pass_index = pass_index_;
    ev.duration_us = last_block_end_us_ - pass_start_us_;
    ev.blocked_total_us = blocked_total_us_;
    ev.gaps = static_cast<int>(gaps_);
    ev.max_gap_us = max_gap_us_;
    if (pass_index_ >= 1) {   // 开机前已遮挡的那次不计入统计
        ++passes_ended_;
        last_.last_start_us = pass_start_us_;
        last_.last_end_us = last_block_end_us_;
        last_.last_duration_us = ev.duration_us;
        last_.last_blocked_us = blocked_total_us_;
        last_.last_max_gap_us = max_gap_us_;
        last_.last_gaps = ev.gaps;
        if (ev.duration_us > longest_pass_us_) longest_pass_us_ = ev.duration_us;
        if (shortest_pass_us_ == 0 || ev.duration_us < shortest_pass_us_) shortest_pass_us_ = ev.duration_us;
    }
    state_ = IrPassState::kIdle;
    clear_since_us_ = -1;
    return ev;
}

int64_t IrPassCounter::NextDeadlineUs() const {
    switch (state_) {
        case IrPassState::kPending:
            return pend_start_us_ + min_block_us_;
        case IrPassState::kClearing:
            return clear_since_us_ + gap_merge_us_;
        default:
            return -1;   // Idle / Blocked：没有到期时刻
    }
}

IrPassSnapshot IrPassCounter::Snapshot() const {
    IrPassSnapshot s;
    s.count = count_;
    s.state = state_;
    s.level_blocked = level_blocked_;
    s.passes_ended = passes_ended_;
    s.last_start_us = last_.last_start_us;
    s.last_end_us = last_.last_end_us;
    s.last_duration_us = last_.last_duration_us;
    s.last_blocked_us = last_.last_blocked_us;
    s.last_max_gap_us = last_.last_max_gap_us;
    s.last_gaps = last_.last_gaps;
    s.longest_pass_us = longest_pass_us_;
    s.shortest_pass_us = shortest_pass_us_;
    s.glitches = glitches_;
    return s;
}

void IrPassCounter::Reset() {
    count_ = 0;
    passes_ended_ = 0;
    glitches_ = 0;
    longest_pass_us_ = 0;
    shortest_pass_us_ = 0;
    last_ = IrPassSnapshot{};
}

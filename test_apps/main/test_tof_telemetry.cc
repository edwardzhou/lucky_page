// TofTelemetry 单测：HTTP/页面消费的「最新视图」只由消息累积而来（纯逻辑，不碰硬件）
//
// 背景（评审 2026-12-03-tof-http-decouple）：用户要求红外测距与 HTTP 解耦 ——
// 传感器只往消息队列写，HTTP 只消费消息。视图的正确性必须先用单测锁死，
// 否则"解耦"会把接口字段悄悄弄丢（本项目 2026-12-02 就因 GET 少一个 last_valid 让页面永远显示无目标）。
#include "lucky_test.h"
#include "tof_link.h"

namespace {

TofMsg MakeFrame(int64_t t_us, int mm, bool valid, bool below) {
    TofMsg m;
    m.kind = static_cast<uint8_t>(TofMsgKind::kFrame);
    m.t_us = t_us;
    m.mm = mm;
    m.range_status = valid ? 0 : 4;
    m.sig_x100 = valid ? 220 : 12;
    m.amb_x100 = 5;
    m.last_spads = 77;
    if (valid) m.flags |= kTofFlagValid;
    if (below) m.flags |= kTofFlagBelow;
    return m;
}

TofMsg MakeStatus() {
    TofMsg m;
    m.kind = static_cast<uint8_t>(TofMsgKind::kStatus);
    m.t_us = 1000000;
    m.flags = kTofFlagReady;
    m.state = static_cast<uint8_t>(TofFallState::kIdle);
    m.model_id = 0xEE;
    m.rev_major = 1;
    m.rev_minor = 1;
    m.count = 4;
    m.passes_ended = 3;
    m.glitches = 2;
    m.suppressed = 1;
    m.frames_total = 900;
    m.confirm_seen = 1;
    m.last_start_us = 500000;
    m.last_duration_us = 250000;
    m.first_mm = 180;
    m.min_mm = 120;
    m.frames_in_fall = 5;
    m.i2c_errors = 7;
    m.i2c_retries = 3;
    m.queue_overflow = 0;
    m.stalls = 2;
    m.recover_fails = 0;
    m.recoveries = 1;
    m.ready_hits = 888;
    m.msg_drops = 9;
    m.params.near_mm = 100;
    m.params.threshold_mm = 200;
    m.params.confirm_frames = 1;
    m.params.cooldown_ms = 1200;
    m.params.gap_merge_ms = 1000;
    m.params.min_sig_x100 = 100;
    m.params.trigger = true;
    return m;
}

}  // namespace

// 一条消息都没来：视图是安全默认值（不能让页面读到垃圾）
TEST(TofTelemetry, EmptyViewIsSafe) {
    const TofTelemetry t;
    const TofView v = t.View();
    EXPECT_FALSE(v.ready);
    EXPECT_EQ(0, v.last_mm);
    EXPECT_FALSE(v.last_valid);
    EXPECT_EQ(-1, (int)TofTelemetry::FrameAgeMs(v, 12345));
    EXPECT_EQ(0, (int)v.count);
}

// 帧消息：有效帧 → 距离/信号/SPAD/below/年龄都更新；无效帧 → 距离对外报 0
TEST(TofTelemetry, FrameMessageUpdatesView) {
    TofTelemetry t;
    t.Apply(MakeFrame(1000000, 150, true, true));
    TofView v = t.View();
    EXPECT_EQ(150, v.last_mm);
    EXPECT_TRUE(v.last_valid);
    EXPECT_TRUE(v.last_below);
    EXPECT_EQ(220, v.last_sig_x100);
    EXPECT_EQ(77, v.last_spads);
    EXPECT_EQ(120, (int)TofTelemetry::FrameAgeMs(v, 1120000));

    t.Apply(MakeFrame(1200000, 8190, false, false));
    v = t.View();
    EXPECT_EQ(0, v.last_mm);   // 对外口径：无效 = 0
    EXPECT_FALSE(v.last_valid);
    EXPECT_FALSE(v.last_below);
    EXPECT_EQ(0, (int)TofTelemetry::FrameAgeMs(v, 1100000));   // now 早于 last → 0，不返回负数
}

// 周期状态消息：参数、计数器、过滤器状态、就绪/型号全部进视图
TEST(TofTelemetry, StatusMessageFillsEverything) {
    TofTelemetry t;
    t.Apply(MakeStatus());
    const TofView v = t.View();
    EXPECT_TRUE(v.ready);
    EXPECT_EQ(0xEE, (int)v.model_id);
    EXPECT_EQ(4, (int)v.count);
    EXPECT_EQ(3, (int)v.passes_ended);
    EXPECT_EQ(2, (int)v.glitches);
    EXPECT_EQ(1, (int)v.suppressed);
    EXPECT_EQ(900, (int)v.frames_total);
    EXPECT_EQ(1, (int)v.confirm_seen);
    EXPECT_EQ(4, (int)v.last_duration_us / 62500);   // 250000 µs
    EXPECT_EQ(180, v.last_first_mm);
    EXPECT_EQ(120, v.last_min_mm);
    EXPECT_EQ(5, v.last_frames);
    EXPECT_EQ(7, (int)v.i2c_errors);
    EXPECT_EQ(2, (int)v.stalls);
    EXPECT_EQ(1, (int)v.recoveries);
    EXPECT_EQ(888, (int)v.ready_hits);
    EXPECT_EQ(9, (int)v.msg_drops);
    EXPECT_EQ(100, v.params.near_mm);
    EXPECT_EQ(200, v.params.threshold_mm);
    EXPECT_EQ(1200, v.params.cooldown_ms);
    EXPECT_TRUE(v.params.trigger);
}

// 状态消息把"未就绪 + 归因"带过来（页面 chip 就靠它显示原因）
TEST(TofTelemetry, StateMessageCarriesNotReadyReason) {
    TofTelemetry t;
    TofMsg m;
    m.kind = static_cast<uint8_t>(TofMsgKind::kState);
    m.fail_reason = 1;   // kResetInMeasure
    m.flags = 0;
    t.Apply(m);
    const TofView v = t.View();
    EXPECT_FALSE(v.ready);
    EXPECT_EQ(1, v.fail_reason);
}

// 落体事件：计数以事件里的 pass_index 为准（ConfirmFall 与 count 同步 +1），不漏掉闪动
TEST(TofTelemetry, FallStartUpdatesCountAndLastPass) {
    TofTelemetry t;
    TofMsg m;
    m.kind = static_cast<uint8_t>(TofMsgKind::kFallStart);
    m.t_us = 2000000;
    m.count = 3;
    m.state = static_cast<uint8_t>(TofFallState::kInFall);
    m.first_mm = 190;
    m.min_mm = 120;
    m.frames_in_fall = 2;
    m.flags = kTofFlagWantTrigger;
    t.Apply(m);
    const TofView v = t.View();
    EXPECT_EQ(3, (int)v.count);
    EXPECT_EQ(2, (int)v.state);   // kInFall = 2（kIdle=0/kConfirming=1）
    EXPECT_EQ(190, v.last_first_mm);
    EXPECT_EQ(120, v.last_min_mm);
    EXPECT_EQ(2, v.last_frames);
}

TEST(TofTelemetry, GlitchAndSuppressedCounters) {
    TofTelemetry t;
    TofMsg g;
    g.kind = static_cast<uint8_t>(TofMsgKind::kGlitch);
    g.glitches = 5;
    t.Apply(g);
    TofMsg s;
    s.kind = static_cast<uint8_t>(TofMsgKind::kSuppressed);
    s.suppressed = 2;
    t.Apply(s);
    EXPECT_EQ(5, (int)t.View().glitches);
    EXPECT_EQ(2, (int)t.View().suppressed);
}

// 状态消息之后来帧消息：两者字段互不覆盖（否则页面要么丢距离要么丢计数）
TEST(TofTelemetry, FrameDoesNotClobberStatusFields) {
    TofTelemetry t;
    t.Apply(MakeStatus());
    t.Apply(MakeFrame(2100000, 170, true, false));
    const TofView v = t.View();
    EXPECT_EQ(170, v.last_mm);
    EXPECT_EQ(4, (int)v.count);
    EXPECT_EQ(100, v.params.near_mm);
    EXPECT_TRUE(v.ready);
}

// 不认识的消息类型：忽略，不破坏已有视图
TEST(TofTelemetry, UnknownKindIsIgnored) {
    TofTelemetry t;
    t.Apply(MakeStatus());
    TofMsg m;
    m.kind = 99;
    t.Apply(m);
    EXPECT_EQ(4, (int)t.View().count);
    EXPECT_TRUE(t.View().ready);
}

// 结束事件：状态回 Idle、已结束计数与时长更新
TEST(TofTelemetry, FallEndUpdatesPassesAndDuration) {
    TofTelemetry t;
    TofMsg m;
    m.kind = static_cast<uint8_t>(TofMsgKind::kFallEnd);
    m.t_us = 3000000;
    m.passes_ended = 6;
    m.last_duration_us = 480000;
    m.first_mm = 195;
    m.min_mm = 101;
    m.frames_in_fall = 24;
    t.Apply(m);
    const TofView v = t.View();
    EXPECT_EQ(0, (int)v.state);
    EXPECT_EQ(6, (int)v.passes_ended);
    EXPECT_EQ(480, (int)(v.last_duration_us / 1000));
    EXPECT_EQ(24, v.last_frames);
}

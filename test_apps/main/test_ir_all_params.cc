// IrAllParamsCheck 单测：红外避障 6 项检测参数的范围 + 关系校验（网页「检测参数」与 PUT /api/ir 共用口径）。
// 设计：specs/2026-12-03-ir-all-params.md
#include "ir_pass_counter.h"
#include "lucky_test.h"

namespace {
IrDetectParams Defs() { return IrDetectParams{}; }   // 出厂 = 合法基线

IrAllParamIssue Check(const IrDetectParams& p) { return IrAllParamsCheck(p); }
}  // namespace

TEST(IrAllParams, FactoryDefaultsAreValid) {
    const IrDetectParams d = Defs();
    EXPECT_EQ(1000, static_cast<int>(d.min_block_us));
    EXPECT_EQ(1000000, static_cast<int>(d.gap_merge_us));
    EXPECT_EQ(3000, static_cast<int>(d.clear_confirm_us));
    EXPECT_EQ(20000, static_cast<int>(d.quiet_exit_us));
    EXPECT_EQ(150, static_cast<int>(d.chatter_edges));
    EXPECT_EQ(5000000, static_cast<int>(d.noisy_poll_us));
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kOk), static_cast<int>(Check(d)));
}

TEST(IrAllParams, RangeChecksForNewFields) {
    IrDetectParams p = Defs();
    p.clear_confirm_us = 999;
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kClearConfirmRange), static_cast<int>(Check(p)));
    p = Defs(); p.clear_confirm_us = 50001;
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kClearConfirmRange), static_cast<int>(Check(p)));

    p = Defs(); p.quiet_exit_us = 4999;
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kQuietExitRange), static_cast<int>(Check(p)));
    p = Defs(); p.quiet_exit_us = 1000001;
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kQuietExitRange), static_cast<int>(Check(p)));

    p = Defs(); p.chatter_edges = 19;
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kChatterEdgesRange), static_cast<int>(Check(p)));
    p = Defs(); p.chatter_edges = 2001;
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kChatterEdgesRange), static_cast<int>(Check(p)));

    p = Defs(); p.noisy_poll_us = 999999;
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kNoisyPollRange), static_cast<int>(Check(p)));
    p = Defs(); p.noisy_poll_us = 60000001;
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kNoisyPollRange), static_cast<int>(Check(p)));

    // 边界值本身合法
    p = Defs(); p.clear_confirm_us = 1000; p.quiet_exit_us = 5000; p.chatter_edges = 20; p.noisy_poll_us = 1000000;
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kOk), static_cast<int>(Check(p)));
    p = Defs(); p.clear_confirm_us = 50000; p.quiet_exit_us = 1000000; p.chatter_edges = 2000; p.noisy_poll_us = 60000000;
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kOk), static_cast<int>(Check(p)));
}

TEST(IrAllParams, Relations) {
    // 畅通确认 必须 < 合并窗口：现有范围内恒成立（畅通确认上限 50 ms < 合并窗口下限 100 ms），
    // 这里只验证极端组合合法；kClearNotLessGap 作为防御性约束保留，范围内无法触发
    IrDetectParams p = Defs();
    p.gap_merge_us = 100000; p.clear_confirm_us = 50000; p.quiet_exit_us = 50000;   // 退出安静须 ≥ 畅通确认
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kOk), static_cast<int>(Check(p)));

    // 畅通确认 必须 ≤ 退出安静（否则永远到不了 quiet）
    p = Defs(); p.quiet_exit_us = 5000; p.clear_confirm_us = 6000;
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kQuietNotLessClear), static_cast<int>(Check(p)));
    p.clear_confirm_us = 5000;
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kOk), static_cast<int>(Check(p)));

    // 原有关系：最短遮挡 < 合并窗口 仍由同一函数把关（两者都在各自范围内时触发）
    p = Defs(); p.min_block_us = 100000; p.gap_merge_us = 100000;
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kMinNotLess), static_cast<int>(Check(p)));
}

TEST(IrAllParams, FirstIssueWinsInDeclaredOrder) {
    // 同时越界多项：范围先于关系；字段顺序 = 结构体顺序
    IrDetectParams p = Defs();
    p.min_block_us = 200000;          // 范围
    p.clear_confirm_us = 0;           // 范围
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kMinBlockRange), static_cast<int>(Check(p)));
    p.min_block_us = 1000;
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kClearConfirmRange), static_cast<int>(Check(p)));
}

TEST(IrAllParams, CooldownField) {
    // 第 7 项（specs/2026-12-04-ir-cooldown.md）：计数冷却 0 ~ 60 s，出厂 2 s，与其它参数无关系约束
    const IrDetectParams d = Defs();
    EXPECT_EQ(2000000, static_cast<int>(d.cooldown_us));
    IrDetectParams p = Defs(); p.cooldown_us = 0;
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kOk), static_cast<int>(Check(p)));      // 0 = 关闭
    p.cooldown_us = 60000000;
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kOk), static_cast<int>(Check(p)));
    p.cooldown_us = -1;
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kCooldownRange), static_cast<int>(Check(p)));
    p.cooldown_us = 60000001;
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kCooldownRange), static_cast<int>(Check(p)));
    // 冷却 < 合并窗口 / 冷却很小：都合法（冷却只是第二道防线）
    p = Defs(); p.gap_merge_us = 100000; p.cooldown_us = 1;
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kOk), static_cast<int>(Check(p)));
}

TEST(IrAllParams, CooldownRangeAfterOtherRangesAndText) {
    IrDetectParams p = Defs();
    p.cooldown_us = -1; p.min_block_us = 200000;            // 两项范围都错：按字段顺序先报最短遮挡
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kMinBlockRange), static_cast<int>(Check(p)));
    p.min_block_us = 1000;
    EXPECT_EQ(static_cast<int>(IrAllParamIssue::kCooldownRange), static_cast<int>(Check(p)));
    const char* t = IrAllParamIssueText(IrAllParamIssue::kCooldownRange);
    EXPECT_TRUE(t != nullptr && t[0] != '\0');
    EXPECT_EQ(0, strcmp(t, "计数冷却时间必须在 0 ~ 60 秒之间"));
}

TEST(IrAllParams, IssueTextNeverEmpty) {
    for (int i = 0; i <= static_cast<int>(IrAllParamIssue::kQuietNotLessClear); ++i) {
        const char* t = IrAllParamIssueText(static_cast<IrAllParamIssue>(i));
        EXPECT_TRUE(t != nullptr && t[0] != '\0');
    }
}

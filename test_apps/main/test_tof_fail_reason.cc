// TofClassifyStartFailure 单测：VL53L0X 启动失败后的「归因」纯函数
//
// 背景（评审 2026-12-03-tof-not-ready-verification）：启动链失败时日志只有一句「PerformRefSpadManagement -7」，
// 分不清总线 / 测量中被复位（供电）/ 测量不完成（模块）。2026-12-03 真机 `tof diag` 给出了可测的判据：
//   DataInit 成功后 0x0A(中断配置)=0x04、0x24(调优表)=0x01；若失败后读回 0x00/0x00（= 上电默认值）
//   → 芯片在测量启动后被复位。下面用例里的寄存器值就是真机读数，不是凭空写的。
#include <string.h>

#include "lucky_test.h"
#include "tof_fail_reason.h"

namespace {
constexpr int kNone = 0;
constexpr int kTimeOut = -7;            // ST API：等不到测量完成
constexpr int kInvalidParams = -4;
constexpr int kControlInterface = -20;  // ST API：I2C 事务失败
constexpr uint8_t kInitIrq = 0x04;      // DataInit 后的 0x0A（真机）
constexpr uint8_t kInitTuning = 0x01;   // DataInit 后的 0x24（真机）
constexpr uint8_t kPor = 0x00;          // 上电默认值
}  // namespace

// 没失败就不该有归因
TEST(TofFailReason, NoFailureIsOk) {
    EXPECT_EQ(TofFailReason::kOk,
              TofClassifyStartFailure(true, kNone, true, kInitIrq, kInitTuning));
}

// 连寄存器都读不到：总线问题，无从判断芯片
TEST(TofFailReason, UnreadableRegistersIsBus) {
    EXPECT_EQ(TofFailReason::kBus, TofClassifyStartFailure(true, kTimeOut, false, 0, 0));
    EXPECT_EQ(TofFailReason::kBus, TofClassifyStartFailure(false, kControlInterface, false, 0, 0));
}

// 真机现象（tof diag 3/3 复现）：初始化成功 → 启动测量 → 1 ms 后读失败 1 次 → 寄存器全回上电值
TEST(TofFailReason, RegistersBackToPowerOnAfterInitMeansResetInMeasure) {
    EXPECT_EQ(TofFailReason::kResetInMeasure,
              TofClassifyStartFailure(true, kTimeOut, true, kPor, kPor));
    // 测量中被复位时，后续步骤会连带报 -20/-4：归因必须仍然是「复位」，不能被错误码带偏
    EXPECT_EQ(TofFailReason::kResetInMeasure,
              TofClassifyStartFailure(true, kControlInterface, true, kPor, kPor));
    EXPECT_EQ(TofFailReason::kResetInMeasure,
              TofClassifyStartFailure(true, kInvalidParams, true, kPor, kPor));
}

// 寄存器还在（没复位）但等不到测量完成：芯片内部不跑测距
TEST(TofFailReason, IntactRegistersWithTimeoutIsMeasureStall) {
    EXPECT_EQ(TofFailReason::kMeasureStall,
              TofClassifyStartFailure(true, kTimeOut, true, kInitIrq, kInitTuning));
}

// 寄存器还在、-20：纯粹的总线失败
TEST(TofFailReason, IntactRegistersWithInterfaceErrorIsBus) {
    EXPECT_EQ(TofFailReason::kBus,
              TofClassifyStartFailure(true, kControlInterface, true, kInitIrq, kInitTuning));
}

// DataInit 本身没成功：0x0A 本来就还是 0，不能据此断言"被复位"
TEST(TofFailReason, CannotClaimResetWhenDataInitDidNotRun) {
    EXPECT_EQ(TofFailReason::kOther, TofClassifyStartFailure(false, kInvalidParams, true, kPor, kPor));
}

// 寄存器没复位 + 其它错误码：归不到前三类
TEST(TofFailReason, IntactRegistersWithOtherErrorIsOther) {
    EXPECT_EQ(TofFailReason::kOther,
              TofClassifyStartFailure(true, kInvalidParams, true, kInitIrq, kInitTuning));
}

// 文本：不回空串；四种失败原因的短语互不相同（页面 chip 靠它区分）
TEST(TofFailReason, TextsAreNonEmptyAndDistinct) {
    const TofFailReason reasons[] = {TofFailReason::kOk, TofFailReason::kResetInMeasure,
                                     TofFailReason::kMeasureStall, TofFailReason::kBus, TofFailReason::kOther};
    for (const TofFailReason r : reasons) {
        TEST_ASSERT_NOT_NULL(TofFailReasonText(r));
        TEST_ASSERT_NOT_NULL(TofFailReasonShort(r));
        TEST_ASSERT_GREATER_THAN(0, static_cast<int>(strlen(TofFailReasonText(r))));
        TEST_ASSERT_GREATER_THAN(0, static_cast<int>(strlen(TofFailReasonShort(r))));
    }
    for (const TofFailReason a : reasons) {
        for (const TofFailReason b : reasons) {
            if (a == b) continue;
            TEST_ASSERT_NOT_EQUAL(0, strcmp(TofFailReasonShort(a), TofFailReasonShort(b)));
        }
    }
}

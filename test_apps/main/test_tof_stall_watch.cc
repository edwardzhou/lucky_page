// TofFrameStalled 单测：VL53L0X「静默停滞」判据（纯逻辑）
//
// 背景（评审 2026-12-02-tof-stall-and-page-fix）：连续测距应每 ~20 ms 出一帧。传感器被电源跌落/
// 总线毛刺打进"不再测距"状态时，GPIO1 不再拉低、I2C 仍能应答 —— 既没有中断也没有 I2C 失败，
// 帧会永久停住。看门狗判据必须容忍启动竞争（守卫期），又不能把「刚好到门限」算成停滞。
#include "lucky_test.h"
#include "tof_stall_watch.h"

namespace {
constexpr int64_t kMs = 1000;
constexpr int64_t kSec = 1000 * kMs;
constexpr int64_t kGuard = 2 * kSec;   // 就绪后守卫 2 s
constexpr int64_t kStall = 1500 * kMs; // 1.5 s 无帧 = 停滞
}  // namespace

// 还没有任何帧（last_frame_us <= 0）：不判停滞（启动早期 / 基线未读到）
TEST(TofStallWatch, NoFrameYetIsNotStall) {
    EXPECT_FALSE(TofFrameStalled(10 * kSec, 0, 0, kGuard, kStall));
    EXPECT_FALSE(TofFrameStalled(10 * kSec, -1, 0, kGuard, kStall));
}

// 就绪守卫期内：即使 last_frame 很旧也不判（Start 后第一帧可能还没到）
TEST(TofStallWatch, GuardPeriodSuppressesStall) {
    const int64_t ready = 100 * kSec;
    EXPECT_FALSE(TofFrameStalled(ready + 1 * kSec, ready - 30 * kSec, ready, kGuard, kStall));
    EXPECT_FALSE(TofFrameStalled(ready + kGuard - 1, ready - 30 * kSec, ready, kGuard, kStall));
}

// 守卫已过、无帧时长刚超过门限：判停滞
// ⚠ last 必须落在守卫期之后：守卫按 now-ready 算，若 last 太早，now 还在守卫里就会被守卫先拦下
//   （首跑就踩了这条 —— 铁律 26：先核对期望，再怀疑实现）
TEST(TofStallWatch, JustPastThresholdIsStall) {
    const int64_t ready = 100 * kSec;
    const int64_t last = ready + kGuard + 100 * kMs;
    EXPECT_FALSE(TofFrameStalled(last + kStall, last, ready, kGuard, kStall));
    EXPECT_TRUE(TofFrameStalled(last + kStall + 1, last, ready, kGuard, kStall));
}

// 守卫已过、无帧时长恰好等于门限：不算停滞（严格大于）
TEST(TofStallWatch, ExactlyAtThresholdIsNotStall) {
    const int64_t ready = 100 * kSec;
    const int64_t last = ready + kGuard + 100 * kMs;
    EXPECT_FALSE(TofFrameStalled(last + kStall, last, ready, kGuard, kStall));
}

// 长时间无帧：判停滞
TEST(TofStallWatch, LongSilenceIsStall) {
    const int64_t ready = 100 * kSec;
    EXPECT_TRUE(TofFrameStalled(200 * kSec, ready, ready, kGuard, kStall));
}

// 时间回退（多来源时间戳交错）：不判停滞，避免负时长误判
TEST(TofStallWatch, TimeRewindIsNotStall) {
    const int64_t ready = 100 * kSec;
    EXPECT_FALSE(TofFrameStalled(ready + 1 * kSec, ready + 2 * kSec, ready, kGuard, kStall));
}

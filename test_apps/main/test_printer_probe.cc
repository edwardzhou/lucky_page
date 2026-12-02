// PrinterProbe 单测：打印机"有没有信号"的判定纯逻辑
//
// 口径沿用串口 pprobe 的真机经验：0 字节 = 无应答；1～4 字节 = 短应答（在线）；>4 字节 = 悬空 RX 的线噪（不算在线）。
// 设计 specs/2026-12-02-printer-presence.md §3、§5。
#include "lucky_test.h"
#include "printer/printer_probe.h"

using probe::Probe;

// ---- 1. 单条命令回读的判定：边界 0 / 1 / 4 / 5 / 负数 ----
TEST(PrinterProbe, VerdictBoundaries) {
    EXPECT_EQ(static_cast<int>(Probe::kSilent), static_cast<int>(probe::Verdict(0)));
    EXPECT_EQ(static_cast<int>(Probe::kPresent), static_cast<int>(probe::Verdict(1)));
    EXPECT_EQ(static_cast<int>(Probe::kPresent), static_cast<int>(probe::Verdict(4)));
    EXPECT_EQ(static_cast<int>(Probe::kNoise), static_cast<int>(probe::Verdict(5)));
    EXPECT_EQ(static_cast<int>(Probe::kNoise), static_cast<int>(probe::Verdict(32)));
    EXPECT_EQ(static_cast<int>(Probe::kSilent), static_cast<int>(probe::Verdict(-1)));  // 读错误按无应答
}

// ---- 2. 两条命令合并：在线 > 线噪 > 无应答 ----
TEST(PrinterProbe, CombinePriority) {
    EXPECT_EQ(static_cast<int>(Probe::kPresent),
              static_cast<int>(probe::Combine(Probe::kPresent, Probe::kSilent)));
    EXPECT_EQ(static_cast<int>(Probe::kPresent),
              static_cast<int>(probe::Combine(Probe::kSilent, Probe::kPresent)));
    EXPECT_EQ(static_cast<int>(Probe::kPresent),
              static_cast<int>(probe::Combine(Probe::kPresent, Probe::kNoise)));
    EXPECT_EQ(static_cast<int>(Probe::kPresent),
              static_cast<int>(probe::Combine(Probe::kNoise, Probe::kPresent)));
    EXPECT_EQ(static_cast<int>(Probe::kNoise),
              static_cast<int>(probe::Combine(Probe::kNoise, Probe::kSilent)));
    EXPECT_EQ(static_cast<int>(Probe::kNoise),
              static_cast<int>(probe::Combine(Probe::kSilent, Probe::kNoise)));
    EXPECT_EQ(static_cast<int>(Probe::kNoise),
              static_cast<int>(probe::Combine(Probe::kNoise, Probe::kNoise)));
    EXPECT_EQ(static_cast<int>(Probe::kSilent),
              static_cast<int>(probe::Combine(Probe::kSilent, Probe::kSilent)));
}

// ---- 3. 合并与"在线"判定对称且一致 ----
TEST(PrinterProbe, CombineSymmetricAndOnlineConsistent) {
    const Probe vals[] = {Probe::kSilent, Probe::kPresent, Probe::kNoise};
    for (Probe a : vals) {
        for (Probe b : vals) {
            const Probe ab = probe::Combine(a, b);
            const Probe ba = probe::Combine(b, a);
            EXPECT_EQ(static_cast<int>(ab), static_cast<int>(ba));
            // 只要有一条在线，合并后就必须在线
            EXPECT_EQ(probe::Online(a) || probe::Online(b), probe::Online(ab));
        }
    }
    EXPECT_TRUE(probe::Online(Probe::kPresent));
    EXPECT_FALSE(probe::Online(Probe::kNoise));
    EXPECT_FALSE(probe::Online(Probe::kSilent));
}

// ---- 4. 服务门禁映射：ready && present != -1 才允许打印（0 = 探测中也允许）----
TEST(PrinterProbe, PrintingEnabledMapping) {
    EXPECT_TRUE(probe::PrintingEnabled(true, 1));    // 在线
    EXPECT_TRUE(probe::PrintingEnabled(true, 0));    // 探测中：允许入队，探测完就处理
    EXPECT_FALSE(probe::PrintingEnabled(true, -1));  // 无信号 → 禁用
    EXPECT_FALSE(probe::PrintingEnabled(false, 1));  // 服务本身未就绪（UART 失败）
    EXPECT_FALSE(probe::PrintingEnabled(false, 0));
}

// WifiScanPolicy 单测：扫描与连接状态的兼容策略（specs/2026-12-03-wifi-scan-while-connected.md）。
// 背景：2026-12-03 起已连接也允许扫描；真正的坑是状态机 —— 已连接时扫描不得把状态切成 kScanning/kIdle。
#include <cstring>
#include "wifi/wifi_scan_policy.h"
#include "lucky_test.h"

namespace {
typedef WifiStaState St;
}  // namespace

TEST(WifiScanPolicy, ConnectedMayScanNow) {
    EXPECT_TRUE(WifiStaCanScan(St::kIdle));
    EXPECT_TRUE(WifiStaCanScan(St::kDisconnected));
    EXPECT_TRUE(WifiStaCanScan(St::kConnected));      // 需求变更：不再要求先断开
}

TEST(WifiScanPolicy, ConnectingAndScanningStillRefused) {
    EXPECT_FALSE(WifiStaCanScan(St::kConnecting));     // 连接在途：扫描会打断关联
    EXPECT_FALSE(WifiStaCanScan(St::kScanning));       // 防堆叠（驱动另有 s_scan_running 幂等）
}

TEST(WifiScanPolicy, ConnectedKeepsStateDuringScanOthersGoScanning) {
    EXPECT_EQ(static_cast<int>(St::kConnected), static_cast<int>(WifiStaStateDuringScan(St::kConnected)));
    EXPECT_EQ(static_cast<int>(St::kScanning), static_cast<int>(WifiStaStateDuringScan(St::kIdle)));
    EXPECT_EQ(static_cast<int>(St::kScanning), static_cast<int>(WifiStaStateDuringScan(St::kDisconnected)));
}

TEST(WifiScanPolicy, AfterScanConnectedStaysConnectedOthersIdle) {
    EXPECT_EQ(static_cast<int>(St::kConnected), static_cast<int>(WifiStaStateAfterScan(St::kConnected)));
    EXPECT_EQ(static_cast<int>(St::kIdle), static_cast<int>(WifiStaStateAfterScan(St::kIdle)));
    EXPECT_EQ(static_cast<int>(St::kIdle), static_cast<int>(WifiStaStateAfterScan(St::kDisconnected)));
}

TEST(WifiScanPolicy, RefusedTextNeverEmptyAndNoDisconnectAdvice) {
    for (St s : {St::kConnecting, St::kScanning}) {
        const char* t = ScanRefusedText(s);
        EXPECT_TRUE(t != nullptr && t[0] != '\0');
        EXPECT_TRUE(std::strstr(t, "断开") == nullptr);   // 不再建议先断开
    }
}

#include "wifi/wifi_scan_policy.h"

bool WifiStaCanScan(WifiStaState s) {
    return s == WifiStaState::kIdle || s == WifiStaState::kDisconnected || s == WifiStaState::kConnected;
}

WifiStaState WifiStaStateDuringScan(WifiStaState before) {
    return before == WifiStaState::kConnected ? WifiStaState::kConnected : WifiStaState::kScanning;
}

WifiStaState WifiStaStateAfterScan(WifiStaState before) {
    return before == WifiStaState::kConnected ? WifiStaState::kConnected : WifiStaState::kIdle;
}

const char* ScanRefusedText(WifiStaState st) {
    (void)st;   // 目前只剩"正在连接中/正在扫描"两类，提示相同
    return "正在连接 WiFi，请稍候再扫描";
}

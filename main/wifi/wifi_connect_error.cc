// wifi_connect_error.cc — WiFi 连接失败分类（纯函数，移植自 esp32-dmx-relay）
#include "wifi/wifi_connect_error.h"

namespace {
// ESP-IDF WIFI_REASON_* 的数值（这里不引 esp_wifi 头，保持可上宿主单测）
constexpr int kReasonAssocLeave = 8;    // WIFI_REASON_ASSOC_LEAVE：本机主动断开
constexpr int kReasonNoApFound = 201;   // WIFI_REASON_NO_AP_FOUND
}  // namespace

const char* WifiConnectErrorName(WifiConnectError error) {
    switch (error) {
        case WifiConnectError::kNone: return "";
        case WifiConnectError::kNotFound: return "not_found";
        case WifiConnectError::kAuth: return "auth";
        case WifiConnectError::kTimeout: return "timeout";
        case WifiConnectError::kOther: return "other";
        case WifiConnectError::kDhcp: return "dhcp";
    }
    return "other";
}

bool IsWifiAuthFailure(int reason) {
    switch (reason) {
        case 2:    // WIFI_REASON_AUTH_EXPIRE
        case 14:   // WIFI_REASON_MIC_FAILURE
        case 15:   // WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT
        case 23:   // WIFI_REASON_802_1X_AUTH_FAILED
        case 202:  // WIFI_REASON_AUTH_FAIL
        case 204:  // WIFI_REASON_HANDSHAKE_TIMEOUT
            return true;
        default:
            return false;
    }
}

WifiConnectError ClassifyWifiDisconnect(int reason, bool associated) {
    if (reason == 0 || reason == kReasonAssocLeave) return WifiConnectError::kNone;
    if (reason == kReasonNoApFound) return WifiConnectError::kNotFound;
    if (IsWifiAuthFailure(reason)) return WifiConnectError::kAuth;
    if (associated) return WifiConnectError::kDhcp;
    return WifiConnectError::kTimeout;
}

bool WifiUserAttemptShouldFail(int attempt, bool auth) {
    return auth || attempt >= kWifiUserConnectAttempts;
}

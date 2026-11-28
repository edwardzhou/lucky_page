// test_wifi_connect.cc — WiFi 连接失败分类与配网提示判定
//（设计 specs/2026-11-28-wifi-provisioning.md，能力移植自 esp32-dmx-relay）
//
// 覆盖：失败分类名（接口稳定字符串）/ 认证失败原因码集合 / 断开原因→分类 /
//      用户发起连接的重试策略 / 未配网提示判定 / 状态 JSON 新字段与不漏密码 / 快照仍是小 POD
#include "lucky_test.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <type_traits>

#include "wifi/wifi_config.h"
#include "wifi/wifi_connect_error.h"

// ============================================================================
// 失败分类：名字是 Web API 的稳定字符串（前端 wifi-connect.js 按它出文案）
// ============================================================================
TEST(WifiConnectError, NamesAreStableApiStrings) {
    EXPECT_STREQ("", WifiConnectErrorName(WifiConnectError::kNone));
    EXPECT_STREQ("not_found", WifiConnectErrorName(WifiConnectError::kNotFound));
    EXPECT_STREQ("auth", WifiConnectErrorName(WifiConnectError::kAuth));
    EXPECT_STREQ("timeout", WifiConnectErrorName(WifiConnectError::kTimeout));
    EXPECT_STREQ("other", WifiConnectErrorName(WifiConnectError::kOther));
    EXPECT_STREQ("dhcp", WifiConnectErrorName(WifiConnectError::kDhcp));
}

// ============================================================================
// 认证/握手失败原因码集合（密码错误最常见）——移植自源项目，逐个锁定
// ============================================================================
TEST(WifiConnectError, AuthFailureReasonSet) {
    const int auth[] = {2, 14, 15, 23, 202, 204};   // AUTH_EXPIRE / MIC / 4WAY / 802.1X / AUTH_FAIL / HANDSHAKE
    for (int r : auth) EXPECT_TRUE(IsWifiAuthFailure(r));
    const int other[] = {0, 1, 3, 4, 8, 201, 203, 205, 209};   // 非密码问题
    for (int r : other) EXPECT_FALSE(IsWifiAuthFailure(r));
}

// ============================================================================
// 断开原因 → 分类（用户发起连接失败时用；associated = 已关联 AP 后才断）
// ============================================================================
TEST(WifiConnectError, ClassifyDisconnect) {
    EXPECT_EQ(WifiConnectError::kNone, ClassifyWifiDisconnect(0, false));    // 没断开过
    EXPECT_EQ(WifiConnectError::kNone, ClassifyWifiDisconnect(8, false));    // ASSOC_LEAVE：自己断的
    EXPECT_EQ(WifiConnectError::kNotFound, ClassifyWifiDisconnect(201, false));   // NO_AP_FOUND
    EXPECT_EQ(WifiConnectError::kAuth, ClassifyWifiDisconnect(202, false));       // AUTH_FAIL
    EXPECT_EQ(WifiConnectError::kAuth, ClassifyWifiDisconnect(15, false));        // 4WAY_HANDSHAKE_TIMEOUT
    EXPECT_EQ(WifiConnectError::kTimeout, ClassifyWifiDisconnect(203, false));    // ASSOC_FAIL（路由器拒绝接入）
    EXPECT_EQ(WifiConnectError::kTimeout, ClassifyWifiDisconnect(205, false));    // CONNECTION_FAIL
    // 已关联后才掉线 → 拿不到 IP 的问题（DHCP）
    EXPECT_EQ(WifiConnectError::kDhcp, ClassifyWifiDisconnect(4, true));          // ASSOC_EXPIRE
    EXPECT_EQ(WifiConnectError::kTimeout, ClassifyWifiDisconnect(4, false));
    // 认证失败优先于 dhcp（即便曾经关联过）
    EXPECT_EQ(WifiConnectError::kAuth, ClassifyWifiDisconnect(202, true));
    // 自己断的永远不算失败
    EXPECT_EQ(WifiConnectError::kNone, ClassifyWifiDisconnect(8, true));
}

// ============================================================================
// 用户发起连接的重试策略：认证失败立即判负（密码错，重试无意义）；其它最多 3 次
// ============================================================================
TEST(WifiConnectError, UserAttemptPolicy) {
    EXPECT_TRUE(WifiUserAttemptShouldFail(1, true));
    EXPECT_TRUE(WifiUserAttemptShouldFail(3, true));
    EXPECT_FALSE(WifiUserAttemptShouldFail(1, false));
    EXPECT_FALSE(WifiUserAttemptShouldFail(2, false));
    EXPECT_TRUE(WifiUserAttemptShouldFail(3, false));
    EXPECT_TRUE(WifiUserAttemptShouldFail(5, false));
}

// ============================================================================
// 未配网提示判定（移植源项目 net_setup_test.cc）
// ============================================================================
TEST(NetSetup, UnconfiguredWifiAlwaysPrompts) {
    EXPECT_TRUE(NeedsNetSetup(true, false, false));
}

TEST(NetSetup, NoWifiCapabilityNeverPrompts) {
    // WiFi 未起来（硬件/驱动异常）：即使什么都没配也不引导配 WiFi
    EXPECT_FALSE(NeedsNetSetup(false, false, false));
    EXPECT_FALSE(NeedsNetSetup(false, true, true));
}

TEST(NetSetup, SavedCredentialsSuppressPrompt) {
    // 已保存但暂时连不上：由状态卡的失败提示处理，不反复弹窗
    EXPECT_FALSE(NeedsNetSetup(true, true, false));
    EXPECT_FALSE(NeedsNetSetup(true, true, true));
}

TEST(NetSetup, ConnectedStaSuppressesPrompt) {
    EXPECT_FALSE(NeedsNetSetup(true, false, true));
}

// ============================================================================
// 状态 JSON 新字段
// ============================================================================
TEST(WifiJson, StatusExposesConnectFields) {
    WifiStatusSnapshot s{};
    s.connect_pending = true;
    s.connect_error = (uint8_t)WifiConnectError::kAuth;
    s.connect_error_reason = 202;
    snprintf(s.connect_target, sizeof(s.connect_target), "%s", "Bad\"Net");
    std::string json = WifiStatusToJson(s);
    EXPECT_NE(std::string::npos, json.find("\"connect_pending\":true"));
    EXPECT_NE(std::string::npos, json.find("\"connect_error\":\"auth\""));
    EXPECT_NE(std::string::npos, json.find("\"connect_error_reason\":202"));
    // 目标 SSID 必须转义（路由器名可含引号）
    EXPECT_NE(std::string::npos, json.find("\\\""));
    EXPECT_EQ(std::string::npos, json.find("Bad\"Net"));
}

TEST(WifiJson, StatusConnectFieldsDefaultEmpty) {
    WifiStatusSnapshot s{};
    std::string json = WifiStatusToJson(s);
    EXPECT_NE(std::string::npos, json.find("\"connect_pending\":false"));
    EXPECT_NE(std::string::npos, json.find("\"connect_error\":\"\""));
    EXPECT_NE(std::string::npos, json.find("\"connect_error_reason\":0"));
    EXPECT_NE(std::string::npos, json.find("\"connect_target\":\"\""));
}

// 后台重连的失败分类由最近断开原因派生（不另存，避免两处打架）；原因码数字也要给（前端按码出建议）
TEST(WifiJson, StatusLastErrorDerivedFromReason) {
    WifiStatusSnapshot s{};
    s.last_disconnect_reason = 15;
    std::string json = WifiStatusToJson(s);
    EXPECT_NE(std::string::npos, json.find("\"last_error\":\"auth\""));
    EXPECT_NE(std::string::npos, json.find("\"last_error_reason\":15"));
    s.last_disconnect_reason = 201;
    EXPECT_NE(std::string::npos, WifiStatusToJson(s).find("\"last_error\":\"not_found\""));
    s.last_disconnect_reason = 203;
    EXPECT_NE(std::string::npos, WifiStatusToJson(s).find("\"last_error\":\"timeout\""));
    s.last_disconnect_reason = 0;
    EXPECT_NE(std::string::npos, WifiStatusToJson(s).find("\"last_error\":\"\""));
    s.last_disconnect_reason = 8;   // 自己断的：不算失败
    EXPECT_NE(std::string::npos, WifiStatusToJson(s).find("\"last_error\":\"\""));
}

TEST(WifiJson, ConnectFieldsNeverLeakPassword) {
    WifiStatusSnapshot s{};
    s.configured = true;
    s.connect_pending = true;
    s.connect_error = (uint8_t)WifiConnectError::kAuth;
    snprintf(s.connect_target, sizeof(s.connect_target), "%s", "ShopWiFi");
    snprintf(s.ssid, sizeof(s.ssid), "%s", "ShopWiFi");
    std::string json = WifiStatusToJson(s);
    EXPECT_EQ(std::string::npos, json.find("password"));
    EXPECT_EQ(std::string::npos, json.find("passwd"));
}

// ============================================================================
// 快照仍是平凡可拷贝的小 POD（跨线程读；新增 4 字段后不得超限）
// ============================================================================
TEST(WifiStatus, SnapshotWithConnectFieldsIsSmallPod) {
    EXPECT_TRUE(std::is_trivially_copyable<WifiStatusSnapshot>::value);
    EXPECT_TRUE(std::is_standard_layout<WifiStatusSnapshot>::value);
    EXPECT_LE(sizeof(WifiStatusSnapshot), (size_t)192);
}

TEST(WifiStatus, ConnectFieldDefaultsAreSafe) {
    WifiStatusSnapshot s{};
    EXPECT_FALSE(s.connect_pending);
    EXPECT_EQ(0, (int)s.connect_error);
    EXPECT_EQ(0, (int)s.connect_error_reason);
    EXPECT_EQ('\0', s.connect_target[0]);
}

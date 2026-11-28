#ifndef _WIFI_CONNECT_ERROR_H_
#define _WIFI_CONNECT_ERROR_H_

/// WiFi 连接失败的分类（能力移植自 esp32-dmx-relay，设计 specs/2026-11-28-wifi-provisioning.md）
///
/// 用途：把驱动的"断开原因码"翻译成用户能看懂的类别，Web UI 据此给出排查建议。
/// 纯函数、不依赖 ESP 头文件，可上片上单测宿主，也可在宿主 g++ 下直接跑。
enum class WifiConnectError {
    kNone = 0,
    kNotFound,  // 找不到该 SSID（AP 关闭 / 超出范围 / 5GHz 专用 / 隐藏）—— 驱动 NO_AP_FOUND(201)
    kAuth,      // 认证或四次握手失败（**密码错最常见** / 加密方式不匹配 / 接入控制拒绝）
    kTimeout,   // 扫到了但连不上，重试耗尽（信号弱 / 路由器达连接上限）
    kOther,     // 写入配置或发起连接直接失败（非 WiFi 层）
    kDhcp,      // 已关联 AP，但迟迟拿不到 IP（DHCP 失败 / 地址池耗尽）
};

/// 分类名 —— Web API 的稳定字符串（"" = 无失败；前端 wifi-connect.js 按它出文案）
const char* WifiConnectErrorName(WifiConnectError error);

/// ESP WiFi 断开原因码是否属于"认证/握手失败"（密码错误最常见）。
/// 集合与源项目一致：2 AUTH_EXPIRE / 14 MIC_FAILURE / 15 4WAY_HANDSHAKE_TIMEOUT /
/// 23 802_1X_AUTH_FAILED / 202 AUTH_FAIL / 204 HANDSHAKE_TIMEOUT。
bool IsWifiAuthFailure(int reason);

/// 断开原因 → 分类。associated = 本次曾经关联上 AP 之后才断（DHCP 阶段的问题）。
/// 0 与 8(ASSOC_LEAVE，本机主动断开) 不算失败；201 → kNotFound；认证集合 → kAuth
/// （优先于 kDhcp）；associated → kDhcp；其余 → kTimeout。
WifiConnectError ClassifyWifiDisconnect(int reason, bool associated);

/// 用户发起的连接：第 attempt 次（从 1 起）失败后是否就此判负。
/// 认证失败立即判负（密码错，重试无意义）；其它原因最多试满 kWifiUserConnectAttempts 次。
constexpr int kWifiUserConnectAttempts = 3;
bool WifiUserAttemptShouldFail(int attempt, bool auth);

#endif  // _WIFI_CONNECT_ERROR_H_

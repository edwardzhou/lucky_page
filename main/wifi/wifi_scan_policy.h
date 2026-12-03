#ifndef _WIFI_WIFI_SCAN_POLICY_H_
#define _WIFI_WIFI_SCAN_POLICY_H_

#include "wifi/wifi_config.h"   // WifiStaState（该头无 ESP 依赖，主机可编译）

/// WiFi 扫描与连接状态的兼容策略（纯函数，无依赖，主机可测）。
///
/// 2026-12-03 用户要求：**扫描不需要先断开当前连接**。ESP-IDF 支持已连接时扫描；扫描的 2~3 s 内射频
/// 离开工作信道，设备网络会短暂卡顿，连接保持（弱信号下偶发掉线由后台退避重连兜底）。
/// 真正的坑在状态机：已连接时扫描**不得**把状态切成 kScanning / 结束回 kIdle —— 否则页面显示掉线、
/// 还可能被状态刷新翻成 kDisconnected 触发后台重连。所以已连接时"进出扫描都不改状态"。
/// 设计：specs/2026-12-03-wifi-scan-while-connected.md

/// 能否发起扫描：空闲 / 已断开 / **已连接** 可扫；正在连接、正在扫描不可（防堆叠由驱动 s_scan_running 幂等）
bool WifiStaCanScan(WifiStaState s);

/// 扫描期间应处于的状态：已连接 → 保持 kConnected；其余 → kScanning
WifiStaState WifiStaStateDuringScan(WifiStaState before);

/// 扫描结束（含失败）应回到的状态：已连接 → kConnected；其余 → kIdle（是否已连由状态刷新兜底）
WifiStaState WifiStaStateAfterScan(WifiStaState before);

/// 扫描被拒时的提示（只剩"正在连接中"这一种原因；不再建议先断开）。不回空串
const char* ScanRefusedText(WifiStaState st);

#endif  // _WIFI_WIFI_SCAN_POLICY_H_

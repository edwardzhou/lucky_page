# 设计：已连接时允许扫描 WiFi（不再要求先断开，2026-12-03）

## 需求

用户：「扫描 WiFi，不需要断开当前连接」。此前策略"已连接时拒绝扫描（怕打断 STA）"作废。

## 事实核对

- ESP-IDF 支持 STA **已连接时扫描**（`esp_wifi_scan_start` 阻塞/非阻塞皆可）。扫描期间射频离开工作信道
  约 2~3 s：设备网络**短暂卡顿**，连接保持；弱信号下有小概率掉线（已有后台退避重连兜底）。
- 旧注释"连着路由器时扫描会打断 STA 连接"是 page-player 时代的保守策略，不是驱动限制。
- **真正的坑在状态机**：现有 `Scan()` / `StartAsyncScan()` 把状态切到 `kScanning`、结束回 `kIdle`。
  已连接时照做 → 结束后状态错成"空闲"：页面显示掉线、`WiFiApState()` 可能把它翻成 `kDisconnected`
  → 触发后台重连。所以已连接时扫描**不得改动连接状态**。

## 方案

| 层 | 改动 |
|---|---|
| 纯逻辑（新文件 `wifi/wifi_scan_policy.{h,cc}`，无依赖、主机可测） | `WifiStaCanScan(s)`：`kIdle/kDisconnected/kConnected` 可扫，`kScanning/kConnecting` 不可（`wifi_config.cc` 的同名函数改为转调，调用点不变）；`WifiStaStateDuringScan(before)`：已连接保持 `kConnected`（不切 `kScanning`），否则 `kScanning`；`WifiStaStateAfterScan(before)`：已连接回 `kConnected`，否则 `kIdle`；`ScanRefusedText(st)`：只剩"正在连接中" |
| 驱动 `wifi_manager.cc` | `Scan()` / `StartAsyncScan()` 与 `SCAN_DONE`/失败路径按上述函数设置状态；记录 `s_scan_state_before`；日志不再写"避免打断连接" |
| 页面 `wifi.html` | `scan()` 删除 409"断开并扫描"分支（409 只剩"正在连接中"→ 显示设备原因）；第 208 行提示改为"已连接也可扫描，扫描的 2~3 秒内网络会短暂卡顿" |
| 回归 | 主机单测 `test_wifi_scan_policy.cc`；`api_verify ⑥` 改为：已连接时 POST scan → 200 + 列表，且**扫描后 STA 仍连接、IP 不变**；`web_smoke` 的「热点清单已渲染」在已连接下应通过 |

## 不变的部分

- "连接在途（kConnecting）拒绝扫描"；扫描堆叠由 `s_scan_running` 幂等。
- `PUT /api/wifi`（更换网络）在已连接/连接在途时仍拒绝 —— 那是另一个功能（先断开再换），本次不动。

## 验证

主机 TDD 先红后绿；真机：设备已连 STA 时串口 `wifi ascan` / 页面扫描出列表，`wifi` 显示 STA 仍连接、IP 不变；
`api_verify`、`web_smoke`、`mobile_layout_check`。

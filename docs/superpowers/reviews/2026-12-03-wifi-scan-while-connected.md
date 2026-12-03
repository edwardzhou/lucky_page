# 评审：已连接时允许扫描 WiFi + 「附近 WiFi」卡前移（2026-12-03）

设计：`specs/2026-12-03-wifi-scan-while-connected.md`

## 现象

1. WiFi 页点「扫描」→ `POST /api/wifi/scan` 返回 **409**（控制台一行 `Failed to load resource`），
   页面弹「扫描会打断当前连接 → 断开并扫描」。用户要求：**扫描不需要断开当前连接**。
2. 扫描出的「附近 WiFi」清单卡位于「以太网（有线）」之后，用户要求**前移**。

## 根因

- 旧策略 `WifiStaCanScan` 只在 `kIdle/kDisconnected` 放行 —— 是 page-player 时代的保守规则，不是驱动限制：
  ESP-IDF 支持已连接扫描；扫描 2~3 s 内射频离开工作信道，网络短暂卡顿、连接保持。
- **真正的坑在状态机**：`Scan()`/`StartAsyncScan()` 把状态切 `kScanning`、结束回 `kIdle`。已连接时照做 →
  页面显示掉线，且 `WiFiApState()`/后台重连可能被误导。所以已连接时"进出扫描都不许改状态"。

## 修法

| 层 | 改动 |
|---|---|
| 纯逻辑 | 新 `wifi/wifi_scan_policy.{h,cc}`：`WifiStaCanScan`（放开 kConnected）、`WifiStaStateDuringScan/AfterScan`（已连接保持）、`ScanRefusedText`（只剩"正在连接中"）；`wifi_config.cc` 的旧实现删除（`wifi_config.h` 声明保留，调用点不变） |
| 驱动 | `wifi_manager.cc`：同步 `Scan()` / 异步 `StartAsyncScan()` 记录 `s_scan_state_before`，按策略设状态；SCAN_DONE（含"非本次异步"分支）与各失败路径用 `WiFiApState()` 以驱动事实兜底 |
| 页面 | `wifi.html`：409 分支删除（只显示设备原因）；提示文案改为"已连接也可以直接扫描（2~3 秒内短暂卡顿）"；卡片顺序改为 连接操作 → **附近 WiFi** → 手动连接 → 以太网 → 已保存 WiFi |
| 文档 | AGENTS.md §1.7 扫描白名单行与配网段更新 |

## 验证证据（强制规则 10）

| 层 | 用例 | 结果 |
|---|---|---|
| 纯逻辑（主机） | 新增 `test_wifi_scan_policy.cc` 5 项（先红后绿）；`test_wifi_config.cc` 的 `kConnected` 断言按需求翻转 | 5 / 0 |
| 接口 | `api_verify.py ⑥` 重写为异步（POST `status=started` → GET 轮询到 `running=false`）+ 结果字段 + **扫描前后 `CONNECTED` 且 IP 不变** | 全段 ✅；总数 **149 / 0** |
| 页面冒烟 | `web_smoke.py`：改点「扫描 WiFi」按钮走真实路径；等待真实行（排除 `.skel` 骨架占位）+ **「附近 WiFi」卡在「以太网」之前**（DOM + 视觉 y 坐标） | **69 / 0** |
| 手机布局 | `mobile_layout_check.py` | **123 / 0** |
| 真机 | 已连接时 HTTP 扫描：8~10 个网络、`sta_state=CONNECTED`、`ip=192.168.0.110` 不变；串口 `wifi ascan` 同结论 | ✅ |
| 构建 | s3-eth + lucky（lucky 需 `reconfigure` 才收集新文件 —— 铁律 21 再现） | ✅ |

## 踩坑

- `api_verify.py` 的 `call()` 返回**文本**不是字典，直接 `.get` 抛异常（脚本中途静默退出）→ `json.loads` 后再取字段。
- 冒烟的 `#aplist .ap` 把扫描动画的 **3 个骨架行**（`.ap.skel`）当成"清单已渲染"（假绿），
  且直接 `fetch POST` 不启动页面的轮询 → 列表永远空。改为点按钮 + 只认 `:not(.skel)` 的真实行。
- 两次 PowerShell here-string 替换静默不匹配（缩进/引号），只能靠 grep 核对发现 —— 铁律 1 再次生效。
- 已连接但信号弱时扫描仍可能掉线（物理层），后台退避重连照旧兜底；属预期，不额外处理。

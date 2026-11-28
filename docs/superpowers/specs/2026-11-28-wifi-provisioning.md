# WiFi 配网能力移植设计（来自 esp32-dmx-relay）

日期：2026-11-28 · 状态：实施中 · 来源项目：`F:/esp32_work/esp32-dmx-relay`

## 需求（用户原话）

> 复制 esp32-dmx-relay 里面的 WiFi 配置能力（首次自动提示配网、wifi sta 密码错误提示等）。

即三件事：

1. **首次自动提示配网**：设备从未保存过 WiFi 时，网页自动弹出「设备尚未配置 WiFi」引导。
2. **STA 密码错误等失败要有明确提示**：分类（密码错 / 找不到 / 超时 / 取不到 IP）+ 原因码 + 排查建议 + 就地改密码重试。
3. 配套（"等"）：**连上才落盘**（错密码不保存、重启后不再反复试错）、取消连接、DHCP 超时判定。

## 现状差距（改前）

| 现象 | 根因 |
|---|---|
| 输错密码后页面只显示「连接中…」，最多一条 `上次断开原因：密码错误或认证失败(4WAY_HANDSHAKE_TIMEOUT)` | 无失败分类、无排查建议；`last_reason` 只是粗粒度文本 |
| 错密码**被保存**，之后每次开机都拿错密码去试（1s…60s 退避永不停） | `PUT /api/wifi` → `ApplySta` 先落盘再连接 |
| 从未配网的设备打开页面没有任何引导 | 接口没有 `needs_net_setup`，页面也没有提示模块 |
| 连接进行中无法取消 | 没有取消接口 |
| 已关联 AP 但拿不到 IP 时永远「连接中」 | 没有 DHCP 超时判定 |

## 源项目能力与本项目改造对照

| 源项目（dmx-relay） | lucky-page | 理由 |
|---|---|---|
| `ConnectTo`：先全信道扫描→只连目标→拿到 IP 才写 `SsidManager`；失败不保存 | `wifi_manager::ConnectTo`：**不预扫描**，直接连接；拿到 IP 才写 `wifi_list`；失败不保存 | 本项目硬规则「扫描白名单不放松」（已连接时扫描会打断 STA，真机事故）。不预扫描也能分类：`NO_AP_FOUND(201)` 由驱动在 connect 阶段照样上报 |
| 已连接时也可切换：扫描期保留旧连接，切换失败回滚旧网络（restore_pending 等一套状态） | **已连接 / 连接中时拒绝新连接**，提示先「断开」（凭据保留）；断开后再连新网络，失败则后台自动连回已保存网络 | 不做回滚状态机（复杂、本项目无此诉求）；"断开再连"已能覆盖更换网络的场景，且失败后自动回到旧网络 |
| `WifiConnectError` 七类（含 scan） | 六类：`kNone/kNotFound/kAuth/kTimeout/kDhcp/kOther`（无预扫描故无 scan） | 诚实建模，不造永远不会出现的分类 |
| `IsWifiAuthFailure`：{2,14,15,23,202,204} | 原样移植 | 密码错误最常见的原因码集合 |
| `ConnectTimer`：已关联 20s 无 IP → dhcp 失败 | 同（仅对用户发起的连接生效） | 防 pending 永久挂住 |
| `CancelConnect` | `CancelConnect`：进行中 → 取消；已失败 → 清除上次失败（对话框"关闭"用） | 同 |
| `/api/status` 带 `needs_net_setup` + 9 个 connect 字段 | `GET /api/wifi` 带 `connect_pending/connect_target/connect_error/connect_error_reason/last_error/needs_net_setup` | 本项目 `/api/status` 走主线程（`MainSync`），抽奖期间会被挡住；`/api/wifi` 直读快照更轻 |
| 失败结果只针对用户发起的连接 | 用户发起 → `connect_error/_reason/target`（**冻结**，后台重连不覆盖）；后台重连 → `last_error`（由最近断开原因派生） | 用户要的"密码错误提示"也包含"已保存网络的密码错了"这种情况；两类信息都要有，且不能互相覆盖（后台 1s 后重连会把用户刚看到的 B 的失败刷成 A 的） |
| 前端 `wifi-connect.js`（纯文案逻辑，node 可测） | 同名移植，去掉 restore 文案，导出 `window.LuckyWifiConnect` | 纯逻辑可单测 |
| 前端 `net-setup-prompt.js`（页面提供弹窗容器） | 同名移植；弹窗**由模块动态创建**（`<dialog class="lp-dialog">`，走设计系统），8 个页面引入（`wifi.html` 自身就是配网页，不引） | 不必在 8 个页面里复制弹窗 HTML |
| `connect-saved` 接口 | 不做；本项目已有 `POST /api/wifi/reconnect`（用已保存凭据重连） | 能力已存在 |
| —— | **新增 `POST /api/wifi/promote {ssid}`**：已保存网络纯重排 | `PUT` 改为"连上才保存"后，原「优先」（重新提交密码走 PUT）在已连接时会被拒；重排本来就不该要密码、不该触发连接 |

## 数据模型

`WifiStatusSnapshot`（定长 POD，跨线程读）新增 4 个字段，总大小 ≤ 192B（单测锁定）：

```cpp
bool    connect_pending;        // 用户发起的连接进行中
uint8_t connect_error;          // WifiConnectError（用户发起的那次结果，冻结）
int16_t connect_error_reason;   // 驱动原因码（0 = 非 WiFi 层失败）
char    connect_target[33];     // 本次目标 SSID（非密码）
```

`GET /api/wifi` 新增字段（**均不含密码**，单测锁定）：

| 字段 | 类型 | 含义 |
|---|---|---|
| `connect_pending` | bool | 用户发起的连接进行中 |
| `connect_target` | string | 目标 SSID |
| `connect_error` | "" / auth / not_found / timeout / dhcp / other | 用户发起那次的失败分类（"" = 无） |
| `connect_error_reason` | number | 驱动原因码 |
| `last_error` | 同上 | **后台**重连的失败分类（由 `last_disconnect_reason` 派生） |
| `needs_net_setup` | bool | WiFi 已启动 && 未保存任何网络 && 未连接 |

`last_reason`（旧文本字段）**保留**（`api_verify.py` 依赖），页面不再直接展示它。

## 纯函数层（上片上单测宿主，`wifi_config.cc` / 新 `wifi_connect_error.cc`）

```cpp
enum class WifiConnectError { kNone, kNotFound, kAuth, kTimeout, kOther, kDhcp };
const char* WifiConnectErrorName(WifiConnectError);         // "" | not_found | auth | timeout | other | dhcp
bool IsWifiAuthFailure(int reason);                         // {2,14,15,23,202,204}
WifiConnectError ClassifyWifiDisconnect(int reason, bool associated);
//   0 / 8(ASSOC_LEAVE，自己断的) → kNone；201 → kNotFound；认证集合 → kAuth；
//   associated（已关联后才断）→ kDhcp；其余 → kTimeout
bool WifiUserAttemptShouldFail(int attempt, bool auth);     // auth || attempt >= 3
bool NeedsNetSetup(bool wifi_capable, bool configured, bool connected);
```

## 驱动层 `wifi_manager` 变更

- **`ConnectTo(ssid, password, error)`**（主线程调用，与 `ApplySta` 同规）：
  校验 → 白名单（`WifiStaCanConnect(s_state)` 且**未连接**，否则中文原因）→ 置 `pending/target`，**密码仅放内存**（`s_connect_password`，失败即清、绝不落盘、绝不打日志）→ `StartSta`（不落盘）。
- **`GOT_IP`**：若 pending 且 ssid==target → `WifiSavedAdd` + 写 `wifi_list/wifi_ssid/wifi_pass` + `SaveSync`；清 pending/target/error。任何 GOT_IP 都清 `last_*`（已连上就不该再显示旧错误）。
- **`STA_DISCONNECTED`**：若 pending → `s_retry++`；`WifiUserAttemptShouldFail(retry, IsWifiAuthFailure(reason))` 为真 → `FailConnect(ClassifyWifiDisconnect(reason, s_associated), reason)`；否则交给 `RetryTask` 退避重试（1s、2s，共 3 次）。
- **`FailConnect(kind, reason)`**：pending=false，记录 error/reason（**保留 target** 供界面命名），清密码；有已保存网络 → 恢复其驱动配置、`s_retry=1`（后台 1s 后自动连回旧网络）；无 → 断开 + 清驱动配置 + `s_sta_running=false`（回到仅热点，`needs_net_setup` 重新为 true）。
- **DHCP 定时器**（20s 一次性，`Start()` 里创建）：`STA_CONNECTED` 启动、`GOT_IP` 停止；到点仍无 IP 且 pending → `FailConnect(kDhcp, 0)`。
- **`CancelConnect`**：pending → 同 FailConnect 的收尾但 error=kNone；否则清除上次失败与目标。
- **`RetryTask`**：pending 时不走"换下一个网络"分支；每次发起连接前置 `kConnecting`（让"连接中"状态真实，白名单才可靠——原来退避重连期间状态停在 kDisconnected，新连接会被误放行并与在途连接打架）。
- **`PromoteSaved(ssid)`**：纯重排 + 落盘；未连接且未在用户连接中 → 切到新首网络。
- **启动路径修正**：`Start()` 改为直接用 `wifi_list` 首项连接（不再 `ApplySta` 回写）。顺带修一个潜在数据损坏：原来 `RemoveSaved` 删首网络后只改 `wifi_ssid` 不改 `wifi_pass`，重启时 `ApplySta(wifi_ssid, wifi_pass)` 会用**旧首网络的密码覆盖新首网络的密码**。
- `ApplySta` 保留给 `ReconnectSta`（已保存凭据路径），语义不变。

## Web API

| 接口 | 变更 |
|---|---|
| `PUT /api/wifi {ssid,password}` | → `ConnectTo`（**语义变更：连上才保存**）。已连接/连接中 → 400 带原因（"请先断开"）；校验负例不变（仍 400 且不落库） |
| `POST /api/wifi/cancel` | 新增：取消 / 清除失败 |
| `POST /api/wifi/promote {ssid}` | 新增：纯重排（缺 ssid / 未知 ssid / 坏 JSON → 400） |
| `GET /api/wifi` | 新增 6 字段（见上） |
| 静态 `/wifi-connect.js`、`/net-setup-prompt.js` | 走 `/*` 通配 |

路由 56 → 58 条 API + 2 静态 = 60 ≤ `kMaxUriHandlers`(64)，编译期 `static_assert` 护栏不动。

## 前端

- **`wifi-connect.js`**（纯逻辑、ES5，`window.LuckyWifiConnect`）：`statusText / isConnecting / isFailure / isSuccess / shouldPoll / failureTitle / failureHints / failureCode`。文案与原因码建议表移植自源项目。
- **`net-setup-prompt.js`**（通用模块，`window.NetSetupPrompt`）：进页面查 `GET /api/wifi`，`needs_net_setup === true` 才弹；同一浏览器会话只提示一次（sessionStorage）；勾选「不再提示」写 localStorage；存储/接口异常一律兜底不抛。「去配网」跳 `wifi.html`（经 `L.link` 保留 demo 参数）。
- **`wifi.html`**：
  - 连接对话框 `#connDlg`（原生 `<dialog class="lp-dialog">`）：进度条 + 已等待秒数 → 失败：标题（`failureTitle`）+ 建议列表 + 原因码 + **密码输入框（预填上次密码）** + [重试] [取消/关闭]；取消 → `POST /api/wifi/cancel`。
  - 状态卡：STA 状态文案改由 `statusText` 给出（已连接 / 正在连接 X / 连接 X 失败 / 已断开 / 未配置）；后台失败（`last_error`）在状态卡内显示同样的标题 + 建议 + 「重新输入密码」（预填 SSID）。
  - 「优先」改走 `POST /api/wifi/promote`（不再要密码）。
  - 扫描被拒的提示改为与连接一致的指引（"先点断开，凭据保留"），同步/异步两处同文案。
- 8 个页面（除 `wifi.html`）在 `app.js` 之后引入 `net-setup-prompt.js`（node 测试断言接线）。
- `demo.js`：wifi mock 补 `needs_net_setup/connect_pending/connect_error` 字段，补 cancel/promote 路由。
- 样式：对话框走 `app.css` 的 `.lp-dialog`；页面内联只写连接对话框特有部分（进度条/建议列表），手机端在 `@media(max-width:640px)` 内补 44px 触控与 16px 输入（对话框在 `.lp-content` 之外，吃不到现有手机规则）。

## 串口

- `wifi set <ssid> [pass]` → `ConnectTo`（连上才保存；输出"已发起连接"）。
- 新增 `wifi cancel`。
- `wifi` 状态打印增加：目标 / 进行中 / 失败分类(原因码)。

## 安全（强制规则 9）

- 待验证密码只在 `s_connect_password`（内存），成功/失败/取消即清；日志与接口只出现 SSID、分类、原因码。
- `WifiStatusToJson` 新字段不含 password/passwd（单测锁定）；`api_verify` 的"响应全文不含明文密码"断言继续覆盖。

## 降级（规则 7）

- `ConnectTo` / `CancelConnect` / `PromoteSaved` 任何驱动错误只返回 false + 中文原因，不 abort；AP 与抽奖不受影响。
- DHCP 定时器创建失败只打日志（退化为无超时判定，界面 45s 轮询超时兜底）。

## 验证

| 层 | 内容 |
|---|---|
| 片上单测 | 新 `test_apps/main/test_wifi_connect.cc`：分类 / 认证码集合 / 重试策略 / `NeedsNetSetup` / JSON 新字段与不漏密码 / POD ≤192B |
| node | `scripts/wifi_connect_test.mjs`（标题/建议/原因码/状态文案）；`scripts/net_setup_prompt_test.mjs`（判定/会话标记/不再提示/兜底/并发 + 8 页接线） |
| 编译 | `idf.py build`（主固件）+ `test_apps` 固件编译（证明可链接） |
| HTTP | `api_verify.py` 新增：新字段与类型、`needs_net_setup` 一致性、cancel/promote 负例、已连接时 PUT → 400、两个静态模块可达 |
| 冒烟 | `web_smoke.py`：两模块已加载、对话框存在 |
| 真机清单（本机无设备，留待有设备的会话） | ① 新设备开机打开首页弹配网提示，勾"不再提示"后不再弹 ② 故意输错密码 → 2~5s 内弹"WiFi 密码或加密方式不匹配"+建议，已保存列表**没有**该网络 ③ 原地改对密码重试 → 连上且出现在已保存列表 ④ 已保存网络密码错（路由器改密码）→ 状态卡显示失败与建议，重输后恢复 ⑤ 连接中点取消 → 回到之前状态 ⑥ 已连接时提交新网络 → 400 提示先断开 |

# WiFi 配网能力移植 实施计划

设计：`specs/2026-11-28-wifi-provisioning.md` · 来源：`esp32-dmx-relay` · 评审：`reviews/2026-11-28-wifi-provisioning.md`

> TDD 顺序：每步先写会失败的测试 → 最小实现 → 重构。测试文件新增后必须 `idf.py -B build reconfigure`
> （`test_apps/main/CMakeLists.txt` 用 `file(GLOB)`，只 build 不会收集新文件 —— 踩坑铁律 21）。
> 本机（Windows 工作树）无设备：片上单测改用 g++ + unity 兼容垫片在宿主跑**同一份测试文件**；
> 浏览器校验用临时 venv + 系统 Edge。真机清单见评审。

## Step 1 纯函数层（先测试后实现）
- [x] 新 `main/wifi/wifi_connect_error.{h,cc}`：`WifiConnectError` / `WifiConnectErrorName` / `IsWifiAuthFailure` /
      `ClassifyWifiDisconnect` / `WifiUserAttemptShouldFail`
- [x] `wifi_config.{h,cc}`：`NeedsNetSetup`；`WifiStatusSnapshot` 加 4 字段（145B ≤ 192）；`WifiStatusToJson` 加
      `connect_pending/connect_target/connect_error/connect_error_reason/last_error/last_error_reason`
- [x] 新 `test_apps/main/test_wifi_connect.cc`（先红：头文件不存在编译失败 → 后绿 14/14）；`test_apps/main/CMakeLists.txt`
      的 `WIFI_SOURCES` 加 `wifi_connect_error.cc`
- [x] 宿主跑同一测试文件（g++）：新 14/14 + 既有 `test_wifi_config.cc` 49/49 回归

## Step 2 驱动层 `wifi_manager`
- [x] 状态：`s_connect_pending / s_connect_target / s_connect_password / s_connect_error / s_connect_reason /
      s_associated` + DHCP 一次性定时器（20s）
- [x] `ConnectTo` / `CancelConnect` / `PromoteSaved`；`StartSta`/`ApplyDriverConfig` 拆出"只连不存"；`ApplySta` 删除
- [x] 事件：DISCONNECTED（pending 分支 + 分类判负）、GOT_IP（连上才落盘，经 `Application::Schedule` 投主线程）、
      STA_CONNECTED（启动 DHCP 定时器）
- [x] `RetryTask`：pending 不换网络；发起前置 `kConnecting`；候选项按值拷贝（不在锁外持有引用）
- [x] 启动路径改用 `wifi_list` 首项（修"删首网络后旧密码覆盖新首网络"）；旧单网络字段一次性迁入列表
- [x] `Status()` 填新字段；已连接时 `ssid` 以驱动事实为准；扫描被拒文案与连接指引统一

## Step 3 Web API + 串口
- [x] `PUT /api/wifi` → `ConnectTo`；新增 `POST /api/wifi/cancel`、`POST /api/wifi/promote`；`GET /api/wifi` 加
      `needs_net_setup`；路由 56→58（+2 静态 = 60 ≤ 64，护栏不动）
- [x] 串口：`wifi set` → `ConnectTo`；`wifi cancel`；状态打印连接进行中 / 上次失败分类

## Step 4 前端（先测试后实现）
- [x] `scripts/wifi_connect_test.mjs`（先红）→ `wifi-connect.js`（9 组用例）
- [x] `scripts/net_setup_prompt_test.mjs`（先红）→ `net-setup-prompt.js`；8 页接线（批量改写后逐文件核对 + diff 核对）
- [x] `wifi.html`：`#connDlg` 连接对话框 + 轮询 + 失败就地重试；状态卡后台失败提示；「优先」走 promote；状态文案走模块
- [x] `demo.js` 补字段与路由；`app.css` 补 `.lp-net-setup-*` 与 `.lp-dialog` 手机规则（44px / 16px）

## Step 5 验证与评审
- [x] `node scripts/wifi_connect_test.mjs`（9 组）、`node scripts/net_setup_prompt_test.mjs`（16 组）全过
- [x] 主固件 `idf.py build` → `Project build complete`（app 0x24de30，23% 余量）；单测宿主固件编译（见评审）
- [x] `mobile_layout_check.py`（临时 venv + Edge）102/102；浏览器流程冒烟 49/49；截图人眼确认 4 张
- [ ] `api_verify.py` / `web_smoke.py`：已补用例、语法通过；**需真机才能跑**（本机无设备）
- [ ] 片上单测（`run_tests.py`）：**需真机**；宿主已用同一测试文件跑过纯函数部分
- [x] 评审记录 `reviews/2026-11-28-wifi-provisioning.md`；AGENTS.md 代码地图 / §1.7 / §五 / §六 同步

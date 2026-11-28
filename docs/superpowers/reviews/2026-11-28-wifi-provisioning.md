# 评审 42：WiFi 配网能力移植（来自 esp32-dmx-relay）

日期：2026-11-28 · 结果：**编译/单测/前端全部通过；真机验证待有设备的会话**（本机 Windows 工作树无串口设备）
设计：`specs/2026-11-28-wifi-provisioning.md` · 计划：`plans/2026-11-28-wifi-provisioning.md`

## 现象（需求）

用户要求：复制 `esp32-dmx-relay` 的 WiFi 配置能力 —— **首次自动提示配网**、**STA 密码错误提示**等。

改前的差距（逐条对应）：

| 现象 | 根因 |
|---|---|
| 输错密码只看到「连接中…」+ 一行 `上次断开原因：密码错误或认证失败(4WAY_HANDSHAKE_TIMEOUT)` | 没有失败分类、没有排查建议、没有就地改密码重试 |
| **错密码被保存**，之后每次开机都拿错密码去试（1s…60s 退避永不停） | `PUT /api/wifi` → `ApplySta` 先落盘再连接 |
| 从未配网的设备打开页面没有任何引导 | 没有 `needs_net_setup`，也没有提示模块 |
| 连接进行中无法取消；已关联但拿不到 IP 时永远「连接中」 | 没有取消接口、没有 DHCP 超时判定 |
| 已连接时提交新网络会把当前连接掐断 | `ApplySta` 没有状态白名单 |

## 修法

**纯函数层**（上片上单测宿主，新增 `main/wifi/wifi_connect_error.{h,cc}`）
- `WifiConnectError{None,NotFound,Auth,Timeout,Other,Dhcp}` + 稳定 API 字符串；`IsWifiAuthFailure`（{2,14,15,23,202,204}）；
  `ClassifyWifiDisconnect(reason, associated)`（0/8 不算失败、201→NotFound、认证集合优先于 Dhcp）；
  `WifiUserAttemptShouldFail(attempt, auth)`（认证失败立即判负，其它最多 3 次）；`NeedsNetSetup(capable, configured, connected)`。
- `WifiStatusSnapshot` 加 `connect_pending/connect_error/connect_error_reason/connect_target[33]`（145B ≤ 192 单测锁死）；
  JSON 新增 6 字段，`last_error` 由 `last_disconnect_reason` 派生（不另存，避免两处打架）。

**驱动层 `wifi_manager`**
- `ConnectTo`：校验 → **白名单**（`WifiStaCanConnect` 且未连接；已连接/在途返回中文原因，不动状态）→ 密码**仅内存** → 连接。
- `GOT_IP`：pending 且连的是目标 → `Application::Schedule` 投**主线程**写 Settings（Settings 归主线程所有）；任何 GOT_IP 清旧错误。
- `STA_DISCONNECTED`：pending → `s_retry++`，`WifiUserAttemptShouldFail` 为真即 `FailConnect(Classify…)`；否则交给 `RetryTask` 退避重试（1s/2s）。
- `FailConnect`：冻结 `connect_error/reason`（保留 target），清密码；有已保存网络 → 恢复其配置、`s_retry=1` 后台 1s 自动连回；无 → 断开、清驱动配置、回仅热点。
- DHCP 定时器（20s 一次性）：`STA_CONNECTED` 启动、`GOT_IP`/断开停止；到点无 IP 且 pending → `FailConnect(kDhcp)`；创建失败只降级。
- `CancelConnect`（进行中→取消；否则清除上次失败）、`PromoteSaved`（纯重排 + 未连接空闲时切换）。
- `RetryTask`：pending 不换网络；发起连接前置 `kConnecting`（让"连接中"真实，白名单才可靠）；候选项按值拷贝。
- **启动路径修正**：直接用 `wifi_list` 首项连接（列表是唯一真源），旧单网络字段一次性迁入。
  顺带修一个潜在数据损坏：原 `RemoveSaved` 删首网络后只改 `wifi_ssid` 不改 `wifi_pass`，重启时 `ApplySta` 会用**旧密码覆盖新首网络**。
- `ApplySta` 删除（"先存再连"的口子不留）；扫描被拒文案与连接指引统一（先断开、凭据保留、连不上自动连回）。

**Web / 串口**
- `PUT /api/wifi` → `ConnectTo`（**语义变更：连上才保存**）；新增 `POST /api/wifi/cancel`、`POST /api/wifi/promote`；`GET /api/wifi` 加 `needs_net_setup`。
  路由 56→58，+2 静态 = 60 ≤ `kMaxUriHandlers`(64)，`static_assert` 护栏不动。
- 串口 `wifi set` → `ConnectTo`；新增 `wifi cancel`；`wifi` 打印连接进行中 / 上次失败分类(原因码)。

**前端**
- `wifi-connect.js`（纯逻辑，node 可测）：状态文案 / 失败标题 / 建议 / 原因码。与源项目的差异：原因码 0 的 `auth` 也给"密码或加密方式不匹配"（更有行动价值），去掉 restore 文案。
- `net-setup-prompt.js`：通用模块，**自动判定**（DOM 就绪即调 `maybePrompt`），动态创建 `<dialog class="lp-dialog">`（走设计系统，不在 8 个页面复制 HTML）；
  查 `/api/wifi`（不走主线程的 `/api/status`）；sessionStorage 一次 / localStorage 不再提示；任何异常兜底。8 页引入（wifi.html 本身是配网页，不引）。
- `wifi.html`：`#connDlg` 连接对话框（进度 → 失败：标题/建议/原因码/预填密码/重试/取消）；状态卡后台失败面板 + 「重新输入密码」预填；「优先」改走 promote（不再要密码）；状态文案由模块给出（`data-cls` 驱动页头 chip）。
- `app.css`：`.lp-net-setup-*`；`.lp-dialog` 手机规则（按钮 44px / 输入 16px —— 对话框在 `.lp-content` 之外，吃不到现有手机规则；顺带让 `L.confirm` 的弹窗也达标）。
- `demo.js`：wifi mock 补字段，PUT 改为先 pending 再 1.5s 成功，已连接时 400；补 cancel/promote 路由。

## 本机踩坑（排障先查这里）

1. **基线构建失败：`GPIO_NUM_43 was not declared`** —— 首次构建漏了 `set-target esp32s3`，生成了 esp32 经典版配置；`dependencies.lock` 的 `target:` 也被改坏。删掉错误的 `build/`、`sdkconfig`、还原锁文件后重跑。Windows 上手工导出环境：`IDF_PATH=F:\esp\v6.1\esp-idf`、`IDF_TOOLS_PATH=F:\Espressif\tools`、`IDF_PYTHON_ENV_PATH=…\python\v6.1\venv`、`ESP_IDF_VERSION=6.1`、`ESP_ROM_ELF_DIR`，并把 cmake/ninja/xtensa 加进 PATH。
2. **配网提示模块"导出了却没人调用"**（铁律 3 再现）：node 单测 16 组全绿（都是显式调用 `maybePrompt()`），浏览器里首页**永远不弹**。修法：模块自己按 `readyState` 自动判定；补用例 15（不手动调用也要弹 + loading 等 DOMContentLoaded）。
3. **vm 里的数组与宿主不同 realm**：`deepStrictEqual([], [])` 失败 —— 改比 `.length`。
4. **测试脚本自身三处笔误**（切片协程、`pw`/`pass` id、引号错配）各跑挂一次，都不是产品问题 —— 归因前先看报错行在哪个文件。
5. `RetryTask` 在锁外持有 `s_candidates` 引用（既有）；这次新增了 `CommitConnectedCredentials` 写点 → 改为锁内按值拷贝。

## 验证证据

| 层 | 内容 | 结果 |
|---|---|---|
| 编译·主固件 | `idf.py -B build build`（Windows 手工环境） | `Project build complete`，app 0x24df50（3MB 槽 23% 余量），**改动文件零新增告警** |
| 编译·单测宿主 | `cd test_apps && idf.py -B build set-target esp32s3 && build` | `Project build complete`；`test_wifi_connect.cc.obj` / `wifi_connect_error.cc.obj` 均已生成（新文件被 GLOB 收集并链接） |
| 片上单测·宿主替代 | **同一份测试文件** `test_wifi_connect.cc` 用 g++ + unity 兼容垫片跑（`build/hosttest/`，不入库） | **14 PASSED / 0 FAILED**（先红：头文件不存在编译失败；后绿） |
| 回归·宿主 | 既有 `test_wifi_config.cc` 同法 | **49 PASSED / 0 FAILED**（JSON 改动未破坏旧断言） |
| 前端纯逻辑 | `node scripts/wifi_connect_test.mjs` / `node scripts/net_setup_prompt_test.mjs` | **9 组 / 16 组 全 PASS**（先红后绿；含 9 页接线断言、自动判定） |
| 布局 | `mobile_layout_check.py`（临时 venv + 系统 Edge，`build/pw/run_layout.py`） | **102/102**（9 页手机+桌面，与评审 41 基线数一致） |
| 浏览器流程 | `build/pw/wifi_flow_smoke.py`（demo 模式） | **49/49**：已连接时提交→400 并指引先断开；断开→连接→进行中→成功且进已保存首位；失败对话框（标题/建议/原因码/预填密码）；重试成功；取消后不再连接；后台失败面板+预填；首页/奖池页配网提示、会话一次、不再提示、去配网跳转；手机视口两对话框无溢出、按钮≥44、输入≥16 |
| 纸面 | 截图 4 张（`build/pw/shots/`）人眼确认 | 桌面/手机 × 连接失败/配网提示，版式正常 |
| 脚本 | `api_verify.py` / `web_smoke.py` 补用例 | `ast.parse` 通过；**需真机**才能跑 |

**未验证（本机无串口设备）**：片上单测实跑（预期 **339 PASSED**，= 原 325 + 新 14；数字不符必须停下核对）、`api_verify.py`、`web_smoke.py`、以及下面的真机清单。

## 真机验证清单（有设备的会话按此跑，跑完把主固件整包烧回）

1. `python3 test_apps/run_tests.py` → 339 PASSED / 0 FAILED，单次启动无重启。
2. 新设备（或先 `wifi off`）开机打开 `http://192.168.4.1/` → 弹「设备尚未配置 WiFi」；勾「不再提示」后刷新不再弹；点「去配网」到网络页。
3. 故意输错密码 → 2~5 秒内弹「WiFi 密码或加密方式不匹配「X」」+ 建议 + `原因码 202`；**已保存列表没有该网络**；串口 `wifi` 显示 `上次连接「X」失败 → auth`。
4. 原地改对密码 → 重试 → 连上，出现在已保存列表首位；串口日志 `WiFi 凭据已保存`。
5. 路由器改密码后重启设备 → 状态卡显示「连接 X 失败」+ 建议；点「重新输入密码」预填 SSID，改对后恢复。
6. 连接中点「取消」→ 回到之前状态；已连接时提交新网络 → 400「当前已连接…请先断开」；断开后再连新网络失败 → 1~2 秒后自动连回旧网络。
7. `python3 scripts/api_verify.py <IP>`（新增 ⑤d 段）与 `python3 scripts/web_smoke.py <IP>` 全过。

## 与源项目的有意差异（详见设计）

- 不做"连接前预扫描 + 旧网络回滚"：本项目禁止已连接时扫描；改为已连接/在途拒绝并指引先断开，失败后台自动连回。
- `needs_net_setup` 放 `GET /api/wifi`（`/api/status` 走主线程，抽奖期间会被挡）。
- 原「优先」（重新提交密码走 PUT）在 PUT 改为"连上才保存"后已连接时会被拒 → 拆成纯重排接口 `POST /api/wifi/promote`。
- 无 `connect-saved`（已有 `POST /api/wifi/reconnect`）；无 `scan` 分类（无预扫描）。

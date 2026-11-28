# 网络负载配置优化 实施计划

设计：`specs/2026-11-28-net-load-tuning.md` · 来源：esp32-dmx-relay 的 WiFi/DHCP/socket 优化
**状态（2026-11-28）**：任务 1~10 全部完成；真机实测与踩坑见 `reviews/2026-11-28-net-load-tuning.md`。

**目标**：按源项目把"连接容量 + 吞吐 + 热点稳定性"搬过来，并用真机基线证明改善（改前 18 路并发只有 7～10 条成功）。

## 任务（顺序执行，每步有红→绿证据）

| # | 任务 | 做法 | 验证 |
|---|---|---|---|
| 1 | **基线** | 写 `scripts/http_load_test.py`、`scripts/captive_portal_test.py`，在改前固件上跑 | 已得：18 路首页 10/18、9/18；小票页 7/18；DNS 并发丢 1 |
| 2 | **DNS 应答（TDD）** | 先写 `test_apps/main/test_dns_response.cc`（5 组）→ g++ 跑红（头文件不存在）→ 新增 `main/wifi/dns_response.h` → 绿 | 宿主 g++ + unity 垫片；之后片上实跑 |
| 3 | **重连推迟策略（TDD）** | 先写 `test_apps/main/test_wifi_ap_defer.cc` → 红 → `wifi_config.{h,cc}` 加 `kWifiApBusyRetryMs` / `WifiRetryDeferMs()` → 绿 | 同上 |
| 4 | **配置** | 改 `sdkconfig.defaults`（参数表）；删两条死配置 | 生成目录 `config/sdkconfig.h` 逐项 grep |
| 5 | **预算头** | 新增 `main/network/net_tuning.h`（常量 + 4 条 static_assert） | g++ 对真 `sdkconfig.h` 通过、对假配置编译失败 |
| 6 | **httpd** | 会话/ backlog/ 超时取常量；`SendFileInChunks()`（4KB，PSRAM，回退栈）；`HttpdTaskHandle()` | 编译；压测 18/18 |
| 7 | **WiFi** | `kApMaxConn` → 常量；退避任务接入推迟策略；`dns_server.cc` 重写 | 编译；串口日志 |
| 8 | **串口** | `netcfg` 命令 + `help` | 真机读值 = 参数表 |
| 9 | **真机回归** | `s3-eth appflash` → `netcfg` → 压测 → captive → `api_verify` → `web_smoke` → 片上单测（烧测试宿主 → 读结果 → **整包烧回主固件**）→ 再跑一遍压测确认设备复原 | 全过 |
| 10 | **文档** | 评审记录（现象/根因/修法/证据）+ AGENTS.md（§1.7 配置表、§二代码地图、§五验证表、§六速查） | — |

## 注意

- 新增测试文件后 `test_apps` 必须 `reconfigure`（铁律 21：`file(GLOB)` 只在 configure 时求值），测试数对不上要停下核对。
- 改了 `sdkconfig.defaults`：已有的 `sdkconfig`/`sdkconfig.eth` 不会更新，本工作树是全新的（首次构建即生效）；别处升级要删文件重建。
- 设备是 S3-ETH 板：验证用 `s3-eth` 变体，烧录用 STA IP 可达的 `appflash`（不动 SPIFFS/素材）。
- 只发 GET 的验证；不出纸、不改设备数据。`web_smoke.py` 自带"快照→测试→整体还原"。

## 实施记录（2026-11-28，S3-ETH 实机 COM10）

| 任务 | 结果 |
|---|---|
| 1 基线 | 首页 18 路 10/18、9/18；小票页 7/18；DNS 并发丢 1 |
| 2 DNS（TDD） | 宿主 g++ 先红后绿 5/5；片上 5/5 |
| 3 推迟策略（TDD） | 4/4（真机行为未验证，需热点上有客户端同时 STA 断线） |
| 4~5 配置与预算头 | 生成目录 `sdkconfig.h` 逐项相符；7 条断言红绿齐备 |
| 6~8 httpd / WiFi / 串口 | `netcfg` 读值 = 设计表；`wstat` 抓到动态 RX 缓冲失败 → 配置由 6/16 修正为 **RX 8/32、TX 16/32、RX BA 16** |
| 9 真机回归 | 首页 18×3、小票页 18×4 全 18/18；`fail_fc` 0；ping 200 s 仅开机丢 6；captive 全过；`api_verify` 109/0；`web_smoke`（Edge）48/0；片上单测 **354/0**；已整包烧回并核对复原 |
| 10 文档 | 本文件 + 评审 45 + AGENTS.md（§1.7 配置行、铁律 33~38、§五/§六） |

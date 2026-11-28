# 网络负载配置优化（移植自 esp32-dmx-relay）

日期：2026-11-28 · 状态：**已实现并真机验证**（评审 45：片上单测 354/0、18 路并发全过、HTTP 109/0、冒烟 48/0）· 来源项目：`F:/esp32_work/esp32-dmx-relay`
（其设计 `docs/superpowers/specs/2026-11-12-wifi-dhcp-socket-optimization-design.md`，再上游是 esp32-dms-pager 的 S3 实板压测结论）

## 需求（用户原话）

> 复制 f:/esp32_work/esp32-dmx-relay 里面的网络负载配置优化 如连接池 内存等，支持更多连接 和 更稳定

即两件事：

1. **支持更多连接**：多台手机/电脑同时打开设备页面不卡死、不被重置（会话数 / socket / TCP / UDP 池 / AP 接入上限一起放大）。
2. **更稳定**：大页面吞吐稳定（TCP 窗口 + 分块）、热点不因后台重连反复消失、DNS 应答规范（手机连热点能弹配网页）。

## 改前基线（真机实测，2026-11-28）

设备：Waveshare ESP32-S3-ETH（`s3-eth` 变体固件，09:58 构建 = HEAD 的网络配置，`sdkconfig.defaults` 自 10-28 未改），
STA `603sys` → `192.168.5.236`，主机同网段（RTT ≈ 15 ms）。脚本 `scripts/http_load_test.py`、`scripts/captive_portal_test.py`。

| 用例 | 改前结果 |
|---|---|
| 18 路并发拉首页 `/`（7 KB） | **10/18、9/18 成功**，其余 `ConnectionResetError` |
| 18 路并发拉小票页 `/receipt.html`（64 KB） | **7/18 成功**，11 条被重置 |
| 18 路并发 API `/api/wifi` | 18/18（短请求不占会话） |
| 单连接吞吐 | 忽快忽慢：首页 5～56 KB/s、小票页 25～111 KB/s、网络页 29～66 KB/s |
| 12 路并发 DNS 查询 | **1 个超时**（UDP 收包队列只有 4 格） |
| Captive Portal 探测路径 302 / DNS A·AAAA 应答 | 全过（本项目早已按"文件真实存在才服务、否则 302"实现） |

根因：

| 现象 | 根因 |
|---|---|
| 第 13 条起连接被重置 | httpd `max_open_sockets=12`；lwip `MAX_SOCKETS=16`（httpd 12 + 监听 1 + DNS + SNTP 已占满） |
| 吞吐忽快忽慢 | TCP 窗口 2920（只有 2 个 MSS 在途）+ 2 KB 分块：每块"1 个整段 + 1 个小尾巴"，小尾巴被 Nagle 压住等延迟 ACK（主机侧最多 200 ms）→ 最坏 ≈ 5 KB/s |
| 并发 DNS 丢包 | `LWIP_UDP_RECVMBOX_SIZE=4` |
| UDP PCB 零余量 | `LWIP_MAX_UDP_PCBS=4`，恰好被"AP DHCP 服务 + DHCP 客户端（lwIP 6.1 全网口共享 1 个）+ DNS + SNTP"用满，再来一个 UDP 就 `udp_new` 失败 |

## 源项目逐项对照

| 源项目项 | 本项目现状 | 处理 | 依据 |
|---|---|---|---|
| PSRAM 优先给 WiFi/LWIP（`SPIRAM_TRY_ALLOCATE_WIFI_LWIP`） | 已有，参数一致 | **不动** | 两边 N16R8/S3R8 同为 8 MB Octal |
| httpd 会话 28 / backlog 28 / LRU 回收 / 收 6 s 发 12 s | 12 / 12 / 有 / 默认 5 s | **改** | 4 台手机 × 6 连接 + 余量；大页面在弱链路下要更长发送时间 |
| 静态文件 4 KB 分块 | 2 KB 栈缓冲 | **改** | 见根因；缓冲走 PSRAM 暂存（铁律 5） |
| lwip：socket 36 / 活动TCP 36 / 监听 8 / accept 队列 28 / recv 队列 10 / 窗口 11680 / UDP PCB 8 / DHCP 池 8 | 16 / 无 / 4 / 4 / 4 / 2920 / 4 / 4 | **改** | 见下方参数表 |
| lwip 内存池宏 `MEMP_NUM_TCP_SEG/PBUF/PBUF_POOL_SIZE=64/64/32` | 无 | **不搬** | **IDF 6.1 的 `lwipopts.h:105` 是 `MEMP_MEM_MALLOC 1`**，`memp.c` 走 `mem_malloc`，池数量不起作用；唯一强制上限是 `MEMP_NUM_TCP_PCB = CONFIG_LWIP_MAX_ACTIVE_TCP`（已改）。搬过去只是安慰剂，还会误导后人 |
| WiFi 缓冲：RX 静态 6 / 动态 16（源项目值） | RX 4 / 8，TX 8 / 8，RX BA 窗口 6 | **改，且比源项目更保守**：RX 静态 **8** / 动态 **32**、TX **16/32**、RX BA **16** | ① TX 回 IDF 默认（Kconfig：上层交帧可快于空口，会耗尽 TX 缓冲）。② **动态 RX=16（源项目值）真机会崩**：18 路 × 64KB 压测时驱动每轮近百次收包因拿不到缓冲被丢弃（丢的是 ACK/ARP/ICMP），设备"失聪"几十秒；32 时计数恒为 0（详见评审 45）。③ RX BA 16 是 IDF 对"PSRAM 优先"配置规定的下限，且驱动要求 RX BA ≤ 动态 RX、≤ 2×静态 RX —— 三者必须同步放大 |
| AP 接入上限 8，与 DHCP 池对齐 | 4，池 4 | **改 + 编译期断言锁死两者关系** | 池满时 lwip 静默踢最旧租约，手机表现为"连着热点却打不开 192.168.4.1" |
| DNS 应答独立构造（`dns_response.h`，可 Host 单测） | 旧版：就地改查询报文，不判 QR / QDCOUNT / QCLASS / 压缩指针 | **移植（TDD）** | 规范应答，杜绝在查询尾部越界追加 |
| DNS 任务 1 s 收包超时 / 安全 Stop / 去每包日志 | 阻塞 `recvfrom`；`Stop()` 强关正在用的 fd（目前无人调用） | **移植** | 强关别人正在 `recvfrom` 的 fd 属未定义行为 |
| Captive Portal：探测路径不存在 → 302 | **已有**（`StaticHandler` 按文件真实存在判定） | 不动，补真机回归脚本 | — |
| WiFi 事件任务去阻塞 | **已有**（独立退避任务） | 不动 | — |
| 扫描结果判空 / 重连耗尽后按退避重扫 / 定时器顺序 | **不适用**（`std::vector`；退避任务永不放弃） | 不动 | — |
| AP 有客户端时推迟**后台**扫描/重连 5 s | 无 | **移植**（本项目无自动扫描，只推迟后台重连） | `esp_wifi_connect()` 未固定 BSSID 会先扫全信道，APSTA 下表现为"热点消失几秒" |
| UDP 收包队列 | 4 | **显式 16**（源项目用默认 6） | 改前实测 12 路并发 DNS 丢 1 个；每格只是一个指针，代价可忽略 |

## 参数表（`sdkconfig.defaults`，两个板型共用；S3-ETH 变体经 `sdkconfig.defaults.eth` 叠加继承）

| 符号 | 改前 | 改后 | 说明 |
|---|---|---|---|
| `LWIP_MAX_SOCKETS` | 16 | **36** | httpd 28 会话 + 1 监听 + DNS + SNTP + HTTP 客户端 + 余量 |
| `LWIP_MAX_ACTIVE_TCP` | 未设（默认 16） | **36** | **真正生效的 TCP PCB 上限**（见上"MEMP 不搬"） |
| `LWIP_MAX_ACTIVE_SOCKETS` | 16（**死配置**） | 删除 | IDF 6.1 无此符号，写了从未生效 |
| `LWIP_MAX_LISTENING_TCP` | 4 | 8 | httpd 单监听 + 余量 |
| `LWIP_TCP_ACCEPTMBOX_SIZE` | 4 | **28** | 与 backlog 对齐，否则超额连接被 lwip 直接 RST |
| `LWIP_TCP_RECVMBOX_SIZE` | 4 | 10 | 多会话同时收包时 mailbox 不再是瓶颈 |
| `LWIP_TCP_SND_BUF_DEFAULT` / `WND_DEFAULT` | 2920 / 2920 | **11680 / 11680** | 8 个 MSS 在途；缓冲按需分配，空闲连接不占内存 |
| `LWIP_MAX_UDP_PCBS` | 4 | 8 | 实际用 4 个，留 4 个余量 |
| `LWIP_UDP_RECVMBOX_SIZE` | 4 | 16 | 并发 DNS 不丢包 |
| `LWIP_DHCPS_MAX_STATION_NUM` | 4 | 8 | 与 `ap.max_connection` 相等 |
| `LWIP_TCP_QUEUE_OOSEQ` | n | 删除该行（回 IDF 默认 y，与源项目一致） | 弱信号下乱序段不再丢弃重传，内存按需 |
| `LWIP_TCPIP_TASK_STACK_SIZE` | 2560 | 删除该行（回 IDF 默认 3072，与源项目一致） | 窗口放大后 tcpip 任务每次要处理的 pbuf 更多 |
| `ESP_WIFI_STATIC_RX_BUFFER_NUM` | 4 | **8** | 每个约 1.6KB 内部 RAM（必须可 DMA）。取 8 是驱动约束的下限：`RX_BA_WIN ≤ 2 × 静态 RX` |
| `ESP_WIFI_DYNAMIC_RX_BUFFER_NUM` | 8 | **32**（IDF 默认） | **真机决定性项**：=16 时 18 路大页面压测每轮丢近百个收包 → 设备失聪；=32 时为 0。按需分配，优先落 PSRAM |
| `ESP_WIFI_STATIC_TX_BUFFER_NUM` / `CACHE_TX_BUFFER_NUM` | 8 / 8 | 16 / 32（IDF 默认 = 源项目实际生效值） | lwIP 交帧速度快于空口时的蓄洪池；静态部分约 25KB 内部 RAM |
| `ESP_WIFI_RX_BA_WIN` | 6 | **16** | IDF Kconfig：PSRAM 优先分配时"默认且最小应为 16"；与动态 RX 同步放大 |
| `HTTPD_MAX_URI_HANDLERS` | 32（**死配置**） | 删除 | IDF 6.1 无此符号；运行期由 `kMaxUriHandlers=64` 设定 |

> ⚠ `sdkconfig` / `sdkconfig.eth` 里**已存在的旧值不会随 defaults 更新**。升级本优化必须删除这两个文件重新生成；
> 烧录后用串口 `netcfg` 直接读设备实际值确认（见下）。

### 实测补充根因（设计时未预见，评审 45）

把会话与窗口放大之后，18 路 × 7KB 首页稳定 18/18、12 路 × 64KB 稳定，但 **18 路 × 64KB（单轮 1.16MB）偶发崩溃**：
第 2 轮起部分流"连上却 30 秒读不到响应"，同时段 **ping/ARP 全无应答**，设备日志却无任何掉线。
串口 `wstat`（`esp_wifi_statis_dump`）给出证据：卡顿轮次里**动态 RX 缓冲**分配失败每轮 +117 / +94 / +131 ——
收到的 ACK 被驱动直接丢弃 → 各流一起等重传 → 越堵越丢（拥塞崩溃）。把 `ESP_WIFI_DYNAMIC_RX_BUFFER_NUM` 调到 32 后
连续 4 段 18/18、失败计数恒为 0、压测期间 300 次 ping 仅开机阶段丢 6。
（中途曾按 Kconfig 文档把 `RX_BA_WIN` 调到 16，**并未**消除崩溃 —— 文档值只说明"应该"，不证明"是它"。）

## 代码变更

### 1. 预算头 `main/network/net_tuning.h`（新增，头文件）

常量单一来源 + **编译期断言锁死预算关系**（本项目"护栏用 static_assert"的惯例）。共 **7 条**，其中 WiFi 两条来自真机实测：

```cpp
constexpr int kHttpdSessions = 28, kHttpdBacklog = 28;
constexpr int kRecvTimeoutS = 6, kSendTimeoutS = 12;
constexpr int kFileChunkBytes = 4096;
constexpr int kApMaxClients = 8;
static_assert(kHttpdSessions + 5 <= CONFIG_LWIP_MAX_SOCKETS);        // 会话 + 监听 + DNS + SNTP + HTTP 客户端
static_assert(kHttpdSessions + 1 <= CONFIG_LWIP_MAX_ACTIVE_TCP);     // 每条会话一个 TCP PCB
static_assert(kHttpdBacklog <= CONFIG_LWIP_TCP_ACCEPTMBOX_SIZE);     // 否则超额连接被 RST
static_assert(kApMaxClients <= CONFIG_LWIP_DHCPS_MAX_STATION_NUM);   // 池满会静默踢旧租约
static_assert(CONFIG_LWIP_TCP_SND_BUF_DEFAULT >= kFileChunkBytes);   // 窗口装得下一块
// 仅 PSRAM 优先分配 WiFi/LWIP 内存时：
static_assert(CONFIG_ESP_WIFI_RX_BA_WIN >= 16);                      // IDF 规定的下限
static_assert(CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM >= 2 * CONFIG_ESP_WIFI_RX_BA_WIN);  // 实测：1 倍仍丢包，2 倍归零
```

断言本身有验证：用 g++ 对着**设备生成的** `sdkconfig.h` 编译（应通过），再对着一份故意写小的假 `sdkconfig.h` 编译（应编译失败）。

### 2. `web_server.cc`

- httpd：会话/ backlog / 超时取自 `net_tuning`；去掉重复的 `lru_purge_enable`。
- `SendFile` 与 `SdDownloadHandler` 共用 `SendFileInChunks()`：4 KB 分块，缓冲 `heap_caps_malloc(…, SPIRAM)`，
  分配失败退回 2 KB 栈缓冲（功能不变、只是慢）；任何发送错误只返回 `ESP_FAIL`（不 abort）。
- 新增 `WebServer::HttpdTaskHandle()`（供 `netcfg` 读任务栈余量）。

### 3. `wifi_manager.cc`

- `kApMaxConn` → `net_tuning::kApMaxClients`。
- 退避任务：**后台**重连（含"换下一个已保存网络"）在 AP 有客户端时推迟 `kWifiApBusyRetryMs`，每 5 s 复查，
  客户端离开后立即恢复且**不重等退避**；推迟只打一条日志。**用户发起的连接（`ConnectTo` / `ReconnectSta` / `PromoteSaved`）不推迟**。
- 策略下沉为纯函数 `WifiRetryDeferMs(user_initiated, ap_clients)`（`wifi_config`，上单测宿主）。

**已知取舍（与源项目相同）**：手机长期挂在设备热点上而 STA 掉线时，后台重连会推迟到手机离开为止。
抽奖机不依赖 STA（抽奖/出票/热点配网页全在本地），热点稳定更重要；页面上「重新连接」按钮走用户路径，不受影响。

### 4. DNS

- 新增 `main/wifi/dns_response.h`：`BuildDnsResponse()` 纯函数（原样移植）—— 只处理单问题标准查询；
  A 查询回答网关 IPv4，其它类型回 NOERROR + 0 答案；强制 ARCOUNT=0 丢弃 EDNS0；应答写独立缓冲并做容量检查。
- `dns_server.cc`：`SO_RCVTIMEO=1s`；独立应答缓冲；`Stop()` 等任务自行退出后再 `close`；去掉每包日志。

### 5. 串口 `netcfg` / `wstat`

`netcfg` 打印编译期生效值 + 运行期内存：httpd 会话/超时/分块、lwip socket/TCP/UDP/窗口、热点接入、WiFi RX 缓冲、
内部 RAM 与 PSRAM 的（最小）空闲、最大空闲块、httpd 任务栈余量。**验证一律以它为准**，不信"defaults 写了"。
`wstat` 调 `esp_wifi_statis_dump()` 打印 WiFi 驱动的收发包与**缓冲分配失败计数**——设备"失聪"时先看它。

## 内存预算

8 MB Octal PSRAM，lwip/WiFi 缓冲优先落 PSRAM：每条连接发送/接收窗口最坏 ≈ 23 KB，28 条满载 ≈ 650 KB；
落内部 RAM 的新增：WiFi 静态 TX 16 × 1.6 KB、静态 RX 8 × 1.6 KB、httpd 会话结构。
**真机实测（S3-ETH）**：空闲内部 RAM 147 KB（仅改 httpd/lwip）→ **130 KB**（WiFi 缓冲放大后），历史最低 117 KB，
PSRAM 余 5.7 MB；18 路 × 64KB 连压四段后内部 RAM 不下降（无泄漏）。

## 降级（规则 7）

分块缓冲分配失败 → 退回 2 KB 栈缓冲；DNS/HTTP/lwip 任何异常只打日志，AP 与抽奖不受影响；无新增 `ESP_ERROR_CHECK`。

## 验证

| 层 | 内容 | 通过标准 |
|---|---|---|
| 片上单测 | 新 `test_dns_response.cc`（5 组，移植源项目 GoogleTest 用例）、新 `test_wifi_ap_defer.cc`（推迟策略） | 全 PASS；总数 = 345 + 9 |
| 预算断言 | g++ 对真/假 `sdkconfig.h` 各编译一次 | 真配置通过、假配置编译失败 |
| 编译 | `scripts\build s3-eth build`（设备板型）与 `scripts\build s3 build` | `Project build complete`；生成目录 `config/sdkconfig.h` 含全部新值 |
| 串口 | `netcfg` | 打印值 = 参数表；httpd 任务栈余量 > 1 KB |
| 并发 | `scripts/http_load_test.py 192.168.5.236`（首页 18×2、小票页 18×2） | **18/18**，无 `ConnectionResetError`；单连接吞吐明显高于基线 |
| 设备侧 | 压测后 `wstat` | 动态 RX 缓冲 `fail_fc` 不增长 |
| 热点 | `scripts/captive_portal_test.py`（含 12 路并发 DNS） | 全 PASS |
| 回归 | `api_verify.py`、`web_smoke.py`、两份 node 单测 | 全过 |

> **实测结果见评审 45**：片上单测 354/0；首页 18×3、小票页 18×4 全 18/18；`fail_fc` 0/0/0/0；HTTP 109/0；冒烟 48/0。
> 接口不新增配置字段（编译期常量，`netcfg` 已可读）。

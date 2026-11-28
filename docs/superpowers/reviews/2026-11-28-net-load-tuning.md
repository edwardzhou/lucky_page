# 评审 45：网络负载配置优化（移植自 esp32-dmx-relay）

日期：2026-11-28 · 结果：**两种板型编译通过；片上单测 354/0；真机并发压测、热点/DNS、HTTP 109、冒烟 48 全过**
设计：`specs/2026-11-28-net-load-tuning.md` · 计划：`plans/2026-11-28-net-load-tuning.md`
设备：Waveshare ESP32-S3-ETH（COM10，`s3-eth` 变体），STA `603sys` → `192.168.5.236`，主机同网段（RTT ≈ 10~40 ms）

## 现象（需求）

用户要求：复制 esp32-dmx-relay 的网络负载配置优化（连接池、内存等），**支持更多连接、更稳定**。

改前真机基线（设备上跑的是 HEAD 的网络配置，`scripts/http_load_test.py`）：

| 用例 | 改前 |
|---|---|
| 18 路并发拉首页 `/`（7 KB）× 2 轮 | **10/18、9/18**，其余 `ConnectionResetError` |
| 18 路并发拉小票页 `/receipt.html`（64 KB） | **7/18**，11 条被重置 |
| 18 路并发 API | 18/18 |
| 单连接吞吐 | 忽快忽慢：首页 5~56 KB/s、小票页 25~111 KB/s、网络页 29~66 KB/s |
| 12 路并发 DNS 查询 | 1 个超时 |

## 根因（三层，逐层被压测逼出来）

| # | 根因 | 证据 |
|---|---|---|
| 1 | **httpd 会话上限 12** + lwip `MAX_SOCKETS=16`：第 13 条连接即被 RST | `n` 路并发恰好在 12 条以上开始失败；IDF 默认 7 |
| 2 | **TCP 窗口 2920（2 个 MSS）+ 2KB 分块**：每块"1 个整段 + 1 个小尾巴"，小尾巴被 Nagle 压住等延迟 ACK（主机最多 200 ms）| 首页 7 KB 最坏 1.36 s ≈ 5 KB/s；同页另一次 0.126 s |
| 3 | **动态 RX 缓冲只有 16**：18 路并发时收到的 ACK/ARP/ICMP 因拿不到缓冲被 WiFi 驱动丢弃 → 设备"失聪"几十秒 → 各流一起等重传 → 越堵越丢 | 串口 `wstat`：卡顿轮次里类型 7（动态 RX 缓冲）`fail_fc` 每轮 +117/+94/+131；压测期间 ping 成段黑洞，而设备日志无任何掉线/驱动报错 |

> 第 3 层是先修完 1、2 之后才暴露的：18 路小页面（7 KB）一直 18/18，12 路大页面稳定，只有 18 路 × 64 KB
> （单轮 1.16 MB）偶发崩溃。源项目自己的真机记录也停在"12 路整页 12/12，18 路受 2.4 GHz 上行带宽限制未全部完成"。

**一个被数据推翻的假设（留档）**：第一次定位时我以为是 `ESP_WIFI_RX_BA_WIN=6` 太小（IDF Kconfig 明文"PSRAM 优先时最小应为 16"）。
改到 16 + TX 缓冲回 IDF 默认后**照样崩**（第 2 轮 13/18，ping 仍黑洞）。随后用 `wstat` 才看到真正的计数器：
是动态 RX 缓冲分配失败。改 `ESP_WIFI_DYNAMIC_RX_BUFFER_NUM=32`（IDF 默认）后 4 段全 18/18、`fail_fc` 恒为 0。
教训：**先拿设备侧计数器，再改配置**；Kconfig 文档值只说明"应该"，不证明"是它"。

## 修法

**配置 `sdkconfig.defaults`**（两个板型共用）

| 符号 | 改前 | 改后 |
|---|---|---|
| `LWIP_MAX_SOCKETS` / `LWIP_MAX_ACTIVE_TCP` | 16 / 未设 | **36 / 36** |
| `LWIP_MAX_LISTENING_TCP` / `TCP_ACCEPTMBOX_SIZE` / `TCP_RECVMBOX_SIZE` | 4 / 4 / 4 | 8 / **28** / 10 |
| `LWIP_TCP_SND_BUF_DEFAULT` / `WND_DEFAULT` | 2920 / 2920 | **11680 / 11680** |
| `LWIP_MAX_UDP_PCBS` / `LWIP_UDP_RECVMBOX_SIZE` | 4 / 4 | **8 / 16** |
| `LWIP_DHCPS_MAX_STATION_NUM` | 4 | **8** |
| `ESP_WIFI_STATIC_RX_BUFFER_NUM` / `DYNAMIC_RX_BUFFER_NUM` | 4 / 8 | **8 / 32** |
| `ESP_WIFI_STATIC_TX_BUFFER_NUM` / `CACHE_TX_BUFFER_NUM` | 8 / 8 | 16 / 32（IDF 默认） |
| `ESP_WIFI_RX_BA_WIN` | 6 | 16（IDF 对 PSRAM 配置规定的下限；须 ≤ 动态 RX 且 ≤ 2×静态 RX） |
| `LWIP_TCPIP_TASK_STACK_SIZE` / `TCP_QUEUE_OOSEQ` | 2560 / n | 删除该行（回 IDF 默认 3072 / y，与源项目一致） |
| `LWIP_MAX_ACTIVE_SOCKETS` / `HTTPD_MAX_URI_HANDLERS` | 16 / 32 | 删除：**IDF 6.1 无此符号，从未生效** |

**不搬源项目的一项**：lwip `MEMP_NUM_TCP_SEG/PBUF/PBUF_POOL_SIZE=64/64/32` 三个编译宏。IDF 6.1 的 `lwipopts.h:105` 是
`MEMP_MEM_MALLOC 1`，`memp.c` 走 `mem_malloc`，池大小不起作用；唯一强制上限是 `MEMP_NUM_TCP_PCB = CONFIG_LWIP_MAX_ACTIVE_TCP`（已改）。

**代码**

- `main/network/net_tuning.h`（新增）：httpd 会话/backlog/超时/分块、热点接入上限的常量单一来源 + **7 条编译期断言**
  （会话 ≤ socket ≤ 活动 TCP、accept 队列 ≥ backlog、接入 ≤ DHCP 池、窗口 ≥ 分块、RX BA ≥ 16、动态 RX ≥ 2×RX BA）。
- `web_server.cc`：httpd 会话 **28** / backlog 28 / 收 6 s 发 12 s；`SendFileInChunks()` 4 KB 分块（PSRAM 暂存，失败退回 2 KB 栈），
  `SendFile` 与 SD 下载共用；`HttpdTaskHandle()`（按任务名 `xTaskGetHandle("httpd")`）。
- `wifi_manager.cc`：`ap.max_connection` = 8；退避任务在**热点有客户端时推迟后台重连**（每 5 s 复查，恢复后不重等退避；
  用户发起的连接不等）。策略纯函数 `WifiRetryDeferMs()`（`wifi_config`）。
- `wifi/dns_response.h`（新增，纯函数）+ `dns_server.cc` 重写：应答从头构造（A → 网关，其它 NOERROR 空答案，丢 EDNS0，
  拒绝 QR=1/多问题/压缩指针/截断）；任务 1 s 收包超时；`Stop()` 等任务退出再关 fd；不打每包日志。
- 串口新增：`netcfg`（配置实际生效值 + 内部 RAM/PSRAM 余量 + httpd 栈余量）、`wstat`（WiFi 驱动收发/缓冲统计）。
- 脚本新增：`scripts/http_load_test.py`、`scripts/captive_portal_test.py`（只发 GET，不出纸、不改数据）。

## 验证证据

| 层 | 内容 | 结果 |
|---|---|---|
| TDD·DNS 应答 | `test_dns_response.cc` 先红（头文件不存在）→ `dns_response.h` → 绿；宿主 g++ `-Wall -Wextra` | **5/5** |
| TDD·重连推迟 | `test_wifi_ap_defer.cc` 先红（符号未声明）→ 绿 | **4/4** |
| 回归·纯逻辑 | `test_wifi_connect` / `test_wifi_config`（宿主） | **14/14、49/49** |
| 预算断言 | g++ 对设备构建目录的真 `sdkconfig.h`（绿）与故意写小的假配置（红）各编译 | **7 条全部会触发**，报错指向要改的 Kconfig 项 |
| 编译 | `scripts\build s3-eth build` / `scripts\build s3 build` | 均 `Project build complete`（app 0x25c600 余 21% / 0x2527a0 余 23%）；改动文件零新增告警 |
| 配置生效 | 生成目录 `config/sdkconfig.h` + 串口 `netcfg` | 与设计表逐项一致 |
| **并发** | 首页 18 路 × 3 轮 | **18/18 × 3**（1.2~2.5 s） |
| | 小票页 64 KB × 18 路：连续 4 段 | **18/18 × 4**（5.0 / 5.9 / 5.8 / 5.5 s） |
| | 小票页 12 路 × 2 轮 | **12/12 × 2**（4.2 s，178 KB/s） |
| | API 18 路并发 | 18/18（0.25~0.97 s） |
| **单连接吞吐** | 首页 / 小票页 / 网络页 | 5~56 → **64 KB/s**；25~111 → **219 KB/s**；29~66 → **182 KB/s**（不再忽快忽慢） |
| **设备侧计数** | `wstat` 动态 RX 缓冲 `fail_fc` 每段 | 16 时 +33/+117/+94/+131 → 32 时 **0/0/0/0** |
| **压测期间 ping** | 200 s 持续 ping | 16 时成段黑洞 → 32 时 **300 次仅开机阶段丢 6** |
| 热点 / DNS | `captive_portal_test.py`（探测路径 302、A/AAAA、并发 DNS） | 全过，**12 路并发 DNS 12/12**（改前丢 1） |
| 内存 | 压测后不复位读 `netcfg` | 内部 RAM 130~131 KB（历史最低 117 KB）不随压测下降；PSRAM 余 5.7 MB；httpd 栈余量空闲 9080 B / 压测后 5864 B |
| HTTP 验收 | `api_verify.py 192.168.5.236` | **109 通过 / 0 失败**（默认不出纸） |
| 浏览器冒烟 | `web_smoke.py`（playwright + 系统 Edge） | **48 通过 / 0 失败** |
| 片上单测 | 烧测试宿主 → 串口 | **354 PASSED / 0 FAILED**（= 345 + 9），`cpu_start` 仅 1 次，无 panic |
| 设备复原 | 整包烧回后 `netcfg;wifi;eth` | 热点 `lucky-page-FEC9`、已存网络 `603sys`、`192.168.5.236`、以太网 DHCP —— 与测试前一致；复测 18/18 × 2 |

内存代价：内部 RAM 空闲 147 KB（仅改 httpd/lwip 时）→ **130 KB**（WiFi TX 缓冲 16/32、静态 RX 8 之后）。

## 本机踩坑（排障先查这里）

1. **给 `powershell -File` 传数组参数被粘成一个字符串**：`-IdfArgs set-target,esp32s3` → idf.py 把它当未知目标，
   但 **CMake 已按默认的 esp32 经典版配置了一遍**：`test_apps/sdkconfig` 变成 `CONFIG_IDF_TARGET="esp32"`、
   `dependencies.lock` 的 `target:` 被改写（评审 42 同款）。→ 删 `test_apps/build` + `test_apps/sdkconfig`、
   `git checkout test_apps/dependencies.lock`，重新 `set-target esp32s3`。
2. **两个完整构建并行时 GCC 内部崩溃**：`esp_lcd_panel_rgb.c: internal compiler error: Segmentation fault (RTL pass: ira)`。
   单独重跑即过 —— 不是代码问题，别去改 IDF。
3. **IDF 6.1 没有 `httpd_get_task_handle`，`httpd_config_t` 也没有 `task_name`**：我凭印象各用了一次，都被编译器拦下。
   httpd 任务名在 `httpd_main.c` 里写死为 `"httpd"`，按名 `xTaskGetHandle()` 取句柄即可。
4. **Windows 上"仅打开串口"就会让芯片复位**：想"不复位读压测后内存"是做不到的。正确做法：复位 → 等设备 HTTP 真正可达
   → 压测 → **在同一个保持打开的串口上**发 `netcfg`。
5. **开机 3 秒就开压测全是假失败**：STA 首次关联总要失败一次再重连（reason 2/204，改前固件即如此），拿到 IP 要 8~30 s。
   压测脚本先探测 `/api/status` 可达再开跑。
6. **PowerShell 的 `@`、`@@`、`$t:`** 都会被当成语法，传给 Python 的参数里有它们要加引号。
7. **压测失败先看是"连不上"还是"连上读不到响应"**：`http_load_test.py` 现在区分这两类 —— 前者是设备没 IP/不可达，后者才是设备侧卡住。
8. **`Where-String` 不存在**（是 `Where-Object`）——我的统计脚本手误，不影响结论。

## 未验证 / 有意保留

- **热点有客户端时后台重连推迟**：策略有 4 项单测，**真机行为未验证**（需要有客户端连着热点同时 STA 断线；本机未接设备热点）。
- 默认板型（Goouuu N16R8）只编译未真机；macOS 侧 `build.sh` / `run_tests.py` 未改（本次 Windows 真机用的是临时脚本）。
- 已知取舍（与源项目相同）：手机长期挂在设备热点上而 STA 掉线时，后台重连会推迟到手机离开；页面「重新连接」走用户路径不受影响。
- 既有告警未动：`LogoRawHandler` 的 `unused variable 'len'`（HEAD 即有）。

## 给下一个会话的真机清单

1. 改过 `sdkconfig.defaults` → 删 `sdkconfig` / `sdkconfig.eth` 重新生成，串口 `netcfg` 对值。
2. `netload` 式流程：复位 → 等 `/api/status` 200 → `http_load_test.py`（`-r 2` 与 `--page /receipt.html -r 2`）→ `netcfg` 看内存。
3. 若再出现"设备失聪"：压测后立刻 `wstat`，看类型 7 的 `fail_fc` 是否增长（动态 RX 缓冲）。
4. 跑完片上单测整包烧回；`wifi` 核对热点名/已存网络/IP 与测试前一致。

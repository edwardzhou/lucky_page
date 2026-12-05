# AGENTS.md - Lucky Page（幸运翻页机）

本文件为 AI 编码助手提供项目上下文、**强制规则**，以及本项目在真机上反复验证过的
**硬事实与踩坑铁律**。与工作区其它项目（page-player 等）保持同一套规则体系。

> 详细设计/评审在 `docs/superpowers/`：设计 `specs/2026-09-29-lucky-page-design.md`、
> 计划 `plans/2026-09-29-lucky-page.md`、评审与真机事故记录 `reviews/2026-09-29-review.md`（**34 节，排障先查它**）。

## 项目概述

基于 ESP32-S3 的**抽奖翻页机**：按按钮触发抽奖 → 水果机随机翻页效果 → 命中奖品页 →
TTL 热敏打印机出票；Web 页面配置奖池/小票版式/Logo/标定/WiFi。

- **框架**：ESP-IDF v6.1.0（`~/.espressif/v6.1/esp-idf`；2026-10-10 自 v5.5.4 升级，
  记录见 `docs/superpowers/reviews/2026-10-10-idf61-upgrade.md`。v6 要点：cJSON 走
  组件管理器 `espressif/cjson`、UART/GPIO 组件依赖须显式 `esp_driver_uart`/`esp_driver_gpio`、
  手工导出环境须带 `ESP_IDF_VERSION` 变量）
- **目标**：`esp32s3`；**板型**：Goouuu ESP32-S3-N16R8（16MB Flash + 8MB Octal PSRAM）
- **分区**：`partitions/16m.csv`（nvs 0x9000 / ota_0 3MB / assets(SPIFFS) 3.44MB / replay /
  **logo 0xD00000(128KB)** / **media 0xD20000(2.875MB，素材库 48 槽 × 48KiB)**）

## 强制规则

1. **不要自主简化需求，或给偷懒实现**；有疑问先问，不要猜着做一半。
2. **用中文思考和对话**；代码注释、日志、文档一律中文。
3. **设计先行**：新需求先写设计到 `docs/superpowers/specs/`，再写计划到 `plans/`，最后才动代码。
4. **自动评审**：每次代码修改后**自动落一条评审记录**到 `docs/superpowers/reviews/`，
   含"现象 / 根因 / 修法 / 验证证据"，未评审不得进入下一步。
5. **SOLID + 分层**：`main/` 业务不依赖具体硬件；硬件访问走 `printer/`、`dmx512/`、`motion/`；
   **纯逻辑下沉为纯函数**（可上单测宿主），驱动层薄。
6. **TDD**：先写会失败的测试 → 再写最小实现 → 再重构。禁止删测试来"修复"失败，禁止无断言测试。
7. **降级不 abort（本项目最高优先级原则）**：
   **网络、WiFi、SPIFFS、打印机、素材任何异常都只降级，绝不阻断抽奖、绝不让设备变砖。**
   例：WiFi 连不上照常抽奖；缺 SPIFFS 只是 Web 素材不可用；打印机缺纸跳过本张；
   素材图损坏只是不出图。**禁止**在初始化路径用 `ESP_ERROR_CHECK` 让失败变成重启循环。
8. **数据安全**：奖品库存扣减即落盘（`SaveSync`）；用户素材写入失败必须保留旧数据（D15）。
9. **密码/密钥绝不回显**：接口与日志中 WiFi 密码只出现 `has_password` 之类的布尔。
10. **任何功能整改都要配"全回归"自动化测试用例**（2026-12-03 用户指定）：
    改动一个功能，不只是给它新加的那段逻辑补单测，而是要让**这个功能的完整链路**有可复跑的自动化用例，
    且本次改动后**必须实际跑一遍**并把结果写进评审记录。按功能涉及的层逐层配齐：
    - **纯逻辑**：片上单测（`test_apps/`）或主机单测（`test_apps/host_test.ps1`，不占设备）；先红后绿。
    - **HTTP 接口**：`scripts/api_verify.py` 加用例 —— 正例（写入 → 读回生效）、**负例必须用真正越界/违反关系的值**
      （曾用 `threshold_mm=300` 当负例，其实是合法值、真改了设备配置）、缺省字段沿用当前值、非整数类型拒绝。
    - **前端页面**：`scripts/web_smoke.py`（真机浏览器冒烟）+ `scripts/mobile_layout_check.py`（手机视口，离线）；
      校验文案与固件同口径，离线 mock（`demo.js`）必须同步新字段，否则离线校验是假绿。
    - **设备命令/驱动**：串口自检夹具（`irsim`/`tofsim` 之类）覆盖真实路径，改动后逐条跑。
    - **持久化**：写入后**冷启动复核**值仍在；恢复默认/清零操作验证只动该动的字段（哨兵）。
    一条功能整改 = 上面各层至少一条用例；评审记录写明"用例数 / 通过数 / 跑的命令"。**没跑回归不得宣称完成**；
    跑不了（无设备）要在评审里明确写"未真机验证"及原因。禁止删/改旧用例来让回归通过。

---

## 一、硬件与现场事实（**不要重新试错**）

### 1.1 串口与控制台

| 项 | 值 |
|---|---|
| 控制台 | **USB-Serial-JTAG** `/dev/cu.usbmodem1433101`（**会重枚举**，换口后先 `ls /dev/cu.*`） |
| 板载 USB-UART 桥 | `/dev/cu.usbserial-*`（接 G43/G44，**禁止占用**） |
| 串口读不到日志时 | 先 `python -m esptool --chip esp32s3 -p <PORT> run` 硬复位，再**立刻**读（启动日志只在前 1 秒） |
| **控制台逐键输入** | 2026-10-26 起控制台按"累积到换行"执行（曾因 USB-JTAG VFS 非阻塞把半行当命令 → 每敲一键回「未知命令」，评审 38）。脚本发命令用 `python3 scripts/serial_cmd.py <命令>` 最稳（自动处理打开端口复位/首行污染） |
| **设备"不可达"先查两件事** | ① **当前烧的是哪套固件**：跑完 `run_tests.py`（片上单测宿主）若不烧回主固件，设备**没有 Web、没有 STA 重连、控制台也不认 `wifi/rstbtn`**（日志里只有 `test_*.cc:PASS` + `Returned from app_main`）→ 表现就是"完全不可达"。② **开发机是否还在同一 WiFi**：本机曾漫游到别的网络（192.168.3.x）却一直在 ping 192.168.0.252。③ 打开串口若未显式 `dtr=False; rts=False`，会因拉了 EN/GPIO0 把芯片**带进下载模式**（应用停机、串口全静默）——`esptool run` 可复位回来 |

### 1.2 打印机（UART2）

| 项 | 值 |
|---|---|
| 接线 | **TX=G9 → 打印机 RX**, **RX=G10 ← 打印机 TX**, **CTS=G11**（打印机→ESP32） |
| 参数 | 115200 8N1；`ppins` 判读：G10 应"外部驱动=高"、G11 应"外部驱动=低" |
| 现场命令 | `pstatus ppins pprobe pscan pswap pflow off\|cts\|rts\|both pdump psample` |
| 流控 | **默认 `off`**；`cts` 在部分机型会让写入超时（实测），另有主动限速兜底 |
| **在位探测（2026-12-02）** | 启动时发 `DLE EOT 1` + `GS r 1`：**无短应答 → present=-1 → 打印禁用**（`Enqueue` 直接拒、开奖不等待、状态行显示"未连接"）。探测在打印任务里做（4 次×500 ms，**期间有任务入队立即中断**），禁用中空闲每 10 s 自动重探（热插拔恢复）；`penable on\|off\|auto` 强制/恢复，**强制态落 NVS（`printer_pforce` 0/1/2）重启保持**（不支持状态查询的机型一次 `penable on` 长期可用；强制态跳过启动探测）；`pprobe` 手动探测清除强制态；`pstatus` 有 present 行（评审 `2026-12-02-printer-presence`） |

### 1.3 打印机能力边界（**真机实测，别再假设**）

1. **不支持 ESC/POS 页面模式**：`ESC L / ESC W / ESC FF / ESC S` 发出后机器忽略、仍按行式输出
   → **"文字压在图上"只能靠设备端位图合成**（见下方 canvas 模式）。
2. **状态查询可用**（按位解码，`pprobe` 已实现）：
   - `GS r 1`：bit2..3 = `11` → **纸尽**（`0x00` 有纸 / `0x0F` 纸尽）
   - `DLE EOT 1`：bit3=1 离线、bit5=1 纸尽、bit6=1 出错（`0x16` 在线有纸）
3. **写路径是"只写不读"**：正常出票不查传感器。因此**出票前会探测纸尽**，缺纸则**跳过本张**并告警
   （`PrinterSvc: 打印机缺纸 → 本张跳过`），打印后再复探以捕捉"打一半没纸"。
4. **大帧有两个独立瓶颈，必须同时治**：
   - **发送侧**：`raw_printer_raw_write` 内部硬编码 **1000ms** 超时 → 超过 ~6KB 会被**半途掐断**，
     打印机收到残缺字节流 → **整张小票乱码**。故走 `raw_printer_raw_send`，超时 `500 + size*3/11` ms。
   - **接收侧**：热敏机烧点速度跟不上 UART（115200 ≈ 11.5 字节/ms）→ 需**主动限速**
     （每 512B 等 FIFO 排空 + 18ms ≈ 8 字节/ms）。
5. **乱码 = 数据没完整到**（超时/丢字节），**不是编码问题**。定位手段：看帧大小 vs 超时量纲。

### 1.4 尺寸与耗时基准（版式设计的硬约束）

| 版式模式 | 帧大小 | 实测耗时 |
|---|---|---|
| `flow` 纯文字 | ~0.5 KB | ~1 s |
| `banner` 上下花边 | ~6 KB | ~0.9 s |
| `canvas` 整框位图 | ~32 KB | ~8 s |

- **素材图上限**：宽 ≤576 点（8 的倍数）、**高 ≤672 点**（=28 行）；`kMaxLogoBytes` **由宽高推导**
  （曾两常量各写一份导致"图在尺寸内却被拒收"）。
- 位图带与文字行对齐靠 **`ESC 3 24`（行距=24 点）**；**2 倍字号占 2 行**；
  **二维码占 `ceil(29×模块尺寸/24)` 行**（三者都必须跳/占够行，否则重叠或大片空白）。

### 1.5 翻页机构 / DMX 引脚（同样别再试错）

| 项 | 值 |
|---|---|
| DMX512 | **2026-12-03 起默认关闭**（Kconfig `LUCKY_DMX_ENABLE`=n → 三脚 -1、`Dmx512Service` 不启动、代码保留在 `dmx512/`，评审 `2026-12-03-dmx-disable`）；启用时 UART1：TX=G17 / RX=G18 / DE=G4。关闭后 G17/G4 空闲 |
| 抽奖按钮 | **GPIO8**（**active_low/按下=0**：内部上拉 + 按下接地）；**软件去抖 30 ms** + **触发限流 1000 ms**（`ButtonGate` 纯逻辑，8 项单测）；短按抽奖 / 长按打自检页（各自一个闸门）；串口 `btbtn` 自检 |
| IR 接收 | GPIO3（预留，遥控接收从未实现；与下面的避障模块不是一回事） |
| **红外避障模块（物体经过计数，2026-11-28）** | **GPIO18**（初版 GPIO2 一开机就有 24~38 kHz 边沿风暴 → 用户要求改接；改回只改 `IR_OBSTACLE_GPIO`；S3-ETH **2026-12-03 起改 G18**=原 DMX RX 脚，用户选定；此前 G48 未验），**遮挡=低**，内部上拉；**GPIO 双沿中断**打 µs 时间戳（1 cm 物体 1 m 落下遮光仅 ≈2.3 ms，轮询会漏）；纯逻辑 `IrPassCounter`：**最短有效遮挡**（出厂 1 ms，短于此=毛刺）+ **空隙合并窗口**（出厂 1 s，畅通不足又遮挡=同一物体），前沿计数、持续遮挡不限时、开机已遮挡不计数；两参数**网页「红外计数」tab / `PUT /api/ir` 可配**（0~100 ms / 100 ms~10 s，min<gap，落 NVS 立即生效，评审 47）。输入悬浮/未供电/比较器振荡 → 边沿率数万/s + ⚠ 诊断（`noisy`）。**2026-12-03 起边沿过密不再关中断退避**（真机：真实物体边缘让 LM393 抖到 50~100 kHz，退避窗口把整段遮挡吞了 → 手扫 10 s 计数 0）：改为 **1 ms 轮询跟踪**（纯逻辑 `IrChatterFilter`：任意低=遮挡、连续 ≥3 ms 高才畅通、安静 ≥20 ms 回中断；评审 `2026-12-03-ir-chatter-poll`）。`noisy` = 轮询 ≥5 s 无一次畅通 或 中断模式边沿率 ≥500/s 持续 3 s。串口 `ir mon [ms]` 做 20 kHz 采样统计（⚠ 看不到 >10 kHz 抖动，测计数时别同时开）。**2026-12-03 起 6 项参数全部可配**（评审 `2026-12-03-ir-all-params`）：最短遮挡 / 合并窗口 / 轮询畅通确认（1~50 ms，出厂 3）/ 轮询退出安静（5~1000 ms，出厂 20，≥畅通确认）/ 抖动判定边沿数（20~2000 沿每 10 ms，出厂 150）/ 输入异常判定时长（1~60 s，出厂 5）；纯函数 `IrAllParamsCheck`（范围先于关系），`PUT /api/ir` 七字段可选、缺省沿用当前值，`range` 对象与 `/api/tof` 同形；页面「检测参数」卡 7 输入。**2026-12-04 起第 7 项「计数冷却」可配**（评审 `2026-12-04-ir-cooldown`；用户原话「红外避障的冷却间隔 2000 ms 也做可调」—— ⚠ 2000 ms 原本是 **TOF** 的 `TOF_COOLDOWN_MS`，红外此前**没有**冷却、只有合并窗口）：`cooldown_us` 0~60 s、出厂 2000 ms、0 = 关闭，落 NVS `ir_cool_us`；语义 = **冷却内不计数**（上一次**被确认的新经过**首次遮挡起算，期内的新经过 `count` 不动、`suppressed`+1、发 `kSuppressed`、序号 0 不进经过统计，**且以它续期** —— 持续抖动不会在冷却一结束就补计一个）；空隙 `kReblock` 不受影响；`Reset()` 清 `suppressed` 但**保留冷却基准**（清零不能绕过冷却），`SyncInitial` 清基准（`irsim` 每次自检确定）。`status.suppressed` 进 `GET /api/ir`/串口 `ir`/页面「冷却抑制」行；`irsim cooldown`（5 ms / 空 1.1 s / 5 ms → 计数 +1、抑制 +1）。⚠ `IrSensor::ApplyParams` 改为**三参**（min/gap/冷却，无默认值：保存/还原必须三参一起）；⚠ 出厂冷却 2 s 意味着**间隔 < 2 s 的两个物体现在只计 1 个**（旧单测里"隔 1 s 计 2"的三条已显式关冷却隔离各自性质，并补"出厂冷却下同序列计 1"）。回归：`api_verify` 红外段 + `web_smoke`「红外计数页」7 条。共脚依据：DMX 纯发送、RX 从未分配、DE 恒高 → 485 RO 高阻（"自动换向"模块的 RO 会推挽对冲）。**DMX 关闭后 DE 不再拉高 → 485 模块必须拔掉**，否则 RO 推挽与模块 OUT 对冲（`ir` 恒畅通/恒遮挡）；串口 `ir`/`irsim`（评审 46） |
| **恢复默认配置按钮** | **GPIO5**（上拉输入、**按下为低**、**长按 5 秒**）→ 复位**网络**配置：热点名/密码(=12345678)/已保存网络/IP=DHCP；**开机 30 s 内忽略**；奖池/模板/标定**不动** |
| **VL53L0X TOF 落体检测（2026-12-02，真机已打通）** | S3-ETH：**SDA=G21 / SCL=G15 / INT=G38 / XSHUT=G2**（G2 原打印机 RX，用户要求本板先不接打印机 → `PRINTER_TX/RX=-1`、打印服务不启动；**恢复打印要同时把 XSHUT 改回 -1**，G2 不能两用）。lucky：**G6/G12/G39**。⚠ **G35～37 不可用**（S3R8 Octal PSRAM 同焊盘）；⚠ **G18 不是自由脚**（485 RO 推挽）。**判定 = 软件距离窗口 `[TOF_NEAR_MM, TOF_THRESHOLD_MM]`（出厂 100~200 mm）+ GPIO1 每帧中断**（硬件阈值上限 255 mm，做不了 50 cm）；每帧 ~28 fps。⚠ **阈值/窗口不受 255 限制**（不再写阈值寄存器）；⚠ **型号在 `ProductType`**（`ProductId[0]` 是 `'V'`=0x56）；⚠ **无目标读 0 mm/8191 且状态位仍 0** → 按 `TOF_RANGE_MIN_VALID_MM..MAX` 判无效；⚠ **回波率门限降到 0.1 Mcps**（20~50 cm 小目标回波 0.1~0.3，0.25 会判无目标）；**真实落体穿过窗口只有 1~3 帧 → 确认帧数用 1**（冷却 2 s 兜底）。**50 kHz**（400 kHz 读回 0x56、100 kHz SPAD 偶发 -20）。驱动自带：INT 常低自愈读帧、任务等待上限 50 ms、降级后 3 s **XSHUT 硬复位自愈**、后台启动重试 3×3 s。串口 `tof`/`tof scan`/`tof set <内> <外> <帧> <冷却> [触发]`/`tof xshut`/`tof simstall`/`tofsim`、`GET/PUT /api/tof`（含 `near_mm`）、独立页面 `tof.html`「红外测距」（评审 `2026-12-02-vl53l0x-tof` P11～P16、`2026-12-02-tof-page`）。**2026-12-02 修复（评审 `2026-12-02-tof-stall-and-page-fix`）**：① `GET /api/tof` 必须含 `status.last_valid` —— 漏了它页面**永远显示「无目标」**（拿着物体也没反应；demo mock 有这个字段所以离线校验是绿的）；② `confirm_frames=1` 必须**首帧即确认**（旧实现要 2 帧，单帧落体永远数不到）；③ **无帧监督任务 `tof_watch`**（与 TOF 任务分离）：就绪守卫 2 s 后 > **1.5 s 无新帧** → 判静默停滞 → 3 s 后 `Teardown+Start`（XSHUT 硬复位），`stalls`/`last_frame_age_ms` 可查、串口 `tof simstall` 自检；④ `TofSensor::kDefaults` 的 **near_mm 是第 5 个字段**（漏了会变 0，`defaults.near_mm` 曾返回 0）；⑤ 自愈重启**不重建过滤器**（否则计数被清零）；⑥ **`TaskLoop` 阻塞接收到的沿必须就地处理** —— 旧注释「结果不重要，回到①再取」是错的（接收成功 = 元素已被取走），每个沿都被吞掉，帧全靠 INT 常低自愈在 50 ms 粒度轮询（只有 22 fps），`tofsim` 注入沿不拉低 INT 所以**真机上从来没通过**；⑦ 修通 ⑥ 后 INT 线会毛刺自持（每个 I2C 事务耦合一个沿 → 再读 → 再耦合：233 fps / 69 fps，I2C 超时降级循环）→ **读闸门** `kTofMinReadGapUs = 预算 − 2 ms`：距上次读开始不足 18 ms 的 ISR 沿一律忽略 → 43 fps、I2C 失败 0。`tofsim` 夹具：基线快照必须在 `BeginInjection()` **之后**取、距离按**当前窗口**取、期望按 confirm 现算（写死 150~200 mm / 「glitch 毛刺 +1」在 200~500 窗口和 confirm=1 下全是错期望）。⚠ `api_verify.py` 曾在 HEAD 上两行粘连跑不起来，且"负例" `threshold_mm=300` 在软件窗口下是**合法值、会真改设备配置**（已改 3000）—— 负例必须用真正越界的值。**2026-12-02 晚用户两条规则（评审 `2026-12-02-tof-display-and-gap-merge`）**：⑧ **对外距离无效 = 0**（固件 `last_mm` 置 0，页面显示 `0 mm`、曲线画 0；原始 0/8190/8191 只在 `tof stream`）；⑨ **空隙合并窗口 `gap_merge_ms`（出厂 1000，100~10000）**：一次下落在「距最后一个窗内帧 ≥ gap」才结束，期间无效/窗外帧只是"这帧没看到"；tick 晚到按「上一帧 + gap」切开；旧 `kTofSilenceUs=60 ms` 与「窗外帧立即结束」已删（停在窗口边缘的物体曾每段有效帧计一次）；确认链仍按连续帧（噪声门限）。⚠ **单测 helper 的 gap 不能用 60**：低于下限会被 `TofFallFilter` 构造函数按"非法回落出厂"整组换掉 → 时序全错 + `r.At(0)` 越界重启循环（真机踩到，用合法下限 100）；`tofsim double` 两次下落必须隔 ≥ gap 才算两个。**2026-12-03「明明没东西却误计」（评审 `2026-12-03-tof-signal-gate`）**：⑩ 根因是**芯片「有效」只表示回波 ≥ 0.1 Mcps**，模块内部串扰（0.10~0.29 Mcps）在无物时也会被标成有效并配随机距离（96% 在 20~100 mm，60 s 无物采样 8.4% 帧如此，约 1 次/分钟落进窗口）；修法 = **回波门限 `min_sig_x100`（单位 0.01 Mcps，0~2000，出厂 100 = 1.00 Mcps）**，判定统一走纯函数 `TofFrameTrusted`（状态 0 **且** 20~8000 mm **且** 回波 ≥ 门限）；**出厂窗口 2026-12-03 中午改为 100~200 mm（用户重定 10~20 cm；此前试过 20~50 cm、5~10 cm）**（Ø25 mm 白瓶在 5~10 cm 处回波 12~15 Mcps，34 cm 处只有 0.9，50 cm 处 0.26 已与噪声重叠）。⚠ 加长测距预算/多开 SPAD **不能**提高回波（`SignalRate` 是计数率）—— 远距离小目标要靠串扰校准或换传感器。真机：无物 60 s 计数 0；瓶子放入 +1。⚠ 实测瓶子在 102~127 mm（用户估 5~10 cm）—— 旧窗口 50~100 时略超远端，现窗口 100~200 已包含。⚠ **I2C 失败累计持续增长**（集中在 WiFi 关联瞬间；疑 3V3 跌落或读帧紧贴测量完成沿撞上内部写），看门狗 3 s 自愈兜住但每次有 3 s 盲区 —— 待另开评审。⚠ **自愈失败曾永久卡死**（`RecoverEntry` 的 `Start()` 失败后既不标降级也不再试 → `ready=False, degraded=False`、任务/队列为空，直到重启；A/B 验证中抓到）→ 现在失败即标降级并按 3/3/10/30/60 s 退避重试，`tof_i2c::Open()` 探测失败先 `i2c_master_bus_reset()`（此前定义了从未调用）再探；`recover_fails` 可查。**A/B 真机**：窗口 50~100 面前无物 60 s，门限关误计 18~21 次、门限 1.00 为 0；3 分钟 soak 0 次。**2026-12-03 中午（同评审 7.6）**：新增 `tof xchk` 判定 XSHUT 有效性（判据：拉低 XSHUT 时 0x29 必须无应答 —— 实测有效，说明"硬复位自愈"不是空操作）；`EnvironmentProbe` 修正为读 `0x13`(就绪位)/`0x14` bit0（旧版读 `0x54` 的结论作废）；**模块测距核心退化**（真断电复位后仍报 -7，每次开机失败步骤在 `GetDeviceInfo` 的 NVM 读选通 / `PerformRefSpadManagement` / `PerformRefCalibration` 间漂移）→ 软件侧已无待修项，需拔 USB 真断电、查 VIN 带载电压、换模块。**2026-12-03 上午定论（评审 `2026-12-03-tof-not-ready-verification`）**：新增串口 **`tof diag`**（空闲电平 / 四速率各 100 次不重试读 / 写读回 / XSHUT 复位后与 DataInit 后的寄存器快照 / 原始单次测距 / 归因结论），真机 3/3 一致 —— **总线与接线全好（400 kHz 都 100/100）、初始化链全过，但写 `0x00=0x01` 启动测量后 1 ms 芯片 I2C 掉线一次，随后 7 个配置寄存器全回上电默认值（0x0A 0x04→0x00、0x24 0x01→0x00）= 芯片在测量启动瞬间被复位 → 模块供电带不动激光脉冲**（VCSEL 脉冲 → VIN/LDO 跌落 → 欠压复位）；此前「-7 等不到测量完成 / 校准期随机 -20 / 之后 -4 / 校准回退从不奏效 / 偶尔能就绪」全部由此解释，`0x13=0x40` 是上电默认值不是"就绪位不动"；旧结论「激光器点不起来、测量从不完成」**机制说错，已更正**。处置：模块 VIN 就近并 100 µF、换短粗供电线/独立电源共地、仍复位换模块；每步用 `tof diag` 复测（⑥ 出现 ✅ 即修好）。固件新增纯函数 `TofClassifyStartFailure`（`main/tof_fail_reason.{h,cc}`，8 项片上单测，基线 416）：失败后读 0x0A/0x24 归类「测量中复位 / 测量不完成 / 总线 / 其它」，进 `TofStatus::fail_reason`、`GET /api/tof` 的 `status.fail_reason|fail_detail`、串口 `tof` 与页面 chip（「未就绪·测量中复位·查模块供电」）。⚠ `i2c_del_master_bus` 前必须先删设备句柄，否则整条总线泄漏并占着 SDA/SCL（驱动下次建总线报 `GPIO is not usable`）；⚠ 打开 COM 口本身就会让芯片复位，"不复位读状态"做不到（每次串口采集都是一次冷启动）。**2026-12-03 中午重写（评审 `2026-12-03-tof-stability-rewrite`）**：驱动改成**单任务 10 ms 轮询状态机**（每轮读 0x13，低 3 位非 0 就读结果），**不再挂 GPIO 中断**（INT 仅诊断电平），删除 ISR/队列/读闸门/边沿自愈 —— 因为真机证据是「读帧失败→清不掉中断→INT 常低→再无沿→帧流静默停摆 1.5~35 s，INT 全程低、读事务全超时（-20）」；对照 `docs/VL53L0X.pdf`（§2.7 明确轮询是合法取数方式、表 4 复位后 0x51=0x0099/0x61=0x0000、tBOOT 1.2 ms、地址 0x29/0x52）复核：协议实现基本正确，`tof diag` 读回 0x51/0x52=0x00/0x99 与手册复位值一致 = **芯片真的复位了**，不是读法错；错在容错架构。现在：停滞 1.5 s 或连续读失败 → 先 `i2c_master_bus_reset` 再 XSHUT + **原地重初始化**（不拆任务），失败 2/5/10/30/60 s 退避；断流 >300 ms 恢复后**过滤器重基线**（不把断流算成"物体离开又回来"）；初始化 2.5 s 截止 + 首帧验收（不测距不宣布就绪）；`Application::TofRetryEntry` 已删（重试只在驱动内，避免两个重试者抢 I2C）；Status 新增 `recoveries/outages/read_fails`，`interrupts` 改为"数据就绪命中次数"。⚠ 剩余不稳定来自模块本身（整段"测量即复位"、只有整机断电才恢复 → 供电/激光驱动退化），处置仍是 VIN 并 100 µF、短粗供电线、独立电源、换模块。**2026-12-03 下午与 HTTP 解耦（评审 `2026-12-03-tof-http-decouple`）**：传感器只写消息队列、HTTP 只消费 —— `main/tof_link.{h,cc}` 定义定长消息（帧节流 10 Hz / 落体事件 / 就绪变化 / 500 ms 周期状态）与纯逻辑消费者视图 `TofTelemetry`；驱动 `Publish()` 写队列（**深度 32，满则丢最旧 drop-oldest，丢弃数进 `msg_drops`**），HTTP 只 `DrainMessage()` + 应用视图，**不再调 `TofSensor::Status()`、不碰 I2C、不取驱动锁**；PUT/POST 只投 `TofCmd` 进命令队列（深度 8，满则拒绝，命令不丢）。HTTP 延迟实测中位 85 ms / p90 166 ms，期间一次真实原地恢复时请求 170 ms（不再被 1.3 s 初始化拖住）。⚠ `TofMsg` 是值语义、无动态分配；接口字段与页面完全兼容（顶层 20 + status 31 个字段逐个核对）；串口命令仍是物理救援通道（`tof diag` 用 `DiagBegin/End` 暂停任务 I2C）。**2026-12-03 15:30**：轮询节拍 `kPollPeriodMs` 由 10 ms 改为 **20 ms**（用户指定；预计 25~50 fps，待模块健康期实测补数）；新增串口 **`tof int [ms]`** 验证 GPIO38 中断通路（`DiagBegin` 暂停驱动 → 装下降沿 ISR → **G38 开漏自测**验证"引脚→GPIO矩阵→ISR"→ 芯片未初始化时先跑最小初始化链 → 统计边沿数 vs 清中断帧数，完成后还原）；真机坏相位结果：ESP32 侧自测 4/5 边沿 ✅ 通路正常，模块侧因"一测量就复位"无帧无边沿（待健康相位复测）。⚠ `gpio_config()` 会清掉中断，配置后须重新 `gpio_set_intr_type`+`gpio_intr_enable`；自测必须用 `GPIO_MODE_INPUT_OUTPUT_OD`（纯 OUTPUT_OD 读不到自己拉的电平）。**15:40 定论**：GPIO38 中断通路 **✅ 正常** —— 健康相位 `tof int 3000` 实测「ISR 下降沿 162 个 = 清掉的帧 162 个、间隔 15~21 ms（平均 18 ms）≈54 Hz」，模块 INT 确实送到 G38；坏相位（芯片"测量即复位"）下无帧无边沿，属硬件问题。**20 ms 节拍实测 43.2 fps**（i2c_errors=0/stalls=0；`tof int` 1 ms 采样显示芯片 ~54 fps，节拍量化损失 ~20%）。**页面「重启传感器」按钮**：`tof.html` 大数字下方状态文字右侧（`.tof-sub-row` + `.mini`），二次确认后 `POST /api/tof/restart`（只投 `TofCmdKind::kRestart` 命令即返回，队列满 503），驱动置 `force_recover_` 执行原地重启，2.2 s 后页面自动刷新；旧文案「传感器已停止（自动复位已关闭…）」已改为「正在自动重试（点「重启传感器」可立即重试）」；demo.js 增加 restart mock。**15:51 时序预算 20 ms → 33 ms**（用户指定；`TOF_TIMING_BUDGET_US=33000`，手册 §2.6.2 默认值/§2.7 预算越长精度越高；轮询节拍仍 20 ms）：真机 10 s 帧数增量 **32.5 fps**（原 20 ms→43.2 fps），ready=True、errors=0、stalls=0；代价是快速落体穿窗采样点变少（confirm_frames=1 不变）。⚠ 漏计时优先把预算调回 20 ms（单点常量），不要动判定逻辑 |
| **禁用引脚** | **G43/G44**（板上 TX0/RX0，接 USB-UART 桥）、**G19/G20**（USB D±） |
| 默认机械参数 | 30 页、`step_speed=60`、`min_page_gap_dmx=8`、行程跨度 0..255 |
| 抽奖时长模型 | `expected = 40 × (Σ⌈d/40⌉ − (延迟数−1))` ms（引擎同 tick 内推进，每个延迟少 1 tick）；n=18→4040ms / n=20→4400ms |
| 奖池默认 | 一等×1 / 二等×5 / 三等×30 / 谢谢参与不限，权重 1:5:20:74，耗尽策略 `kFallbackToLose`（落空） |

> 尚未完成真机验证的一环：**DMX 翻页落页是否与票面一致**、30 页标定可用性判据
> （需接上执行器后用「标定」页逐页点动确认）。

### 1.6 标定 = 「页码调整模式」（学习 page-player）

| 项 | 值 |
|---|---|
| 数据模型 | **基础映射**（`PageMapping`，理论基准）+ **每页偏移**（`PageAdjust`，int8）；实际 DMX = `clamp(基础+偏移, 0, 255)` |
| 持久化 | 偏移存 `/spiffs/page_adjust.json`；每次改动**立即落盘** |
| 接口 | `GET /api/adjust`（offsets 二维 + mapping）、`PUT /api/adjust`（`{cell:0,page,offset}` → 返回 `{offset,base,value}`）、`POST /api/adjust/reset`（`{cell:0,page}` 清本页 / `{cell:-1}` 清全部）|
| 界面 | `calibrate.html`：状态卡（当前页/基础值/偏移/实际值）+ ±10/±5/±1 微调（**只改偏移不翻页**）+ 上页/下页/首页/末页/跳页 + 清零；「高级：基础映射」折叠区保留整表编辑能力 |
| 单机 | `cell_count` 恒为 1；接口保留 `cell` 字段与二维 `offsets` 形状，便于将来多机扩展 |
| **点动已叠加偏移** | `Application::DirectDrive()` 用 `GetAdjustedValue(0,page)` —— 所以「微调 → 点动 → 眼睛确认」闭环成立 |
| **`current_page` 不可用于标定** | `set_current_page` 只在**归零**路径写，`DirectDrive` 点动**不更新**它 → 标定界面的"当前页"必须用**界面本地游标**（加载时读一次作初值） |
| 校验纪律 | `PUT /api/adjust` 必须显式校验（cell≠0 / page 越界 / offset 超出 -128..127 → 400）：`PageAdjust::SetOffset` 对越界是**静默忽略** |

### 1.7 WiFi 进阶能力（学习 artnet-controller，2026-10-10）

| 项 | 值 |
|---|---|
| 接口 | `PUT /api/wifi/ap`（改热点名 **和/或** 热点密码 `ap_pass`，空串=复原默认）· `PUT /api/wifi/ip`（`{dhcp:true}` 或 `{ip,netmask,gateway}`）· `POST /api/wifi/disconnect`（断开**保留凭据**）· `POST /api/wifi/reconnect`（用已保存凭据重连）· `POST /api/wifi/scan`（**启动异步扫描**）· `GET /api/wifi/scan`（轮询 `{running}` / `{done,aps[]}`） |
| 持久化 | `ap_ssid`（空=默认 `lucky-page-XXXX`）· `ip_mode`（0=DHCP/1=静态）· `st_ip`/`st_mask`/`st_gw` |
| 安全校验 | 掩码必须**连续 1**、网关必须与 IP **同网段**、网关≠本机 IP；热点名 1..31 字节且无控制字符/首尾空格（都是"配错就失联"的现场事故点）|
| **断开要真的断** | `s_user_disconnected` 置位后退避任务**不再自动重连**，直到 `ConnectTo`/`ReconnectSta` 或重启（否则 1 秒后就连回来，功能是假的）|
| **扫描不再要求先断开**（2026-12-03 用户要求）| `WifiStaCanScan` 放开 `kConnected`（策略在 `wifi/wifi_scan_policy.{h,cc}`，纯函数、主机可测；评审 `2026-12-03-wifi-scan-while-connected`）：已连接可扫，仅 `kConnecting/kScanning` 拒绝（409）。⚠ **已连接时扫描期间/结束都不改状态**（否则页面显示掉线、还会触发后台重连）；扫描 2~3 s 内网络短暂卡顿、连接保持，弱信号偶发掉线由退避重连兜底。页面「附近 WiFi」卡已移到「以太网（有线）」之前 |
| **密码不回显 → 必须有 reconnect 接口** | 前端拿不到已保存密码，若无 `POST /api/wifi/reconnect`，"断开"在界面上就是**单向门**（只能靠串口救）|
| **`esp_netif_ip_info_t` 是 lwIP 内部序** | 必须 `IP4_ADDR(&info.ip, o1,o2,o3,o4)`；直接赋 `ParseIpv4` 的"大端数值"会**字节反序**（真机事故：设完显示 252.0.168.192，若非热点兜底即失联）|
| 串口兜底 | `wifi disc`/`wifi on`/`wifi ascan`/`wifi ap <名>`/`wifi ip <ip> <mask> <gw>`/`wifi dhcp`；`httptest [GET\|POST\|PUT\|DELETE] <path>`（**断开后只有本机 AP 可达，这是唯一的验证/救援通道**）|
| **AP 密码可改**（用户要求）| 页面状态行「AP 密码」+「修改」内联编辑；`wifi appass <密码>` 串口改；校验 **8..63 字节**、无控制字符；**空串 = 复原默认 12345678**（不是开放网络，`authmode` 恒 WPA2）；立即生效且重启仍生效 |
| **密码绝不回显**（强制规则 9）| HTTP 只回 `ap_pass_custom` 布尔、页面只显示"默认 12345678 / 已自定义（不显示）"、**启动日志不打明文**；三处断言锁定"响应/页面文本不含明文"；**串口 `wifi` 打印真实密码**（物理接触才是救援通道，页面文案里明示这条出路）|
| 串口读**驱动**而非 Settings | `ApPasswordForConsole()` 用 `esp_wifi_get_config(WIFI_IF_AP)` 读当前生效值 —— "Settings 里有值" ≠ "驱动接受了"，只有读驱动才能验证真的应用上（改名/静态 IP 同理，验证时优先读设备实际状态）|
| **G4 是 DMX DE，勿复用** | 恢复按钮原本要求用 G4，但它已是 `DMX512_DE_PIN`（输出、初始化拉高）→ 改用 **GPIO5**；新增功能脚必须先核对 §1.5 引脚表并加编译期 static_assert |
| 网络复位范围 | `Settings::ResetNetworkConfig()` 只清 9 个网络字段；**用户数据（奖池/三模板/标定/计数/票号）有哨兵单测锁死不许碰**；按钮与 `wifi resetnet` 同一函数 |
| **复位是真操作，别把自己的验证当事故** | 复位会按设计清掉网络配置；**验证复位功能的脚本必须自己负责恢复**（页面上重填最稳；串口连续 `wifi set` 会撞 `ESP_ERR_WIFI_STATE`，且可能让 STA 卡在"扫描返回 0 个 AP"，**重启即恢复**）。曾因为"脚本自己复位 + 恢复失败"而一路追查一个不存在的"神秘触发"——**先复盘自己的操作时间线，再怀疑硬件** |
| **GPIO5 有常驻"引脚黑匣子"** | 10 ms 周期采样，**任何一次电平跳变都打 `W App` 日志**（含开机毫秒与累计低电平），`rstbtn` 可读 `累计跳变/累计低电平/最近跳变/当前电平`。作用：把"没人按却被复位"从"只能推断"变成"可直接取证"——跳变=0 即证明引脚从未被拉低（问题在软件侧）；低电平≈5000 ms 即证明电气上真的被拉低了 |
| **复位必须过"可信性闸门"**（2026-10-11 血泪）| 真机在**无人接触**时跑过一次复位（`net_rst_cnt 0→1`，NVS 有时间戳；脚本/重启/串口/HTTP/用户操作/空闲噪声**逐条排除**，只剩"驱动误报长按"）。现在复位前必须同时满足：**① 我们亲眼见过 `PRESS_DOWN`**（幽灵事件不会先发按下）**② 引脚连续 8×10ms 采样全为低 ③ 已过开机 30s 守卫**；不满足则拒绝并打 `E App` 显眼日志 + 累加 `幽灵长按拒绝次数`（`rstbtn` 可读）。复位日志带**来源标记**（按钮/串口）。逻辑在纯函数 `main/reset_gesture.{h,cc}`，6 项单测 |
| **复位有持久化证据** | `network_reset.cc` 会写 `net_rst_cnt`/`net_rst_epoch`，WiFi 页显示"曾被恢复默认 N 次 + 最近时间"；配合**开机 30 s 守卫**与**按下/松开/长按日志**，以及串口 `rstbtn`/`rstmon [秒]` 引脚监视 —— 用于排查"没人按却被复位"这类无日志现象（曾有一次被我误判为神秘触发，实为**我自己的验证脚本**所清；现已有计数/时间/按键日志/引脚监视四重证据，5 分钟可定性）|
| 凭据被清也能救回 | NVS 是**日志结构**：字段被覆盖前旧条目仍在。真机事故中就是用 `esptool read_flash 0x9000 0x4000` 读 NVS、提取明文 JSON 捞回两台已保存网络的 SSID 与明文密码（恢复时**低优先网络先 set**，保持原优先级顺序）。**凭据本身不写进仓库**：只记录方法与命令，真值留在设备 NVS，需要时按上述 `read_flash` 流程现场读取 |
| **页面布局 = artnet 风格**（用户指定）| 页标题 + 卡片标题带下边框 + 状态行（标签左/加粗值右 + 「修改」小按钮）+ **通栏主操作按钮**（`.action-btn.primary/danger`）+ 居中空状态提示 + 内联编辑区（`.ip-edit-area`）；**保留本项目菜单与配色**，不采用 artnet 的 bottom tab 与配色 |
| 页面内容 | 2026-10-26 起新增第 7 页 `pages.html`：每页文字 + 图片（从素材库选）；模板块 `page_text`/`page_image`；图片仅 canvas 生效；接口 `/api/assets`、`/api/pages/content` |
| 音效 | 第 8 页 `sound.html`：欢迎/中奖/落空可上传自定义（浏览器转 24k mono WAV，≤4s），存 media 分区尾部 3×192KiB；接口 `/api/sounds`；未上传回落默认 |
| SD 卡 | 第 9 页 `sdcard.html`：文件管理（列表/上传/下载/删除/重命名/新建目录/挂载卸载）；**有卡时素材优先存 SD**（`/sdcard/lucky/{assets,sounds}`），无卡回落 flash 槽；接口 `/api/sdcard/*`；FATFS **CP936** + `storage/sd_name_codec` 做 UTF-8↔GBK；`HTTPD_MAX_URI_LEN=1024`（长中文路径） |
| **配网能力**（移植自 esp32-dmx-relay，2026-11-28）| ① **连上才保存**：`PUT /api/wifi` → `wifi_manager::ConnectTo`，拿到 IP 才落盘（GOT_IP 事件经 `Application::Schedule` 投主线程写 Settings，Settings 归主线程所有）；**错密码不会保存、不会重启后反复试**；`ApplySta` 已删除。② **失败分类**：纯函数 `wifi/wifi_connect_error.{h,cc}`（`auth` {2,14,15,23,202,204} / `not_found` 201 / `dhcp` 已关联 20s 无 IP / `timeout` / `other`），`GET /api/wifi` 回 `connect_pending/connect_target/connect_error/connect_error_reason`（**用户发起那次的冻结结果**，后台重连不覆盖）+ `last_error/last_error_reason`（后台）；认证失败立即判负、其它最多 3 次。③ **首次配网提示**：`needs_net_setup` = WiFi 已起 && 未保存 && 未连接；`net-setup-prompt.js` 在 8 个页面（除 wifi.html）**自动判定**（模块自己调 `maybePrompt`，页面不用管），会话一次（sessionStorage）/「不再提示」（localStorage）。④ `POST /api/wifi/cancel`（取消/清除失败）、`POST /api/wifi/promote`（纯重排，不要密码）；串口 `wifi cancel`。⑤ **已连接/连接在途时拒绝新连接**（提示先「断开」，凭据保留，新网络连不上后台自动连回）—— ⚠ 2026-12-03 起**扫描**已不在此列（已连接也可扫，见 §1.7 扫描白名单行）—— 不做源项目的"预扫描+回滚"，因为本项目禁止已连接时扫描 |
| 宽度 | **6 页统一 `--w-page:760px`**；唯一例外是小票编辑页 `body.wide`（要与属性栏并排）。WiFi 页曾短暂用 480px 窄列（artnet 观感），用户要求"与其他页一致"后已取消 → **宽度例外必须显式枚举进断言**（`mobile_layout_check.py` 的 `WANT` 表 + `web_smoke.py` 真机复核），不能悄悄放宽 |
| **网络负载配置**（移植自 esp32-dmx-relay，2026-11-28，评审 `reviews/2026-11-28-net-load-tuning.md`）| **改前真机基线**：18 路并发拉首页只有 10/18、9/18 成功、小票页 7/18（其余 `ConnectionResetError`），单连接吞吐忽快忽慢（最坏 5KB/s），12 路并发 DNS 丢 1 个。**现值**：httpd 会话/backlog **28/28**、收 6s 发 12s、静态分块 **4KB**（PSRAM 暂存，失败退回 2KB 栈）；lwip socket **36** / 活动 TCP **36** / 监听 8 / accept 队列 **28** / recv 队列 10 / 收发窗口 **11680** / UDP PCB **8** / UDP 收包队列 16 / DHCP 池 **8**；WiFi RX 缓冲 **静态 8 / 动态 32**、TX **16/32**、RX BA 窗口 **16**；热点接入 **8**。**改后**：首页 18×3、小票页 18×4 全 18/18，单连接 64 / 219 / 182 KB/s，DNS 并发 12/12。常量单一来源 `network/net_tuning.h`（**7 条编译期断言**锁死"会话 ≤ socket ≤ TCP PCB、accept 队列 ≥ backlog、接入 ≤ DHCP 池、窗口 ≥ 分块、RX BA ≥ 16、动态 RX ≥ 2×RX BA"）。**串口 `netcfg` 读设备实际生效值 + 内存余量，`wstat` 读 WiFi 驱动收发/缓冲失败计数** —— 改 defaults 后一律以 `netcfg` 为准 |
| 风险操作验证纪律 | "真的断开一次""真的设静态 IP"这类会改变可达性的验证**走串口**，HTTP 只测校验负例与可逆项（改热点名只影响 AP 接口，安全）|

### 1.8 S3-ETH 板型（Waveshare ESP32-S3-ETH，板载 W5500；2026-11-28 移植自 esp32-dmx-relay）

| 项 | 值 |
|---|---|
| 选板 | Kconfig「lucky-page → 开发板型号」`BOARD_TYPE_LUCKY`（默认）/ `BOARD_TYPE_ETH`；`boards/board_config.h` 按它选 `boards/<板>/config.h`，**驱动层只 include `board_config.h`**；与板型无关的参数（去抖/波特率/采样率…）在 `boards/common/board_common.h` |
| 构建 | `scripts\build s3-eth build` / `bash scripts/build.sh s3-eth …` → **独立 `sdkconfig.eth`**（由 `sdkconfig.defaults` + `sdkconfig.defaults.eth` 生成）+ `build-esp32s3-eth/`；两个板型产物并存，切板不用 fullclean |
| 接线（用户选定，`boards/esp32s3_eth/config.h`）| **DMX 默认关闭（`LUCKY_DMX_ENABLE`=n，2026-12-03）**：G17/G16 空闲、**G18 = 红外避障**（开启时 TX G17 / RX G18 / DE G16，开启前须先把红外挪走）；pscan 候选 `{1,16,17}`（有编译期护栏：候选不得落在功能脚上）；打印机 TX G1 / RX G2 / CTS **无（2026-12-02 起 G38 让给 TOF 中断，PRINTER_FLOW_PIN=-1）**；抽奖按钮 G39；恢复按钮 G40；喇叭 BCLK G41 / LRCK G42 / DOUT G47；**TOF：SDA G15 / SCL G21 / INT G38**（原红外 G15、WS2812 G21）；**SD = 板载 TF 座** CS G4 / MISO G5 / MOSI G6 / SCK G7（**SPI3**） |
| 板载固定 | W5500：SPI2，MOSI G11 / MISO G12 / SCLK G13 / CS G14 / RST G9 / INT G10，20 MHz |
| **排针只有 13 个可用 GPIO** | G1、G2、G15~G18、G38~G42、G47、G48。占死：G0/3/45/46 strapping、G4~7 TF 座、**G8 摄像头电源门控（不在排针上，不能当按钮）**、G9~14 W5500、G19/20 USB、G21 WS2812、G26~37 Octal PSRAM、G43/44 UART0 —— `config.h` 的 static_assert 拒绝任何功能脚落在上面 |
| **TF 与 W5500 不能共用 SPI 主机** | 两者引脚不同（4~7 vs 9~14），SD 必须 SPI3、W5500 SPI2；`static_assert(ETH_SPI_HOST != SD_SPI_HOST)` |
| 网络行为 | 上电 WiFi APSTA 照旧 + 以太网；以太网拿到 IP → **默认路由**（HTTP/SNTP 走有线）；拔网线 → 回退 WiFi STA（已连接）或 AP；STA 拿到 IP 时仅在以太网不是主接口才接管。**回退时不要重复 set AP 为默认**（会把 AP 标成"手动默认"，阻断 STA 自动接管 —— 源项目真机踩过） |
| IP 配置 | Settings `eth_dhcp`(1) / `eth_ip` / `eth_mask`(255.255.255.0) / `eth_gw`(空=自动算 `(ip&mask)\|1`)；静态 IP 走本项目严格校验（掩码连续、网关同网段）；**恢复按钮/`wifi resetnet` 一并回 DHCP** |
| 接口 | `GET /api/eth`（`enabled/link_up/use_dhcp/ip/netmask/gw/static_*`，无以太网的板 `enabled:false`）、`POST /api/eth`（`{use_dhcp:true}` 或 `{use_dhcp:false,static_ip,static_netmask?,static_gw?}`；非法 → 400 不落库；真切静态 IP 可能掐断当前连接，属正常）。路由 58→60（+2 静态 = 62）；红外计数 +3 → **63 API + 2 静态 = 65，`kMaxUriHandlers` 64 → 80** |
| 页面 | 网络页「以太网（有线）」卡：`enabled:false` 整卡隐藏（WiFi 板/演示模式看不到）；状态行 + 内联 DHCP/静态编辑，样式复用 STA IP 卡 |
| 配网提示 | **有线已拿到 IP → 不弹**"未配置 WiFi"（与源项目不同：抽奖机走有线即可用；`NeedsNetSetup(…, eth_up)`） |
| 串口 | `eth`（状态）/ `eth dhcp` / `eth ip <ip> [mask] [gw]`；`wifi` 状态末尾有以太网摘要；**`ethdbg`** 读 W5500 寄存器原始值 + G9~G14 的 GPIO 配置（链路一直断时先看它） |
| **打印机引脚来自 NVS，必须过板级护栏** | `pswap` 可改打印机 TX/RX 并持久化，所以 `application.cc` 取的是 `Settings::printer_tx_pin()` 而不是板级宏 —— 真机踩到：S3-ETH 板沿用了 NVS 里的 9/10/11（= **W5500 的 RST/INT/MOSI**），UART2 直接驱动网口的脚。现在每块板 `config.h` 定义 `BOARD_PRINTER_PIN_OK(p)`，`ResolvePrinterPins()`（`boards/common/board_common.h`）把不在本板允许范围的 NVS 值回落到板级默认并打 W 日志；`pswap` 拒绝非法脚；`pscan` 候选表 `kBoardScanCandidates[]` 按板型给（在 S3-ETH 上对 G9~G14 做 `gpio_reset_pin` 会复位 W5500） |
| **W5500 驱动（espressif/w5500 2.0.1）的三个事实** | ① `w5500_verify_id` 只定义、**从未被调用**：`esp_eth_mac_new_w5500` 成功 ≠ 芯片在应答，要自己读 VERSIONR（期望 0x04）；② 寄存器全地址 = `offset<<16 \| bsb<<3`（`W5500_ADDR_OFFSET=16`，**不是 `<<8`**，按 `<<8` 拼会读到全 0 并误判为芯片不应答 —— 本机踩到）；③ **INT 与轮询互斥**：`int_gpio_num>=0` 与 `poll_period_ms>0` 同时给会让 `esp_eth_mac_new_w5500` 返回 NULL |
| 本机真机结论（2026-11-28）| VERSIONR=0x04、PHYCFGR=0xF8（RST 正常、自协商）但 **LNK=0**：芯片与 SPI 都好，**PHY 报告无链路伙伴** → 属物理层（网线/交换机端口/RJ45 灯），不是固件问题； wired 不通时设备仍可靠 WiFi AP/STA 访问 |
| 控制台任务栈 | **8192**（原 4096）。`wifi resetnet` 整条链（Settings 落盘 + 改热点名/密码 + DHCP + 以太网 ApplyIpSettings + 日志 vprintf）都在控制台任务里跑，4K 时栈溢出重启（真机回归抓到） |
| ⚠ 变体 sdkconfig 的坑 | IDF 6.1 只认 **CMake 变量** `SDKCONFIG`（`idf.py -DSDKCONFIG=…`），**不读同名环境变量**（`SDKCONFIG_DEFAULTS` 环境变量则读）。只导出环境变量的后果：变体构建把默认板型的 `sdkconfig` 改写成 `BOARD_TYPE_ETH`（本机真踩到，靠 `set-target` 留下的 `sdkconfig.old` 还原）。两个构建脚本都已改成每次 `idf.py` 带 `-DSDKCONFIG=` |
| 未真机验证 | 本机无设备：烧录、链路 up/down 切换、板载 TF、各外设新引脚都要按评审 44 的清单跑一遍 |

> 2026-11-28 已做 S3-ETH 真机回归（评审 44）：烧录/AP/STA/HTTP 109/冒烟 48/片上单测 345 全过；**有线链路 LNK=0 待用户查网线**；板载 TF 座未插卡（挂载 3 次超时后降级，属正常）。

---

## 二、代码地图（改哪里）

```
main/
  application.{h,cc}        启动编排、主线程调度（Schedule）、PrintTemplateForTest
  console_cmd.cc            串口命令（真机排障主力）
  settings.{h,cc}           数据驱动字段表（新增字段：加成员 + 字段表加一行）
  button_gate.{h,cc} / reset_gesture.{h,cc} / ir_pass_counter.{h,cc}   根目录纯逻辑（可上单测宿主）：
                            按钮去抖限流 / 恢复手势可信性 / **红外经过计数状态机**（Idle→Pending→Blocked→Clearing）
  ir/ir_sensor.{h,cc}       红外避障驱动：GPIO 双沿中断 → 队列 → 任务喂 IrPassCounter；风暴保护、边沿率诊断、
                            irsim 注入（BeginInjection 暂停真实中断）。**tick 只在队列清空后**（铁律 38）
  tof_fall_filter.{h,cc}    **TOF 落体检测纯逻辑**（根目录，上片上单测）：逐帧样本 → 一次下落；连续 N 帧确认 /
                            距末个窗内帧 ≥ `gap_merge_ms`（出厂 1000）结束 / 冷却抑制 / 开机守卫；`TofParamsCheck`；
                            `TofFrameTrusted`（状态+量程+回波门限三条件，驱动 ReadFrame 共用）
  tof_stall_watch.{h,cc}    **TOF 静默停滞判据纯逻辑**（根目录，上片上单测）：就绪守卫 2 s 之后、距最近一帧
                            >1.5 s → 判停滞；驱动里的独立 `tof_watch` 任务据此触发 3 s 自愈
  tof/tof_sensor.{h,cc}     VL53L0X 驱动：I2C 总线 + ST API 初始化链（Adafruit begin 同序）+ 连续测距 + 阈值中断
                            → GPIO 下降沿 → 队列 → 任务喂过滤器；流式模式（NEW_MEASURE_READY）、tofsim 注入、降级
  tof/tof_i2c_bus.{h,cc}    I2C 总线/设备句柄（IDF 6.1 只有设备句柄版事务；错误计数、总线复位）
  tof/vl53l0x_platform.cc   ST API 平台契约（12 个函数）的 i2c_master 实现（vendor 目录**只改** vl53l0x_i2c_platform.h）
  tof/vl53l0x_api/          ST 官方 API 原文（BSD-3，见其 README 的来源 blob/许可证/API 行为核对结论）
  printer/printer_probe.{h,cc}  打印机在位判定纯函数（verdict/combine/printing_enabled，上片上单测）
  boards/board_config.h     板型选择（Kconfig BOARD_TYPE → boards/<板>/config.h）；驱动层只 include 它
  boards/common/board_common.h  与板型无关的外设参数（去抖/波特率/采样率…）+ 参数护栏
  boards/esp32s3_lucky/config.h 默认板（N16R8）引脚 + 冲突 static_assert
  boards/esp32s3_eth/config.h   Waveshare ESP32-S3-ETH 引脚（用户选定）+ 板载资源占位 static_assert
  network/ethernet.{h,cc}   以太网服务：S3-ETH 板型 = W5500 驱动 + 默认路由策略；其它板型 = 桩
  network/net_tuning.h      网络负载预算：httpd 会话/超时/分块、热点接入上限的常量 + 编译期断言（对 sdkconfig）
  wifi/wifi_manager.{h,cc}  AP+STA 管理、退避重连（热点有客户端时后台重连让路 WifiRetryDeferMs）、异步扫描、断开/重连、热点改名、静态 IP、
                            ConnectTo（连上才保存）/ CancelConnect / PromoteSaved、DHCP 超时判定
  wifi/wifi_config.{h,cc}   纯函数层（凭据/热点名/IPv4 与静态 IP 校验、状态白名单、退避、JSON、NeedsNetSetup、
                            以太网默认网关 / 静态配置解析 Ipv4DefaultGateway / ResolveEthStaticConfig / 后台重连让路 WifiRetryDeferMs）
  wifi/wifi_connect_error.{h,cc} 纯函数层：连接失败分类（IsWifiAuthFailure / ClassifyWifiDisconnect / 重试策略）
  wifi/dns_response.h       纯函数层：捕获门户 DNS 应答构造 BuildDnsResponse（A → 热点网关，其它 NOERROR 空答案，丢 EDNS0）
  wifi/dns_server.{h,cc}    捕获门户 DNS 任务（1s 收包超时；Stop 等任务退出再关 fd；不打每包日志）
  printer/
    printer_uart.{h,cc}     UART 收发、纸尽探测、pdump 抓帧（**只保留最后 1024B**）
    printer_service.{h,cc}  打印任务（互斥+任务通知）、缺纸跳过、整帧日志
    receipt_template.{h,cc} v3 块模板模型（三种模式、JSON 读写、校验）
    receipt_render.{h,cc}   渲染核心：BuildCanvas 排版内核 + flow/hybrid/banner 三条路径
    receipt_defaults.{h,cc} 出厂预设（1 经典 / 5 canvas / 6 banner）+ 分槽加载/保存/重置
    bmp_canvas.{h,cc}       位图画布（图形模式的"文字压图"能力，含点阵字库解析）
    logo_store.{h,cc}       素材独立分区读写（CRC 校验 + 从 SPIFFS 一次性迁移）
    printer_logo.cc         LGO1 校验、GS v 0 分块
  web/web_server.{h,cc}     63 个接口（含标定 `/api/adjust`、WiFi 进阶 `/api/wifi/ap|ip|
                            disconnect|reconnect|scan`、配网 `/api/wifi/cancel|promote`、红外计数 `GET/PUT /api/ir` +
                            `POST /api/ir/reset`）；`MainSync` 单层类型擦除投递主线程；`kMaxUriHandlers`(80) 有 static_assert 护栏
  storage/sd_card.{h,cc}    SD 卡服务（SPI：MISO=G13/SCK=G14/MOSI=G21/CS=G47；
                            延迟挂载/3 次重试/失败降级；IDF esp_vfs_fat + FATFS）
  storage/sd_paths.{h,cc}   SD 路径/素材文件名纯函数（防穿越，可单测）
  page_mapping.{h,cc}       页码→DMX 基础映射（理论基准）
  page_adjust.{h,cc}        每页 int8 行程**偏移**（实际值 = clamp(基础+偏移, 0, 255)）
  assets/spiffs_contents/   11 个页面（index/prizes/receipt/logo/calibrate/wifi/pages/sound/sdcard/**ir**/**tof**）；
                            ir.html 由 sound.html **机器派生**，ir.js 状态卡每秒轮询、参数框不覆盖编辑中的输入；demo.js 有 /api/ir mock
                            **tof.html「红外测距」（2026-12-02）**：由 ir.html 机器派生（评审 `2026-12-02-tof-page` P1：派生必须带
                            `</main>` 后的外壳块 lp-scrim/lp-mobile-nav/抽屉 + 页脚 #footerMode，否则 app.js 崩、底栏缺失）。
                            tof.js **200 ms 轮询** GET /api/tof：大数字距离（有效/窗口内绿/无目标灰）+ canvas 曲线（环形 150 点=30 s，
                            窗口带淡绿虚线、无目标断线画圈）+ **★触发闪动**（`status.count` 递增 → `.hit` 600 ms，会话计数独立累加）；
                            参数 near/threshold/confirm/cooldown/trigger，校验=固件 TofParamsCheck。ir.html 的 TOF 卡已移除（单一入口）。
                            demo.js 的 /api/tof mock 含动态距离序列（模拟 3 次下落）供离线演示
                            **UI v2「Lucky Studio」**（2026-10-26 起）：侧栏+顶栏+工作台
                            卡片布局，app.css 39KB 设计系统 + workspace/prizes/demo/
                            page-enhancements 四个脚本；demo.js 仅 ?demo=1 生效。
                            旧 760px 单列布局已废弃，布局断言见 mobile_layout_check.py
  assets/spiffs_contents/app.css  设计系统 v2（6 页唯一来源）：
                            §1 设计令牌（**语义色分离**：brand/ok/warn/danger/info + 表面/尺度）
                            §2 基础层（body/排印/按钮/表单/表格/旧提示类兼容）
                            §3 骨架组件（.page-head / .card-head / .kv / .metrics / .chip /
                                      .msg / #toast / .zone-danger / .empty / .field / .prob-bar / .seg）
                            §4 导航（品牌 + tab，选中态由 app.js 按 URL 判定并打 aria-current）
                            §5 底栏 → §6 手机层（≤640px：44px 触控/16px 输入/安全区/抽屉/宽表转卡片）
                            ⚠ 被 mobile_layout_check 锁定的量纲：760px · 卡片 16/12 ·
                            按钮 8×16·14·8 · 输入 8×10·14·8 · h3 15px —— 改前先看断言
  assets/spiffs_contents/app.js   共享脚本（按 URL 自动高亮当前页菜单，避免各页手写漂移）
  assets/spiffs_contents/net-setup-prompt.js  未配网提示（8 页引入，自动判定 needs_net_setup；node 单测）
  assets/spiffs_contents/wifi-connect.js      连接状态/失败标题/建议文案（纯逻辑，node 单测；wifi.html 用）
  assets/font24.bin         点阵字库（EMBED 进固件，7542 字形/≈630KB）
test_apps/                  单测宿主（独立分区表！见 §四-6）；run_tests.py（macOS）/ run_tests_win.py（Windows）
tools/gen_border.py         花纹边框素材生成
tools/gen_font.py           点阵字库生成（`--gb2312` 全覆盖）
scripts/api_verify.py       HTTP 接口验收（可复跑）
scripts/web_smoke.py        前端浏览器冒烟（playwright，含手机视口段）
scripts/mobile_layout_check.py  手机布局离线校验（本地 mock，不需真机，出截图）
scripts/build.ps1 + build.cmd   Windows 构建（语义对齐 build.sh；自导出 v6.1 环境并做版本闸门；build.cmd 绕过执行策略）
                                    两端都支持 s3-eth 变体（-DSDKCONFIG=sdkconfig.eth，见 §1.8）
sdkconfig.defaults          默认板型（lucky 板）的 sdkconfig 默认值
sdkconfig.defaults.eth      S3-ETH 变体叠加项（BOARD_TYPE_ETH + esp_eth SPI）
scripts/wifi_connect_test.mjs          wifi-connect.js 纯逻辑单测（node，不需设备/浏览器）
scripts/net_setup_prompt_test.mjs      配网提示 + 10 页接线/导航一致/页面身份断言（node）
scripts/http_load_test.py     HTTP 并发压测（整页 18 路并发 + 单连接吞吐；只发 GET，不出纸）
scripts/captive_portal_test.py  Captive Portal 探测路径 302 + DNS A/AAAA 应答 + 并发 DNS（真机）
scripts/tof_sample.py       TOF 逐帧采样统计（tof stream on → 回波/距离直方图/窗口内帧/落体事件；现场定回波门限用）
```

---

## 三、小票版式体系（三种模式，各槽独立）

| 模式 | 渲染 | 特点 |
|---|---|---|
| `flow` | 全部走打印机自带文字 | 最快最省，无图 |
| `canvas` | **整票位图合成**（`BuildCanvas` → `BmpCanvas` → `GS v 0`） | 文字可与图**逐像素叠加**、四边完整边框；慢、行数受图高限制 |
| `banner` | 上下两段花边位图 + 中间文字 | 快、**行数不限**；代价是画不出左右竖线 |

- **模式是推导值**（`EffectiveMode()`）：`mode_raw` 为空时"有 bg 块→canvas，否则 flow"，
  **不要**依赖存储字段（曾因"代码构造模板忘设 mode"被自己校验拒收）。
- **分槽存储**：`receipt_tmpl`(flow) / `tmpl_canvas` / `tmpl_banner` + `tmpl_mode`；
  `GET /api/receipt/template?mode=0|1|2` 读指定槽（不改生效模式）；
  `PUT` 存进**模板自己的槽并设为生效**；`POST /api/receipt/template/reset {"mode":-1}` 全部重置为预设。
- **页面**：「打测试页」= **所见即所打**（把当前画布内容发给打印机，未保存也照打）；
  「服务端预览」不打印、只显示真实渲染文本。

---

## 四、踩坑铁律（**本会话血泪，违反必再踩**）

1. **批量/正则改写源码后必须核对实际结果**（grep 或实测），`str.replace` 会**静默不匹配**。
   本会话多次"以为改了其实没改"：`open(h,...)` 把内容当路径、正则只替到第一个 `}`、
   补丁锚点不匹配。**改完立即验证**，别相信"脚本没报错"。
2. **新增块字段必须同时改三处**：`ToJson`/`FromJson`、编辑器 `fromServer` 与 `payload`。
   漏一处 → **画布保存一次就丢字段**（曾丢 `bg` → 背景层退化成普通图 → 整票版式崩坏）。
3. **"纯函数规则 + 单测通过" ≠ "规则生效"**：必须接进**调用点**并在集成路径验一次
   （曾写了 `WifiStaCanScan` 却没接到 `Scan()`，已连接时扫描把连接打断）。
   2026-11-28 又一次：配网提示模块导出了 `maybePrompt()`、node 单测全绿，但**没有任何地方调用它**——
   页面上永远不弹；是浏览器冒烟抓到的。→ 前端"通用模块"要么**自动执行**，要么接线断言必须查到
   "有人调用"，只查 `<script src>` 存在不够。
4. **排障工具的自身缺陷会伪装成产品缺陷**：
   `pdump` 只留尾部 1024B（帧头的大图看不到）、硬编码 1000ms 超时、测试没滚动导致"拖动失败"。
   → **归因前先做量纲估算**（例：15KB ÷ 11.5B/ms = 1.3s > 1.0s 超时），并换一个独立证据交叉验证。
5. **48KB 级缓冲绝不放栈上**（走 PSRAM 暂存）。曾因栈上 48KB 数组溢出，**把 USB 外设一起拖死、串口都不出字**。
6. **测试宿主必须用独立 NVS 分区**（`test_apps/partitions/test_app.csv`，NVS 在 0xC00000）。
   曾与主固件共用 0x9000 → **跑一次测试就抹掉设备真实配置**（WiFi/奖池/票号全丢）。
7. **前端改动必须整包烧**（HTML 在 SPIFFS 里，`appflash` 不动 SPIFFS）；只改固件用 `appflash`
   （现为 app+分区表）。**素材已独立分区，不再受烧录影响**。
8. **静态响应必须带 `Cache-Control: no-store`**：否则浏览器缓存旧页面 → "改了没生效"。
9. **HTTP 层必须有端到端验收**：后端单测覆盖不到前端 JS。曾出现"所有页面 404"
   （ESP-IDF 默认精确匹配，`/*` 通配必须显式设 `uri_match_fn = httpd_uri_match_wildcard`）。
10. **前端要自诊断**：`window.onerror`/`unhandledrejection` 显示顶部错误条（现场排障不必连电脑）。
11. **高频编辑要防抖 + 单飞**：曾每敲一键发一次预览请求（15 字符 = 16 次）→ 打爆设备 HTTP。
12. **路径穿越防护**：静态文件拼接必须拒绝含 `..` 的请求（已加纯函数 + 单测）。
13. **编辑器元素尺寸用 `minHeight`**：写死高度会裁字（大字要占 2 行、二维码按实际高度占位）。
14. **SPIFFS 的 `rename` 不覆盖已存在目标** → 覆盖写必须先 `remove` 再 `rename`（否则"换个 logo 必失败"）。
15. **前端改动必须跑手机视口校验**：`python3 scripts/mobile_layout_check.py`
    （本地静态服务 + playwright mock `/api/**`，**不需要真机**）—— PC 布局肉眼看不出的
    手机问题（横向溢出/触控太小/输入框触发 iOS 缩放）只有它能拦住；截图输出在 `/tmp/lucky-mobile/`。
16. **手机端约定（改前端必须遵守，勿退回 PC 布局）**：
    - **组件样式一律走 `app.css` 基础层，页面内联样式只写"页面特有"部分**。
      曾因 6 页各写一份 `:root/body/.card/button/input` → PC 实测内容宽度 480/560/620/720/760/全宽、
      卡片内距 6 种、按钮内距 6 种（用户反馈"各页风格不一致"）。
      改组件外观 = 改 `app.css` 的令牌或基础层，**不要**在页面里重定义。
      内容宽度统一 `--w-page:760px`；**唯一例外**是小票编辑页 `body.wide`（要与属性栏并排）。
      例外必须**显式枚举进断言**（`mobile_layout_check.py` 的 `WANT` 表 + `web_smoke.py` 真机复核），
      不能悄悄放宽；曾给 WiFi 页开过 480px 窄列，用户要求"与其他页一致"后取消。
    - **一致性由探针断言锁定**：`mobile_layout_check.py` 往每个页面注入
      `.card/h3/button/input` 探针并比对跨页计算样式 —— 不要改成"取页面第一个按钮"，
      抽奖大圆按钮/标定微调大按钮/WiFi `.mini` 都是**有意的变体**，那样会误判。
    - 6 个页面都在内联 `<style>` **之后**引入共享 `app.css`；移动端规则**全部**写在
      `@media(max-width:640px)` 内 → 桌面端零影响。
    - 页面**自身**的 `@media` 块必须放在该页样式表**末尾**（媒体查询不提升优先级，
      放前面会被后面的基础规则盖掉 —— 本项目踩过：`#ruler` 隐藏失效、固定栏不生效）。
    - 小票编辑页手机端：画布**默认适应宽度**（`fitCanvas()` 按可用宽度反算列宽）、
      属性面板是**底部抽屉** `#panels`（点选元素滑出）、主操作是**底部固定栏** `.card.actions`
      （复用同一批按钮，**不许复制 DOM** —— 否则冒烟测试的文本选择器会命中多个）。
    - **抽屉绝不能盖住正在编辑的元素**（真机反馈过）：底部固定抽屉弹出后必须把选中元素
      滚到抽屉上方可见带（`ensureSelectedVisible()`），且**只有轻点选中才弹抽屉、拖动时不弹**
      （`pointerdown` 就弹会在手指下盖一层，连拖动都受影响）；抽屉打开时 `.layout`
      追加 `padding-bottom:52vh`，否则最底部元素滚不上去。不变量已由两个校验脚本锁定。
    - **"轻点"必须容忍真手指抖动**：真手指点一下必然带 1~3px 位移并产生 `pointermove`，
      若把任何指针移动都当拖动，真机轻点就永远弹不出面板
      （真机事故：面板点不出来）。判定阈值 `TAP_SLOP=6`，位移以按下点为基准。
      **测试必须用 `jittery_tap()`（down→move 2px→up），`touchscreen.tap()` 不产生中间 move，
      会绕过这条路径而假绿**。底栏另有「属性」按钮作保底入口，不依赖手势识别。
    - **顶部菜单只有一个来源**：外观在共享 `app.css` 的 nav 段，**哪一项高亮由 `app.js`
      按 URL 自动判定**（不在页面里手写 `class="on"`）。曾因 6 页各写一份 → 只有 2 页有高亮、
      同一条链接 3 种文案（真机反馈"选中风格不一致"）。改菜单只需改 `app.css`/`app.js`。
    - 桌面端 `colw=14/lineh=22` **不可自动改**：`web_smoke.py` 的拖动断言按
      `28px=2 列 / 22px=1 行` 写死。
    - 量纲基准用 `document.documentElement.clientWidth/clientHeight`，
      **不要用 `window.innerWidth/innerHeight`**：手机模拟下会被 shrink-to-fit 放大
      （实测 598×1295 vs 真实 390×844），会把"已溢出"判成正常。
17. **回归脚本的清理必须"整体快照 → 整体还原"，禁止用 pop/猜测哪个是测试数据**。
    `web_smoke.py` 曾在真机上**删掉真实模板块**：脚本中途切到 canvas 槽后 `blocks`
    已换成 canvas 模板，此时 `blocks.pop()` 删的是真实块并把生效模式留在 canvas。
    现在测试前快照 3 个槽 + 生效模式，结束时整体还原（生效槽最后写）再复载复核。
18. **测试要能在真实数据上工作，离线 mock 必须包含"重叠元素"这类真实特征**：
    `web_smoke.py` 的 `query_selector_all(".el")[0].click()` 在真机模板上超时——
    元素重叠被上层拦截；离线 mock 模板太简单，掩盖了它。
    现用 `clickable_el_index()`（`document.elementFromPoint` 找真正可点元素）。
    **轻点类断言一律用 `jittery_tap()`**（见 §四-16）；`touchscreen.tap()` 只用于
    需要"干净触摸事件"的场合，不能单独代表真手指轻点。
19. **设备数据不是测试夹具：回归前确认没人在编辑，还原前先问**。
    回归脚本会"快照 → 测试 → 还原"模板，**与用户手机上的手工编辑并发时会互相覆盖**
    （真实事故：曾把"模板与备份不一致"误判成脚本写坏，用备份还原，
    可能覆盖了用户当时的编辑；实际差异是用户自己改的 —— 两次差异内容各不相同、
    都是语义明确的人工编辑，而逐步隔离复测证明代码路径零写入）。
    另外：只比"块数/元素数"会漏掉字段级漂移，故 `web_smoke.py` 结束时对
    **三个槽逐块**与**本次运行开始时**的快照比对（语义是"本次运行期间不得漂移"，
    不是"设备必须等于我的备份"）。
20. **新增 URI 路由必须核对"注册条数 vs `max_uri_handlers`"**。
    httpd 超限时是**静默注册失败**：后注册的通配静态路由 `/*` 不生效 →
    **所有静态页面 404 "Nothing matches the given URI"**，而 API 全部正常
    （极易误判成 SPIFFS 坏了。真机事故：加 3 条 `/api/adjust` 后 31+2=33 > 32 顶破）。
    现已有 `kMaxUriHandlers` + **编译期 static_assert**（再加路由会直接编译不过），
    启动日志也会打 `路由注册完成：N/M 条`，不完整时 `ESP_LOGE` 明确提示。
    → 加路由后若页面 404，**先看启动日志这两行**，别急着怀疑 SPIFFS。
21. **新增测试文件后必须 `idf.py -B build reconfigure`**。
    `test_apps/main/CMakeLists.txt` 用 `file(GLOB ...)`，CMake 只在 configure 时求值 →
    只 `build` 不会收集新测试文件（真机事故：加了 7 个 PageAdjust 单测后仍显示 240 PASSED，
    与改造前一样）。**测试数与预期不符时必须停下核对**，不能把"数字没变"当通过。

22. **会改变"可达性"的验证必须走串口兜底通道，且先准备好救援手段**。
    断开 WiFi / 改静态 IP 这类操作会让设备**离开你能访问它的那条链路**
    （真机实测：`POST /api/wifi/disconnect` 后主机立刻不可达）。
    因此：① 先实现并验证救援命令（`wifi on`、`httptest [METHOD] <path>` 走本机 AP 192.168.4.1）；
    ② 风险操作只在串口做；③ HTTP 侧只测**校验负例**与**可逆项**；
    ④ 每次验证完必须核对设备已复原（热点名/IP 模式/连接状态/已保存网络/模板/偏移）。
23. **`esp_netif_ip_info_t` 是 lwIP 内部字节序**：必须 `IP4_ADDR(&info.ip, o1,o2,o3,o4)`。
    把 `ParseIpv4` 解析出的"大端数值"直接赋给 `.addr` 会**字节反序**
    （真机事故：静态 IP 显示成 252.0.168.192）。同类"看起来对、实际反序"的坑，
    靠**真机读回显示值**才能发现 —— 单测覆盖不到（纯函数是对的，错在赋值方式）。

24. **多字段可选参数的 handler 不能用"前一步的 ok"做后一步的门禁**。
    真机事故：`PUT /api/wifi/ap` 支持 `ap_ssid` 与 `ap_pass` 二选一，写成
    `if (has_ssid) ok = SetApSsid(...); if (ok && has_pass) ok = SetApPassword(...);` →
    **只传密码时 `ok` 保持初值 false，密码那步被跳过并整体返回 400**。
    正确写法：`if (has_ssid && !A(...)) return; if (has_pass && !B(...)) return; ok = true;`
    —— `ok` 的语义是"**所有被请求的操作都成功**"，不是"前面成功了"。


25. **异步事件处理器不得抢走同步路径的驱动资源**。
    真机事故：为"异步扫描"新增的 `WIFI_EVENT_SCAN_DONE` 处理器**无条件**调用
    `esp_wifi_scan_get_ap_records()`；而**同步** `Scan()`（`esp_wifi_scan_start(blocking=true)`）
    也会收到同一事件 → 事件任务先把结果取走，同步路径只剩 0 个网络
    （串口 `wifi scan` 从此"永远扫描不到任何 AP"，看起来像硬件坏了）。
    修法：加"这次是不是**我自己**发起的异步操作"标志（`s_scan_async_pending`），
    只有自己发起时才在事件里消费结果；别人的事件只复位状态。
    → 通用原则：**共享的驱动资源（扫描结果、DMA 缓冲、事件队列）在事件处理器里必须先判断
    "这事件是不是我触发的"再消费。**

26. **测试期望值必须先用"真实轨迹"确定，不能凭直觉写**。
    真机事故（2026-10-11，按钮去抖）：我先凭直觉写了两条断言 —— "220 ms 那次算限流拒绝"、
    "999 ms 被拒后 1000 ms 必接受" —— 连续两次跑挂。把纯逻辑模块单独用 g++ 在主机上跑出
    **真实轨迹**才看清：去抖是"等安静"语义（220 ms 距上次事件仅 20 ms 仍属抖动）；
    被限流拒绝的那次**也是事件**、会顺延去抖窗口（1000 ms 距它 1 ms = 同一次抖动的尾巴）。
    → 对"时序/边界"类逻辑：**先把序列在主机上跑出来，再照实测值写断言**；
    断言失败时先怀疑自己的期望，再怀疑实现。
    另注：本项目 `EXPECT_EQ(a,b)` 内部按 `(b,a)` 调 Unity，报错 "Expected X Was Y" 里的 X 是**实际值**。

27. **多板型变体的 sdkconfig 路径：IDF 6.1 只认 CMake 变量 `-DSDKCONFIG=`，不读同名环境变量。**
    真机踩坑（2026-11-28）：给 `s3-eth` 变体只 `export SDKCONFIG=sdkconfig.eth`，构建照样读写默认板型的
    `sdkconfig`，把 `CONFIG_BOARD_TYPE_ETH=y` 写进了 lucky 板的配置（靠 `set-target` 留下的 `sdkconfig.old` 还原）。
    `SDKCONFIG_DEFAULTS` 环境变量倒是读的。→ 变体构建每次 `idf.py` 都带 `-DSDKCONFIG=…`；
    验证隔离要看**两个构建目录各自的 `config/sdkconfig.h`**，别只看根目录文件。
28. **换板型先查排针与板载占用，再分配功能脚。** Waveshare S3-ETH 排针只有 13 个可用 GPIO，
    G8 是摄像头电源门控（不在排针上、不能当按钮）、G4~7 是 TF 座、G9~14 是 W5500 —— lucky 板的
    打印机 G9/10/11、按钮 G8、恢复键 G5 全部撞车。且板载 TF 与 W5500 引脚不同，**不能共用 SPI 主机**。
    引脚事实以 Waveshare wiki / espboards.dev 引脚图为准；每块板的 `config.h` 用 static_assert 把
    板载占用全部锁死（见 `boards/esp32s3_eth/config.h` 的 `S3ETH_RESERVED_PIN`）。
29. **换固件不擦 NVS = 继承别人的配置。** NVS 命名空间 `settings` 与 esp32-dmx-relay 相同，S3-ETH 板上
    烧 lucky 固件后直接继承了 dmx-relay 留下的 `eth_*` 静态 IP（192.168.0.214，旧网段）与打印机引脚。
    把一块板改作他用先 `esptool erase-region 0x9000 0x4000`（NVS 分区，`partitions/16m.csv`）；
    运行期所有"从 NVS 取引脚/IP"的地方都要过校验（见 §1.8 打印机引脚护栏）。
30. **`api_verify.py` 的 ⑤c（改热点名/密码）会切断热点连接**：本机若正通过**设备热点**访问设备，改热点名
    瞬间连接被重置（WinError 10054），后面全部超时 —— 假失败。该段必须走 **STA**；而大页面
    （receipt/wifi 等几十 KB）在弱 WiFi（RSSI ≈ -82）下会超时，应走**热点**。两条链路各跑一遍、按段取并集。
    `web_smoke.py` 曾把"新设备没传 Logo → /api/logo 404"记成 API 错误与 JS 异常（已改为按 URL 精确判定）。
31. **USB-Serial-JTAG 开机日志会丢行**：开机瞬间刷出的若干行（包括 `[7/7] 启动完成`、Eth 的日志）
    可能整段丢失，**"没看到某行日志"不等于"卡住"**（本机据此误判过一次 `ethernet::Start()` 死锁）。
    判断设备状态要用串口命令问设备（`wifi`/`eth`/`ethdbg`），不要靠日志行的有无。
32. **控制台任务里的"长链路命令"要算栈**：`wifi resetnet` 一条命令串起 Settings 落盘、改热点名/密码、
    DHCP、以太网 ApplyIpSettings、多条带 `%s` 的日志 —— 4096 B 的栈在 S3-ETH 真机上溢出重启
    （`A stack overflow in task console`，回溯 CORRUPTED 看不出谁）。给救援通道多留栈（现 8192），
    新增走控制台的长链路时同步核对 `console_cmd_start()` 的栈。
33. **"连接池"在 IDF 的 lwIP 里只有 `CONFIG_LWIP_MAX_ACTIVE_TCP` 真正管用**：IDF 6.1 的 `lwipopts.h` 是
    `MEMP_MEM_MALLOC 1`，`memp.c` 走 `mem_malloc`，`MEMP_NUM_TCP_SEG / MEMP_NUM_PBUF / PBUF_POOL_SIZE`
    这些"池大小"编译宏**不起作用**（源项目加了三个 `-D`，实为空操作，本项目不搬）。同类"写了从未生效"的还有
    `CONFIG_LWIP_MAX_ACTIVE_SOCKETS`、`CONFIG_HTTPD_MAX_URI_HANDLERS`（IDF 6.1 无此符号，已从 defaults 删除）。
    → 新增任何 Kconfig 项前先 `Select-String` 一遍 IDF 的 `Kconfig*` 确认符号存在；连接容量改完用 `netcfg` 读设备。
34. **sdkconfig.defaults 只对"未定义"的符号生效**：已生成的 `sdkconfig` / `sdkconfig.eth` 里的旧值不会更新
    （`reconfigure`、`clean` 都不行）。改了 defaults（尤其网络/PSRAM 这类）必须删掉这两个文件重新生成，
    再看**构建目录里的** `config/sdkconfig.h` 与串口 `netcfg`，三处一致才算生效。
35. **多连接并发的缺陷只有并发压测能暴露**：单次 curl 全 200，18 路并发才有 8 条被 RST（会话上限 12）。
    网络层改动后必跑 `scripts/http_load_test.py`（会话/吞吐）与 `scripts/captive_portal_test.py`（探测路径/DNS）。
    吞吐"忽快忽慢"先想 **Nagle + 延迟 ACK + 小于 MSS 的分块尾巴**（2KB 分块最坏 5KB/s），不是 WiFi 信号。
36. **设备"失聪"（ping 不通、各流一起等重传、日志却毫无掉线）= WiFi 动态 RX 缓冲耗尽**。真机：`ESP_WIFI_DYNAMIC_RX_BUFFER_NUM=16`
    （源项目的值）在 18 路 × 64KB 压测下每轮近百次收包因拿不到缓冲被驱动丢弃（丢的是 ACK/ARP/ICMP），
    调到 IDF 默认 32 后计数恒为 0。→ ① 排查先压测后立刻 `wstat` 看类型 7 的 `fail_fc`；② `RX_BA_WIN`、动态 RX、静态 RX
    必须同步放大（驱动检查：RX BA ≤ 动态 RX 且 ≤ 2×静态 RX；实测动态 RX 要 ≥ 2×RX BA）；③ **Kconfig 文档值只说明"应该"，
    不证明"是它"**——我先按文档把 RX BA 调 16，照样崩，拿到计数器才找到真凶。`net_tuning.h` 已用断言锁死。
37. **Windows 串口纪律**：① **仅打开 COM 口就会让芯片复位**（pyserial 打开即拉 DTR/RTS），"不复位读状态"做不到 ——
    要读"压测后"内存就**复位 → 等设备 HTTP 可达 → 压测 → 在同一个保持打开的串口上发命令**；
    ② 硬复位用 esptool 自带的 `esp_pylib.serial_reset.hard_reset(port, 0.2, 0.2)`，别用 `esptool run`
    （芯片不在下载模式时它只返回 2，"碰巧复位"不可靠）；③ 开机 8~30 秒内 STA 首次关联总要失败一次再重连
    （reason 2/204，改前固件即如此），**没等到 `/api/status` 200 就开压测全是假失败**；
    ④ `powershell -File` 传数组参数会被粘成一个字符串 → `idf.py set-target,esp32s3` 失败且 CMake 已按 esp32 经典版配置
    （要删 `test_apps/build`、`test_apps/sdkconfig` 并 `git checkout test_apps/dependencies.lock`）；
    ⑤ 两个完整构建并行时 GCC 会偶发 `internal compiler error (RTL pass: ira)`，单独重跑即可，不是代码问题；
     ⑥ `… | Tee-Object` 管道跑 `scripts\build` 时作业退出码可能为 1 而日志是 `Project build complete`（stderr 假象）—— 以日志/产物时间戳为准。
     ⑦ `COMx busy` 先查占用者祖先链：Explorer 下 cmd 的是**用户自己的 monitor**，不能杀、请其 Ctrl+]；DSH 下的才是残留（`job_kill` 杀不净 idf_monitor 子树）。
     ⑧ `appflash` 在分区表烧录失败时 ninja 直接中止，**app 不会重编**（时间戳不变）→ 烧录受阻先单独 `build`，否则"烧成功"的是旧固件。
38. **「中断 → 队列 → 任务」的状态机，到期 tick 只能在队列清空之后**（评审 46）：清除沿还在队列里，tick 却按"仍遮挡"把 0.2 ms 抖动
    确认成空隙 → 任务循环先清空队列再算到期，超时也回循环顶部。"此刻仍为 X"只在所有已知事件消费完后成立。
39. **自检/注入要与真实中断隔离；给坏输入加"保护"要防它自己造事件**（评审 46）：① 注入与真实沿混队列 → `BeginInjection`
    暂停中断；② 置位与关中断之间有竞争（退避回调在关中断后又打开）→ 置位后等一拍再关、回调开中断前再查；③ 风暴关中断前
    最后一个噪声沿留在"待确认"、期间无清除沿 → 每次风暴多一个假计数（时长=关中断时长）→ 关中断前补"畅通"收尾沿；基线快照在隔离后取。
40. **派生页面机器生成 + 核对页面身份**（评审 47）：手敲长单行 HTML 必与模板不一致；由模板定点替换生成后，**面包屑/`<title>`/
    `data-page` 最易残留母页名**（真机截图抓到 ir.html 顶栏「音效」）。node 测试锁定：面包屑==h1、title 以 h1 开头、data-page==文件名；
    新页面还要插 10 页导航（锚点恰 1 次）、demo.js mock、三个校验脚本的页面清单。
    **2026-12-02 补充（tof-page P1/P3）**：① 派生 = head + `<main>` **全部** + `</main>` 之后的**外壳块**（lp-scrim / lp-mobile-nav /
    抽屉）+ `<footer class="lp-footer">`（含 `#footerMode`，app.js demo 模式直接写它）—— 缺外壳 = `Cannot set properties of null`
    + 底栏缺失，**node 测试抓不到，只有 `mobile_layout_check.py` 能抓**；② 母页自身的 `class="on"` 不要删（app.js 的高亮是叠加
    不是替代）；③ 断言"不再含某字符串"时排除 `toFixed`（`'tof' in s` 会误报）。
41. **PowerShell 里不要写 `python -c "…"` 含正则/引号**：连续 3 次解析失败（`字符串中缺少终止符` / `UnexpectedToken`）。
    一律写成 `.tmp_*.py` 文件再执行；用完删掉、不入库。
42. **会让设备离开当前链路的请求，前端绝不能 `await` 它的响应**（wifi-connect-ux P6）：经 STA 访问时点「断开」，设备先断 STA
    再回包，响应永远到不了浏览器 → `await fetch` 挂到 TCP 超时 20 s+，页面像卡死。正确做法：先显示"链路即将中断、请改用热点
    192.168.4.1"的**吸顶横幅**（`position:fixed`，放在文档流里会落到视口外 top=1320px，用户看不见 —— P7），请求后台发出即可。
    `is_visible()` ≠ 在视口内，断言要查 `getBoundingClientRect().top`。


---

## 五、验证纪律（**做完必须跑，通过了才能说"完成"**）

| 层级 | 命令 | 通过标准 |
|---|---|---|
| 编译 | `bash scripts/build.sh s3`（Linux/macOS）· `scripts\build s3 build`（Windows，见 §六）；S3-ETH 变体 `scripts\build s3-eth build` | `Project build complete` |
| 片上单测 | `cd test_apps && idf.py -B build -p $PORT flash` + 读串口；Windows：`test_apps\run_tests_win.py COM10`（用 IDF venv 的 python） | **全 PASS / 0 FAIL**，且**单次启动无重启**；当前基线 **408**（= 评审 45 的 354 + 46 的 16 + 47 的 3 + TOF 过滤器 24（含空隙合并 5 条、回波门限 3 条）+ printer-probe 4 + 停滞判据 6；2026-12-03 真机逐条清点无重复 —— 之前文档写「TOF 15 / 基线 392」是文档漂移），数字不符必须停下核对 |
| HTTP 验收 | `python3 scripts/api_verify.py <设备IP>` | 全通过（含负例：坏 JSON→400、路径穿越→302）；**默认不出纸** |
| 前端冒烟 | `python3 scripts/web_smoke.py <设备IP>` | 6 页面无 JS 异常 + 画布交互全通过 |
| 前端纯逻辑 | `node scripts/wifi_connect_test.mjs && node scripts/net_setup_prompt_test.mjs` | 两份全 PASS（不需设备/浏览器；含页面接线断言） |
| 网络并发 | `python scripts/http_load_test.py <设备IP>` | 整页 18 路并发 **18/18** 无重置；单连接吞吐 ≥ 20KB/s；只发 GET |
| 热点/DNS | `python scripts/captive_portal_test.py <设备IP>` | 探测路径全 302、DNS A→192.168.4.1 / AAAA 空答案、12 路并发 DNS 全应答 |
| 网络配置 | 串口 `netcfg`（压测后 `wstat`） | 打印值 = AGENTS §1.7 网络负载配置；压测前后内部 RAM 不明显下降；`wstat` 类型 7 的 `fail_fc` 不增长 |
| 真机打印 | 串口 `psample` | `整帧 N 字节（logo 已包含）` + `打印完成 (ok=1 fail=0)` |
| 纸面 | **人眼确认** | 版式/字迹/二维码正确（自动化验证不到的只有这一项） |

> **默认不跑会真出纸的用例**（用户要求：除非明确要求，否则排除实际打印）：
> `api_verify.py` 里的 `POST /api/printer/test`（真出纸）需显式 `--with-print`，
> 抽奖全链路 `POST /api/draw`（会转页 + 出票）需显式 `--draw`；默认只做**只读**的
> `GET /api/status` 打印机状态检查。脚本结束会打印「本次跳过」清单，避免"以为验了其实没验"。
> 新增任何会物理出纸/出票的用例，一律走"默认跳过 + 参数显式开启"，不要直接塞进默认路径。

> **跑完片上单测必须把主固件整包烧回**（测试宿主的分区表没有 assets 分区，
> 否则主固件会因找不到 SPIFFS 重启——虽然代码已改成降级不 abort，仍应烧回）。

---

## 六、常用命令速查

```bash
# 构建/烧录
bash scripts/build.sh s3                 # 只编译
bash scripts/build.sh s3 flash           # 整包（含分区表 + SPIFFS 页面）
bash scripts/build.sh s3 appflash        # 只 app + 分区表（**不动 SPIFFS、素材也不受影响**）
bash scripts/build.sh s3 monitor
bash scripts/build.sh s3 merge           # 合并出厂 bin
bash scripts/build.sh s3-eth build       # Waveshare ESP32-S3-ETH（W5500）变体：独立 sdkconfig.eth / build-esp32s3-eth

# Windows（无需激活 ESP-IDF：脚本自己导出环境并校验必须是 v6.1.x；探测不到用 -IdfPath/-ToolsPath 指定）
scripts\build s3 build                   # = build.sh；首次自动 set-target esp32s3
scripts\build s3 appflash -p COM5        # 只 app + 分区表
scripts\build s3 merge-bin               # -> output\lucky-page-esp32s3-<ver>-<ts>.bin
scripts\build s3 reconfigure             # 新增测试文件后必须跑（铁律 21）
#   build.cmd 以 -ExecutionPolicy Bypass 启动 build.ps1（仅本次进程，不改系统策略）；
#   build.ps1 必须是带 BOM 的 UTF-8（PowerShell 5.1 否则按 GBK 解析中文注释报错）
#   串口/烧录在 Windows 上**已真机验证**（2026-11-28，COM10）：scripts\build s3-eth appflash -p COM10 / flash -p COM10
#   Windows 片上单测：F:\Espressif\tools\python\v6.1\venv\Scripts\python.exe test_apps\run_tests_win.py COM10
#     （自导出 v6.1 环境、自动 reconfigure、烧录后等串口重新枚举；必须用 IDF venv 的 python —— 要 pyserial；
#      开机头几行会丢，"无重启"看 PASS 行总数=用例数 且 无重复用例名）
#   `serial_cmd.py` 仍是 macOS 的；纪律见铁律 37
#   Windows 前端校验（评审 47）：临时 venv `pip install playwright`，用系统 Edge —— `set LUCKY_BROWSER_CHANNEL=msedge`
#     再跑 scripts\mobile_layout_check.py（离线 10 页 113 项）/ scripts\web_smoke.py <IP>（真机）；LUCKY_SHOTS_DIR 改截图目录

# 验收
python3 scripts/api_verify.py 192.168.5.72 [--draw]
python3 scripts/web_smoke.py 192.168.5.72
python3 test_apps/run_tests.py           # 片上单测（端口可用 LUCKY_PORT 覆盖）
node scripts/wifi_connect_test.mjs       # wifi-connect.js 文案纯逻辑（不需设备）
node scripts/net_setup_prompt_test.mjs   # 配网提示 + 10 页接线/导航一致/页面身份断言（不需设备）
python scripts/http_load_test.py 192.168.5.236        # HTTP 并发压测（18 路 × 2 轮 + 单连接吞吐；只发 GET）
python scripts/captive_portal_test.py 192.168.5.236   # 探测路径 302 + DNS 应答 + 并发 DNS

# 素材生成
python3 tools/gen_border.py              # 花纹边框（384×672）
python3 tools/gen_font.py --gb2312       # 点阵字库（改了要重新 build 才会 EMBED）

# 串口现场命令（真机排障主力）
pstatus      # 打印统计 + 纸状态/缺纸跳过 + 接线
pprobe       # 打印机实时状态（按位解码：在线/纸尽/出错）
ppins pscan pswap pflow off|cts|rts|both  # 引脚/找脚/对调/流控
pdump        # 最近一帧十六进制（**只保留最后 1024B**，大图看帧头要另想办法）
psample      # 按**当前保存的版式**打一张
pdemo 1..6   # 装演示版式（1 经典 2 简洁 3 促销 4 并排 5 水印 6 花边）
ptmpl <json> # 直接装模板（注意：串口行缓冲小，长 JSON 会被截断）
preceipt ptime prizes gbtest
wifi [scan|ascan|set <ssid> <pass>|off|disc|on|cancel|ap <名>|appass <密码>|ip ...|dhcp]   # set 连上才保存；cancel 取消/清除失败
eth [dhcp|ip <ip> <mask> <gw>]   # 以太网状态/配置（仅 S3-ETH 板型；配错静态 IP 连 WiFi 热点改回）
ethdbg                           # 读 W5500 VERSIONR/PHYCFGR 原始值 + SPI 脚 GPIO 配置（链路排查第一步）
netcfg                           # 网络负载配置实际生效值 + 内部 RAM/PSRAM 余量 + httpd 栈余量（改 defaults 后以它为准）
wstat                            # WiFi 驱动收发/缓冲统计（十六进制计数；设备"失聪"时看类型 7 动态 RX 的 fail_fc）
btbtn        # 抽奖按钮自检（触发电平/去抖/限流/当前电平/统计）
rstbtn       # 恢复按钮自检（长按阈值/当前电平/幽灵长按拒绝次数/可信性要求）
ir           # 红外避障物体计数：引脚/极性/当前电平/状态/计数/上次经过/近 1 秒边沿率/风暴；⚠=输入异常先查接线
ir reset | ir debug on|off     # 计数清零 / 空隙毛刺明细
irsim fast|glitch|gaps|chatter|slow|double|hold   # 注入模拟波形自检判定逻辑（期望 vs 实际；自检期间暂停真实中断）
tof            # VL53L0X 落体检测：引脚/型号/预算/阈值/状态/计数/最近一帧(mm/状态/回波)/I2C 失败/栈余量
tof stream on|off   # 真机标定：每帧打一行（mm/状态/回波/SPAD，触发强制关闭）；丢实物看是否 ≥3 帧跌破阈值
tof reset | tof trigger on|off   # 计数清零 / 触发抽奖开关（落 NVS）
tofsim drop|glitch|double|hold   # 注入帧序列自检判定逻辑（期望 vs 实际；期间真实中断暂停）
penable on|off|auto   # 打印在位强制开/强制关/恢复自动重探（不支持状态查询的机型用 on）
pstatus        # 含"在位=在线/探测中/无信号(已禁用)"与"无信号跳过 N 张"
httptest [GET|POST|PUT|DELETE] <path>   # 板内自测；断开后唯一通道
```

---

## 七、已知边界与待办

- 本机不支持页面模式 → "文字压图"用 canvas 位图合成实现（慢、帧大是固有代价）
- 边距/密度调整：改 `tools/gen_border.py` 参数重画；行位置在画布上拖
- 纸尽探测使每张票 +约 0.4s（可接受；如需更快可只在连续多张后抽检）
- `pdump` 只留尾部 1024B —— 需要看帧头大图时应借助"整帧字节数"日志或另加分段抓取
- **红外避障输入仍在硬件侧排查**（评审 46/47）：初版 GPIO2 一开机就有 24~38 kHz 边沿风暴；用户改接 GPIO18 后
  先是 1.2k/s + 风暴 409 次，最后一次读取 **156/s、风暴 0、无 ⚠** —— 已大幅改善但离"≈0"还差一点。
  模块端（供电 / 灵敏度电位器 / OUT 开漏需 10kΩ 上拉到 3V3）调完后看网页「红外计数」状态卡或串口 `ir` 的边沿率归零，
  再做真实落体验证。G18 若接着"自动换向"485 模块的 RO 会对冲（`ir` 恒"畅通"）—— 必须是 DE/RE 短接的手动换向模块。

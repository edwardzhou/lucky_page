# 评审：打印机在位探测（无应答 → 禁用打印）

日期：2026-12-02 · 设计：`specs/2026-12-02-printer-presence.md` · 计划：`plans/2026-12-02-printer-presence.md`

## 一、现象

用户要求："打印机开始初始化的时候，如果没有信号，打印功能 disable。"

代码现状（改前）：
- `PrinterService::Init()` 只初始化 UART + 建任务就 `ready_=true`，**没有任何"打印机在不在"的判断**。
- 出票前的纸尽探测 `printer_uart_paper_end()` 对**无应答一律返回 false（当作有纸）**——这是为兼容不支持状态查询的机型刻意设计的。
- 后果：没接打印机时，每次开奖照常渲染整帧（canvas ≈ 8 s）、照常限速发送（TX 脚没人听不会超时），
  最后报 `打印完成 (ok=1)`：**白等数秒、状态还是假的**。抽奖流程被拖慢且无任何告警。

## 二、根因

1. 缺"在位"这一维状态：`ready_` 只表示"服务起来了"，不表示"打印机在"。
2. 纸尽探测的"乐观"语义（无应答 = 有纸）是对的（不能因为机型不答就阻断出票），
   但**不能**用它来做"在不在"的判断 —— 两件事必须分开。

## 三、修法

- **纯函数**（`printer/printer_probe.{h,cc}`，可单测）：`Verdict(got)`：0 → 无应答；1～4 → 在线；>4 → 悬空 RX 线噪（不算在线）。
  `Combine(a,b)`：在线 > 线噪 > 无应答。口径沿用串口 `pprobe` 的真机经验（曾把噪声判成在线）。
- **驱动**：`printer_uart_probe_presence()`：发 `DLE EOT 1` + `GS r 1`，各回读 150 ms，按纯函数合并。
- **服务**（`PrinterService`）：
  - `present_`：1 在线 / 0 探测中 / −1 无信号；`printing_enabled() = ready && present != -1`。
  - **启动探测**在打印任务里做（不阻塞主线程）：立即探一次，无应答每 500 ms 重试，共 4 次（≈3.5 s 窗口，覆盖打印机自身上电）。
    探测等待用 `xTaskNotifyWait(0, 0, …)` —— **不清除**通知位：期间有打印任务入队就中断探测去处理，主循环仍能收到同一通知。
  - **热插拔恢复**：禁用中且未强制时，空闲每 10 s 重探一次，在线即打 I 日志恢复。
  - **禁用语义**：`Enqueue()` 直接返回 false 并计 `skipped_no_printer_`（不渲染、不入队）。
    控制器已有的"入队失败 → kSkipped → 立即 EnterDone"路径天然复用（开奖不被拖慢），日志文案改为含"打印机无信号已禁用"。
    **探测中（0）允许入队**（任务探测完就处理）。
  - `penable on|off|auto`：强制开/强制关/清强制并重探；`pprobe` 手动探测会回写 present 并清强制。
- **串口**：`pstatus` 增 `在位=在线|探测中|无信号(已禁用)|在线(强制)|无信号(强制禁用)` 与"无信号跳过 N 张"；
  `pprobe` 探测后回写；新增 `penable`；help 更新。
- **接口/页面**：`GET /api/status` 增 `printer_present`（1/0/−1）、`printer_enabled`、`printer_skipped_no_signal`；
  首页 `workspace.js` 状态行在 `printer_enabled===false` 时显示"未连接，打印已禁用"；`demo.js` mock 补字段。
- **附带修复**：`ppins` 原来**写死 G9/G10/G11**——在 S3-ETH 上这是 W5500 的 RST/INT/MOSI，`gpio_reset_pin` 会复位网口
  （`pscan` 早已按板型改，`ppins` 漏了）。改为 `ResolvePrinterPins()` 的实际引脚，flow<0 显示"本板未配置"。
- **与 TOF 的交叉**：S3-ETH 的 `PRINTER_FLOW_PIN` 置 −1（G38 让给 TOF 中断）；`pflow` 在 flow<0 时拒绝非 off
  （`ResolvePrinterPins` 本就支持 `cfg_flow<0`；驱动在 off 下从不分配 flow 脚）。

### P2 真机：本机打印机不回应状态查询 → 禁用会永久阻断出票（已加持久化强制态）

- **现象**：lucky 板 + 打印机，`ppins` 显示 G9/G10 有外部驱动（RX 空闲高 = 打印机上电、接线在），但 `pprobe` 的
  `DLE EOT 1` 与 `GS r 1` 均回读 0 字节；`pswap` 交换 TX/RX 后仍 0 字节（**排除接反**），已还原。
- **根因**：该机（或当前接线状态）不支持/不回应状态查询。而"无信号 → 禁用"是按用户需求做的硬门禁 → 会导致**永远无法打印**。
- **修法**：`penable on|off|auto` **持久化到 NVS**（`printer_pforce` 0/1/2）；强制态下启动探测跳过；`pprobe` 手动探测清除强制态并落 NVS。
  这样"不支持查询的机型"一次 `penable on` 长期可用，同时保留用户要求的默认行为（无应答 → 禁用）。
- **待用户确认**：这台打印机是否本来就支持状态查询（AGENTS §1.3 记录过真机可用）。若不是同一台机/波特率不同，
  需先核对电源、波特率与接线；`penable on` 是绕过查询的兜底。

## 四、验证证据

| 项 | 结果 |
|---|---|
| 纯函数主机单测 | **4/4 PASS**（verdict 边界 0/1/4/5、combine 优先级与对称、`printing_enabled` 映射） |
| 默认板型编译 | Project build complete |
| S3-ETH 编译 | Project build complete（与 TOF 同一轮） |
| 片上单测 | **392 PASSED / 0 FAILED**；首跑 389/3 是"在位门禁拦掉了投递层测试"（见 P1），修 `InitDeliveryForTest` 后一致 |
| **真机**（lucky 板 + 打印机，COM10） | 启动 4 次探测无应答 → `W PrinterSvc: 打印机无应答（4 次探测）→ 打印功能已禁用`；`pstatus` 显示"在位=无信号(已禁用) ⚠ 打印功能已禁用"；`pprobe` 回读 0 字节并回写禁用；`penable on` → "在位=在线(强制) 打印启用"，`penable off` → 强制禁用，`pstatus` 同步变化 |
| 真机接口 | `GET /api/status` 200（新字段在 body 中） |
| 页面 | `demo.js` 已补 `/api/tof` 与 printer 字段；`workspace.js` 文本分支已改；`node --check` 通过；`mobile_layout_check.py` 113/113 |

### P1 真机：投递层单测被在位门禁拦掉（已修）

- 现象/根因/修法见 `2026-12-02-vl53l0x-tof.md` P10（同一次修改）。
- 教训：**给 Enqueue 加门禁时必须同时检查"测试专用入口"是否绕过服务就绪**——`InitDeliveryForTest` 是独立路径，
  门禁把它一起挡了，只有片上单测能抓到。

### 待确认（现场观察）

- 该打印机对 `DLE EOT 1` 与 `GS r 1` **均无应答**，但 `ppins` 显示 G9/G10 有外部驱动（RX 空闲高 = 打印机上电、有接线）。
  → 可能该机不支持状态查询（用 `penable on` 强制），或波特率不是 115200（`pstatus` 可改流控/`pswap` 换脚后重试）。

## 五、风险与边界

1. **不支持状态查询的廉价机型会被判"无信号"**：用 `penable on` 强制（设计 §3 已写明前提）。
2. **启动窗口 3.5 s**：若打印机上电启动 >3.5 s，会先判无信号再在空闲重探时恢复（最多 10 s），不影响最终可用。
3. **探测期间入队**：`present_==0` 允许入队；若此时打印机确实不在，该张仍会走原路径（渲染+发送）一次后才被判定——
   属可接受的启动瞬态。
4. 本轮未改 `PrinterService` 的"连续失败 ≥3 → printer_fault"逻辑（与在位状态正交）。

# 打印机在位探测（无应答 → 禁用打印）设计

日期：2026-12-02 · 状态：实施中 · 关联：`specs/2026-09-29-lucky-page-design.md` §6（打印机）、AGENTS §1.3

## 1. 需求（用户原话）

> 打印机开始初始化的时候，如果没有信号，打印功能 disable

## 2. 现状与根因

- `PrinterService::Init()` 只初始化 UART + 建任务就 `ready_=true`，**没有任何"打印机在不在"的判断**。
- 出票前的纸尽探测 `printer_uart_paper_end()` 对**无应答一律返回 false（当作有纸）**——这是为兼容不支持状态查询的廉价机型而刻意设计的。
- 后果：没接打印机时，每次开奖照常渲染整帧（canvas ≈ 8 s）、照常限速发送（TX 脚没人听，`uart_write` 不会超时），
  最后报 `打印完成 (ok=1)`：**白等数秒、状态还是假的**。
- 与 TOF 的关系：2026-12-02 起 S3-ETH 的 G38 让给 TOF 中断、打印机 CTS 不接（`PRINTER_FLOW_PIN=-1`），正好需要在启动时知道打印机到底在不在。

## 3. "没有信号"的判定（D1）

沿用 `pprobe` 已验证的口径（串口命令真机用过）：发 `DLE EOT 1`（10 04 01）与 `GS r 1`（1D 72 01）各一次，回读：

| 回读字节 | 判定 |
|---|---|
| 0 | 无应答（没接 / 没上电 / RX 接错） |
| 1～4 | 短应答 → **在线** |
| > 4 | 悬空 RX 的线噪（真机踩过：曾把噪声判成在线）→ **不算在线** |

两条命令**任一**在线 → 在线；否则若任一线噪 → 线噪；否则无应答。**无应答 / 线噪 = 没有信号 → 禁用打印**。

> 前提：本项目的打印机两条状态查询都可用（AGENTS §1.3）。不支持状态查询的机型会被判为"无信号"——用串口 `penable on` 强制开启。

## 4. 时序（D2：启动探测在打印任务里做，不阻塞主线程）

- 打印任务启动后立即探测；无应答则每 500 ms 重试，共 4 次（≈ 3.5 s 窗口，覆盖打印机自己上电启动的时间）。
- 探测等待用 `xTaskNotifyWait(500 ms)`：期间有打印任务入队 → **立即中断探测去处理**（不因探测拖慢开机首张）。
- 结果：`present_` = 1 在线 / −1 无信号 / 0 仍在探测。日志：在线 `I`，无信号 `W`"打印功能已禁用（串口 pprobe 重探 / penable on 强制）"。
- **热插拔恢复**：`present_==-1` 且未被强制时，打印任务空闲每 10 s 自动重探一次；在线即恢复并打 `I` 日志。

## 5. 禁用的语义（D3）

- `PrinterService::Enqueue()` 在禁用时**直接返回 false** 并计 `skipped_no_printer_`（不渲染、不入队）。
  控制器已有的"入队失败 → `kSkipped` → 立即 `EnterDone()`"路径天然复用，开奖不被拖慢；日志文案改为含"打印机未连接"。
- 探测中（`present_==0`）允许入队（任务探测完就处理）。
- `penable on|off|auto`：强制开 / 强制关 / 回到自动探测。**强制态持久化到 NVS**（`printer_pforce`：0 自动 / 1 强制开 / 2 强制关），
  重启后仍生效 —— 不支持状态查询的机型一次 `penable on` 即可长期使用；强制态下启动探测被跳过。
  `pprobe` 手动探测会更新 `present_` 并**清除**强制态（同时落 NVS），因为手动探测是权威。
- `pstatus` 增一行 `present=在线|未连接(已禁用)|探测中|强制开|强制关`；`GET /api/status` 增 `printer_present` 字段，首页状态行显示"打印机：未连接"。

## 6. 分层与测试（TDD）

- 纯函数（`printer/printer_uart.h`，可上片上单测）：`PrinterProbeVerdict(int got)`、`PrinterProbeCombine(a, b)`。
- 驱动：`printer_uart_probe_presence()`（两条命令 + 回读 + 上面的纯函数）。
- 服务：`PrinterService` 的 `present_/forced_/skipped_no_printer_`、探测循环、空闲重探、`Enqueue` 门禁。
- 单测（`test_apps/main/test_printer_probe.cc`，4 项）：verdict 三档边界（0 / 1 / 4 / 5）、combine 的优先级（在线 > 线噪 > 无应答）、
  combine 对称性、`present_` 与 `printing_enabled()` 的映射（0/1 启用，−1 禁用）。基线 373 → +15(TOF) +4。

## 7. 决定记录

- **D1** 判定口径沿用 `pprobe`；线噪不算在线。
- **D2** 探测在打印任务里做、可被入队中断；4 次 × 500 ms。
- **D3** 禁用 = `Enqueue` 直接拒绝（复用 kSkipped 路径）；支持强制开关与热插拔恢复。

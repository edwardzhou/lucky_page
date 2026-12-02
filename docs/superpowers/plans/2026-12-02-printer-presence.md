# 计划：打印机在位探测（无应答 → 禁用打印）

> 设计：`specs/2026-12-02-printer-presence.md`　|　评审：`reviews/2026-12-02-printer-presence.md`

## Task 1 纯函数（红 → 绿）
- [ ] Step 1.1 `test_apps/main/test_printer_probe.cc`：verdict 边界 0/1/4/5、combine 优先级与对称、`printing_enabled` 映射
- [ ] Step 1.2 **红**：主机 g++ 编译 → `PrinterProbeVerdict` 未定义
- [ ] Step 1.3 `printer_uart.h/.cc`：`printer_probe_t`、`PrinterProbeVerdict`、`PrinterProbeCombine`、`printer_uart_probe_presence()` → **绿**

## Task 2 服务与接线
- [ ] Step 2.1 `printer_service.{h,cc}`：`present_/forced_/skipped_no_printer_`；任务启动探测（可被入队中断）；空闲 10 s 重探；`Enqueue` 门禁；`SetPresent`
- [ ] Step 2.2 `lottery_controller.cc:259` 日志文案含"打印机未连接"
- [ ] Step 2.3 `application.cc InitPrinter` 日志；`pflow cts` 在 `flow<0` 时拒绝（G38 已给 TOF）

## Task 3 串口 / 接口
- [ ] Step 3.1 `console_cmd.cc`：`pstatus` 增 present 行；`pprobe` 回写 present 并清强制；新增 `penable on|off|auto`；help
- [ ] Step 3.2 `web_server.cc` `GET /api/status` 增 `printer_present`；首页状态行显示

## Task 4 编译与文档
- [ ] Step 4.1 两板型编译；片上单测基线核对；烧回主固件
- [ ] Step 4.2 评审记录；AGENTS.md §1.3 加"无信号 → 禁用"一行、§六 命令 `penable`

## 完成情况（2026-12-02）

- [x] Task 1 纯函数 + **4 项主机单测全绿**
- [x] Task 2 服务（present 状态机 / Enqueue 门禁 / 探测可被入队中断 / 空闲重探）+ 控制器日志文案 + pflow 护栏
- [x] Task 3 串口（pstatus/pprobe/penable）+ /api/status 字段 + workspace.js 文本
- [x] Task 4.1 两板型 build complete、片上单测宿主构建通过；4.2 评审 + AGENTS §1.2/§六
- [ ] Task 4.1 后半（烧回主固件 / 真机拔插验证）**阻塞：本机无 USB 串口**
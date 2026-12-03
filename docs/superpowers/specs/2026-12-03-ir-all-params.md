# 设计：红外避障参数全部可配置（对齐「红外测距」页，2026-12-03）

## 需求

用户：「把红外避障的所有参数可配置，像红外测距」。确认范围 = **检测 + 模式切换 6 项**
（纯诊断用的轮询周期 1 ms、中断模式边沿率门限 500/s 不开放）。

## 参数表（出厂值 = 现常量）

| # | 参数 | JSON 字段 | 范围 | 出厂 | 作用 |
|---|---|---|---|---|---|
| 1 | 最短有效遮挡 | `min_block_us`（已有） | 0 ~ 100000 | 1000 | 短于此 = 毛刺 |
| 2 | 空隙合并窗口 | `gap_merge_us`（已有） | 100000 ~ 10000000 | 1000000 | 畅通不足又遮挡 = 同一物体 |
| 3 | 轮询畅通确认 | `clear_confirm_us` | 1000 ~ 50000 且 **< gap_merge** | 3000 | 抖动跟踪中连续高 ≥ 此值才判畅通 |
| 4 | 轮询退出安静时间 | `quiet_exit_us` | 5000 ~ 1000000 且 **≥ clear_confirm** | 20000 | 连续畅通 ≥ 此值退出轮询、回中断 |
| 5 | 抖动判定边沿数 | `chatter_edges` | 20 ~ 2000 | 150 | 10 ms 窗口内边沿 ≥ 此值 → 切轮询（150 = 15 kHz） |
| 6 | 输入异常判定时长 | `noisy_poll_us` | 1000000 ~ 60000000 | 5000000 | 轮询中无一次确认畅通 ≥ 此值 → `noisy` |

关系约束（返回首个问题）：min_block < gap_merge（已有）；clear_confirm < gap_merge（否则每个空隙都会结束经过）；
clear_confirm ≤ quiet_exit（否则永远到不了 quiet）。

## 固件

- **纯逻辑**（`ir_pass_counter.h/.cc`）：`IrDetectParams`（6 项）+ `IrAllParamsCheck()` + `IrAllParamIssueText()`。
  原 `IrParamsCheck(min, gap)` 保留（`IrPassCounter`/`irsim` 仍用）。
- **Settings**：新增 4 个 int 字段（`ir_clear_cfm_us` / `ir_quiet_us` / `ir_chatter_edges` / `ir_noisy_us`），字段表各一行，落 NVS。
  不属于网络配置，恢复网络默认不碰（与现有红外字段一致）。
- **驱动** `IrSensor`：`Start(const IrDetectParams&)`；`DetectParams()` / `ApplyDetectParams(const IrDetectParams&)`
  （计数器参数走 `SetParams`，过滤器参数走 `IrChatterFilter::SetParams`，抖动门限与异常时长用原子量；全部立即生效）。
  `IrChatterFilter` 的两个时长由 const 成员改为可设置。
- **接口**：`GET /api/ir` 增 4 个当前值、`defaults` 增 4 项、`range` 对象给出全部 6 项上下限（与 `/api/tof` 同形）。
  `PUT /api/ir` 六字段可选、至少一个，`IrAllParamsCheck` 失败 400 不落库；成功 → 主线程写 Settings + `SaveSync` → `ApplyDetectParams`。
- **串口** `ir`：列出 6 项参数。

## 页面（`ir.html` / `ir.js` / `demo.js`）

- 「时间参数」卡改名「检测参数」，新增 4 个输入（畅通确认 ms / 退出安静 ms / 抖动判定边沿数 / 异常判定 s），样式复用现有 `.field`。
- 校验口径 = `IrAllParamsCheck`（范围 + 三条关系）；「恢复默认」写全部 6 项出厂值；chip「已自定义」按 6 项比对。
- 状态卡「信号风暴（已暂停中断）」→「抖动切换轮询」；新增「当前模式：中断 / 轮询」。
- `demo.js` 的 `/api/ir` mock 同步。

## 验证

主机单测 `test_ir_all_params.cc`（范围 + 三条关系 + 首个问题优先级）先红后绿；`mobile_layout_check.py`；整包烧录后
`api_verify`/串口核对 GET/PUT 生效与重启保持。

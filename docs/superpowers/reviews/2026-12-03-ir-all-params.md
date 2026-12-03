# 评审：红外避障参数全部可配置（对齐「红外测距」，2026-12-03）

设计：`specs/2026-12-03-ir-all-params.md` · 计划：`plans/2026-12-03-ir-all-params.md`

## 需求

用户：「把红外避障的所有参数可配置，像红外测距」。确认范围 = 检测 + 模式切换 **6 项**：
最短有效遮挡 / 空隙合并窗口（原有）+ **轮询畅通确认 / 轮询退出安静时间 / 抖动判定边沿数 / 输入异常判定时长**（新增）。
轮询周期 1 ms、中断模式边沿率门限 500/s 属纯诊断/性能常量，不开放。

## 修法

| 层 | 改动 |
|---|---|
| 纯逻辑 | `IrDetectParams`（6 项）+ `IrAllParamsCheck` / `IrAllParamIssueText`（范围先于关系；三条关系：min<gap、clear<gap、quiet≥clear） |
| Settings | 新增 `ir_clr_cfm_us / ir_quiet_us / ir_chtr_edges / ir_noisy_us`，落 NVS；不属于网络配置 |
| 驱动 | `IrSensor::Start(IrDetectParams)`、`DetectParams()`、`ApplyDetectParams()`（计数器 + 过滤器 + 两个原子量，立即生效）；`IrChatterFilter::SetParams`；`static_assert` 锁死出厂值与常量一致 |
| 接口 | `GET /api/ir`：6 项当前值 + `defaults` 6 项 + `range`（与 `/api/tof` 同形）+ `status.polling`；`PUT /api/ir` 六字段可选、至少一个、缺省沿用当前值、整体校验 |
| 串口 | `ir` 列出 6 项与出厂值 |
| 页面 | 「时间参数」→「检测参数」+ 4 个输入；状态卡「当前模式」行；「抖动切换轮询」替换「信号风暴」；`ir.js` 校验/默认/chip 按 6 项；`demo.js` mock 同步 |

## 验证证据（强制规则 10：全回归）

| 层 | 用例 | 结果 |
|---|---|---|
| 纯逻辑（主机） | `test_ir_all_params.cc` 5 项（先红后绿）；复跑 `test_ir_pass_counter` 19 / `test_ir_chatter_filter` 6 / `test_ir_level_stats` 6 | **36 / 0 失败**（`test_apps/host_test.ps1`） |
| HTTP 接口 | `scripts/api_verify.py 192.168.0.110`：红外段新增 6 条负例（4 项越界 + 关系 + 非整数）+ 负例后未变 + 只传新字段 min/gap 沿用 + 旧 2 字段不清掉新 4 项 + 还原 6 项复核 | **145 / 0 失败** |
| 前端页面 | `scripts/web_smoke.py`（Edge）新增「红外计数页」7 条：回填 / 模式行 / 关系拦截文案同口径 / 拦截后未变 / UI 保存读回 / chip / 还原 | **65 / 1**，红外 7/7；唯一失败 `wifi 热点清单已渲染` 为环境性（设备 STA 已连接 → 按设计拒绝扫描，旧用例未改） |
| 手机布局 | `scripts/mobile_layout_check.py` | **124 / 0** |
| 设备命令 | `irsim` 七波形（驱动改后复跑） | 7/7 ✓；`ir` 列出 6 项 |
| 持久化 | PUT 6 项自定义 → `esptool read-mac` 硬复位冷启动 → GET 读回 6 项仍在 → 还原出厂复核 | ✓ |
| 构建 | s3-eth + lucky 两板 | ✓ |

## 踩坑

- 单测期望三次按直觉写错（合并窗口下限 100 ms、最短遮挡上限 100 ms、"极端组合"忘了 quiet≥clear）—— 实现都对，
  是我没按范围/关系先把组合算合法（铁律 26 再现）。
- `kClearNotLessGap` 在现有范围内恒成立（畅通确认上限 50 ms < 合并窗口下限 100 ms），作为防御性约束保留，测试只验证边界组合合法。
- 冒烟的关系负例先填了范围外的值（安静 2 ms），触发的是范围校验而非关系校验，且非法值未复原导致正例被拦 —— 用例修正（范围内 8/5），产品行为无误。
- `api_verify` 用 `[Array]::FindIndex` 按行号替换整段：之前用 edit 工具因一处锚点手误没匹配上。
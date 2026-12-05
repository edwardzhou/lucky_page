# 设计：红外避障计数新增「冷却时间」可配置（2026-12-04）

## 需求与澄清

用户问：「红外避障的冷却间隔时间是 2000 ms 吗，这个设计也做可调」。

事实澄清：2000 ms 冷却是 **TOF 激光测距**（`TOF_COOLDOWN_MS`）的参数，早已可调（`tof set` / `PUT /api/tof` / 红外测距页）。
**红外避障计数（`IrPassCounter`）此前没有冷却参数**，只有「空隙合并窗口」（出厂 1 s）。

用户选定：**给红外避障计数新增冷却参数**，语义 = **冷却内不计数**：

> 上一次经过开始后 `cooldown` 内出现的新经过**不计数**，只累加「冷却抑制」次数；
> **被抑制的那次也成为新的冷却基准**（持续抖动不会在冷却一结束时补计一个）。

出厂 2000 ms，范围 0 ~ 60000 ms（0 = 关闭冷却）。

## 语义细则

| 项 | 规则 |
|---|---|
| 冷却基准 | 最近一次**被确认的新经过**（计数或被抑制）的**首次遮挡时刻** |
| 判定时机 | 状态机 `kPending → 确认` 且 `pend_from_pass_ == false`（即"新物体"，空隙合并已在之前处理） |
| 命中冷却 | `count_` 不变、`suppressed_ + 1`、发 `kSuppressed` 事件、`pass_index_ = 0`（与"开机前已遮挡"同样**不进经过统计**） |
| 冷却基准 | 无论计数还是抑制，都更新为本次首次遮挡时刻 |
| `cooldown = 0` | 恒不抑制（与旧行为完全一致） |
| 空隙（kReblock） | 不受冷却影响（它属于同一次经过） |
| 被抑制经过中的空隙 | 照常发 kReblock，不计统计 |
| `SyncInitial` | 清空冷却基准（开机 / `irsim` 自检都从"无基准"起步，保证自检确定性） |
| `Reset()`（清零） | 同时清 `suppressed`；**冷却基准保留**（不打断冷却期，否则清零即可绕过冷却） |
| 运行期改参数 | 立即生效，基准不变 |
| 与合并窗口的关系 | 无约束。冷却 < 合并窗口时冷却几乎不起作用（窗口内的再次遮挡已判为同一物体），允许 |

## 参数表（在 6 项基础上加第 7 项）

| # | 参数 | JSON 字段 | 范围 | 出厂 |
|---|---|---|---|---|
| 7 | 计数冷却时间 | `cooldown_us` | 0 ~ 60000000 | 2000000 |

`IrAllParamIssue` 新增 `kCooldownRange`（排在范围类最后、关系类之前，保持"范围先于关系、字段按结构体顺序"）。
冷却是 `IrDetectParams` 的**最后一个**字段（不破坏现有聚合初始化的顺序）。

## 固件

- **纯逻辑** `ir_pass_counter.{h,cc}`：`IrPassParams` 加 `cooldown_us`（第 3 成员，默认 2000000）；`IrDetectParams` 加 `cooldown_us`；
  `IrPassCounter`：`cooldown_us()` / `SetCooldownUs()`、`cool_base_us_`、`suppressed_`、事件 `kSuppressed`、快照 `suppressed`。
- **Settings**：`ir_cool_us`（NVS 键 `ir_cool_us`，默认 2000000）；不属于网络配置。
- **驱动** `IrSensor`：`IrStatus` 增 `cooldown_us` / 快照带 `suppressed`；`Start` / `DetectParams` / `ApplyDetectParams` 带 7 项；
  `ApplyParams(min, gap, cooldown)` 三参（两参保留 = 冷却取出厂值 **不允许**，故改为必须显式给：irsim 保存/还原三参）。
- **接口**：`GET /api/ir` 增 `cooldown_us`（当前 + defaults + range）与 `status.suppressed`；`PUT /api/ir` 七字段可选。
- **串口**：`ir` 列出冷却与「冷却抑制」；`irsim cooldown`（5 ms / 空 1.1 s / 5 ms → 计数 +1、抑制 +1）；
  `irsim double` 间隔 2.5 s > 出厂冷却 2 s，期望不变。
- **页面**：「检测参数」卡在合并窗口后加「计数冷却时间（毫秒）」；状态卡加「冷却抑制」行；`ir.js` 校验/回填/恢复默认/chip 按 7 项；`demo.js` mock 同步。

## 验证（强制规则 10）

- 纯逻辑（主机，先红后绿）：`test_ir_pass_counter` +5（冷却内抑制 / 基准续期 / 到期恢复计数 / 0 = 关闭 / 清零保留基准）、`test_ir_all_params` +3。
- HTTP：`api_verify.py` 红外段 —— `cooldown_us` 纳入字段集；负例 60000001、非整数；只传冷却 → 其它 6 项沿用；还原 7 项复核。
- 前端：`web_smoke.py` 红外页 —— 回填含冷却、UI 改冷却保存读回、还原 7 项；`mobile_layout_check.py`；`demo.js` mock 同步。
- 设备命令：`irsim` 八波形逐条跑（含新增 `cooldown`）。
- 持久化：PUT 冷却 → 冷启动 → 读回仍在 → 还原。

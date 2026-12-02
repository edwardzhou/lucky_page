# 设计：TOF 两条判定/显示语义（用户 2026-12-02 晚确认）

> 用户原话：
> 问题 1：不管是否触发，都显示探测到的距离，如果没有物体探测到就为零。
> 问题 2：间隔没有超过 1 秒的探测，一秒钟内持续有探测到物体，视为同一个，只计一次；
> 如果超过一秒没有探测到物体后，首次探测到物体算为新的有效。
> 前置：`specs/2026-12-02-tof-stall-and-page-fix.md`（评审同名）。

## 1. 显示：距离永远显示，无目标 = 0

| 层 | 改动 |
|---|---|
| 驱动 | 对外报出的 `last_mm`：**有效帧 = 实测距离；无效帧（无目标 / 超量程 / 状态≠0）= 0**。原始值只留在 `tof stream` 诊断日志里（芯片会回 0 / 8190 / 8191，报给页面会误导） |
| 接口 | `GET /api/tof` 的 `status.last_mm` 遵守上一条；`last_valid` 保留（页面据此切灰色样式） |
| 页面 | 大数字：有效 `NNN mm`，无效 **`0 mm`**（灰色，副标「未探测到物体」）；曲线对无效帧画 **0**（不再是断线+空心圈），"无目标 ○" 图例移除；`demo.js` mock 同步 |

"不管是否触发"：距离显示本来就不依赖窗口，窗口只决定变绿与 ★ 触发，保持不变。

## 2. 判定：空隙合并窗口 `gap_merge_ms`（出厂 1000）

把红外计数 `IrPassCounter` 的「空隙合并」语义搬到 `TofFallFilter`：

> **一次下落在「距最后一个窗内帧 ≥ gap_merge_ms」时结束。** 期间出现的无效帧、窗外帧都只是"这一帧没看到"，不立即结束。
> 结束后第一个被确认的窗内帧 = 新的一次下落。

- 替换原 `kTofSilenceUs = 60 ms`（3 帧静默即结束）；原「流式模式下有效窗外帧立即结束」**删除**（与用户规则矛盾）。
- **确认链语义不变**：连续 `confirm_frames` 个窗内帧才确认；链中出现无效/窗外帧仍断链记毛刺（这是**噪声门限**，与"合并已确认物体"是两件事；链断之前没有计数，所以不会重复计）。
- **tick 晚到也要对**：InFall 中来了窗内帧但距上一帧已 ≥ gap → 先按 `上一帧 + gap` 结束上一次，再把这一帧当新物体（与 IR 的 Clearing 处理同款）。
- 待确认链（kConfirming）的到期也改为「**末个窗内帧** + gap」（到期仍未凑够 → 毛刺；每个新窗内帧顺延）。
- 参数：`TofFallParams::gap_merge_ms`，范围 **100 ~ 10000 ms**，出厂 `TOF_GAP_MERGE_MS = 1000`；`TofParamsCheck` 新增 `kGapRange`。
  落 NVS（`tof_gap_ms`）、`PUT /api/tof` 可改、页面「合并窗口（毫秒）」输入框、串口 `tof set <内> <外> <帧> <冷却> [触发] [窗口ms]`（第 6 个可选参数，向后兼容）。
  与 IR 一致地做成可配：用户现场可能要调，硬编码就得重烧固件。

## 3. 影响面

| 文件 | 改动 |
|---|---|
| `tof_fall_filter.{h,cc}` | 参数 + 结束条件 + 晚到 tick + 校验 |
| `boards/common/board_common.h` | `TOF_GAP_MERGE_MS` + static_assert |
| `settings.{h,cc}` | `tof_gap_ms` 字段表 + 默认值断言 |
| `tof/tof_sensor.{h,cc}` | `kDefaults` 第 6 个字段 + static_assert；`last_mm_` 无效报 0（含开机基线） |
| `web_server.cc` | GET/PUT 带 `gap_merge_ms` + `range.gap_merge_ms_min/max` |
| `tof.html` / `tof.js` / `demo.js` | 显示 0、曲线画 0、新输入框 |
| `console_cmd.cc` | `tof` 打印、`tof set` 第 6 参数 |
| `application.cc` | 从 Settings 读 `gap_merge_ms` |
| 测试 | 过滤器：现有用例通过 helper 默认 gap=60 ms 保持时序；改 1 条（窗外帧不再立即结束）；新增 4 条（窗内合并 / 过窗新物体 / 晚到 tick / 参数范围）；settings 哨兵 +1 |

## 4. 验证

片上单测（预期 400 → 404）；两板型编译；真机：页面无目标显示 `0 mm`、遮挡后显示距离；`tofsim drop/double/hold/glitch` 全过（hold 波形的"持续帧"现在在 1 s 内本就是同一物体）；
`api_verify`；真机把物体停在窗口边缘不再每段有效帧计一次（评审遗留项）。

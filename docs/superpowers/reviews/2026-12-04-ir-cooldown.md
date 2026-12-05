# 评审：红外避障计数新增「冷却时间」可配置（2026-12-04）

设计：`specs/2026-12-04-ir-cooldown.md` · 计划：`plans/2026-12-04-ir-cooldown.md`

## 现象

用户问：「红外避障的冷却间隔时间是 2000 ms 吗，这个设计也做可调」。

## 根因（事实澄清）

- **2000 ms 冷却是 TOF 激光测距的参数**（`TOF_COOLDOWN_MS`），且早已可调（`tof set` / `PUT /api/ir` 之外的 `PUT /api/tof` / 红外测距页，0~10000 ms）。
- **红外避障计数（`IrPassCounter`）此前没有冷却参数**，只有「空隙合并窗口」（出厂 1 s）。用户的真实诉求是给红外也加一个可调冷却。
- 与用户确认语义：**冷却内不计数**，且被抑制的那次成为新的冷却基准。出厂 2000 ms，范围 0 ~ 60000 ms（0 = 关闭）。

## 修法

| 层 | 改动 |
|---|---|
| 纯逻辑 | `IrPassParams` / `IrDetectParams` 加 `cooldown_us`（第 7 项，放最后不破坏聚合初始化）；`IrPassCounter`：`SetCooldownUs()`、`cool_base_us_`、`suppressed_`、事件 `kSuppressed`；`IrAllParamIssue::kCooldownRange` + 文案 |
| 判定时机 | `ConfirmPending` 且 `pend_from_pass_ == false`（新物体）；基准 = 上一个被确认的新经过的**首次遮挡时刻**（计数或抑制都续期） |
| Settings | `ir_cool_us`（NVS 键同名，默认 2000000）；`settings.cc` 的 static_assert 同时锁 `IR_COOLDOWN_US` |
| 驱动 | `IrSensor::ApplyParams(min, gap, cooldown)` **三参无默认值**；`Start/DetectParams/ApplyDetectParams/Status` 带 7 项；`static_assert` 锁出厂值 |
| 接口 | `GET /api/ir`：`cooldown_us`（当前/defaults/range）+ `status.suppressed`；`PUT /api/ir` 七字段可选（字段表 + `kIrFieldCount`，不再手写 6） |
| 串口 | `ir` 列出冷却 + 冷却抑制；`irsim cooldown` 新波形；`irsim` 自检按出厂冷却跑、还原三参 |
| 页面 | `ir.html`「计数冷却时间（毫秒）」输入 + 状态卡「冷却抑制（不计数）」行；`ir.js` 校验/回填/恢复默认/chip 按 7 项，冷却 < 合并窗口时提示"几乎不起作用"；`demo.js` mock 同步 |

## 验证证据（强制规则 10）

| 层 | 用例 | 结果 |
|---|---|---|
| 纯逻辑（主机，先红后绿） | `test_ir_pass_counter` +7（出厂 2 s / 冷却内抑制且续期 / 到期恢复计数 / 0 = 关闭 / 被抑制经过内的空隙不算新经过 / 清零保留基准 / 运行期改冷却）、`test_ir_all_params` +2（范围与边界 / 顺序与文案） | **45 / 0**（`test_apps/host_test.ps1`：pass_counter 26 + all_params 7 + chatter_filter 6 + level_stats 6） |
| 前端页面（离线） | `scripts/mobile_layout_check.py` 新增「ir 计数冷却（离线 demo）」9 条：回填 2000 / 冷却抑制行 / chip / 越界拦截文案同口径 / 保存回填 2500 / chip 已自定义 / 接口读回 2500000 / 恢复出厂 2000 / 无脚本异常 | **133 / 0**（3 次：133/0、132/1、133/0，见踩坑） |
| 构建 | s3-eth + lucky 两板 | ✓（s3-eth app 余量 18%） |
| HTTP 接口 | `scripts/api_verify.py 192.168.0.127` 红外段：新增 6 条（出厂 2000 / 越界 60000001 / 负数 / 非整数 / 只传冷却读回 / 其余 6 项沿用）+ 负例后未变 + 还原 7 项复核 | **155 / 0** |
| 前端页面（真机浏览器） | `scripts/web_smoke.py 192.168.0.127`（Edge）红外页 10 条：7 框回填 / 模式行 / 冷却抑制行 / 关系拦截 / 拦截后未变 / 60001 冷却越界拦截文案 / UI 保存读回 / UI 保存冷却读回 / chip / 还原 7 项 | **72 / 0** |
| 设备命令 | 串口 `irsim fast\|glitch\|gaps\|chatter\|slow\|double\|hold\|cooldown`（`serial_cmd.py --port COM10`） | **8 / 8 ✓** |
| 持久化 | `PUT {"cooldown_us":2500000}` → 串口硬复位冷启动 → 串口 `ir` 显示「计数冷却 2500 ms（出厂 2000 ms）」、`GET` 读回 2500000 → 还原 2000000 复核，其它 6 项未动 | ✓ |

真机：S3-ETH 板，COM10 / 192.168.0.127；整包烧录 `scripts\build s3-eth flash -p COM10`（页面改了，含 SPIFFS）。

## 踩坑

- **`irsim cooldown` 夹具波形写错（真机 7/8 → 修夹具 → 8/8）**：第一版两次遮挡只隔 **0.5 s**，小于合并窗口 1 s，状态机按规则判成"同一物体的空隙"（实际 `空隙 +1`），根本走不到冷却判定。冷却只在「合并窗口 < 间隔 < 冷却」这段起作用 → 波形改为隔 **1.1 s**。**夹具的间隔必须先对照两个时间参数算一遍**（量纲先于实现），否则"期望抑制"测的是别的规则。
- **行为变化的现场含义**：出厂冷却 2 s > 合并窗口 1 s，所以**间隔 1~2 s 的两个物体从"计 2"变成"计 1"**；间隔 < 1 s 的本来就被合并窗口并成一个。要全计 → 冷却设 0；要更宽松 → 冷却调到不大于合并窗口（此时冷却等于不起作用，页面会提示）。
- **新需求让 3 条旧单测的期望过时**（`GapBoundaryIsDecidedByEdgeNotByTickTiming` / `InvalidParamsFallBackToSafeValues` / `SetParamsAppliesImmediately`）：它们的序列里两个"物体"分别隔 1.0 s / 3 µs / 400 ms，出厂冷却 2 s 下第二个**按新需求就该被抑制**。没有删断言，而是把这三条**显式关冷却**（`{min, gap, 0}`）隔离各自验证的性质，并给第一条补了第 ③ 段"出厂冷却下同一序列 → 结束照发、新经过被抑制"。
- **行为变化要向用户明示**：出厂冷却 2000 ms 意味着**间隔 < 2 s 的两个物体从此只计 1 个**。要想全计，把冷却设 0。
- 新用例的期望值我连错 5 次（事件下标忘了 `kPassEnd`、经过时长算成 15 ms、抑制次数多数一次、第四次经过没按续期后的基准算），全是用例错、实现行为正确 —— 与上一次评审同一条教训：**先把序列按规则手推一遍再写 EXPECT**。
- **夹具时间线自相矛盾**：`Pass(c, 1000 ms)` 写在上一次"结束 tick"（1005 ms）之前，被时间单调保护钳位成 0 µs → 判毛刺。夹具的每一次经过必须落在上一次结束之后。
- `edit` 工具三次锚点没匹配（`.h` 内容误写到 `.cc`、缩进不同、行尾无换行），其中一次还把两行粘连 —— 改完脚本一律 `ast.parse` / `node --check` / grep 计数复核（铁律 1）。
- `/tof.html 无横向溢出` **偶发**（393 > 390，3 次 1 失败）：该页与 `tof.js` 本次零改动，且该检查跑在新增段落之前，属既有抖动，未改旧断言，留待单独排查。

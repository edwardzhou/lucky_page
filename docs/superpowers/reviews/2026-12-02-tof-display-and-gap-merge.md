# 评审：TOF 显示 0 + 空隙合并窗口（用户两条规则）

日期：2026-12-02 · 设计：`specs/2026-12-02-tof-display-and-gap-merge.md` · 计划：`plans/2026-12-02-tof-display-and-gap-merge.md`
前置：`reviews/2026-12-02-tof-stall-and-page-fix.md`（其"遗留"第 3 条即本评审的问题 2）

## 一、现象（需求，用户原话）

1. 不管是否触发，都显示探测到的距离，如果没有物体探测到就为零。
2. 间隔没有超过 1 秒的探测，一秒钟内持续有探测到物体，视为同一个，只计一次；如果超过一秒没有探测到物体后，首次探测到物体算为新的有效。

## 二、根因 / 修法

### R1 页面对"无目标"的显示不符合用户预期
旧：无效帧显示「无目标」、曲线断线画空心圈；固件把芯片原始的 0 / 8190 / 8191 原样报给页面。
修：**固件对外 `last_mm` 无效 = 0**（`ReadFrame` 与开机基线两处；原始值只留 `tof stream` 诊断日志）；
页面大数字显示 `0 mm`（灰色、副标「未探测到物体」），曲线画 0，移除「无目标 ○」图例；`demo.js` mock 同步。

### R2 一次下落的"结束"条件是 60 ms 静默 + 窗外帧立即结束
旧 `TofFallFilter`：3 帧（60 ms）没有窗内帧就结束；流式模式下有效窗外帧**立即**结束。
后果：停在窗口边缘的物体读数在 `无目标 ↔ 有效` 之间抖，每段有效帧都被判成一次独立"落体"（真机 10 s 计数 2→39）。
修：新增参数 **`gap_merge_ms`（出厂 1000，范围 100~10000）**：
- 一次下落在「距最后一个窗内帧 ≥ gap」时结束；期间的无效帧、窗外帧只是"这一帧没看到"，不立即结束；
- tick 晚到：InFall 中窗内帧距上一帧已 ≥ gap → 先按「上一帧 + gap」结束上一次，再当新物体（与 IR 的 Clearing 同款）；
- 待确认链到期改为「末个窗内帧 + gap」；**确认链语义不变**（无效/窗外帧仍断链记毛刺 —— 这是噪声门限，链断前没有计数）；
- 删除 `kTofSilenceUs` 与「有效窗外帧立即结束」。
参数全链路：`TofFallParams` → `TOF_GAP_MERGE_MS` 板级默认 + static_assert → `Settings::tof_gap_ms` 字段表 →
`TofSensor::kDefaults` 第 6 字段 + static_assert → `GET/PUT /api/tof`（含 `range`）→ 页面输入框 → 串口 `tof set … [合并窗口ms]`。

### R3 `tofsim double` 波形在新规则下是"同一个物体"
两次下落只隔 150 ms < gap → 只会计 1 次。修：改为隔「合并窗口 + 100 ms」；抑制期望按 `冷却 > 间隔` 现算。

## 三、验证证据（2026-12-03 真机，S3-ETH + VL53L0X，窗口 200~500 / 1 帧 / 冷却 2000 / gap 1000 / 触发开）

| 层级 | 结果 |
|---|---|
| 片上单测 `run_tests_win.py COM10` | **405 PASSED / 0 FAILED**（= 400 + 新增 5 条 #17~#21；逐条清点无重复；首跑 3540/60/36 次重启见 P1） |
| s3-eth 编译 + 整包烧录 | `Project build complete`；5 段 `Hash of data verified`（含 SPIFFS 页面） |
| s3（默认板型）编译 | `Project build complete` |
| 前端 | `node --check` tof.js / demo.js 通过；`net_setup_prompt_test.mjs` 18 组 PASS |
| HTTP 验收 `api_verify.py` | **133 通过 / 0 失败**（新增：`gap_merge_ms` 在范围内且出厂 1000；无目标 `last_mm=0`；`gap_merge_ms=99 → 400`；负例不改参数） |
| 真机 `GET /api/tof` | `gap_merge_ms:1000`、`defaults.gap_merge_ms:1000`、`range.gap_merge_ms 100~10000`；无目标时 `last_mm:0`，有目标时为实测值（现场读到 108 mm） |
| 真机 `tof` | `参数: 窗口 200~500 mm  连续 1 帧  冷却 2000 ms  合并窗口 1000 ms  触发=开`；`最近一帧: 0 mm  无效`；帧数 +404/8 s |
| 真机 `tofsim` ×4 | **drop ✓ / glitch ✓ / double ✓（计数 +2 抑制 +1 —— 两次下落隔 gap+100 才是两个）/ hold ✓** |
| 页面 | 已随整包烧录；无目标显示 `0 mm`、曲线画 0。**肉眼确认待用户复核** |

## 四、踩坑

### P1 单测首跑 3540/60、36 次重启：helper 给了非法 gap（铁律 26 再现）
为了保住旧用例的时序，我把 helper 默认 `gap_merge_ms` 设成 60 ms —— **低于下限 100**。
`TofFallFilter` 构造函数按"非法回落出厂"纪律把**整组**参数换成默认（gap 1000 / confirm 2 / 触发关）：
- 旧用例的 deadline 全部变成 `末帧 + 1000`（报 `Expected 1100000 Was 160000`，X 是实际值）；
- `InitialBelowIsNotCounted` 因此没有任何事件，`r.At(0)` 越界 → `Guru Meditation LoadProhibited` → 重启 → 运行器累加 12 轮。
**修法**：helper 默认改用合法下限 100 ms；写死的 tick 时刻全部改成 `末帧 + kGapUs` 表达（用脚本逐处替换、每处断言恰好命中 1 次）。
**教训**：给"回落出厂"的对象写测试夹具，参数必须先过校验 —— 否则错的不是时序，是整组参数。

### P2 `tofsim double` 在新规则下变成同一个物体
两次下落只隔 150 ms < gap → 只计 1。改为隔 `gap + 100 ms`；"抑制"期望按 `冷却 > n 帧 + gap + 100` 现算，不再写死。

### P3 `edit` 在单行长 HTML / CRLF 文件上锚点不匹配
`tof.html` 是单行长 HTML、`tof.js`/`demo.js` 含 CRLF，多次 `old_string` 不命中（铁律 1）。改为用脚本先打印精确原文，
再以**行内短锚点**替换；替换后 `node --check` + grep 复核。

## 五、遗留

- 确认链（confirm ≥ 2）仍按"连续帧"判，窗内/无效交替抖动的物体在 confirm ≥ 2 下可能凑不齐帧数而漏计；
  现场 confirm=1 不受影响。若用户希望 confirm 也按 gap 合并，另起设计。

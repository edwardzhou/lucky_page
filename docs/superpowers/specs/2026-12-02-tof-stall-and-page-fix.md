# 设计：红外测距「看不到反应」的两处修复（页面字段 + 静默停滞自愈）

> 2026-12-02。用户现象：**在「红外测距」页面拿着物体测试距离，完全没有任何反应**。
> 相关实现：`specs/2026-12-02-vl53l0x-tof.md`、`specs/2026-12-02-tof-page.md`、评审 `2026-12-02-vl53l0x-tof` / `2026-12-02-tof-page`。

## 1. 现象拆解（真机取证）

| 证据 | 结论 |
|---|---|
| 串口 `tof`：`帧总数=7236 中断=7238`，且 20 分钟后仍为 7236 | 传感器**早已停止出帧**（不是页面刷新问题） |
| 该状态下 `tofsim drop` 注入 4 帧，`帧总数` 不变、`计数 +0` | TOF 任务没有消费注入帧（任务侧停滞） |
| 复位后：`帧总数` 每 20 s 约 +450（≈22 帧/s），`最近一帧` 正常变化 | 硬件/接线是好的；问题在**运行期静默停滞** |
| 复位后运行中：一次 `I2C transaction timeout` → 连续 5 次失败 → 既有降级 → 3 s 后 `XSHUT` 自愈成功 | 既有 I2C 失败自愈**有效**，但它只覆盖"I2C 报错" |
| `GET /api/tof` 响应**没有 `status.last_valid`**；`tof.js` 用 `!!s.last_valid` 显示距离 | **页面永远显示「无目标」**：大数字不更新、曲线不画距离、窗口内不变绿；只有 `demo.js` mock 有这个字段，所以离线校验/演示截图是绿的 |
| `GET /api/tof` 也没有 `rev_major/rev_minor` | 页面脚注 `rev 0.0`（次要显示错误） |
| `TofSensor::kDefaults` 初始化漏了 `near_mm` | 出厂默认窗口变成 0~500 mm（应为 200~500） |

## 2. 根因与修法

### R1 `/api/tof` 缺 `last_valid`（用户看到的"没反应"）
`TofStatus::last_valid` 存在、页面也在用，但 HTTP 序列化漏了。补 `last_valid`、`rev_major`、`rev_minor`。

### R2 传感器静默停滞没有看门狗
VL53L0X 连续测距应每 ~20 ms 出一帧。若它被电源跌落/总线毛刺打进"不再测距"状态：
GPIO1 不再拉低、I2C 仍能应答（**不会**触发"I2C 连续失败 5 次"的既有降级）→ 帧永久停住。
修法：**独立监督任务**（不放在 TOF 任务里 —— 任务本身也可能卡住）：

- 每 500 ms 检查：就绪 && 非注入 && 距最近一帧 > **1.5 s**（约 30 帧）→ 判停滞；
- 就绪后 **2 s 守卫**内不判（避免启动竞争）；
- 停滞 → 计数 + 打印 E（含 INT 电平、帧数）→ `ready=false, degraded=true` → 复用既有 `RecoverEntry`（3 s 后 `Teardown + Start`，Start 先 `XSHUT` 硬复位）；
- 判据下沉为纯函数 `TofFrameStalled()`，上片上单测（边界：无帧 / 守卫内 / 刚好等于 / 超过 / 时间回退）。

### R3 恢复会清零计数
`Start()` 每次都 `filter_ = TofFallFilter(p)` → 自愈后计数/统计归零（评审里"计数保留"的日志与实现不符）。
修法：`filter_inited_` 标志 —— 只有首次 Start 构造过滤器；之后只在原过滤器上 `SetParams()`，`SyncInitial()` 只重置"当前状态"不动计数。

### R4 `kDefaults.near_mm = 0`
`TofFallParams` 的字段顺序是 `threshold, confirm, cooldown, trigger, near`，`kDefaults` 只给了前 4 个 → `near_mm` 落到默认 0。
补第 5 个 `TOF_NEAR_MM`，并加编译期断言锁死 kDefaults 与板级宏一致。

### R5 诊断可见性
`GET /api/tof` / 串口 `tof` 增加 `last_frame_age_ms`、`stalls`；页面状态卡显示"停滞自愈次数"，>`1.5 s` 无新帧时状态 chip 标「停滞」。
串口加 `tof simstall` 自检：主动停止测距，验证"1.5 s 判停滞 → 3 s 自愈"整条链路。
顺带修正串口 `tof` 的"← 在阈值区内"只比较了远边界（还要 ≥ 内边界）。

## 3. 兼容与边界

- 不改变 TOF 判定语义（窗口/确认帧/冷却/触发）与参数接口；
- 停滞重试不逐帧打日志：每次停滞一条 E + 一条恢复 I；
- 传感器未接/启动失败时 `ready=false`，监督任务不动作（不会反复硬复位）；
- `tofsim` 注入期间（`injecting_`）不判停滞。

## 4. 验证

| 层级 | 内容 |
|---|---|
| 单测 | `test_tof_stall_watch.cc` 6 条边界；基线 392 → 398 |
| 编译 | `scripts\build s3-eth build`（真机板）与 `s3 build` |
| 真机 | 烧录后：`tof` 帧数持续增长；`GET /api/tof` 含 `last_valid:true` 且 `last_mm` 随遮挡变化；`tof simstall` → 日志「停滞」→ 3 s 后「自愈成功」；页面大数字/曲线随物体变化 |
| 回归 | `api_verify.py`（只读；/api/tof 相关项） |

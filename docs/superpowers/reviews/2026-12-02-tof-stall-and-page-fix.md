# 评审：红外测距「拿着物体没有任何反应」—— 页面字段 + 静默停滞自愈

日期：2026-12-02 · 设计：`specs/2026-12-02-tof-stall-and-page-fix.md` · 计划：`plans/2026-12-02-tof-stall-and-page-fix.md`
前置：`reviews/2026-12-02-vl53l0x-tof.md`、`reviews/2026-12-02-tof-page.md`

## 一、现象（用户原文）

「红外探测距离没有起作用，在红外测试页面上，我拿着物件测试距离，没有看到任何反应。」
真机：S3-ETH（Waveshare W5500 板）+ VL53L0X（SDA=G21 / SCL=G15 / INT=G38 / XSHUT=G2），窗口 200~500 mm、确认 1 帧、触发开。

## 二、根因（真机取证，逐条可复现）

### R1 页面永远显示「无目标」（直接原因）

`tof.js` 用 `status.last_valid` 决定是否显示距离，但 `GET /api/tof` **没有序列化这个字段**：

```
串口 httptest GET /api/tof → 200
body: {"ok":true,...,"status":{"state":"畅通",...,"last_mm":8190,"last_status":4,
       "last_below":false,...}}          ← 没有 last_valid
```

`!!undefined === false` → 大数字永远「无目标」、曲线永不画距离点、窗口内永不变绿。
`demo.js` 的 mock **包含** `last_valid`，所以离线手机校验与演示截图是绿的 —— 真机上才暴露。
（`rev_major/rev_minor` 同样漏了，页面脚注显示 `rev 0.0`。）

### R2 传感器静默停滞，没有看门狗

现象取证（复位前）：

- `tof`：`帧总数=7236 中断=7238`，**20 分钟后仍完全相同**；
- 该状态注入 `tofsim drop`：`帧总数` 不变、`计数 +0` → 任务侧确实停了；
- `I2C 失败累计=26`（不再增长）→ 不是 I2C 连续失败（既有降级未触发）。

复位后：

- 帧数每 20 s 增长 ~450（**≈22 帧/s**），距离随遮挡变化 → 硬件/接线正常；
- 运行中自发一次 `I2C transaction timeout` → 连续 5 次失败 → 既有降级 → 3 s 后 `XSHUT` 自愈
  **成功**（`帧 4152 → 4223`，日志「TOF 自愈成功」）。

结论：既有自愈只覆盖「I2C 报错」；传感器被电源跌落/总线毛刺打进「不再测距」但 I2C 仍应答时，
GPIO1 不再拉低 → 没有中断、没有 I2C 错误、没有自愈 → 页面/计数永久停住。
**修法：独立监督任务 `tof_watch`**（不放在 TOF 任务里，任务本身卡住也能兜底）：500 ms 检查，
就绪守卫 2 s 后 >1.5 s 无新帧 → 判停滞 → 3 s 后 `Teardown + Start`（XSHUT 硬复位）。
判据下沉为纯函数 `TofFrameStalled()`。

### R3 `confirm_frames=1` 实际需要 2 帧（现场推荐值失效）

`TofFallFilter` 的 `kIdle` 分支只把 `confirm_seen_` 置 1，**不检查是否已够帧数**；确认只在
`kConfirming` 分支做。于是 `confirm=1` 等价于 2 帧 —— 真实落体穿过窗口常只有 1 帧，
于是「怎么丢都不计数」。真机 `tofsim drop`（4 个 below 帧）首跑 `计数 +0 / 毛刺 +1` 也暴露了这条路径。
修法：`kIdle` 里 `confirm_seen_ >= confirm_frames` 就立即 `ConfirmFall()`；补单测
`ConfirmFramesOneCountsOnFirstFrame`。

### R4 `kDefaults.near_mm` 落到 0

`TofFallParams` 字段顺序是 `threshold/confirm/cooldown/trigger/near`，`TofSensor::kDefaults`
只给了前 4 个 → `near_mm` 用结构体默认 0。真机 `GET /api/tof` 曾返回 `defaults.near_mm:0`
（应为 200），点「恢复默认」会把窗口变成 0~500 mm。修法：补第 5 个 `TOF_NEAR_MM` + 编译期断言。

### R5 自愈会把计数清零

`Start()` 每次都 `filter_ = TofFallFilter(p)` → 自愈重启后 `count` 归零（日志「计数保留」与实现不符）。
修法：`filter_inited_` 只在首次构造；其后 `SetParams()`，`SyncInitial()` 只重置当前状态。

### R6 中断路径事实上是死的：`TaskLoop` 把每个唤醒它的沿都吞了

`tofsim` 在真机上从来没通过（上一份评审的真机段是空的，只验过"未就绪时不崩"）。用 `tof stream on`
做零烧录实验：注入窗口 200 ms 内**一条流式日志都没有**，而前后真实帧都正常出事件。根因在 `TaskLoop` 末尾：

```cpp
xQueueReceive(queue_, &e, ticks);   // 结果不重要：回到①处理
```

注释是错的：**阻塞接收成功时元素已经被取走**，回到①的非阻塞清空里什么都没有 → 这个沿被丢弃。
真实帧之所以还在出，全靠循环顶部「INT 常低 >50 ms 就主动读一帧」的自愈在 **50 ms 粒度上轮询**
（实测只有 ~22 fps，传感器 20 ms 预算本可 ~45 fps）；`tofsim` 的注入沿不会拉低 INT → 永远没人救。
修法：阻塞接收拿到的那条**必须就地处理**（处理完仍回循环顶部，先清空队列再算到期 —— 铁律 38 不变）。

### R7 修通 R6 后 INT 线毛刺自持循环 → 读闸门

R6 修通后真机帧率 **233 fps**（物理上限 50）：GPIO1 一次拉低弹跳出多个沿，每个都去读 I2C → 读到未就绪数据
→ `I2C 失败累计 38` → 连续失败 5 次降级 → 自愈，来回打转。再合并"读完成前"的沿 → 仍 **69 fps**
（= 每周期 ≈14 ms ≈ 一次 ST API 读帧的 I2C 总时长）：**每次 I2C 事务都在 INT 线上耦合出一个毛刺沿 →
立刻再读 → 再耦合**。15 ms 的闸门挡不住（毛刺刚好落在闸门外沿，仍 70 fps）。
最终判据（物理上可靠）：两次真实「测量就绪」间隔 ≥ 时序预算 → **距上次读开始不足 预算−2 ms = 18 ms 的
ISR 沿一律忽略**。结果：**43.4 fps、I2C 失败 0**。

## 三、改动清单

| 层 | 文件 | 内容 |
|---|---|---|
| 纯逻辑 | `main/tof_stall_watch.{h,cc}`（新） | `TofFrameStalled()`：无帧/守卫内/刚好等于/超过/时间回退；常量 1.5 s / 2 s |
| 单测 | `test_apps/main/test_tof_stall_watch.cc`（新，6 条）、`test_tof_fall_filter.cc`（+1 条 confirm=1） | 边界由测试锁定；`test_apps/main/CMakeLists.txt` 收录新 .cc |
| 驱动 | `tof/tof_sensor.{h,cc}` | `tof_watch` 任务；`stalls` / `last_frame_age_ms`；`kDefaults` 补 near + static_assert；`filter_inited_`；`StopRangingForTest()`；`RequestRecoverTask()` 统一自愈入口；**`TaskLoop` 处理阻塞接收到的沿（R6）+ 读闸门 `kTofMinReadGapUs`（R7）** |
| Web | `web/web_server.cc` | `GET /api/tof` 补 `last_valid` / `rev_major` / `rev_minor` / `last_frame_age_ms` / `stalls` |
| 前端 | `tof.js` + `tof.html` | 状态卡「停滞自愈」行；>1.5 s 无新帧 → 状态 chip「停滞」、大数字「停滞 + 正在自愈」；修复后真实 rev 显示 |
| 串口 | `console_cmd.cc` | `tof` 打印「最近帧年龄 / 停滞自愈」；「← 在触发窗口内」同时判 near；新增 `tof simstall` 自检；**`tofsim` 夹具按当前窗口取距离、期望按 confirm 现算、基线快照移到 `BeginInjection` 之后（P4）** |
| 测试工具 | `test_apps/run_tests_win.py` | `latest_tool_dir` 的 `re.match` → `re.search`（见下 P1） |
| 验收脚本 | `scripts/api_verify.py` | 修复 HEAD 上的语法错误（两行粘连）+ 三条过时断言 + 会改设备配置的"负例"（P5） |
| 文档 | `AGENTS.md` §1.5/§二/§五 | 记录本评审的硬事实；片上单测基线 392 → 400 |

## 四、踩坑

### P1 单测构建选错工具链（`re.match` 锚在开头）
`run_tests_win.py` 用 `re.match(r"\d+(\.\d+)*", name)` 给工具目录排序；Windows 目录名是
`esp-15.2.0_20251204`（以 `esp-` 开头）→ 全部失配 → 所有 key 相同 → `max()` 取到 `os.listdir`
的第一个（`esp-14.2.0_20260121`），CMake 报 `Tool doesn't match supported version`。
改为 `re.search`，取名字里第一段版本号；删掉 `test_apps/build` + `test_apps/sdkconfig` 重跑。
**教训**：工具目录名带前缀时，版本解析不能用 `match`。

### P2 页面字段遗漏只有真机能抓
`demo.js` mock 比真实 API 多字段 → 离线校验全绿（与评审 47 的「前端通用模块只在 mock 下工作」同类）。
→ 新增页面字段时，**真实 API 的字段清单要能与页面 `s.*` 引用逐一对上**；本次把 `last_valid` 补上后
在真机 `GET /api/tof` 回读确认。

### P3 单测首跑 399/1：`JustPastThresholdIsStall` 期望写错（铁律 26 再现）
我把 `last` 放在 `ready + 100 ms`，然后 `now = last + 1500 ms + 1` —— 此时 `now - ready` 只有 1600 ms，
**还在 2 s 守卫期里**，实现按设计先被守卫拦下 → `Expected TRUE Was FALSE`。是测试的错不是实现的错：
判据是「守卫期 **之后**、无帧 > 1.5 s」，用例的 `last` 必须落在守卫之后。修用例（`last = ready + guard + 100 ms`），
实现不动；并在两条边界用例里各加一条「等于门限不算」的断言让对照更清楚。

### P4 `tofsim` 夹具三处错（都伪装成"判定逻辑错"）
1. **基线快照取早了**：`pre` 在 2.3 s 冷却等待**之前**取，视场里有真实物体时这段时间的真实落体全算进「实际」
   （期望 +1 报 +14）。→ 基线移到 `BeginInjection()` 之后（它才暂停真实中断并把过滤器归到「畅通」）。
2. **波形距离写死**：150~200 mm 是旧窗口 `[0,250]` 的值；换成现场窗口 200~500 后 `hold` 一个都落不进窗（+0 是**对的**），
   `drop` 的 200/190/180/170 只有第一帧在窗内，通过是碰巧。→ 按**当前窗口**取：中点附近递减、步长 ≤ 窗宽/8。
3. **`glitch` 期望只对 confirm ≥ 2 成立**：confirm=1 时单帧 below 按设计就该计数。→ 期望按 confirm 现算。
**教训**：自检夹具的期望值不能脱离"当前参数"写死 —— 与铁律 26 同源。

### P5 `api_verify.py` 在 HEAD 上跑不起来 + 三条过时断言 + 一条会改设备的"负例"
- 提交 8523804 把 `print(...)` 与下一行 `code, data, _ = call(...)` 粘成一行 → `SyntaxError`，自那之后验收脚本一直不可用
  （上一份评审的 116/0 是在那之前跑的）。→ 拆回两行。
- 「阈值出厂 ≤255」「触发现场值为关」写于硬件阈值时代 / 把用户现场配置当出厂值 → 改按 `range` 与 `defaults` 判。
- **`PUT threshold_mm=300 → 400` 在软件窗口下是合法值，真的把设备阈值改成了 300 并落了 NVS**（本机踩到，已手工还原 500）
  → 负例改用 3000（> 上限 2000）+ `near_mm == threshold_mm`。「负例未改动参数」比对扩到 near/trigger。
**教训**：负例必须用**真正越界**的值；"被拒绝"的断言一旦在固件演进后变成合法值，就会悄悄改设备配置。

### P6 片上单测 400 ≠ 文档基线 392：是文档漂移，不是测试异常
逐条清点：400 条、无重复、无遗漏；`test_tof_fall_filter.cc` 实际 16 条（AGENTS 写「TOF 15」），改动前真实基线是 393。
AGENTS §五 已改为 400 并写明拆分。

### P7 `edit` 锚点不匹配（铁律 1）
一次大块替换因 old_string 里手误（`x->expect_count`）报"未找到"，若当时不核对就会以为改了。拆成三段小改动并 `grep`
确认无残留 `w->expect_`（剩余 3 处属 `irsim` 自己的表）。

## 五、验证证据（2026-12-02 真机，S3-ETH + VL53L0X，窗口 200~500 / 1 帧 / 冷却 2000 ms / 触发开）

| 层级 | 结果 |
|---|---|
| s3-eth 编译 | `Project build complete`，app 0x270de0，分区余 19% |
| s3（默认板型）编译 | `Project build complete`（本 worktree 首次构建 1179 步） |
| 片上单测 `run_tests_win.py COM10` | **400 PASSED / 0 FAILED**（首跑 399/1 见 P3；逐条清点无重复） |
| 前端纯逻辑 | `net_setup_prompt_test.mjs` 18 组、`wifi_connect_test.mjs` 9 组 全 PASS；`node --check` tof.js/demo.js 通过 |
| HTTP 验收 `api_verify.py` | **130 通过 / 0 失败**（修复脚本后；含 `last_valid` 字段断言、负例不改参数） |
| `GET /api/tof` 字段 | `last_valid:true`、`rev_major 1 rev_minor 1`、`defaults.near_mm:200`、`last_frame_age_ms:48`、`stalls:1` |
| 帧率 | **43.4 fps**（旧固件 22；R6/R7 修通中断路径后，物理上限 50）；`I2C 失败累计 0` |
| `tofsim` 四种波形 | **drop ✓ / glitch ✓ / double ✓（计数 +2 抑制 +1）/ hold ✓** —— 真机首次全部通过 |
| `tof simstall` | 停测 → **1.6~1.8 s** 判「TOF 停滞」→ 3 s 后 XSHUT 硬复位 → `自愈成功` → `停滞次数 0→1`、帧恢复 +462/6 s、**计数保留** |
| 运行中 I2C 失败自愈 | 旧路径仍有效（修复过程中多次观察到 `I2C 连续失败 → 降级 → 自愈成功`） |
| 页面 | `tof.html` 已随整包烧录；大数字/曲线依赖的 `last_valid` 现已由真实 API 提供。**实物距离随遮挡变化的肉眼确认待用户复核** |

## 六、遗留

- 传感器静默的**电气根因**未定位（电源跌落/总线毛刺都可能；板上 TOF 与喇叭/翻页共用 3V3）。
  本次只保证「1.5 s 判停、3 s 内自动恢复」，并在页面留下 `停滞自愈 N 次` 的证据；若频繁出现，下一步加电源去耦/独立 LDO。
- **INT 线毛刺的电气来源未定位**（模块电平转换 / 杜邦线耦合）。读闸门是软件兜底；若以后提高 I2C 速率或缩短预算，
  `kTofMinReadGapUs` 要同步复核（它 = 预算 − 2 ms 的前提是"一次读帧 ≈ 14 ms < 预算"）。
- **静止/边缘物体反复计数**：验证期间视场里有一个 ~45 cm 处的真实物体，读数在 `8191 无目标 ↔ 420~500 有效` 之间跳，
  每段有效帧（1~40 帧）都被判成一次独立「落体」（冷却 2 s 兜底只保护触发，不保护计数）。这是既有判定语义
  （上一份评审已接受"单帧确认下噪声也可能计数"），**本次未改** —— 是否要加"结束后短时间内再次出现即合并"属设计决策，待用户定。
- `tof simstall` 是诊断命令，不改变产品行为。

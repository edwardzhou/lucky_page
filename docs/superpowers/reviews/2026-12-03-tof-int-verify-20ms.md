# TOF：GPIO38 中断通路验证 + 轮询 20 ms + 页面「重启传感器」按钮

- 日期：2026-12-03 15:40
- 触发：用户「验证 GPIO38 是否能接收到中断信息」「且轮询改为 20 ms」「（页面提示）旁边加一个重启按钮」
- 关联：`2026-12-03-tof-stability-rewrite.md`、`2026-12-03-tof-issues-summary.md`、`2026-12-03-tof-http-decouple.md`

## 一、GPIO38（INT）中断通路验证 —— ✅ 结论：能收到

### 新串口命令 `tof int [ms]`（默认 3000 ms）

流程：`TofSensor::DiagBegin()` 暂停驱动并持住 I/O 锁 → ① 采 G38 电平 → ② 装 `GPIO_INTR_NEGEDGE` ISR（只计数）
→ ③ 拿设备句柄（芯片未初始化就先跑最小初始化链）→ ④ 等数据就绪 → **⑤ 每 1 ms 采样，读到 `0x13` 就绪就清中断，
统计「ISR 下降沿数 vs 清掉的帧数」** → ②b ESP32 侧开漏自测（G38 临时当 `INPUT_OUTPUT_OD` 自拉 5 个沿）
→ ⑥ 结论 → ⑦ 还原（删 ISR、恢复输入、恢复/停止测距、删设备句柄）。

### 健康相位真机结果（决定性证据）

```
① 初始电平：100 次采样里低 99 次（驱动被暂停时有一次中断没被清，属正常）
② 已装下降沿中断
③ 芯片：0x00=0x02 0x0A=0x04 0x13=0x44（已初始化、NEW_MEASURE_READY 已配置、有数据就绪）
④ 芯片正在连续测距（0x13 已报数据就绪）
⑤ 采样 3001 ms：ISR 下降沿 162 个、读到并清掉的帧 162 个；边沿间隔 64 段：
   最小 15 ms / 平均 18.0 ms / 最大 21 ms → 约 54.0 Hz
结论：· GPIO38 中断通路：✅ 正常 —— 收到 162 个下降沿，与清掉的 162 帧匹配（≈54.0 Hz），
        说明模块 INT 真的送到了 G38
```

**162 个边沿 = 162 帧，平均间隔 18 ms（与 20 ms 测量预算一致）→ GPIO38 中断通路、极性、
模块 NEW_MEASURE_READY 配置全部正常。**

### 坏相位（芯片"一测量就复位"时）的结果

```
① 空闲高；② 中断装上；②b ESP32 侧自测 4/5 边沿 ✅（引脚+ISR 正常）
③ 0x00=0x00 0x0A=0x00 0x13=0x40（上电默认值 = 芯片在复位循环）
⑤ 0 边沿、0 帧 → 结论：芯片没在测距，测不出模块 INT（先修硬件）
```

### 自测的坑（已修进工具）

- `gpio_config()` 会**清掉该脚中断**，配置后必须 `gpio_set_intr_type` + `gpio_intr_enable` 再测；
- 纯 `GPIO_MODE_OUTPUT_OD` 读不到自己拉的电平，必须 `GPIO_MODE_INPUT_OUTPUT_OD`；
- **模块正在测距时会一直占着 INT 低电平**，自测拉不出干净下降沿 → 顺序改为「先做模块实测，
  再停测距 + 清中断 + 等 INT 回高，然后自测」，并给出「受模块占线影响，仅供参考」的结论措辞；
- 因此**模块实测（162/162）是权威证据**，开漏自测只作辅助。

## 二、轮询节拍 10 ms → 20 ms（已生效）

- `TofSensor::kPollPeriodMs = 20`（`main/tof/tof_sensor.h`）。
- 真机健康相位实测（`GET /api/tof` 帧数 10 s 增量）：**43.2 fps**（939→1371 帧/10 s），
  `i2c_errors=0、stalls=0`；`tof int` 里 1 ms 采样得到 54 Hz，说明芯片本身 ~54 fps，
  驱动 20 ms 节拍实际取到 43.2 fps（节拍与就绪相位的量化损失）。
- 影响：快速落体穿过窗口的采样点比 10 ms 节拍少，`confirm_frames=1` 仍最敏感；
  若现场漏计可把 `kPollPeriodMs` 调回 10。

## 三、页面「重启传感器」按钮（用户要求）

| 项 | 内容 |
|---|---|
| 位置 | 「实时距离」大数字下方、状态文字右侧（`tof-sub-row` 内，`.mini` 次级按钮样式） |
| 行为 | 二次确认 → `POST /api/tof/restart` → toast「已提交重启，约 2 秒后刷新状态」→ 2.2 s 后自动 `load()`；请求期间按钮禁用 |
| 接口 | `POST /api/tof/restart`：**只投命令**（`TofCmdKind::kRestart`）进命令队列就返回 `{"ok":true,"status":"restarting"}`，**不阻塞、不等初始化**（与传感器解耦；队列满 → 503） |
| 驱动 | 命令消费后置 `force_recover_` → 主循环执行原地重启（XSHUT 硬复位 + 重初始化，约 1~3 s，计数保留） |
| 文案 | 旧文案「传感器已停止（自动复位已关闭，串口 tof restart 可重启）」已过时 → 改为「传感器未就绪，正在自动重试（点「重启传感器」可立即重试）」/「传感器已中断，正在自动重试（…）」 |
| demo | `demo.js` 增加 `/api/tof/restart` mock（离线演示不报错） |

真机验证：

```
页面含 restartBtn: True；页面含「重启传感器」: True；JS 含 /api/tof/restart: True；旧文案残留: False
POST /api/tof/restart → {"ok":true,"status":"restarting"}
1.5 s 后 GET /api/tof → ready=True frames=764 fail=正常   （重启后传感器恢复就绪）
```

## 四、待办

1. 硬件处置同 `2026-12-03-tof-issues-summary.md` 第五节（模块仍会整段"测量即复位"）。
2. 模块长期稳定后跑 10 分钟 soak（20 ms 节拍）记录 fps/errors/stalls/recoveries。

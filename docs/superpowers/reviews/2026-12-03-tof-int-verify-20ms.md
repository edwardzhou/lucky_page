# TOF：GPIO38 中断通路验证 + 轮询节拍改 20 ms

- 日期：2026-12-03 15:30
- 触发：用户「验证 GPIO38 是否能接收到中断信息」「且轮询改为 20 ms」
- 关联：`2026-12-03-tof-stability-rewrite.md`、`2026-12-03-tof-issues-summary.md`

## 一、GPIO38（INT）中断通路验证

### 做法（新串口命令 `tof int [ms]`，默认 3000 ms）

1. 先 `TofSensor::DiagBegin()`：暂停驱动任务的全部 I2C 并持住 I/O 锁（避免驱动轮询把中断清掉、抢总线）；
2. ① 采样 G38 电平 100 次，判断 INT 是否常低（低 = 有一次中断没清）；
3. ② 装 `GPIO_INTR_NEGEDGE` 下降沿中断（ISR 只做原子计数，不取时间/打日志）：
   - **②b ESP32 侧自测（与模块无关）**：把 G38 临时配成 `GPIO_MODE_INPUT_OUTPUT_OD` 开漏输出，自拉 5 个
     下降沿 —— INT 也是开漏，两边都拉低不会打架。收到 ≥4 个边沿 = 「引脚 → GPIO 矩阵 → ISR」整条路正常。
     （坑：`gpio_config()` 会把中断关掉，配置后必须重新 `gpio_set_intr_type` + `gpio_intr_enable`；
     且必须用 `INPUT_OUTPUT_OD`，纯 `OUTPUT_OD` 读不到自己拉的电平。）
4. ③ 拿设备句柄；若芯片是上电默认态（`0x0A` 低 3 位 ≠ 0x04），先跑**最小初始化链**
   （DataInit/GetDeviceInfo/StaticInit/TimingBudget/GpioConfig NEW_MEASURE_READY/连续测距），否则写 `0x00=0x01` 没意义；
5. ⑤ 采样期每 1 ms 看一次 ISR 计数（记录边沿间隔），读到 `0x13` 就绪就清中断（`0x0B=0x01/0x00`），
   统计**边沿数 vs 帧数**；
6. ⑥ 结论：边沿 ≥3 且与帧数同量级 → G38 中断通路正常；边沿 0 而帧 >0 → INT 没接/未配置/极性错；
   两者都 0 → 芯片没在测距（先修硬件）；最后还原 ISR/引脚/测距状态。

### 真机结果（15:2x，模块当时处于"一测量就复位"的坏相位）

```
① 初始电平：100 次采样里低 0 次（空闲高，符合低有效）
② 已装下降沿中断（GPIO_INTR_NEGEDGE）
②b ESP32 侧自测（开漏自拉 5 个下降沿）：ISR 收到 4 个 → ✅ 引脚 + ISR 通路正常（问题只可能在模块/接线上）
③ 芯片：0x00=0x00 0x0A=0x00 0x13=0x40（上电默认值 = 芯片正在复位循环）
④b 最小初始化链：DataInit=0 GetDeviceInfo=0(型号 0xEE) StaticInit=0 TimingBudget=0 GpioConfig=0
⑤ 3000 ms：ISR 下降沿 0、读到帧 0（芯片在启动测量的瞬间被复位，日志里出现 I2C transaction timeout）
结论：中断与帧都没有 → 芯片没在测距（模块复位/供电问题）→ 需健康相位再测模块 INT
```

**结论拆两层**：
- **ESP32 这一侧 ✅ 已证实**：G38 能装中断、能收到下降沿、ISR/GPIO 矩阵正常（开漏自测 4/5，丢的那一个在 gpio_config 切换瞬间）。
- **模块这一侧 ⏳ 待健康相位**：芯片当前整段"一测量就复位"，测距都不成立，INT 自然没有沿；
  等模块恢复后用同一条命令复测（健康时应看到 ≈ 帧数的下降沿，约 25~50 Hz）。

## 二、轮询节拍 10 ms → 20 ms

- `TofSensor::kPollPeriodMs` 由 10 改为 **20 ms**（`main/tof/tof_sensor.h`），已编译烧录。
- 影响：每帧最多 50 次询问/秒（预算 20 ms 与节拍同量级）；实际帧率取决于就绪与节拍的相位，
  预计 25~50 fps（改前 10 ms 节拍实测 53 fps）。
- 快速落体穿过窗口的帧数会略少（原先 1~3 帧，现在可能 1~2 帧）→ 现有 `confirm_frames=1` 正好匹配；
  若现场漏计，可把 `confirm_frames` 保持 1（已是最敏感）或把节拍调回 10 ms（一个常量）。
- **实测待补**：当前模块坏相位（frames=0），20 ms 节拍的 fps 要等模块恢复后补测；届时用
  `GET /api/tof` 的 `status.frames_total` 10 秒增量即可。

## 三、待办

1. 模块恢复健康后：① `tof int 3000` 补测模块 INT；② 测 20 ms 节拍 fps；③ 顺带跑 10 分钟 soak。
2. 硬件处置同 `2026-12-03-tof-issues-summary.md` 第五节（VIN 并 100 µF+100 nF、短粗线、5 V、换模块）。

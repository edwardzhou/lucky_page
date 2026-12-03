# 评审：关闭 DMX512 输出，引脚让给红外避障（2026-12-03）

设计：`specs/2026-12-03-dmx-disable.md` · 计划：`plans/2026-12-03-dmx-disable.md`

## 现象（需求）

用户要求：**取消 DMX 支持，不删代码，不启用即可；引脚释放给红外避障**。澄清：当前板 = S3-ETH，红外避障接 **G18**。

## 根因（为什么要动的不只是"注释掉一行"）

- `Dmx512Service` 在 `Application::InitMotion()` 里无条件创建；`UartDmxOutput::Initialize()` 装 UART1 驱动并把 **DE(G16) 拉高**。
- S3-ETH 的 `kBoardScanCandidates[]` 含 **18**（注释写"G18 是 DMX RX 占位，只读扫描无副作用"）——
  G18 一旦成为红外避障脚，`pscan` 的 `gpio_reset_pin` 会把红外中断打掉。**这是本次最容易漏掉的坑。**
- 电气：G18 此前能用是因为 DE 恒高 → 485 处于发送态 → RO 高阻。DMX 关闭后 DE 不再被驱动，
  若 485 模块仍插着，RO 变推挽输出，与红外模块 OUT 对冲。

## 修法

| # | 改动 | 文件 |
|---|---|---|
| 1 | 新增 Kconfig `LUCKY_DMX_ENABLE`（默认 n）；`sdkconfig.defaults` / `.defaults.eth` 显式 `=n` | `main/Kconfig.projbuild`、两个 defaults |
| 2 | DMX 三脚按 `CONFIG_LUCKY_DMX_ENABLE` 取值：开启=原引脚，关闭=-1 | `boards/esp32s3_eth/config.h`、`boards/esp32s3_lucky/config.h` |
| 3 | `IR_OBSTACLE_GPIO` G48 → **G18** | `boards/esp32s3_eth/config.h` |
| 4 | `InitMotion()`：`DMX512_TX_PIN < 0` → 跳过 `Dmx512Service`（W 日志）；`Initialize()` 失败也只降级 | `application.cc` |
| 5 | `UartDmxOutput` 构造显式转 `gpio_num_t`（-1 否则编译失败）；`Initialize()` 加关闭兜底 | `dmx512/uart_dmx_output.cc` |
| 6 | pscan 候选 `{1,18}` → `{1,16,17}` + **编译期护栏 `S3EthScanCandidatesAllOk()`**（候选不得落在任何功能脚上） | `boards/esp32s3_eth/config.h` |
| 7 | 引脚表更新 | `AGENTS.md` §1.5 / §1.8 |
| 8 | 新工具 `scripts/serial_read_win.py`（Windows 读串口/发命令/过滤；`dtr=rts=False` 不进下载模式） | `scripts/` |

## 验证证据

**TDD（编译期断言，先红后绿）**
- 红：候选表临时改回 `{1, 18}`（红外已在 G18）→ `error: static assertion failed: pscan 候选脚不能落在功能脚上…`（3 个 TU 同时报）。
- 绿：还原 `{1, 16, 17}` → s3-eth 构建通过。

**构建**
- `s3-eth`：`lucky-page.bin 0x273770`（18% free）✅；默认板 `s3`：`0x26e670`（19% free）✅（两块板的 static_assert 都过）。
- `sdkconfig.eth`：`# CONFIG_LUCKY_DMX_ENABLE is not set` ✅；`lucky-page.map` 仍含 `Dmx512Service::SendTask` / `UartDmxOutput::Initialize`
  = **代码保留在镜像里、只是不被调用**（符合"不移除代码"）。
- 首次构建抓到一个真问题：`Dmx512Uart` 成员是 `gpio_num_t`，`-1` 的整数初始化列表 **编译失败** → 修法 #5。

**真机（S3-ETH，COM10，USB-Serial-JTAG；`appflash` 不动 NVS/素材）**
```
W (998) App: [4/7] MotionEngine 就绪；DMX512 已关闭（CONFIG_LUCKY_DMX_ENABLE=n）→ 翻页执行器无输出，标定点动不会有动作…
I (1004) IrPass: 红外避障模块就绪：GPIO18，遮挡=低电平…当前电平=1（畅通）
I (1592) App: [6/7] TOF 落体检测就绪 (SDA=G21 SCL=G15 INT=G38…)
I (1871) WebServer: 路由注册完成：69/69 条
I (1901) App: [7/7] Application 启动完成
```
启动日志中 **无任何 `UartDmxOutput` 行**（UART1 未装驱动、DE 未拉高）✅；TOF/按钮/恢复按钮/Web 全部不受影响 ✅。

## ⚠ 真机遗留问题（硬件侧，固件已按设计工作）

G18 开机即有边沿风暴，随后持续"假计数"：
```
W (5003) IrPass: GPIO18 输入信号异常：边沿过密（第 1 次风暴）…
W (6300) IrPass: GPIO18 输入信号异常：边沿过密（第 2 次风暴）…
W (6539) IrPass: GPIO18 输入信号异常：边沿率 975/s…已持续 3 秒。此时计数不可信
I (68677) IrPass: 物体 #5 结束：经过 323.9 ms … 计数 = 5     ← 无人遮挡却每 1~2 s 计一次
I (99091) IrPass: 物体 #12 结束：经过 35.1 ms … 计数 = 12
```
这正是设计里预警的电气情形，可能原因（按概率）：
1. **桌上 485 模块还插着**：DMX 关闭后 DE(G16) 悬空/低 → 485 接收态 → RO 推挽驱动 G18，与红外模块 OUT 对冲。
   处置：**拔掉 485 模块**（或把其 DE/RE 上拉到 3V3）。
2. 红外模块实际不在 G18（此前配置是 G48，"不用重新接线"未实测确认）；模块悬浮也会风暴。
3. 模块未供电 / 灵敏度电位器振荡 / OUT 开漏无上拉（固件内部上拉已开，外部 10 kΩ 更稳）。

**验证方法**：拔掉 485 后复位，看 `IrPass` 是否还有风暴；`ir` 看边沿率应接近 0，手遮一下计数 +1。
若仍不稳，**G17/G16 现在完全空闲且无任何板载驱动**，把红外改接 G17 只需改 `IR_OBSTACLE_GPIO` 一行。

## 追加：`ir mon [ms]` 引脚高速采样统计 + G18 干净了的结论（同日稍后）

**现象**：用户拔掉 485 模块、万用表量得 OUT 畅通 3.10 V / 遮挡 0.12 V 且 G18 与之一致，但 `ir` 仍报
「电平=0 + 边沿率 147/s + 长短不一的假经过（35 ms ~ 8 s）」。万用表只看平均值，`ir` 的边沿率又因风暴保护
关中断而低估 —— 两边证据打架，无法归因。

**修法**：新增串口 `ir mon [ms]`（默认 2000，上限 10000）：在控制台任务里忙等采样（≈20 kHz），统计
遮挡电平占比 / 跳变次数 / 最长遮挡、畅通 / 已结束遮挡段按宽度分桶（≤0.1/0.5/2/10/100/1000 ms/>1 s）/
结束时是否仍在遮挡段，并按结果给判读提示。
- 纯逻辑 `main/ir_level_stats.{h,cc}`（`IrLevelStatsAccum`），**6 项单测** `test_apps/main/test_ir_level_stats.cc`；
  已加入片上单测宿主 CMake 列表（**跑片上前须 `reconfigure`，铁律 21**；本次只在主机跑）。
- 驱动 `IrSensor::Monitor(ms, period_us)`（硬件采样）；`main/CMakeLists.txt` 登记 `ir_level_stats.cc`。
- **主机侧 TDD 工具**：`test_apps/host_test.ps1` + `test_apps/host_shim/`（Unity 垫片 `-include` 强制先包含、
  守卫名与真 Unity 相同 → 真 unity.h 被跳过；`lucky_test.h` 把 TEST 桥接成 TEST_CASE，垫片只需提供 TEST_CASE）。
  用法：`powershell -NoProfile -ExecutionPolicy Bypass -File test_apps/host_test.ps1 <test名> <被测源...>`。
  ⚠ .ps1 必须纯 ASCII（PowerShell 5.1 把无 BOM UTF-8 当 GBK）。

**验证证据**（S3-ETH 真机，冷启动后）：
```
I (1004) IrPass: 红外避障模块就绪：GPIO18 … 当前电平=1（畅通）
ir mon：4000 ms 高速采样中…
  采样 75967 点  遮挡电平占比 0.0%  电平跳变 0 次
  最长遮挡 0.0 ms  最长畅通 3798.3 ms
计数器=0  原始边沿=0  风暴 0 次
```
→ **G18 现在完全干净**。回看时间线：开机风暴（5 s、6.3 s…）与假经过都出现在 485 模块还插着的时段；
拔掉后的一次 `ir` 仍报 147/s，应是拔线/量电压过程中的触碰，随后冷启动至今 0 边沿。
**结论：此前的噪声源就是 485 模块的 RO（DMX 关闭后 DE 不再恒高）**，与设计预判一致；模块与 G18 本身无问题。

**本次踩的坑（工具侧，已修）**：① PowerShell 调脚本传 `ir mon 3000` 没加引号 → 被当成 3 条命令
（`ir` / `mon` / `3000`），表现为"ir 打印状态 + 两条未知命令"，差点误判成固件分发行有 bug —— 带参数的串口命令必须
整体引号；② `[IO.File]::ReadAllText` + `Substring(IndexOf(..))` 替换把文件尾部一起吃掉（铁律 1 的又一例）。
## 工具备注

- 本机（Windows）USB-Serial-JTAG：pyserial 的 DTR/RTS 复位序列**不能**复位芯片（uptime 连续）；
  `esptool … --after hard-reset read-mac` 后立刻开端口可抓到完整启动日志（本次用的就是它）。
- 打开 COM 口期间 esptool 报 `port is busy`：端口独占，读取器要先关。

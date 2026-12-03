# 设计：关闭 DMX512 输出，引脚让给红外避障（2026-12-03）

## 需求（用户原话）

> 取消 dmx 支持，不需要移除代码，不启用即可，引脚也释放出来，给红外避障

澄清结果：当前接在手上的板是 **S3-ETH**；红外避障模块接 **G18**（不用重新接线）。

## 目标 / 非目标

- 目标：固件**不再启动** DMX512（UART1 + DE 都不初始化），`G17 / G18 / G16` 在 S3-ETH 上成为空闲脚；
  红外避障改到 G18。`dmx512/` 目录代码**原样保留**，随时可重新启用。
- 非目标：不删代码、不删 Web 页面（标定页/状态里的行程参数仍可编辑，只是没有 DMX 输出）、不动 `MotionEngine`
  （抽奖翻页动画的时序状态机要靠它推进「归零完成/减速完成」回调，与是否有 DMX 无关）。

## 方案

### 1. 开关：Kconfig `LUCKY_DMX_ENABLE`（默认 n）

- `main/Kconfig.projbuild` 新增 `config LUCKY_DMX_ENABLE`，`default n`；
  `sdkconfig.defaults` 显式写 `CONFIG_LUCKY_DMX_ENABLE=n`（与 `LUCKY_SKIP_HOMING_ON_BOOT` 同一纪律：出厂值显式）。
- 两块板 `config.h` 里：
  ```c
  #if CONFIG_LUCKY_DMX_ENABLE
  #define DMX512_TX_PIN GPIO_NUM_17 ...
  #else
  #define DMX512_TX_PIN (-1) ...   // 关闭 = 置 -1，与「本板未接打印机」同一套约定
  #endif
  ```
- 重新启用 = menuconfig 打开（或 sdkconfig 写 `=y`）后重新构建，**不改源码**。

### 2. 启动路径：`Application::InitMotion()` 跳过 `Dmx512Service`

`DMX512_TX_PIN < 0` → 不创建 `Dmx512Service`、不装 UART1 驱动、DE 不再拉高；打 W 日志。
`MotionEngine` 照常启动（回调接线不变）。`Application::dmx()` 目前**无任何调用点**（grep 核实），保持不动。

### 3. 引脚重排（S3-ETH）

| 脚 | 改前 | 改后 |
|---|---|---|
| G17 | DMX TX | 空闲 |
| G18 | DMX RX 占位（实测被板上 485 RO 推挽驱动） | **红外避障** |
| G16 | DMX DE | 空闲 |
| G48 | 红外避障（未真机验证） | 空闲 |

⚠ **电气前提**：此前 G18 能用是因为 DE=G16 恒高、485 处于发送态、RO 高阻。DMX 一关，DE 不再被驱动
（485 模块若还插着，RE 使能 → RO 推挽输出）→ 会与红外模块 OUT 对冲（现象：`ir` 恒「畅通」或恒「遮挡」）。
**桌上 485 模块必须拔掉**，或确保其 DE/RE 被外部上拉为发送态。

### 4. 护栏（本次真正"会失败"的检查）

- `kBoardScanCandidates[]`（S3-ETH）原含 **18**（"DMX RX 占位，只读扫描无副作用"）—— `pscan` 会对候选脚做
  `gpio_reset_pin`，现在 G18 是红外避障脚，**会把红外中断打掉**。改为 `{1, 16, 17}`（16/17 是本次释放的空闲脚）。
- 新增编译期断言 `S3EthScanCandidatesOk()`：每个 pscan 候选必须是本板可用脚，且不得落在任何功能脚上
  （按钮/恢复/红外避障/喇叭/TOF/DMX 启用时）。先写断言再改表 → 断言先红后绿。
- 红外避障脚与 DMX 三脚的冲突断言在 DMX 启用时才生效（关闭时 DMX 全为 -1）。

## 影响面

- 抽奖流程：不受影响（开奖/打印/音效与 DMX 无关；归零流程由 MotionEngine 推进）。
- 标定页「点动」：接口照常返回成功，只是没有执行器动作 —— 页面加一句提示属于后续工作，本次不做。
- 路由数、NVS 字段、分区：不变。

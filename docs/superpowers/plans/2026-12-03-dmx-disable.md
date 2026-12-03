# 计划：关闭 DMX512 输出，引脚让给红外避障（2026-12-03）

对应设计：`specs/2026-12-03-dmx-disable.md`。

- [x] 1. Kconfig：`LUCKY_DMX_ENABLE`（默认 n）+ `sdkconfig.defaults` 显式 `=n`
- [x] 2. `boards/esp32s3_eth/config.h`：
  - [x] 先加编译期断言 `S3EthScanCandidatesOk()`（此刻 `{1, 18}` 里的 18 还没成为功能脚 → 绿；
        把 `IR_OBSTACLE_GPIO` 改 G18 后必须**变红**，证明确实拦住了）
  - [x] DMX 三脚按 `CONFIG_LUCKY_DMX_ENABLE` 取值（关闭 = -1）
  - [x] `IR_OBSTACLE_GPIO` → G18；`kBoardScanCandidates` → `{1, 16, 17}` → 断言回绿
- [x] 3. `boards/esp32s3_lucky/config.h`：DMX 三脚同样按 Kconfig 取值（其余不动）
- [x] 4. `Application::InitMotion()`：`DMX512_TX_PIN < 0` → 跳过 `Dmx512Service`，W 日志
- [x] 5. 构建：`s3-eth` 变体 + 默认板型都编译通过（两块板都验证 static_assert）
- [x] 6. 真机（若设备在线）：烧录 → 启动日志无 `UartDmxOutput`、`[4/7]` 显示 DMX 关闭；`ir` 显示 GPIO18
- [x] 7. 评审记录 `reviews/2026-12-03-dmx-disable.md`；AGENTS.md §1.5/§1.8 引脚表更新

# 计划：红外避障模块 · 物体经过计数

> 设计：`specs/2026-11-28-ir-pass-counter.md`　|　评审：`reviews/2026-11-28-ir-pass-counter.md`

## Task 1 纯逻辑 + 单测（红 → 绿）
- [x] Step 1.1 `test_apps/main/test_ir_pass_counter.cc`（16 项，期望值按设计逐条手推）
- [x] Step 1.2 **红**：主机 g++ + unity 垫片（`build/hosttest/`，不入库）编译 → `ir_pass_counter.h` 不存在，编译失败
- [x] Step 1.3 `main/ir_pass_counter.{h,cc}` 最小实现 → **绿**：16/16（首跑 14/16，两项是**用例写错**：
      `last_*` 是"上次已结束"的经过、开机遮挡用例里下一个物体放在了上一次结束 tick 之前造成时间倒流）
- [x] Step 1.4 两处 CMake 登记（`main/CMakeLists.txt`、`test_apps/main/CMakeLists.txt`）

## Task 2 板级参数与引脚护栏
- [x] Step 2.1 `board_common.h`：极性/最短遮挡/合并窗口/最小间隔 + 3 条 static_assert
- [x] Step 2.2 `esp32s3_lucky/config.h`：`IR_OBSTACLE_GPIO=GPIO_NUM_2`，加入三处护栏，扫描候选移除 2
      （断言必须放在 `RESET_BUTTON_GPIO` 定义之后 —— 首次编译在此报错）
- [x] Step 2.3 `esp32s3_eth/config.h`：`IR_OBSTACLE_GPIO=GPIO_NUM_48`，加入护栏/去重表，扫描候选移除 48

## Task 3 驱动与接线
- [x] Step 3.1 `main/ir/ir_sensor.{h,cc}`：GPIO 中断 + 队列 + 任务 + 到期 + 日志 + 快照 + 注入
- [x] Step 3.2 `application.{h,cc}`：`InitIrSensor()`（失败只降级）+ 访问器

## Task 4 串口
- [x] Step 4.1 `console_cmd.cc`：`ir` / `ir reset` / `ir debug` / `irsim <波形>`；help 更新
- [x] Step 4.2 **真机之后追加**：风暴保护 + 收尾沿 + 边沿率诊断；`irsim` 自检区间暂停真实中断；tick 纪律

## Task 5 编译与真机
- [x] Step 5.1 `scripts\build s3 build` 与 `scripts\build s3-eth build`（两板型均 `Project build complete`）
- [x] Step 5.2 reconfigure + 烧片上单测 → **370 PASSED / 0 FAILED**（= 354 + 16，0 重复行，单次运行）
- [x] Step 5.3 **烧回主固件** `appflash` → `ir` → `irsim` 八种波形全 ✓ → 真机暴露输入风暴（见评审）

## Task 6 文档
- [x] Step 6.1 评审 `reviews/2026-11-28-ir-pass-counter.md`
- [x] Step 6.2 `AGENTS.md`：§1.5 引脚表、代码地图、单测基线、§六 命令速查、Windows 片上单测

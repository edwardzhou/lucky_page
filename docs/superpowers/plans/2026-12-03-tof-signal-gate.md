# 计划：TOF 回波门限 + 出厂窗口 5~10 cm（2026-12-03）

设计：`specs/2026-12-03-tof-signal-gate.md`。TDD。

1. 单测先行：`TofFrameTrusted` 两条（状态/量程/回波三条件；门限边界与关闭）、`min_sig_x100` 范围；settings 哨兵 +1
2. 纯逻辑：`TofFallParams::min_sig_x100`、`kSigRange`、`TofFrameTrusted()`；量程常量迁入 `tof_fall_filter.h`
3. 板级：`TOF_NEAR_MM` 50 / `TOF_THRESHOLD_MM` 100 / `TOF_MIN_SIG_X100` 100 + static_assert（含与纯函数常量一致）
4. 持久化：`Settings::tof_sig_x100` + 默认值断言
5. 驱动：`kDefaults` 第 7 字段 + static_assert；ReadFrame / 开机基线改用 `TofFrameTrusted`
6. 接口/页面/串口：GET/PUT `min_sig_x100` + range；页面「回波门限（Mcps）」；`tof set … [回波门限x100]`；demo mock
7. 验证：片上单测 405 → 408 → s3-eth 整包烧 → 设备窗口设 50/100 → 面前无物 60 s 计数 0 → 瓶子 5~10 cm 计数 +1 → `api_verify` → s3 编译
8. 文档：评审 + AGENTS

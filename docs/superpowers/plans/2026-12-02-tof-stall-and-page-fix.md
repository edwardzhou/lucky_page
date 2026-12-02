# 计划：TOF 静默停滞自愈 + 页面 `last_valid` 修复（2026-12-02）

设计：`specs/2026-12-02-tof-stall-and-page-fix.md`。TDD：先写会失败的 `ToFFrameStalled` 单测，再实现。

## 步骤

1. **纯逻辑** `main/tof_stall_watch.{h,cc}`：`TofFrameStalled(now, last_frame_us, ready_since_us, guard_us, stall_us)`（µs）。
2. **单测** `test_apps/main/test_tof_stall_watch.cc`：无帧 / 守卫内 / 刚好等于 / 超过 / 时间回退 / 零帧。
   - `ext/CMakeLists` 把新 .cc 加进 `MAIN_SOURCES`（铁律 21：新增文件后 reconfigure）。
3. **驱动** `main/tof/tof_sensor.{h,cc}`
   - `kDefaults` 补 `TOF_NEAR_MM`（第 5 个字段）+ `.cc` 编译期断言；
   - `filter_inited_`：Start 不重建过滤器（计数保留）；
   - `ready_since_us_`、`last_frame_us_`（已有）、`stalls_`；
   - 监督任务 `tof_watch`：500 ms 周期 → `TofFrameStalled` → `RequestRecover("静默停滞")`（复用 RecoverEntry，3 s 后 Teardown+Start）；
   - `Teardown()` 同时删除监督任务；
   - `Status()` 增加 `last_frame_age_ms` / `stalls`；
   - `tof simstall` 支持：`StopRangingForTest()`（Lock 内 `VL53L0X_StopMeasurement`）。
4. **Web** `web_server.cc`：`GET /api/tof` 补 `last_valid` / `rev_major` / `rev_minor` / `last_frame_age_ms` / `stalls`。
5. **前端** `tof.html` + `tof.js`：状态卡加「停滞自愈次数」行；`last_frame_age_ms > 1500` 时 state chip 标「停滞」、副标题提示"正在自愈"；引脚行随 API 显示真实 rev。
6. **串口** `console_cmd.cc`：`tof` 打印「最近帧年龄 / 停滞次数」、修正「在阈值区内」判据；`tof simstall` 自检；用法行更新。
7. **文档**：评审 `reviews/2026-12-02-tof-stall-and-page-fix.md`（现象/根因/修法/证据），AGENTS §1.5 更新。
8. **验证**：片上单测（398）→ 编译两板 → 烧录 s3-eth → 串口帧数持续增长、`tof simstall` 自愈、`GET /api/tof` 有 `last_valid`、页面实测（物体靠近数字变化）→ `api_verify.py`。

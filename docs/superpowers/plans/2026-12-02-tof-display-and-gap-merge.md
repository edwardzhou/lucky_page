# 计划：TOF 显示 0 + 空隙合并窗口（2026-12-02）

设计：`specs/2026-12-02-tof-display-and-gap-merge.md`。TDD：先改/加片上单测，再实现。

1. **单测先行**（`test_tof_fall_filter.cc`）
   - helper `P()/W()` 增加 `gap_merge_ms` 形参，默认 60（现有 16 条时序不变）
   - 改 #13：窗外有效帧**不再**立即结束 → 到 gap 才结束
   - 新增：`GapMergeWithinWindowIsOneObject`、`AfterGapNextDetectionIsNewObject`、`LateTickSplitsAtGapBoundary`、`ParamsCheckGapRange`
   - `test_settings.cc` 哨兵 +`tof_gap_ms`
2. **纯逻辑** `tof_fall_filter.{h,cc}`：`gap_merge_ms` 字段、`kGapRange`、结束条件、晚到 tick、删 `kTofSilenceUs`
3. **板级/持久化**：`TOF_GAP_MERGE_MS` + 断言；`Settings::tof_gap_ms` + 字段表 + 默认值断言
4. **驱动**：`kDefaults` 第 6 字段 + static_assert；`last_mm_` 无效报 0（ReadFrame + 开机基线）；`Start()` 参数校验日志带 gap
5. **应用/接口**：`InitTofSensor` 读 gap；`GET/PUT /api/tof` + `range`
6. **前端**：`tof.html` 加输入框；`tof.js` 显示 0 / 曲线画 0 / 校验 / 保存；`demo.js` mock
7. **串口**：`tof` 打印 gap；`tof set` 第 6 可选参数；`tofsim` 用法行
8. **验证**：片上单测 404/0 → s3-eth 整包烧（页面在 SPIFFS）→ 真机 `tof` / `tofsim` ×4 / `GET /api/tof` / 页面 → `api_verify` → s3 编译
9. **文档**：评审 `reviews/2026-12-02-tof-display-and-gap-merge.md`；AGENTS §1.5 + 基线 404

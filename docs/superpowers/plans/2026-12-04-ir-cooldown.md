# 计划：红外避障计数新增「冷却时间」可配置（2026-12-04）

对应设计：`specs/2026-12-04-ir-cooldown.md`

- [x] 1. 纯逻辑：`test_ir_pass_counter.cc` +5、`test_ir_all_params.cc` +3（主机红）→ `IrPassParams/IrDetectParams.cooldown_us`、`kSuppressed`、`suppressed`、`kCooldownRange`（绿）
- [x] 2. Settings `ir_cool_us`；`IrSensor` Start/DetectParams/ApplyDetectParams/ApplyParams 三参/Status；`application.cc`
- [x] 3. Web `GET/PUT /api/ir` 七字段 + `status.suppressed`；串口 `ir`、`irsim cooldown`
- [x] 4. 前端 `ir.html` / `ir.js` / `demo.js`
- [x] 5. 回归（2026-12-05 真机 S3-ETH / COM10 / 192.168.0.127）：主机单测 45/0、构建两板 ✓、mobile_layout_check 133/0、api_verify 155/0、web_smoke 72/0、irsim 八波形 8/8、冷启动读回冷却 2500000 ✓
- [x] 6. 评审记录 + AGENTS.md 更新

# 计划：红外避障参数全部可配置（2026-12-03）

对应设计：`specs/2026-12-03-ir-all-params.md`

- [x] 1. 纯逻辑：先写 `test_apps/main/test_ir_all_params.cc`（主机红）→ 实现 `IrDetectParams` / `IrAllParamsCheck` / 文案（绿）
- [x] 2. `IrChatterFilter::SetParams`（+1 项单测）
- [x] 3. Settings 4 字段（成员 + 字段表）；`IrSensor::Start/DetectParams/ApplyDetectParams`；`application.cc` 改用 `IrDetectParams`
- [x] 4. Web：`GET/PUT /api/ir` 六参数 + range；串口 `ir` 列出 6 项
- [x] 5. 前端：`ir.html` 4 输入 + 文案、`ir.js` 校验/默认/chip、`demo.js` mock
- [x] 6. 构建 s3-eth + lucky；`mobile_layout_check.py`；整包烧录；串口核对 PUT 生效 + 重启保持
- [x] 7. 评审记录 + AGENTS.md 更新

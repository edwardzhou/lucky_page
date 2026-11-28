# 计划：红外计数时间参数可配置（Web tab「红外计数」）

> 设计：`specs/2026-11-28-ir-params-ui.md`

## Task 1 纯逻辑（红 → 绿，主机 g++）
- [x] Step 1.1 `test_ir_pass_counter.cc` 追加：`IrParamsCheck` 边界 / `SetParams` 生效与拒绝 / 状态名非空
- [x] Step 1.2 **红**：主机编译失败（`IrParamIssue`/`IrParamsCheck` 不存在）
- [x] Step 1.3 `ir_pass_counter.{h,cc}`：`IrParamsCheck` + `IrParamIssueText` + `IrStateName` + `SetParams` → 主机 **19/19**
      （首跑 18/19：`(2000,1000)` 我期望"关系违例"，但 gap 本身越界、按设计"范围先于关系"——用例改，实现不动）

## Task 2 持久化
- [x] Step 2.1 `settings.{h,cc}`：`ir_min_blk_us` / `ir_gap_mrg_us` 两字段 + static_assert 锁死默认值 == 板级宏
- [x] Step 2.2 `test_settings.cc`：网络恢复哨兵加两项（复位后原样）

## Task 3 驱动
- [x] Step 3.1 `IrSensor::Start(params)` 读入并再校验（坏值回落默认 + W）；`ApplyParams()/Params()`；`IrStatus` 带参数/引脚/极性；`kDefaults`
- [x] Step 3.2 串口 `ir` 打印当前参数（自定义时注出厂值）；`irsim` 按出厂参数自检并还原

## Task 4 HTTP
- [x] Step 4.1 `GET/PUT /api/ir`、`POST /api/ir/reset`；`kMaxUriHandlers` 64 → 80（62+3=65 ≤ 80）

## Task 5 前端
- [x] Step 5.1 `ir.html`（由 sound.html **机器派生**，外壳逐字符一致）+ `ir.js`（参数卡 / 状态卡每秒轮询 / 输入不覆盖 / 清零二次确认）
- [x] Step 5.2 9 页侧栏「设备与品牌」末尾加「红外计数」（脚本插入，每文件锚点断言恰 1 次）
- [x] Step 5.3 `demo.js` mock（GET/PUT/reset，旧 localStorage 无 ir 时补默认）

## Task 6 脚本
- [x] Step 6.1 `mobile_layout_check.py` / `web_smoke.py` `PAGES` 加 `ir`；两脚本加 `LUCKY_BROWSER_CHANNEL`（Windows 用系统 Edge）/ `LUCKY_SHOTS_DIR`；
      `api_verify.py` 静态页 + 只读 + `⑤c` 参数负例与可逆正例；`net_setup_prompt_test.mjs` 加「10 页导航一致」断言

## Task 7 验证
- [x] Step 7.1 两板型编译：s3 / s3-eth 均 `Project build complete`，本功能 0 告警
- [x] Step 7.0 主机 19/19；node 两份全 PASS（17 组 / 9 组）；`mobile_layout_check.py` **113 通过 / 0 失败**（10 页，Edge）
- [x] Step 7.2 片上单测 **373 PASSED / 0 FAILED**（= 370 + 3）→ **整包 `flash`**（SPIFFS 3.6 MB 含新页面；差分校验不符时 esptool 自动整镜像重写，最终 `Hash verified`）
- [x] Step 7.3 `api_verify.py` **116/0**（+7）；串口 `ir` 显示参数、`irsim fast` ✓；`web_smoke.py` 10 页全 PASS（Edge）；
      真机页面端到端 11 项全过（改 → 立即生效 / 轮询不覆盖输入 / 校验 / 恢复默认 / 清零 / 手机无溢出）

## Task 8 文档
- [x] Step 8.1 评审 `reviews/2026-11-28-ir-params-ui.md`（含真机截图抓到的面包屑残留 → 铁律 40）
- [x] Step 8.2 AGENTS.md（路由 65/80、10 页、基线 373、Windows 浏览器通道；压回 65,536 B 预算内）

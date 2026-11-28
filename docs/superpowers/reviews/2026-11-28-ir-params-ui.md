# 评审 47：红外计数时间参数可配置（Web tab「红外计数」）

日期：2026-11-28 · 结果：**通过**（真机 HTTP 116/0、浏览器冒烟全过、页面端到端 11 项全过、片上单测 373/0）
设计：`specs/2026-11-28-ir-params-ui.md`　|　计划：`plans/2026-11-28-ir-params-ui.md`　|　前置：评审 46

## 一、现象（需求）

用户要求"把几个时间参数做出可配置的，在设置页面中一个 tab"。本项目没有页内 tab 控件，侧栏导航项即 tab
→ 在「设备与品牌」分组加 **「红外计数」**（`ir.html`），可改 **最短有效遮挡**（0~100 ms，出厂 1 ms）与
**空隙合并窗口**（100 ms~10 s，出厂 1 s），保存即落 NVS 并**立即生效**；页面同时显示实时状态与计数清零。

## 二、实现

| 层 | 内容 |
|---|---|
| 纯逻辑 `ir_pass_counter.{h,cc}` | `IrParamsCheck()`（范围先于关系：min 0~100 000、gap 100 000~10 000 000、min < gap）、`IrParamIssueText()`、`IrStateName()`、`IrPassCounter::SetParams()`（校验失败不改；成功立即生效，进行中的经过按新窗口结束） |
| 持久化 `settings.{h,cc}` | `ir_min_blk_us` / `ir_gap_mrg_us`（int 字段表）；static_assert 锁死默认值 == `board_common.h` 宏；不属于网络配置 |
| 驱动 `ir_sensor.{h,cc}` | `Start(params)`（再校验，坏值回落默认 + W）、`ApplyParams()`（互斥锁内 SetParams）、`Params()`、`IrStatus` 带参数/引脚/极性、`kDefaults`；`Application::InitIrSensor()` 从 Settings 读出传入（驱动不依赖 Settings） |
| HTTP `web_server.cc` | `GET /api/ir`（参数 + 默认 + 范围 + 状态）、`PUT /api/ir`（HTTP 任务内纯函数校验 → 400 不落库；通过 → MainSync 写 Settings + SaveSync → ApplyParams）、`POST /api/ir/reset`；`kMaxUriHandlers` 64 → 80 |
| 前端 | `ir.html`（由 `sound.html` 机器派生）+ `ir.js`（状态卡每秒轮询；参数框只在首载/保存后回填，**不覆盖正在编辑的输入**；gap ≥ 2 s 提示；清零二次确认）；10 页侧栏导航项；`demo.js` mock |
| 串口 | `ir` 打印当前生效参数（自定义时注出厂值）；`irsim` **按出厂参数**自检、结束还原（期望值表不随调参漂移） |
| 脚本 | `api_verify.py`（+7 项）、`web_smoke.py` / `mobile_layout_check.py`（`PAGES` 加 ir；`LUCKY_BROWSER_CHANNEL`/`LUCKY_SHOTS_DIR`）、`net_setup_prompt_test.mjs`（+导航一致、+页面身份一致） |

## 三、验证证据

| 层级 | 结果 |
|---|---|
| 主机 g++（TDD 先红后绿） | **19 PASSED / 0 FAILED**（`ParamCheckBounds` / `SetParamsAppliesImmediately` / `SetParamsRejectsInvalidAndKeepsOld`） |
| 片上单测（`run_tests_win.py`） | **373 PASSED / 0 FAILED**（= 370 + 3；`Settings.NetworkResetClearsOnlyNetworkFields` 含两项红外参数哨兵），0 重复、无 panic |
| 编译 | s3 / s3-eth 均 `Project build complete`；本功能文件 0 告警 |
| node 纯逻辑 | `net_setup_prompt_test.mjs` 18 组、`wifi_connect_test.mjs` 9 组 全 PASS |
| 手机布局（Edge，离线演示） | **113 通过 / 0 失败**（10 页） |
| 真机 HTTP `api_verify.py` | **116 通过 / 0 失败**（= 109 + 7：`/ir.html`、`GET /api/ir`、⑤c 负例×4 → 400、可逆正例改→读回→还原） |
| 真机浏览器 `web_smoke.py`（Edge） | 10 页无 JS 异常 / API 无 4xx，全部 PASS |
| 真机页面端到端（playwright） | 11 项全过：参数初值=设备值；窗口 2.5 s → 提示可见；**1 s 轮询不覆盖输入**；保存 → `GET` 立即读回 2 500 000；chip「已自定义」；3000 ms → 报范围错误且设备不变；min == gap（都在范围内）→ 报「必须小于」；恢复默认 → 1000/1000 且输入框回填；清零（二次确认）→ 计数 0；无 JS 异常；手机端无横向溢出 |
| 真机串口 | `ir`：`GPIO18 … 最短有效遮挡 1000 µs 空隙合并窗口 1000 ms`；`irsim fast` ✓ |
| 烧录 | 测试宿主 → **整包 `flash`**（app + 分区表 + SPIFFS 3.6 MB）；差分校验不符时 esptool 自动整镜像重写，以最后一行 `Hash of data verified` 为准 |

## 四、真机踩坑

| # | 现象 | 根因 | 修法 |
|---|---|---|---|
| 1 | 手敲的 `ir.html` 外壳与 `sound.html` 不一致（比对脚本首个差异在 `<head>`） | 人工复制长单行 HTML 必漏 | **机器派生**：读 `sound.html` 做定点替换，再逐字符比对外壳 |
| 2 | 真机手机端截图：顶栏显示「音效」 | 派生时漏改面包屑 `<span class="lp-breadcrumb-slash">/</span><span>音效</span>`；外壳比对以 sound.html 为基准，所以"一致"反而是错的 | 改为「红外计数」；node 测试加 **页面身份断言**（面包屑 == h1、title 以 h1 开头、data-page == 文件名）—— 这类残留**只有真机截图能抓到** |
| 3 | 主机首跑 18/19 | 用例写错：`(2000,1000)` 期望"关系违例"，但 gap 自身越界，按设计"范围先于关系"报范围 | 改用例；补一条注释说明两者都在范围内时唯一能违反关系的是上边界相等 |
| 4 | 端到端 1 项 ❌ | 我的测试把最短遮挡填成 3000 ms（> 100 ms 上限），页面正确报了**范围**错误 | 补一条 min == gap（都在范围内）的用例验证"关系"提示；实现无问题 |
| 5 | 片上单测/烧录两次报 `COM10 busy` | 用户自己开着 `monitor`（祖先链 Explorer→cmd） | 不杀、请用户 Ctrl+]（铁律 37⑦）；`appflash/flash` 在烧录步骤失败时 ninja 直接中止 |
| 6 | `web_server.cc` 既有告警 `unused variable 'len'` 行号从 1772 变 1880 | 我在前面插了处理器 | 核对是同一条既有告警（非本次引入） |

## 五、遗留

- GPIO18 输入：验证期间 `ir` 一度显示边沿率 1.2k/s + ⚠（风暴 409），最后一次读取为 156/s、风暴 0、无 ⚠ —— 硬件侧
  似已改善，但离"≈0"还差一点；页面状态卡就是现场调电位器/上拉的"眼睛"。
- S3-ETH 板型：代码编译通过，未真机验证（本机只有 lucky 板）。

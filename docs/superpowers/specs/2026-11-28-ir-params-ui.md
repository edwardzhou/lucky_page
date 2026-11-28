# 设计：红外计数时间参数可配置 —— Web 侧栏新增「红外计数」tab

> 日期：2026-11-28　|　状态：待实现　|　前置：`specs/2026-11-28-ir-pass-counter.md`（红外计数本体，评审 46）
> 用户需求："把几个时间参数做出可配置的，在设置页面中一个 tab"。

## 0. 需求理解与范围

| 项 | 决定 |
|---|---|
| "几个时间参数" | 红外计数的两个判定参数：**最短有效遮挡**（`min_block`，默认 1 ms）与**空隙合并窗口**（`gap_merge`，默认 1 s）。其余（极性/引脚）不是时间参数，不进本次 |
| "设置页面中一个 tab" | 本项目没有页内 tab 控件，侧栏导航项即"tab"（AGENTS §二"§4 导航（品牌 + tab）"）。在侧栏 **「设备与品牌」分组**（品牌素材 / 设备标定 / 网络连接）之后新增 **「红外计数」** → `ir.html` |
| 页面内容 | ① 时间参数（可改、保存、恢复默认）② 实时状态（电平 / 状态 / 计数 / 边沿率 / 上次经过…）③ 计数清零。状态卡是参数调优的"眼睛"，一并做 |
| 生效方式 | 保存即落 NVS 并**立即生效**（无需重启）；重启后沿用 |

## 1. 参数校验（纯函数，可单测）

```cpp
// main/ir_pass_counter.h
enum class IrParamIssue { kOk, kMinBlockRange, kGapRange, kMinNotLess };
IrParamIssue IrParamsCheck(int64_t min_block_us, int64_t gap_merge_us);   // 返回首个问题
const char* IrParamIssueText(IrParamIssue);
```
| 参数 | 范围（µs） | 说明 |
|---|---|---|
| `min_block_us` | 0 … 100 000 | 0 = 不滤毛刺；上限 100 ms |
| `gap_merge_us` | 100 000 … 10 000 000 | 100 ms … 10 s |
| 关系 | `min_block < gap_merge` | 否则"确认"永远晚于"结束" |

> 用户约束"不同物体间隔 ≥ 2 s"不再用断言锁死（要可配置），改为：**页面在 `gap ≥ 2 s` 时显示醒目提示**
> （"窗口 ≥ 2 秒可能把相邻两个物体并成一个"），后端仍放行到 10 s。

`IrPassCounter::SetParams(min_block_us, gap_merge_us)`：校验失败返回 false 且**不改**；成功则立即生效
（进行中的经过其"结束"到期时刻按新窗口重算——`NextDeadlineUs()` 本来就是按参数现算的）。
构造函数继续兜底非法值（单测宿主既有用例不变）。

## 2. 持久化（Settings 字段表）

| key（≤15 字节） | 成员 | 默认 |
|---|---|---|
| `ir_min_blk_us` | `ir_min_block_us_` | `IR_MIN_BLOCK_US`（1000） |
| `ir_gap_mrg_us` | `ir_gap_merge_us_` | `IR_GAP_MERGE_US`（1000000） |

- 不属于网络配置：`ResetNetworkFields()` **不碰**；`test_settings` 的哨兵用例加这两项（防"恢复默认"误清）。
- `IrSensor::Start()` 从 Settings 读，**过 `IrParamsCheck`**；NVS 里是坏值（继承自别的固件/手改）→ 回落板级默认并 W 日志。

## 3. 运行期生效

```cpp
bool IrSensor::ApplyParams(int64_t min_block_us, int64_t gap_merge_us);   // 互斥锁内 SetParams；任意线程可调
IrPassParams IrSensor::Params() const;
```
串口 `ir` 改为打印**当前生效**参数（不再是宏）；`irsim` **按出厂参数**自检（进入前保存当前值 → 置默认 → 注入 → 还原），
期望值表不随用户调参漂移，输出里注明。

## 4. HTTP 接口

| 方法 | 路径 | 请求 | 响应 |
|---|---|---|---|
| GET | `/api/ir` | — | `{ok, ready, pin, blocked_level, min_block_us, gap_merge_us, defaults:{…}, status:{count, passes_ended, state, level_blocked, raw_level, edge_rate, noisy, storms, glitches, last_* , shortest/longest}}` |
| PUT | `/api/ir` | `{min_block_us?, gap_merge_us?}`（至少一项；缺省项沿用当前值） | 校验 → 400 不落库；通过 → 主线程写 Settings + `SaveSync` → `ApplyParams` → 回实际生效值 |
| POST | `/api/ir/reset` | — | 计数与统计清零 |

- 写路径沿用 D23：HTTP 任务内做纯函数校验，通过才 `MainSync` 进主线程写 Settings（Settings 归主线程）。
- **路由预算**：现有 60 API + 2 静态 = 62；+3 → 65 > `kMaxUriHandlers`(64)。`kMaxUriHandlers` 64 → **80**，编译期断言继续锁死。
- 模块未就绪（`ready=false`）：GET 照常返回并带 `ready:false`（页面显示"未就绪"），PUT 仍可保存（下次启动生效）。

## 5. 页面 `ir.html` + `ir.js`

- 骨架与 `sound.html` 同构：`lp-page-head`（标题 / 副标题 / 状态 chip / 刷新）+ `lp-content` 两张 `card`；
  **全部用 `app.css` 基础层组件**（`.card .card-head .kv .field .hint .msg .chip .primary/.danger`），页面内不重定义基础样式。
- **参数卡**：「最短有效遮挡」数字输入（单位 ms，步进 0.1，0~100）、「空隙合并窗口」（单位 ms，步进 100，100~10000，旁注"= x.x 秒"）、
  「保存」「恢复默认」；`gap ≥ 2000 ms` 时显示 warn 提示（§1）。保存成功 toast + 回填实际值。
- **状态卡**：当前电平、状态、计数器、已结束经过、近 1 秒边沿率、风暴次数、上次经过（开始 / 经过 / 遮挡 / 空隙）、最短/最长经过；
  `noisy` 时显示 ⚠ 横幅（与串口同口径）；「计数清零」按钮走 `L.confirm` 二次确认后 `POST /api/ir/reset`。
- 轮询：页面可见时每 1 s `GET /api/ir` 刷新**状态卡**；参数输入框只在首次加载 / 保存后回填，**不覆盖正在编辑的输入**。
- 引入顺序：`demo.js → app.js → net-setup-prompt.js → ir.js`（与其它页一致，接线断言要求）。
- 导航：9 个既有页面的侧栏「设备与品牌」分组末尾各加一项 `./ir.html`「红外计数」（移动底栏保持 4 项 + 更多，不变）。
- 演示模式：`demo.js` 增加 `/api/ir` GET/PUT/reset 的 mock（`ready:true`、默认参数、计数 0）。

## 6. 脚本与断言

| 脚本 | 改动 |
|---|---|
| `scripts/mobile_layout_check.py` | `PAGES` 加 `ir`（跨页样式探针会取本页第一个数字输入框 → 用基础样式即可通过） |
| `scripts/web_smoke.py` | `PAGES` 加 `ir`（无 JS 异常 / API 无 4xx） |
| `scripts/api_verify.py` | 静态页加 `/ir.html`；只读加 `GET /api/ir`（键 `min_block_us`）；新增 `PUT /api/ir` 负例（越界 → 400、`min ≥ gap` → 400）与可逆正例（改 → 读回 → 还原） |
| `scripts/net_setup_prompt_test.mjs` | 无需改（自动遍历 html，要求新页引入模块） |

## 7. 验证

| 层级 | 内容 |
|---|---|
| 主机 g++ | `IrPassCounter` 新增：`IrParamsCheck` 边界（0 / 100000 / 越界 / 关系）、`SetParams` 成功生效（到期时刻随新窗口改变）/ 失败不改；全量回归 |
| 片上单测 | 上述 + `Settings` 哨兵（网络恢复不碰两字段）→ 基线 370 → 370 + N |
| 编译 | 两板型；路由 65 ≤ 80 断言 |
| 真机 HTTP | `api_verify.py`（含新接口）；串口 `ir` 显示保存后的参数；`irsim` 仍 8/8 ✓ |
| 真机前端 | `web_smoke.py`（Windows：playwright + Edge）10 页无异常；`mobile_layout_check.py` 10 页布局；页面改参数 → 串口 `ir` 立即反映 |

## 8. 风险

| 风险 | 对策 |
|---|---|
| 路由超限 → 静态页全 404（铁律 20） | `kMaxUriHandlers` 提到 80，static_assert 锁死；启动日志核对 `路由注册完成：65/65` |
| 9 个页面手改导航漏改 | 脚本断言：每个 html 都含 `./ir.html` 导航项且恰在"设备与品牌"分组 |
| 轮询覆盖用户正在编辑的输入 | 参数框只在首次/保存后回填；状态卡与参数卡分离 |
| 调参把窗口调到 ≥ 2 s → 相邻物体并成一个 | 页面醒目提示 + `ir`/`irsim` 可验证；后端上限 10 s 防呆 |
| SPIFFS 页面改动未烧 | 必须整包 `flash`（铁律 7），`appflash` 不动页面 |

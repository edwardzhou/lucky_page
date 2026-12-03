# 红外测距与 HTTP 解耦：传感器只写消息队列，HTTP 只消费

- 日期：2026-12-03 下午
- 触发：用户「红外测距的一切，和 http 解耦，传感器只管往消息队列写，http 只管消费有的消息」
  「队列有长度限制，超过了自动丢弃最旧的内容」
- 关联：`2026-12-03-tof-stability-rewrite.md`（轮询状态机与原地恢复）

## 一、目标与约束

| 要求 | 落实 |
|---|---|
| 传感器只往消息队列写 | 驱动在帧/落体事件/就绪变化/周期状态时 `Publish(TofMsg)`，**不再被消费者调用** |
| HTTP 只消费消息 | `GET /api/tof` 只做两件事：`DrainMessage()` 把队列里已有的消息取空 → 应用到本地 `TofTelemetry` 视图 → 出 JSON。**不调 `TofSensor::Status()`、不碰 I2C、不取驱动锁** |
| 队列有上限、满了丢最旧 | 消息队列深度 **32**，满时 `xQueueReceive` 丢掉一条最旧的再写入（drop-oldest），丢弃次数进 `status.msg_drops`；命令队列深度 **8**，满了**直接返回失败**（命令不能悄悄丢） |
| HTTP 改参数/清零也不碰驱动 | PUT/POST 只把 `TofCmd` 投进命令队列，由驱动任务在自己的上下文里执行 |

## 二、消息契约（`main/tof_link.h/.cc`，纯逻辑）

| 消息 | 频率 | 内容 |
|---|---|---|
| `kFrame` | **节流 10 Hz**（页面 200 ms 轮询，不需要 50 Hz） | 距离/状态/回波/环境光/SPAD/是否在窗口内 |
| `kFallStart` / `kFallEnd` / `kGlitch` / `kSuppressed` | 事件时 | 计数（=pass_index，与 ConfirmFall 同步 +1 → 页面闪动不漏）、帧数、首帧/最近距离、时长 |
| `kState` | 就绪/失联瞬间 | ready/degraded/cal_fallback/fail_reason/型号/参数 |
| `kStatus` | 500 ms 周期 | 参数 + 全部统计（含 i2c_errors/retries/stalls/recoveries/msg_drops）+ 过滤器快照 |

消费者视图 `TofTelemetry`：`Apply(msg)` 是**纯函数式累积**（无锁、无时间源），`FrameAgeMs(v, now)` 由消费者自己算——
这样"最近帧年龄"不需要问驱动。默认值/取值范围是编译期常量，消费者自己算，不从驱动取。

丢消息语义：消费者被阻塞/没人轮询时（例如页面关着、串口占着），队列最多攒 32 条，
再来的**新**消息顶掉**最旧**的一条 → 消费者恢复后读到的是最新状态，不会读到"几十秒前的一帧"。

## 三、验证

- **单元测试**：新增 `test_apps/main/test_tof_telemetry.cc` 9 项（帧更新/无效帧归零/状态消息填满/未就绪归因/落体计数/
  毛刺抑制/不互相覆盖/未知消息忽略/结束事件）；片上 **425 PASSED / 0 FAILED**（原 416 + 9）。
- **HTTP 不再阻塞在驱动上**（真机，150 s × 392 次请求，250 ms 间隔）：
  - 延迟：中位 **85 ms**、p90 **166 ms**（与 `/api/ir`、`/api/status` 同量级；本机 WiFi 单次 TCP 建连就 ~70 ms）；
  - 期间 **t=81 s 真实发生了一次原地恢复**，那一刻的请求 **170 ms**（正常区间）→ 驱动重初始化 1.3 s 不再拖住 HTTP；
  - 一次 **2.9 s** 离群值出现在 t=141 s，期间**没有任何恢复**，是主机侧短连接大量 TIME_WAIT（150 s 建了 392 条 TCP）；
- **命令队列生效**：`PUT /api/tof {"trigger":false}` → 回读 false（`applied:true`）；`{"trigger":true}` 复原；
  `POST /api/tof/reset` → `count=0`。
- **接口字段完整性**：`GET /api/tof` 顶层 20 个字段 + `status` 31 个字段全部存在（脚本逐个核对，缺 0 个），
  页面无需改动。
- **HTTP 处理器里已无驱动调用**：`TofGet/Put/ResetHandler` 不再出现 `Status()/ApplyParams()/ResetCounter()/ready()`。

## 四、已知取舍

1. 参数/统计最多**晚 500 ms** 反映（`kStatus` 周期）；落体计数是**事件驱动**，不延迟（页面闪动不受影响）。
2. 无人消费时 `msg_drops` 会增长（正常现象，队列有界、内存不涨）；页面一开就停止增长。
3. `msg_drops`/`queue_overflow` 分开计：前者是"消息被新状态顶掉"，后者是"tofsim 注入队列满被拒"。
4. 串口命令仍是**直连驱动**（物理救援通道，`tof restart`/`tof set`/`tof diag`）；`tof diag` 用 `DiagBegin/End`
   暂停任务 I2C 并持住 I/O 锁，不会与任务抢总线。

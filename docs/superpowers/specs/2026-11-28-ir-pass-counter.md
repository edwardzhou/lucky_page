# 设计：红外避障模块 · 物体经过计数（快速/慢速/带空隙均不重复计数）

> 日期：2026-11-28　|　状态：待实现
> 用户需求（原文要点）：模块固定位置，用来测试快速经过的物体（如自由落体）；每检测到一个物体经过，
> 计数器 +1；物体经过期间可能因形状（空隙）导致信号变化，**不能一个物体重复计数**；
> 物体可能很快也可能很慢经过；**两个不同物体经过的最短间隔 ≥ 2 秒**；**日志输出事件和计数器**便于串口观察。

## 0. 已确认的硬件事实与范围（用户答复，2026-11-28）

| 项 | 值 |
|---|---|
| 模块 OUT → ESP32 | 初版 **GPIO2**（用户指定）；2026-11-28 真机该脚有 24~38 kHz 边沿风暴，用户要求改接 → **现值 GPIO18**（试验中，见 §2）|
| 极性 | **遮挡 = 低电平**（畅通 = 高）；常见 LM393/FC-51 类避障模块 |
| 「间隔 ≥ 2 秒」的量法 | 上一个物体**完全离开光束** → 下一个物体**进入光束** ≥ 2 秒 |
| 范围 | **仅串口**：`ir` 查看、`ir reset` 清零、`irsim` 注入模拟波形自检；不做持久化、不做网页 |

## 1. 问题分析

### 1.1 为什么不能轮询
自由落体：2 cm 小球从 1 m 落下，末速 ≈ 4.4 m/s，**遮光仅 ≈ 4.5 ms**；1 cm 物体 ≈ 2.3 ms。
现有「引脚黑匣子」的 10 ms 周期采样会**整段漏掉**；1 ms 轮询既有抖动又常驻占 CPU。
→ 用 **GPIO 双沿中断**（`GPIO_INTR_ANYEDGE`），ISR 里 `esp_timer_get_time()` 打时间戳，**微秒级精度、空闲零开销**。

### 1.2 「一个物体」如何界定（核心）
传感器只给「遮挡/畅通」两态电平，无法直接告诉软件「这是同一个物体」。能用的先验只有用户给的
**不同物体间隔 ≥ 2 秒**：

> **畅通持续不足 `gap_merge` 又被遮挡 → 同一物体（空隙）；畅通持续 ≥ `gap_merge` → 本次经过结束。**

`gap_merge` 必须 < 2 s（否则相邻两个物体会被并成一个）。取 **1 s**：对慢速物体（经过时长任意长）都成立，
且留 1 s 余量（用户手工投放的"2 秒"总有误差）。代价：**单个物体上 ≥ 1 s 的空隙会被判成两个物体** ——
物理上无法区分「长空隙」与「两个物体」，属固有边界（见 §7）。

### 1.3 快/慢物体与比较器抖动
- LM393 比较器在光束边缘会**抖动**（一串 µs~ms 级脉冲）：全部落在 `gap_merge` 窗口内 → 自然被合并。
- 电子毛刺（< 1 ms 的脉冲）若直接按前沿计数会**误计** → 加 **最短有效遮挡 `min_block`**（默认 1 ms）：
  遮挡持续 ≥ 1 ms 才算「真遮挡」，否则丢弃并计入 `毛刺` 统计。
- 自由落体量纲：1 cm 物体 ≈ 2.3 ms（> 1 ms ✓）；5 mm ≈ 1.1 ms（临界）；3 mm ≈ 0.7 ms（会被当毛刺，见 §7）。

## 2. 参数（`boards/common/board_common.h`，两板共用）

```c
#define IR_OBSTACLE_BLOCKED_LEVEL   0          // 遮挡时模块输出电平（用户确认：低）
#define IR_MIN_BLOCK_US             1000       // 最短有效遮挡（µs）：短于此的脉冲视为毛刺
#define IR_GAP_MERGE_US             1000000    // 空隙合并窗口（µs）：畅通不足 1 s 再次遮挡 = 同一物体
#define IR_MIN_OBJECT_INTERVAL_US   2000000    // 用户约束：不同物体间隔 ≥ 2 s（只用于断言与文档）
```
编译期断言：电平 ∈ {0,1}；`min_block ≥ 0`；`min_block < gap_merge`；**`gap_merge < 2 s`**。

引脚：`boards/esp32s3_lucky/config.h` `IR_OBSTACLE_GPIO = GPIO_NUM_18`（初版 GPIO2；2026-11-28 真机该脚一开机就有
24~38 kHz 边沿 → 用户要求**改接 GPIO18 试试**，改回只需改这一个宏）；`boards/esp32s3_eth/config.h`
取 **G48**（该板 G2 是打印机 RX、G18 是 DMX RX；G48 是其排针空闲脚；**未真机验证**）。两板都：加入全部功能脚冲突护栏
（`SPEAKER_PINS_OK / SD_PINS_OK / BOARD_PRINTER_PIN_OK / S3ETH_FUNC_PINS`）并从 `kBoardScanCandidates`
移除（`pscan` 会对候选脚做 `gpio_reset_pin`，会打断本模块）。

**GPIO18 为什么可用（与 DMX512 RX 共脚的依据）**：本固件 DMX512 是**纯发送** —— `uart_dmx_output.cc` 的
`uart_set_pin()` 对 RX 传 `UART_PIN_NO_CHANGE`（从未分配）、从不读 RX，`DMX512_RX_PIN` 只出现在护栏宏里；
DE=G4 初始化后恒为高，TTL485 收发器一直在发送态 → 其 RO 输出为高阻。因此护栏只禁止与 TX/DE 冲突。
⚠ **电气前提**：仅当桌上真的接了 485 模块时才需考虑 —— 必须是 **DE/RE 短接**的手动换向模块（RO 才高阻）；
"自动换向"模块接收器常开、RO 被推挽驱动，会与模块 OUT 对冲（现象：`ir` 恒"畅通"、遮挡不计数）。

## 3. 分层

| 层 | 文件 | 职责 |
|---|---|---|
| 纯逻辑 | `main/ir_pass_counter.{h,cc}`（与 `button_gate` / `reset_gesture` 同级，可上单测宿主） | 状态机：输入「带时间戳的电平」与「到期 tick」，输出「事件」；**不碰任何硬件** |
| 驱动 | `main/ir/ir_sensor.{h,cc}` | GPIO 中断 → 时间戳 → 队列 → 专属任务喂状态机；到期定时；日志；快照；注入 |
| 接线 | `application.{h,cc}` | 持有 `std::unique_ptr<IrSensor>`，`InitIrSensor()` 在 `InitButton()` 之后启动；失败只降级 |
| 串口 | `console_cmd.cc` | `ir` / `ir reset` / `ir debug on\|off` / `irsim <波形>` |

## 4. 纯逻辑 `IrPassCounter`

### 4.1 状态

```
            遮挡沿                     清除沿且时长 < min_block（毛刺）
  IDLE ──────────────► PENDING(from_idle) ─────────────────────► IDLE
   ▲                      │   │
   │                      │   └─ tick：仍遮挡且已 ≥ min_block ── 确认 ──► BLOCKED
   │                      └─ 清除沿且时长 ≥ min_block ── 确认 ─────────► CLEARING
   │                                                                    │
   │  畅通 ≥ gap_merge（tick 或后来的遮挡沿发现已超时）      遮挡沿（未超时）   │ 清除沿
  IDLE ◄──────────── CLEARING ─────────────────────────► PENDING(from_pass) ──► BLOCKED
                          ▲          │ 确认（≥ min_block）→ 记一个空隙 ──► BLOCKED
                          └──────────┘ 毛刺（< min_block）→ 回 CLEARING，**clear_since 不变**
```

| 状态 | 含义 | 到期时刻 `NextDeadlineUs()` |
|---|---|---|
| `kIdle` | 光束畅通，等物体 | 无 |
| `kPending` | 刚出现遮挡，尚未确认是「真遮挡」还是毛刺 | `start + min_block` |
| `kBlocked` | 已确认为一次经过，光束被遮挡 | 无（**持续遮挡不限时**，慢速物体经过多久都跟得住）|
| `kClearing` | 光束刚恢复，判断是空隙还是结束 | `clear_since + gap_merge` |

**计数时机 = 首个真遮挡被确认的瞬间**（前沿计数，延迟最低）。确认有两条等价路径：
① 清除沿到来时实测时长 ≥ `min_block`；② 仍遮挡且到期 tick 触发。因此 **tick 晚到不会漏判**。

### 4.2 接口

```cpp
struct IrPassParams { int64_t min_block_us; int64_t gap_merge_us; };     // 非法值兜底：min→0，gap→1 µs
struct IrPassEvent {                                                    // 事件（按发生顺序逐个回调）
    enum class Kind { kNone, kPassStart, kReblock, kGlitch, kPassEnd };
    Kind kind; int64_t now_us; int64_t pass_index;                      // 序号：计数物体从 1 起；开机前已遮挡 = 0
    int64_t duration_us, blocked_total_us, gap_us, max_gap_us; int gaps;
};
class IrPassCounter {
    explicit IrPassCounter(const IrPassParams&);
    void SyncInitial(int64_t now_us, bool blocked);   // 开机基线：若已遮挡 → 不计数的"经过"（index 0）
    void OnEdge(int64_t now_us, bool blocked);        // 电平事件（同电平重复 = 幂等空操作）
    void OnTick(int64_t now_us);                      // 到期检查；早到 = 空操作
    int64_t NextDeadlineUs() const;                   // -1 = 无
    void SetEventCallback(std::function<void(const IrPassEvent&)>);
    IrPassSnapshot Snapshot() const;  void Reset();   // Reset 只清计数/统计，不打断进行中的经过
};
```
- **时间单调保护**：`now` 小于上次 → 按上次处理（多来源时间戳不会"倒流"出错）。
- **`Clearing` 中的遮挡沿先查窗口是否已过**：已过 → 先发 `kPassEnd` 再按 IDLE 处理该沿（发 `kPassStart`）。
  这样「结束」的判定**不依赖 tick 是否准时**（边界 1.000 s 处无论 tick 先后结果一致）。
- 同电平重复事件（漏掉中间某个沿、或重同步注入）在四个状态里都是空操作 → 驱动层可随时"重读当前电平"自愈。

### 4.3 快照（`ir` 命令）

`count`、`state`、`level_blocked`、`passes_ended`、上次经过（开始时刻/时长/遮挡时长/空隙数/最大空隙）、
最短/最长经过、`glitches`；驱动层另加 `raw_edges`（ISR 边沿总数）、`queue_overflow`。

## 5. 驱动 `IrSensor`

- `Start()`：`gpio_config`（输入、内部上拉、`ANYEDGE`）→ `gpio_install_isr_service(0)`（容忍
  `ESP_ERR_INVALID_STATE`，以太网 W5500 也会装）→ `gpio_isr_handler_add` → 队列（32 × 16 B）→ 任务
  `ir_pass`（栈 4096，优先级 5）。**任一步失败只打 W 日志、功能置为未就绪**（规则 7：不影响抽奖/打印）。
- **ISR**：`esp_timer_get_time()` + `gpio_get_level()` → `xQueueSendFromISR`；队列满则丢弃并累加
  `overflow`（原子）。ISR 内不做任何逻辑、不打日志。
- **任务**：先清空队列逐个 `OnEdge`；若 `overflow>0` → 重读当前电平喂一次（幂等自愈）；若到期时刻已到 →
  立即 `OnTick`；否则按到期时刻（向上取整到 1 tick，`FREERTOS_HZ=1000`）等队列。日志在任务里打。
- 上拉的作用：模块未接/断线时引脚恒为高 = 畅通，**不会悬空乱跳误计**。
- 注入 `InjectLevel(blocked)`：经**同一条队列**进入状态机（`irsim` 用；接线自检与单测同一代码路径）。
- `BeginInjection()/EndInjection()`：自检区间**暂停真实中断**、状态机从"畅通"重新起步（计数保留），比对完成后再恢复
  中断并重读电平 —— 这样即使输入脚有噪声，`irsim` 的结果也是确定的（只验证判定逻辑）。

### 5.1 输入信号风暴保护与诊断（真机之后新增，2026-11-28）

真机上 GPIO2 一开机就有 **24~38 kHz 的边沿**（见评审）：每个沿都是一次 ISR + 一次任务处理，白耗 ~20% CPU。
按「降级不拖累整机」原则加三层：

| 层 | 做法 | 参数 |
|---|---|---|
| **风暴保护** | ISR 里滑动窗口计数：10 ms 内 ≥ 150 个沿（≥ 15 kHz 持续）→ 判为风暴：**关该脚中断**，到期再开并重读电平。风暴连续发生则关中断时长翻倍，安静 ≥ 2 s 回到起点 | 窗口 10 ms / 150 沿；退避 20→40→80→160→**200 ms 上限**；安静 2 s |
| **收尾沿** | 关中断前补一个"畅通"沿：否则最后一个噪声低沿把状态机留在"待确认"，关中断期间没有清除沿，1 ms 后 tick 按"仍遮挡"确认 —— **每次风暴反而造一个假计数**（真机踩到：一串"经过 320 ms"）| — |
| **诊断** | 任务每秒算一次边沿率；边沿率 ≥ 500/s **或这一秒发生过风暴**，连续 3 秒 → 判"输入异常"：W 告警 + `ir` 横幅（指向接线/供电/上拉/电位器）；恢复（< 100/s 且无风暴）打 I | 门限 500/s、3 s |

正常物体不可能触发风暴保护：最短真遮挡 1 ms，两沿间隔 ≥ 1000 µs；15 kHz 持续 10 ms 只有坏掉的输入才有
（编译期断言锁死门限 ≥ 10 kHz）。

**tick 纪律**：只有队列清空时才允许 tick（"仍遮挡"才可信）。真机自检抓到：清除沿还在队列里，tick 却把
0.2 ms 的抖动确认成了 1.1 ms 的空隙。

日志（TAG `IrPass`，中文）：
```
I: 物体经过 #7 开始（开机 12.345 s）
I: 物体 #7 结束：经过 8.1 ms（遮挡 6.0 ms），空隙 2 个（最大 2.0 ms），计数 = 7
D: 物体 #7 空隙 20.0 ms 后再次遮挡（第 1 个空隙）        ← 空隙明细（ir debug on 打开）
D: 忽略 300 µs 毛刺（开机 12.100 s）                      ← 毛刺明细
W: 开机时光束已被遮挡：等它恢复畅通，本次不计
```

## 6. 串口命令

| 命令 | 作用 |
|---|---|
| `ir` | 引脚/极性/参数、**当前电平**（畅通应为 1）与状态、计数器、上次经过明细、最短/最长、毛刺/原始边沿/队列溢出 |
| `ir reset` | 计数与统计清零（不打断进行中的经过） |
| `ir debug on\|off` | TAG 日志级别 DEBUG/INFO（看空隙、毛刺明细） |
| `irsim fast` | 遮挡 3 ms（似自由落体）→ 期望 **+1** |
| `irsim glitch` | 遮挡 0.3 ms → 期望 **+0**（毛刺 +1） |
| `irsim gaps` | 10 ms 遮挡/20 ms 空/10 ms/40 ms 空/15 ms → 期望 **+1**（结束后空隙 = 2） |
| `irsim chatter` | 8 ms 遮挡 + 边缘 5 次 0.2 ms 抖动 → 期望 **+1**、空隙 0、毛刺 5 |
| `irsim slow` | 600 ms 遮挡/300 ms 空/400 ms 遮挡 → 期望 **+1**（经过 ≈ 1.3 s） |
| `irsim double` | 5 ms 遮挡，等 2.5 s，再 5 ms → 期望 **+2**（约 2.6 s 返回） |
| `irsim hold` | 持续遮挡 3 s → 期望 **+1**（经过 ≈ 3 s；约 3 s 返回） |

`irsim` 在控制台任务里实时注入（短间隔忙等、长间隔 `vTaskDelay`），逐项打印「期望 vs 实际」。
注入区间内真实中断被暂停（§5），所以**接了有噪声的模块也能验证逻辑**；此时会提示"真实物体的计数在噪声
消除前不可信"。基线快照必须在暂停中断**之后**取，否则暂停前几毫秒的噪声毛刺会混进增量。

## 7. 风险与边界

| 风险 | 对策 |
|---|---|
| 极性接反（模块是"遮挡=高"） | `ir` 打印当前电平与"畅通应为 1"；反了改 `IR_OBSTACLE_BLOCKED_LEVEL` 一处 |
| 物体比 1 ms 还薄/还快 → 漏计 | 调小/置 0 `IR_MIN_BLOCK_US`；`ir` 的「毛刺」计数可佐证是否被当毛刺 |
| 单个物体上有 ≥ 1 s 的空隙 → 被拆成 2 个 | 固有边界（与「两个物体」不可区分）；可调大 `IR_GAP_MERGE_US`，但必须 < 2 s |
| 两个物体实际间隔 < 1 s → 被并成 1 个 | 用户约束保证不会发生（≥ 2 s）；若现场不满足只能缩小窗口 |
| 比较器高频抖动 → 中断风暴 | **风暴保护**：关中断退避（§5.1），真机把 38 kHz 压到 ~700/s；`ir` 看「近 1 秒边沿率 / 信号风暴次数」 |
| 输入脚悬浮/模块未供电/比较器振荡 → 误计、漏计 | 软件只能保护整机与**告警**，不能修复电气：`ir` 的 ⚠ 横幅 + 开机 W 日志直接指向接线/供电/10kΩ 上拉/灵敏度电位器 |
| `pscan` 把 G2 当候选脚 `gpio_reset_pin` | 已从 `kBoardScanCandidates` 移除 G2（S3-ETH 移除 G48） |
| 共享 GPIO ISR 服务只能装一次 | 容忍 `ESP_ERR_INVALID_STATE`（与 `ethernet.cc` 互容） |

## 8. 验证

| 层级 | 内容 | 通过标准 |
|---|---|---|
| 单测（片上 + 主机 g++ 同一份文件） | `test_ir_pass_counter.cc`：快速 3 ms、空隙合并、毛刺、边缘抖动不算空隙且不延长、慢速、两物体、窗口边界（±1 µs，**不依赖 tick**）、长时间遮挡、开机已遮挡不计数、重复事件幂等、非法参数、到期时刻、早到 tick、时间倒流、统计、Reset | 全 PASS；基线 354 → 354 + N |
| 编译期 | 两板型引脚护栏 + 参数断言 | `scripts\build s3 build` 与 `scripts\build s3-eth build` 均 `Project build complete` |
| 真机 | 片上单测 → **烧回主固件** → `ir`（畅通=电平 1）→ `irsim` 七种波形期望 vs 实际 → 手挥遮挡看两条 I 日志 | 计数增量全部符合期望；`irsim glitch` 计数不变 |

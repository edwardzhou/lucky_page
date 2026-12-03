# TOF 时序预算 20 ms → 33 ms（2026-12-03 15:51）

- 触发：用户「时序预算改用 33 ms」
- 关联：`2026-12-03-tof-int-verify-20ms.md`（20 ms 节拍与中断验证）、`2026-12-03-tof-issues-summary.md`

## 改动

- `main/boards/common/board_common.h`：`TOF_TIMING_BUDGET_US` **20000 → 33000**。
  - 依据 `docs/VL53L0X.pdf` §2.6.2：默认时序预算 **33 ms**（init/ranging/housekeeping 共 33 ms，其中实际测量 23 ms）；
    §2.7：预算越长精度越高、测距越远（最小值 20 ms、最大 5 s）。
  - ST API 硬下限 20 ms 的 `static_assert` 保留不变（33 ms > 下限）。
- 轮询节拍 `kPollPeriodMs` 保持 **20 ms**（用户上一轮指定）：33 ms 一帧、20 ms 一问，
  每帧平均被问 1~2 次（多余的轮询只读 1 字节 `0x13`，可忽略）。

## 真机验证（S3-ETH）

```
烧录后 GET /api/tof：ready=True
10 s 帧数增量：464 → 789 = 32.5 fps（33 ms 一帧，理论 30.3 fps，实测相符）
i2c_errors=0、stalls=0
```

对照：
| 时序预算 | 实测帧率 |
|---|---|
| 20 ms（High speed） | 43.2 fps |
| **33 ms（默认，现用）** | **32.5 fps** |

## 影响与取舍

1. **精度/量程**：33 ms 是手册默认档，比 20 ms 的 High speed 精度更好（表 13：High speed ±5% →
   默认档按表 12 的 33 ms 列）；对我们的 10~20 cm 窗口，量程本来就富余，收益在**读数稳定性/σ**。
2. **帧率下降**：43 → 32.5 fps。快速落体穿过 100~200 mm 窗口的采样点会更少
   （原 1~3 帧，现可能 1~2 帧）——`confirm_frames=1` 已是最敏感设置，保持不变。
3. **不会影响**：停滞判据 1.5 s、断流重基线 300 ms、消息队列节流（帧消息 10 Hz）都远大于 33 ms，无需调整。
4. 若现场出现漏计（快速落体只穿过窗口一次没被记到），优先回调 `TOF_TIMING_BUDGET_US` 到 20000
   （单点常量），而不是改判定逻辑。

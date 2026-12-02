# ST VL53L0X API（vendor）

**来源**：[adafruit/Adafruit_VL53L0X](https://github.com/adafruit/Adafruit_VL53L0X) `master`，`library.properties` 版本 **1.2.5**，
抓取日期 2026-12-02。Adafruit 库内部打包的就是 STMicroelectronics 官方 VL53L0X API（STSW-IMG005，v1.0.3），
Adafruit 把 `.c` 改名为 `.cpp` 以便 Arduino 按 C++ 编译——内容即 ST 原文。

**为什么 vendor 而不是组件依赖**：Espressif 组件库里没有官方 VL53L0X 驱动；esp-idf-lib 的实现非官方且 IDF v6.1
兼容性未知（设计 `docs/superpowers/specs/2026-12-02-vl53l0x-tof.md` §5 D1）。

## 文件与来源（GitHub blob SHA，可逐个核对）

| 文件 | blob |
|---|---|
| `vl53l0x_api.h` | `4d0ea3418dc80e26cf9171a48b3ceb0308734431` |
| `vl53l0x_api_calibration.h` | `76ad88d71fff158d5e857af1c4e9c68551eb7495` |
| `vl53l0x_api_core.h` | `19733a4b55582b6a05f0533678b7134855818d38` |
| `vl53l0x_api_ranging.h` | `9afb7580057ed733fd7613678e5a5cf1172bbc69` |
| `vl53l0x_api_strings.h` | `fba20fae69744fc276b62ec2e205ea589cf11` |
| `vl53l0x_def.h` | `d62c47e40b6348e4018f9633f69ebf5bede3cc9d` |
| `vl53l0x_device.h` | `eb8a5e79cb02693de4ed05eacc2b5c176788edd1` |
| `vl53l0x_interrupt_threshold_settings.h` | `64aba5ecfaf7bc3a699e2c432bb27e18a76fb6b4` |
| `vl53l0x_platform.h` | `ab522cf84fcb1416557fcbe6e188ac4bfbdfd9a1` |
| `vl53l0x_platform_log.h` | `37636aa7976349fda67964876ffa194422ce39e9` |
| `vl53l0x_tuning.h` | `94cbb7507a14dad10f2aa22558798c0ac577f662` |
| `vl53l0x_types.h` | `c72518810ea8be92e4ff9d5e96fa7dbd4e772a0b` |
| `core/src/vl53l0x_api.cpp` | `fd3b0fcfb73d936646fada41c571200abcd9695a` |
| `core/src/vl53l0x_api_calibration.cpp` | `bc9389f58359165cfdbd4f0341832ad94453d748` |
| `core/src/vl53l0x_api_core.cpp` | `46b48528b3a5e8ffa1ccdc328ba6e91414e991a9` |
| `core/src/vl53l0x_api_ranging.cpp` | `22ffc2024792ade919bcbe0d828e293e0a4cb1c0` |
| `core/src/vl53l0x_api_strings.cpp` | `1980745fc3598a349a4fbd6dd247d2a81106f2d6` |

`core/src/` 的两级目录是**刻意保留**的：这些 `.cpp` 用 `#include "../../vl53l0x_api.h"` 引头文件，
保持布局就不用改它们的一行。

## 与上游的差异（只有这一处）

- **`vl53l0x_i2c_platform.h` 已替换**为 ESP-IDF 版。原件是 Adafruit 私有的 Arduino 封装声明
  （`#include "Arduino.h"`/`"Wire.h"`，`VL53L0X_write_multi(TwoWire*)`…），ST 核心从不调用它们。
  本项目只需它给 `VL53L0X_Dev_t` 里的 `TwoWire* i2c` 字段一个类型：定义成 `struct i2c_master_dev_t`，
  `Dev->i2c` 即 `i2c_master_dev_handle_t`。
- Adafruit 自己的 `src/platform/src/vl53l0x_platform.cpp` / `vl53l0x_i2c_comms.cpp`（Arduino Wire 实现）**未收录**；
  平台契约的 ESP-IDF 实现在上级目录 `../vl53l0x_platform.cc`（+ `../tof_i2c_bus.{h,cc}`）。

## 使用时要知道的 API 行为（读源码核对，设计 §5 ① ②）

1. **GPIO 极性**：`VL53L0X_SetGpioConfig(…, Polarity)` 写 `GPIO_HV_MUX_ACTIVE_HIGH`(0x84) bit4：
   `VL53L0X_INTERRUPTPOLARITY_LOW` → bit4=0 → GPIO1 **低有效**；`…HIGH` → bit4=1。配模块板载 47 kΩ 上拉 → ESP32 下降沿触发。
2. **阈值 > 255 mm 会换掉时序预算**：`VL53L0X_CheckAndLoadInterruptSettings()` 在阈值模式下只要低/高阈值任一 > 255 mm，
   就在 `StartMeasurement` 时灌入 `InterruptThresholdSettings` 整表（覆盖 0x51/52、0x70~72 等 = 测距配置），
   20 ms 高速预算会被冲掉。**两个阈值都 ≤ 255 mm 即不触发**。
3. **timing budget 下限 20000 µs**（`vl53l0x_api_core.cpp` `cMinTimingBudgetMicroSeconds`）。
4. `VL53L0X_SetInterruptThresholds` 的 FixPoint1616 = `mm << 16`，寄存器值 = `>> 17`（FW 再 ×2）。
5. ECE：本版 API 无显式 ECE 处理（`SYSTEM__RANGE_CONFIG` 仅由 `SetRangeFractionEnable` 触碰）；
   阈值模式的调参由第 2 条的整表完成。

## 许可证

上游各文件头均保留原版权声明；`library.properties` 标 `license=BSD`。STMicroelectronics 原文如下
（Adafruit 对其改动部分同样以 BSD-3-Clause 发布）：

```
Copyright 2015/2016, STMicroelectronics International N.V.
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:
  * Redistributions of source code must retain the above copyright
    notice, this list of conditions and the following disclaimer.
  * Redistributions in binary form must reproduce the above copyright
    notice, this list of conditions and the following disclaimer in the
    documentation and/or other materials provided with the distribution.
  * Neither the name of STMicroelectronics nor the
    names of its contributors may be used to endorse or promote products
    derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE, AND
NON-INFRINGEMENT OF INTELLECTUAL PROPERTY RIGHTS ARE DISCLAIMED.
IN NO EVENT SHALL STMICROELECTRONICS INTERNATIONAL N.V. BE LIABLE FOR ANY
DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND
ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

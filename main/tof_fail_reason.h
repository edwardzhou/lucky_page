// tof_fail_reason.h —— VL53L0X「为何未就绪」归因纯函数（不碰硬件，可上片上单测宿主）
//
// 为什么需要它（评审 2026-12-03-tof-not-ready-verification）：
//   启动链失败时日志只有一句「PerformRefSpadManagement -7」，页面只有「未就绪」三个字，分不清
//   ① 总线（接线/供电/上拉）  ② 芯片在测量启动后被复位（模块供电带不动激光脉冲）  ③ 芯片内部不跑测距（模块损坏）。
//   `tof diag` 真机找到了可测的判据：DataInit 成功后 0x0A(中断配置)=0x04、0x24(调优表)=0x01；
//   失败后若这两处都回到上电默认值 0x00 → 芯片在两次读数之间经历过复位。
//   本函数把这个判据做成纯函数，串口 `tof`、启动日志、`GET /api/tof` 与页面 chip 共用同一口径。
#pragma once

#include <cstdint>

enum class TofFailReason {
    kOk = 0,             ///< 没有失败（就绪）
    kResetInMeasure,     ///< 芯片在测量启动后被复位（寄存器回到上电默认值）→ 模块供电带不动激光脉冲
    kMeasureStall,       ///< 寄存器完好但等不到测量完成 → 芯片内部不跑测距（模块损坏）
    kBus,                ///< I2C 读不到 / 事务失败 → 接线、上拉、供电（不是测距问题）
    kOther,              ///< 其它初始化错误
};

/// 启动链失败后的归因。
/// @param data_init_ok  DataInit 是否成功过（只有它成功过，0x0A 才会被写成 0x04，"回到 0x00"才说明复位）
/// @param st            失败那一步的 ST API 错误码（0 = 没失败）
/// @param read_ok       失败后两处寄存器是否读到了
/// @param irq_cfg       0x0A SYSTEM__INTERRUPT_CONFIG_GPIO 的读数（DataInit 后 = 0x04；上电默认 0x00）
/// @param reg_tuning    0x24 的读数（调优表写入 0x01；上电默认 0x00）
TofFailReason TofClassifyStartFailure(bool data_init_ok, int st, bool read_ok, uint8_t irq_cfg,
                                      uint8_t reg_tuning);

/// 完整说明（串口 `tof` / 启动日志用），不回空串
const char* TofFailReasonText(TofFailReason r);
/// 页面 chip 用的短语（不含处置建议），不回空串；四种失败原因互不相同
const char* TofFailReasonShort(TofFailReason r);

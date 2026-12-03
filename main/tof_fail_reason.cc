// tof_fail_reason.cc —— 见 tof_fail_reason.h
#include "tof_fail_reason.h"

namespace {
constexpr int kSTimeOut = -7;            // VL53L0X_ERROR_TIME_OUT：等不到测量完成
constexpr int kSControlInterface = -20;  // VL53L0X_ERROR_CONTROL_INTERFACE：I2C 事务失败
}  // namespace

TofFailReason TofClassifyStartFailure(bool data_init_ok, int st, bool read_ok, uint8_t irq_cfg,
                                      uint8_t reg_tuning) {
    if (st == 0) return TofFailReason::kOk;
    if (!read_ok) return TofFailReason::kBus;
    // DataInit 成功过，两处却被写回上电默认值 → 只能是芯片复位了（寄存器不会自己变回去）
    if (data_init_ok && irq_cfg == 0x00 && reg_tuning == 0x00) return TofFailReason::kResetInMeasure;
    if (st == kSControlInterface) return TofFailReason::kBus;
    if (st == kSTimeOut) return TofFailReason::kMeasureStall;
    return TofFailReason::kOther;
}

const char* TofFailReasonText(TofFailReason r) {
    switch (r) {
        case TofFailReason::kOk:
            return "正常";
        case TofFailReason::kResetInMeasure:
            return "芯片在测量启动后被复位（寄存器回到上电默认值）→ 模块供电带不动激光脉冲："
                   "模块 VIN 就近加 100 µF、换短粗供电线/独立电源并共地；仍复位则换模块（串口 tof diag 可复测）";
        case TofFailReason::kMeasureStall:
            return "芯片不复位、总线也通，但测量从不完成 → 模块内部测距核心故障，换模块（串口 tof diag 可复测）";
        case TofFailReason::kBus:
            return "I2C 读不到/事务失败 → 查模块 VIN 供电、SDA/SCL/GND 接线与上拉（串口 tof scan / tof diag）";
        case TofFailReason::kOther:
        default:
            return "其它初始化错误（看启动日志 TofFall；串口 tof diag 可复测）";
    }
}

const char* TofFailReasonShort(TofFailReason r) {
    switch (r) {
        case TofFailReason::kOk:
            return "正常";
        case TofFailReason::kResetInMeasure:
            return "测量中复位·查模块供电";
        case TofFailReason::kMeasureStall:
            return "测量不完成·模块故障";
        case TofFailReason::kBus:
            return "总线故障·查接线供电";
        case TofFailReason::kOther:
        default:
            return "初始化失败";
    }
}

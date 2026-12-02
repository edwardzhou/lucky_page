// ST VL53L0X API 平台层 —— ESP-IDF i2c_master 实现（lucky-page，2026-12-02）
//
// 对应 ST 原包里的 vl53l0x_platform.c / Adafruit 的 vl53l0x_platform.cpp：实现
// tof/vl53l0x_api/vl53l0x_platform.h 声明的 12 个函数，ST 核心（vl53l0x_api*.cpp）只认这些。
// 本文件只做"寄存器 ↔ I2C 事务"的搬运：大端序拼装、count 上限、错误码映射，不含任何判定逻辑。
// 字节序：VL53L0X 多字节寄存器一律高字节在前（手册 §3），与 ST/Adafruit 一致。
#include "vl53l0x_platform.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "vl53l0x_api.h"
#include "tof/tof_i2c_bus.h"

namespace {

// 与 ST/Adafruit 的 VL53L0X_MAX_I2C_XFER_SIZE 一致（栈缓冲 1 + 64 字节，任务栈可承受）
constexpr uint32_t kMaxXfer = 64;

VL53L0X_Error ToStatus(int32_t e) {
    return e == 0 ? VL53L0X_ERROR_NONE : VL53L0X_ERROR_CONTROL_INTERFACE;
}

inline bool DevOk(VL53L0X_DEV Dev) { return Dev != nullptr && Dev->i2c != nullptr; }

}  // namespace

extern "C" {

// ST 原包这里就是空实现（todo mutex acquire）。本项目所有对传感器的访问都由 TofSensor
// 的互斥锁串行化，PAL 单次读写的原子性由 i2c_master 驱动的事务锁保证，这里保持无锁。
VL53L0X_Error VL53L0X_LockSequenceAccess(VL53L0X_DEV Dev) {
    (void)Dev;
    return VL53L0X_ERROR_NONE;
}

VL53L0X_Error VL53L0X_UnlockSequenceAccess(VL53L0X_DEV Dev) {
    (void)Dev;
    return VL53L0X_ERROR_NONE;
}

VL53L0X_Error VL53L0X_WriteMulti(VL53L0X_DEV Dev, uint8_t index, uint8_t* pdata,
                                 uint32_t count) {
    if (!DevOk(Dev) || pdata == nullptr || count >= kMaxXfer) return VL53L0X_ERROR_INVALID_PARAMS;
    uint8_t buf[kMaxXfer + 1];
    buf[0] = index;
    memcpy(&buf[1], pdata, count);
    return ToStatus(tof_i2c::Write(Dev->i2c, buf, count + 1));
}

VL53L0X_Error VL53L0X_ReadMulti(VL53L0X_DEV Dev, uint8_t index, uint8_t* pdata,
                                uint32_t count) {
    if (!DevOk(Dev) || pdata == nullptr || count == 0 || count >= kMaxXfer)
        return VL53L0X_ERROR_INVALID_PARAMS;
    return ToStatus(tof_i2c::WriteRead(Dev->i2c, &index, 1, pdata, count));
}

VL53L0X_Error VL53L0X_WrByte(VL53L0X_DEV Dev, uint8_t index, uint8_t data) {
    return VL53L0X_WriteMulti(Dev, index, &data, 1);
}

VL53L0X_Error VL53L0X_WrWord(VL53L0X_DEV Dev, uint8_t index, uint16_t data) {
    if (!DevOk(Dev)) return VL53L0X_ERROR_INVALID_PARAMS;
    uint8_t buf[2] = {static_cast<uint8_t>(data >> 8), static_cast<uint8_t>(data & 0xFF)};
    return VL53L0X_WriteMulti(Dev, index, buf, 2);
}

VL53L0X_Error VL53L0X_WrDWord(VL53L0X_DEV Dev, uint8_t index, uint32_t data) {
    if (!DevOk(Dev)) return VL53L0X_ERROR_INVALID_PARAMS;
    uint8_t buf[4] = {static_cast<uint8_t>(data >> 24), static_cast<uint8_t>((data >> 16) & 0xFF),
                      static_cast<uint8_t>((data >> 8) & 0xFF), static_cast<uint8_t>(data & 0xFF)};
    return VL53L0X_WriteMulti(Dev, index, buf, 4);
}

VL53L0X_Error VL53L0X_RdByte(VL53L0X_DEV Dev, uint8_t index, uint8_t* data) {
    if (data == nullptr) return VL53L0X_ERROR_INVALID_PARAMS;
    return VL53L0X_ReadMulti(Dev, index, data, 1);
}

VL53L0X_Error VL53L0X_RdWord(VL53L0X_DEV Dev, uint8_t index, uint16_t* data) {
    if (data == nullptr) return VL53L0X_ERROR_INVALID_PARAMS;
    uint8_t buf[2] = {0, 0};
    VL53L0X_Error st = VL53L0X_ReadMulti(Dev, index, buf, 2);
    if (st == VL53L0X_ERROR_NONE) *data = static_cast<uint16_t>((buf[0] << 8) | buf[1]);
    return st;
}

VL53L0X_Error VL53L0X_RdDWord(VL53L0X_DEV Dev, uint8_t index, uint32_t* data) {
    if (data == nullptr) return VL53L0X_ERROR_INVALID_PARAMS;
    uint8_t buf[4] = {0, 0, 0, 0};
    VL53L0X_Error st = VL53L0X_ReadMulti(Dev, index, buf, 4);
    if (st == VL53L0X_ERROR_NONE) {
        *data = (static_cast<uint32_t>(buf[0]) << 24) | (static_cast<uint32_t>(buf[1]) << 16) |
                (static_cast<uint32_t>(buf[2]) << 8) | static_cast<uint32_t>(buf[3]);
    }
    return st;
}

// 读-改-写：与 ST/Adafruit 相同，两次独立事务（无并发写者：TofSensor 串行化）
VL53L0X_Error VL53L0X_UpdateByte(VL53L0X_DEV Dev, uint8_t index, uint8_t AndData,
                                 uint8_t OrData) {
    uint8_t data = 0;
    VL53L0X_Error st = VL53L0X_RdByte(Dev, index, &data);
    if (st != VL53L0X_ERROR_NONE) return st;
    data = static_cast<uint8_t>((data & AndData) | OrData);
    return VL53L0X_WrByte(Dev, index, data);
}

// ST 建议 ~5 ms / Adafruit 忙等 250 nop。只在校准/单次测距的完成轮询里被调用
// （热路径是中断驱动，不经过这里）；FREERTOS_HZ=1000 → 1 ms 粒度，让出 CPU 不占总线。
VL53L0X_Error VL53L0X_PollingDelay(VL53L0X_DEV Dev) {
    (void)Dev;
    vTaskDelay(pdMS_TO_TICKS(1));
    return VL53L0X_ERROR_NONE;
}

}  // extern "C"

/*******************************************************************************
 * ESP-IDF 移植版（lucky-page，2026-12-02）—— 本目录里**唯一**被修改的文件。
 *
 * 原件来自 Adafruit_VL53L0X（src/vl53l0x_i2c_platform.h），依赖 Arduino.h / Wire.h，
 * 声明 VL53L0X_write_multi 等 Adafruit 私有 I2C 封装。ST 核心（vl53l0x_api*.cpp）从不
 * 调用这些函数，只有 Adafruit 自己的 vl53l0x_platform.cpp 用；本项目的平台层
 * （../vl53l0x_platform.cc + ../tof_i2c_bus.cc）直接对接 esp_driver_i2c，不需要它们。
 *
 * vl53l0x_platform.h 只从这里要一样东西：VL53L0X_Dev_t 里的 `TwoWire* i2c` 字段类型
 * （Adafruit 加的 Arduino 总线对象指针）。把 TwoWire 定义成 i2c_master 设备句柄所指的
 * 结构体，Dev->i2c 就恰好是 i2c_master_dev_handle_t，ST 平台层按句柄收发。
 ******************************************************************************/
#pragma once

#include "driver/i2c_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct i2c_master_dev_t TwoWire;

#ifdef __cplusplus
}
#endif

// tof_i2c_bus.h —— VL53L0X 的 I2C 总线/设备句柄管理（lucky-page 自有，不属于 ST API 契约）
//
// 为什么单独一层：ST 平台层（vl53l0x_platform.cc）只做"寄存器 ↔ 事务"的搬运，不该知道
// 总线怎么建、怎么拆、失败怎么计数；驱动层 TofSensor 也不该直接碰 i2c_master 句柄。
// IDF 6.1 已删掉总线级带地址的 i2c_master_transmit()，只剩设备句柄版，故这里建两条句柄：
// 总线（项目里唯一的 I2C 主机）+ 设备（地址 0x29）。
#pragma once

#include <cstdint>

#include "driver/i2c_master.h"
#include "esp_err.h"

namespace tof_i2c {

/// 建总线 + 建设备句柄 + 探测地址。设备不在总线上 → ESP_ERR_NOT_FOUND / ESP_ERR_TIMEOUT，
/// 且**不留任何半成品**（句柄已回收）。重复调用（总线已存在）→ ESP_ERR_INVALID_STATE。
esp_err_t Open(int sda_gpio, int scl_gpio, uint32_t hz, uint8_t addr7,
               i2c_master_dev_handle_t* out_dev);

/// 只建总线（不探测、不建设备句柄）—— 供 `tof scan` 全地址扫描用
esp_err_t OpenBus(int sda_gpio, int scl_gpio, uint32_t hz);
/// 在已建总线上探测某 7 位地址（ESP_OK = 有应答）
esp_err_t Probe(uint8_t addr7);
/// 在已建总线上建设备句柄
esp_err_t AddDevice(uint8_t addr7, uint32_t hz, i2c_master_dev_handle_t* out);
/// 删除设备句柄
void RemoveDevice(i2c_master_dev_handle_t dev);
/// 只删总线（设备句柄必须已删）
void CloseBus();

/// 删设备句柄 + 删总线（幂等；传 nullptr 只删总线）
void Close(i2c_master_dev_handle_t dev);

/// 单次写事务（寄存器地址 + 数据一起发）。超时/NACK 后自动重发（最多 3 次，间隔 3 ms）；
/// 只有全部失败才返回错误并计入 Errors()（被吸收的重发计入 Retries()）
esp_err_t Write(i2c_master_dev_handle_t dev, const uint8_t* data, size_t len);

/// 写后读（先发寄存器地址，再重复起始读 len 字节）。同样带事务级重试
esp_err_t WriteRead(i2c_master_dev_handle_t dev, const uint8_t* tx, size_t tx_len, uint8_t* rx,
                   size_t rx_len);

/// 上电以来 I2C 事务失败累计（3 次重试都失败才算一次；串口 `tof` / `GET /api/tof` 诊断用；持续增长 = 接线/供电问题）
uint32_t Errors();
/// 上电以来被重试吸收的事务毛刺累计（>0 说明总线处于临界：速率/线材/上拉余量不够）
uint32_t Retries();

/// 总线恢复（SCL 被从机拉死时 9 个时钟解锁）。总线未建 → ESP_ERR_INVALID_STATE。
esp_err_t Reset();

/// 总线是否已建
bool Ready();

}  // namespace tof_i2c

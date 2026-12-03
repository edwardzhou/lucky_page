// tof_i2c_bus.cc —— 见 tof_i2c_bus.h
#include "tof/tof_i2c_bus.h"

#include <atomic>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace tof_i2c {

namespace {
// 单次事务超时：400 kHz 下 64 字节 ≈ 1.5 ms，50 ms 足够宽裕；真超时说明总线挂死，由调用方降级
constexpr int kXferTimeoutMs = 50;
// 探测超时：地址无应答时驱动立即返回 ESP_ERR_NOT_FOUND，不会等满
constexpr int kProbeTimeoutMs = 50;
// 事务级重试：2026-12-03 真机 —— 同一模块、同一固件，昨晚 50 kHz 连续数分钟 0 失败，今早每一步初始化都有
// 一定概率 NACK/超时（ST API 把它映射成 -20 CONTROL_INTERFACE），而 10 kHz 软件 I2C 连探 3/3 全 ACK：
// 硬件 I2C 在 50 kHz 下处于**临界**（温度/线材/电平转换器边缘都能让临界点漂移）。
// 对读事务重发是幂等的；写事务重发对本器件也安全（写的是配置/启动/清中断寄存器，重复写结果相同）。
// 只有 3 次都失败才算一次失败（错误计数不再把被吸收的毛刺算进去，另有 retries 计数可查）。
constexpr int kXferRetryMax = 3;
constexpr int kXferRetryGapMs = 3;

std::atomic<uint32_t> s_errors{0};
std::atomic<uint32_t> s_retries{0};
i2c_master_bus_handle_t s_bus = nullptr;

void Count(esp_err_t e) {
    if (e != ESP_OK) s_errors.fetch_add(1, std::memory_order_relaxed);
}
}  // namespace

bool Ready() { return s_bus != nullptr; }
uint32_t Retries() { return s_retries.load(); }

esp_err_t OpenBus(int sda_gpio, int scl_gpio, uint32_t hz) {
    if (s_bus != nullptr) return ESP_ERR_INVALID_STATE;
    i2c_master_bus_config_t bus_cfg = {};
    bus_cfg.i2c_port = -1;  // 自动选口（S3 只有一个 I2C 主机，不用指定）
    bus_cfg.sda_io_num = static_cast<gpio_num_t>(sda_gpio);
    bus_cfg.scl_io_num = static_cast<gpio_num_t>(scl_gpio);
    bus_cfg.clk_source = I2C_CLK_SRC_DEFAULT;
    bus_cfg.glitch_ignore_cnt = 7;
    bus_cfg.intr_priority = 0;
    bus_cfg.trans_queue_depth = 0;  // 只用同步事务
    // 模块板载 10 kΩ 外部上拉（原理图 R1/R2），内部上拉再并一路，抬高高电平余量
    bus_cfg.flags.enable_internal_pullup = 1;
    esp_err_t e = i2c_new_master_bus(&bus_cfg, &s_bus);
    if (e != ESP_OK) s_bus = nullptr;
    (void)hz;   // 速率在设备句柄上配置
    return e;
}

esp_err_t Probe(uint8_t addr7) {
    if (s_bus == nullptr) return ESP_ERR_INVALID_STATE;
    return i2c_master_probe(s_bus, addr7, kProbeTimeoutMs);
}

esp_err_t AddDevice(uint8_t addr7, uint32_t hz, i2c_master_dev_handle_t* out) {
    if (s_bus == nullptr || out == nullptr) return ESP_ERR_INVALID_STATE;
    i2c_device_config_t dev_cfg = {};
    dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev_cfg.device_address = addr7;
    dev_cfg.scl_speed_hz = hz;
    dev_cfg.scl_wait_us = 0;  // 0 = 用寄存器默认值
    return i2c_master_bus_add_device(s_bus, &dev_cfg, out);
}

void RemoveDevice(i2c_master_dev_handle_t dev) {
    if (s_bus != nullptr && dev != nullptr) i2c_master_bus_rm_device(dev);
}

void CloseBus() {
    if (s_bus == nullptr) return;
    i2c_master_bus_wait_all_done(s_bus, kXferTimeoutMs);
    i2c_del_master_bus(s_bus);
    s_bus = nullptr;
}

esp_err_t Open(int sda_gpio, int scl_gpio, uint32_t hz, uint8_t addr7,
               i2c_master_dev_handle_t* out_dev) {
    if (out_dev == nullptr) return ESP_ERR_INVALID_ARG;
    *out_dev = nullptr;
    esp_err_t e = OpenBus(sda_gpio, scl_gpio, hz);
    if (e != ESP_OK) return e;
    i2c_master_dev_handle_t dev = nullptr;
    e = Probe(addr7);
    if (e != ESP_OK && s_bus != nullptr) {
        // 探测失败先做一次总线复位再探：从机若把 SDA 拉死（2026-12-03 真机自愈失败的场景），
        // 新建总线本身救不回来，i2c_master_bus_reset 会打一串时钟脉冲把它释放。
        const esp_err_t r = i2c_master_bus_reset(s_bus);
        ESP_LOGW("TofI2C", "探测 0x%02X 失败 %s → 总线复位 %s后重探", addr7, esp_err_to_name(e), esp_err_to_name(r));
        e = Probe(addr7);
    }
    if (e == ESP_OK) e = AddDevice(addr7, hz, &dev);
    if (e != ESP_OK) {
        if (dev != nullptr) RemoveDevice(dev);
        CloseBus();
        return e;
    }
    *out_dev = dev;
    return ESP_OK;
}

void Close(i2c_master_dev_handle_t dev) {
    if (s_bus == nullptr) return;
    RemoveDevice(dev);
    CloseBus();
}

esp_err_t Write(i2c_master_dev_handle_t dev, const uint8_t* data, size_t len) {
    if (dev == nullptr) {
        Count(ESP_ERR_INVALID_ARG);
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t e = ESP_OK;
    for (int attempt = 1; attempt <= kXferRetryMax; ++attempt) {
        e = i2c_master_transmit(dev, data, len, kXferTimeoutMs);
        if (e == ESP_OK) {
            if (attempt > 1) s_retries.fetch_add(1, std::memory_order_relaxed);
            return ESP_OK;
        }
        if (attempt < kXferRetryMax) vTaskDelay(pdMS_TO_TICKS(kXferRetryGapMs));
    }
    Count(e);
    return e;
}

esp_err_t WriteRead(i2c_master_dev_handle_t dev, const uint8_t* tx, size_t tx_len, uint8_t* rx,
                   size_t rx_len) {
    if (dev == nullptr) {
        Count(ESP_ERR_INVALID_ARG);
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t e = ESP_OK;
    for (int attempt = 1; attempt <= kXferRetryMax; ++attempt) {
        e = i2c_master_transmit_receive(dev, tx, tx_len, rx, rx_len, kXferTimeoutMs);
        if (e == ESP_OK) {
            if (attempt > 1) s_retries.fetch_add(1, std::memory_order_relaxed);
            return ESP_OK;
        }
        if (attempt < kXferRetryMax) vTaskDelay(pdMS_TO_TICKS(kXferRetryGapMs));
    }
    Count(e);
    return e;
}

uint32_t Errors() { return s_errors.load(std::memory_order_relaxed); }

esp_err_t Reset() {
    if (s_bus == nullptr) return ESP_ERR_INVALID_STATE;
    return i2c_master_bus_reset(s_bus);
}

}  // namespace tof_i2c

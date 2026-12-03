// TofSensor 实现 —— 见 tof_sensor.h。ST API 调用顺序对齐 Adafruit_VL53L0X::begin() + configSensor(HIGH_SPEED)；
// 平台契约见 ../vl53l0x_platform.cc；API 行为核对结论见 vl53l0x_api/README.md。
#include "tof/tof_sensor.h"

#include <inttypes.h>
#include <string.h>

#include "esp_log.h"
#include "tof/tof_i2c_bus.h"
#include "tof_fail_reason.h"
#include "vl53l0x_api.h"
#include "vl53l0x_platform.h"

// 日志 TAG 与 kLogTag 同源（串口 `tof debug` 用 esp_log_level_set(kLogTag) 切级别）
#define TAG TofSensor::kLogTag

// kDefaults 的字段顺序坑：TofFallParams 是 threshold/confirm/cooldown/trigger/**near** —— near 是第 5 个。
// 2026-12-02 真机：初始化漏了它 → default.near_mm=0，"恢复默认"把窗口变成 0~500 mm。这里逐项锁死。
static_assert(TofSensor::kDefaults.near_mm == TOF_NEAR_MM, "TofSensor::kDefaults.near_mm 必须等于 TOF_NEAR_MM（第 5 个字段）");
static_assert(TofSensor::kDefaults.threshold_mm == TOF_THRESHOLD_MM, "TOF 出厂外边界必须等于 TOF_THRESHOLD_MM");
static_assert(TofSensor::kDefaults.confirm_frames == TOF_CONFIRM_FRAMES,
              "TOF 出厂确认帧数必须等于 TOF_CONFIRM_FRAMES");
static_assert(TofSensor::kDefaults.cooldown_ms == TOF_COOLDOWN_MS, "TOF 出厂冷却必须等于 TOF_COOLDOWN_MS");
static_assert(TofSensor::kDefaults.trigger == (TOF_TRIGGER_DEFAULT != 0),
              "TOF 出厂触发开关必须等于 TOF_TRIGGER_DEFAULT");
static_assert(TofSensor::kDefaults.gap_merge_ms == TOF_GAP_MERGE_MS, "TofSensor::kDefaults.gap_merge_ms 必须等于 TOF_GAP_MERGE_MS（第 6 个字段）");
static_assert(TofSensor::kDefaults.min_sig_x100 == TOF_MIN_SIG_X100, "TofSensor::kDefaults.min_sig_x100 必须等于 TOF_MIN_SIG_X100（第 7 个字段）");
// 板级量程宏与纯函数 TofFrameTrusted 的常量必须是同一组数（判定统一走纯函数）
static_assert(TOF_RANGE_MIN_VALID_MM == kTofRangeMinValidMm && TOF_RANGE_MAX_VALID_MM == kTofRangeMaxValidMm,
              "TOF_RANGE_MIN/MAX_VALID_MM 必须与 tof_fall_filter.h 的 kTofRangeMin/MaxValidMm 一致");

namespace {

// Adafruit configSensor(VL53L0X_SENSE_HIGH_SPEED) 的门限（FixPoint1616 = 值 × 65536）
// 回波率门限：Adafruit 默认 0.25 Mcps，但 2026-12-02 真机在 20~50 cm 对小物体（钥匙/瓶盖）实测回波只有
// 0.1~0.3 Mcps → 大量有效距离被判"无目标"（返回 0/8191）。降到 0.1 Mcps 换检出率（σ 门限保持 32 mm 防跳点）
constexpr FixPoint1616_t kSignalRateMinFp = 6554;     // 回波 ≥ 0.1 Mcps
constexpr FixPoint1616_t kSigmaMaxFp = 32u << 16;     // σ ≤ 32 mm
const char* RangeStatusName(int s) {
    switch (s) {
        case 0: return "有效";
        case 1: return "SIG_FAIL 回波弱";
        case 2: return "SIG_FAIL 环境光强";
        case 3: return "MIN_RANGE 过近";
        case 4: return "PHASE_OUT_OF_BOUNDS";
        case 5: return "SIG_FAIL(硬件)";
        case 6: return "WRAP_AROUND_CHECK_FAIL";
        default: return "未知";
    }
}

/// ST API 一步调用：失败打 W（含步骤名）并原样返回错误码 —— 供 Start 的链式检查使用
VL53L0X_Error Step(const char* name, VL53L0X_Error st) {
    if (st != VL53L0X_ERROR_NONE) {
        ESP_LOGW(TofSensor::kLogTag, "VL53L0X %s 失败（错误码 %d）", name, static_cast<int>(st));
    }
    return st;
}

}  // namespace

/// ST API 的设备句柄 + I2C 设备句柄（堆分配：VL53L0X_Dev_t 含 LLData，数百字节，不放任务栈）
struct TofSensor::Impl {
    VL53L0X_Dev_t dev{};
    i2c_master_dev_handle_t i2c = nullptr;
    VL53L0X_DeviceInfo_t info{};
    bool measuring = false;
};

// ============================================================================
// ISR：只做时间戳 + 入队（ISR 里不判定、不打日志、不做 I2C）
// ============================================================================
void IRAM_ATTR TofSensor::Isr(void* arg) {
    auto* self = static_cast<TofSensor*>(arg);
    const int64_t now = esp_timer_get_time();
    self->interrupts_.fetch_add(1, std::memory_order_relaxed);
    self->int_level_.store(gpio_get_level(TOF_INT_GPIO), std::memory_order_relaxed);
    Edge e{};
    e.t_us = now;
    e.kind = 0;
    BaseType_t woken = pdFALSE;
    if (xQueueSendFromISR(self->queue_, &e, &woken) != pdTRUE) {
        self->overflow_.fetch_add(1, std::memory_order_relaxed);
    }
    if (woken == pdTRUE) portYIELD_FROM_ISR();
}

// ============================================================================
// 启动 / 回收
// ============================================================================
bool TofSensor::Start(const TofFallParams& params) {
    if (ready_.load()) return true;
    cal_fallback_.store(false);   // 每次启动重新判定

    // ⓪-a 先硬复位传感器（XSHUT 接 G18；悬空时 TOF_XSHUT_GPIO<0 空操作）：
    //     模块卡死/半初始化时只有断电或拉 XSHUT 能恢复，而 VIN 常电、ESP32 复位不会复位它
    HardwareReset();

    // ⓪ Settings 里可能是继承自别的固件/手改的坏值 → 再校验一次，非法回落板级默认
    TofFallParams p = params;
    const TofParamIssue issue = TofParamsCheck(p);
    if (issue != TofParamIssue::kOk) {
        if (p.threshold_mm != kDefaults.threshold_mm || p.confirm_frames != kDefaults.confirm_frames ||
            p.cooldown_ms != kDefaults.cooldown_ms) {
            ESP_LOGW(TAG, "保存的 TOF 参数非法（阈值 %d mm / 连续 %d 帧 / 冷却 %d ms：%s），回落板级默认",
                     p.threshold_mm, p.confirm_frames, p.cooldown_ms, TofParamIssueText(issue));
        }
        p = kDefaults;
    }

    impl_ = std::make_unique<Impl>();

    // ① I2C 总线 + 设备句柄 + 探测 0x29（不在总线上 → ESP_ERR_NOT_FOUND，功能关闭）
    esp_err_t e = tof_i2c::Open(TOF_I2C_SDA_GPIO, TOF_I2C_SCL_GPIO, TOF_I2C_HZ, TOF_I2C_ADDR, &impl_->i2c);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "I2C 总线/设备 0x%02X 探测失败: %s（SDA=G%d SCL=G%d；TOF 不可用，不影响抽奖/打印）",
                 TOF_I2C_ADDR, esp_err_to_name(e), static_cast<int>(TOF_I2C_SDA_GPIO),
                 static_cast<int>(TOF_I2C_SCL_GPIO));
        impl_.reset();
        fail_reason_.store(static_cast<int>(TofFailReason::kBus));   // 0x29 都探不到：总线/供电/接线
        return false;
    }
    VL53L0X_DEV dev = &impl_->dev;
    dev->I2cDevAddr = TOF_I2C_ADDR;
    dev->i2c = impl_->i2c;   // 平台层只认这个句柄（vl53l0x_i2c_platform.h 把 TwoWire 定义成 i2c_master_dev_t）
    dev->comms_speed_khz = TOF_I2C_HZ / 1000;

    // ② ST API 初始化链（Adafruit begin() 同序）+ HIGH_SPEED 门限 + 20 ms 预算 + 阈值中断（低有效）
    uint32_t spad_count = 0;
    uint8_t is_aperture = 0, vhv = 0, phase = 0;
    VL53L0X_Error st = VL53L0X_ERROR_NONE;
    bool data_init_ok = false;
    do {
        if ((st = Step("DataInit", VL53L0X_DataInit(dev))) != VL53L0X_ERROR_NONE) break;
        data_init_ok = true;
        if ((st = Step("GetDeviceInfo", VL53L0X_GetDeviceInfo(dev, &impl_->info))) != VL53L0X_ERROR_NONE) break;
        // ⚠ 型号在 ProductType（0xC0 读出的字节）；ProductId 是 check_part_used 填的字符串 "VL53L0X"，
        //   取 ProductId[0] 会得到 'V' = 0x56 —— 2026-12-02 真机就踩了这个（误判成模块坏，实际是自己读错字段）。
        model_id_ = static_cast<uint8_t>(impl_->info.ProductType);
        rev_major_ = impl_->info.ProductRevisionMajor;
        rev_minor_ = impl_->info.ProductRevisionMinor;
        if (model_id_ != TOF_MODEL_ID) {
            ESP_LOGW(TAG, "型号寄存器 0x%02X ≠ 0x%02X（不是 VL53L0X 或 I2C 线噪声）→ TOF 不可用",
                     model_id_, TOF_MODEL_ID);
            st = VL53L0X_ERROR_INVALID_PARAMS;
            break;
        }
        if (rev_major_ != 1 || rev_minor_ != 1) {
            ESP_LOGW(TAG, "VL53L0X 版本 %d.%d（Adafruit 期望 1.1），继续", rev_major_, rev_minor_);
        }
        if ((st = Step("StaticInit", VL53L0X_StaticInit(dev))) != VL53L0X_ERROR_NONE) break;
        if ((st = Step("PerformRefSpadManagement",
                       VL53L0X_PerformRefSpadManagement(dev, &spad_count, &is_aperture))) != VL53L0X_ERROR_NONE) {
            // SPAD 校准失败**不致命**：Adafruit 的 begin() 同样不因此中止；继续用 StaticInit 的默认 SPAD 设置，
            // 精度略降但能测距（2026-12-02 真机：该模块 SPAD 校准时好时坏，中止会让 TOF 整个不可用）
            ESP_LOGW(TAG, "SPAD 校准失败（错误码 %d，I2C 失败累计 %u）→ 用默认 SPAD 继续", static_cast<int>(st),
                     tof_i2c::Errors());
            st = VL53L0X_ERROR_NONE;
        }
        // 参考校准（VHV/相位）：2026-12-03 真机出现过 SPAD 与 Ref 两步同时瞬间报 -20（CONTROL_FAIL），
        // 退避重试 60 次（每 60 s）全部失败 → TOF 整天不可用。先原地重试 3 次；仍失败则**用默认校准值继续**
        // （DataInit 已装入出厂校准；精度略降，但"能测距 + ⚠ 标记"好过"整天未就绪"—— 规则 7 降级不 abort）。
        for (int attempt = 1; attempt <= 3; ++attempt) {
            st = VL53L0X_PerformRefCalibration(dev, &vhv, &phase);
            if (st == VL53L0X_ERROR_NONE) break;
            ESP_LOGW(TAG, "参考校准第 %d/3 次失败（错误码 %d，I2C 失败累计 %u）", attempt, static_cast<int>(st),
                     tof_i2c::Errors());
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        if (st != VL53L0X_ERROR_NONE) {
            ESP_LOGE(TAG, "参考校准 3 次均失败（错误码 %d）→ ⚠ 用默认校准值继续（精度可能略降）；环境探针见下一行",
                     static_cast<int>(st));
            EnvironmentProbe(dev);
            cal_fallback_ = true;
            st = VL53L0X_ERROR_NONE;
        }
        if ((st = Step("LimitCheck sigma en",
                       VL53L0X_SetLimitCheckEnable(dev, VL53L0X_CHECKENABLE_SIGMA_FINAL_RANGE, 1))) !=
            VL53L0X_ERROR_NONE) {
            break;
        }
        if ((st = Step("LimitCheck signal en",
                       VL53L0X_SetLimitCheckEnable(dev, VL53L0X_CHECKENABLE_SIGNAL_RATE_FINAL_RANGE, 1))) !=
            VL53L0X_ERROR_NONE) {
            break;
        }
        if ((st = Step("LimitCheck signal val",
                       VL53L0X_SetLimitCheckValue(dev, VL53L0X_CHECKENABLE_SIGNAL_RATE_FINAL_RANGE,
                                                  kSignalRateMinFp))) != VL53L0X_ERROR_NONE) {
            break;
        }
        if ((st = Step("LimitCheck sigma val",
                       VL53L0X_SetLimitCheckValue(dev, VL53L0X_CHECKENABLE_SIGMA_FINAL_RANGE, kSigmaMaxFp))) !=
            VL53L0X_ERROR_NONE) {
            break;
        }
        if ((st = Step("TimingBudget", VL53L0X_SetMeasurementTimingBudgetMicroSeconds(dev, TOF_TIMING_BUDGET_US))) !=
            VL53L0X_ERROR_NONE) {
            break;
        }
        if ((st = Step("DeviceMode", VL53L0X_SetDeviceMode(dev, VL53L0X_DEVICEMODE_CONTINUOUS_RANGING))) !=
            VL53L0X_ERROR_NONE) {
            break;
        }
        // 每帧中断（NEW_MEASURE_READY）：窗口判定（20～50 cm 这类 >255 mm 的窗口）只能放软件里做，
        // 硬件阈值中断的上限是 255 mm（超了 ST API 会整表覆盖 20 ms 时序预算）
        if ((st = Step("GpioConfig",
                       VL53L0X_SetGpioConfig(dev, 0, VL53L0X_DEVICEMODE_CONTINUOUS_RANGING,
                                             VL53L0X_GPIOFUNCTIONALITY_NEW_MEASURE_READY,
                                             VL53L0X_INTERRUPTPOLARITY_LOW))) != VL53L0X_ERROR_NONE) {
            break;
        }
    } while (false);
    if (st != VL53L0X_ERROR_NONE) {
        ESP_LOGW(TAG, "VL53L0X 初始化失败（I2C 失败累计 %u）→ TOF 不可用，不影响抽奖/打印",
                 tof_i2c::Errors());
        // 归因（纯函数 TofClassifyStartFailure）：读两处"DataInit 之后必然被改写"的寄存器 ——
        // 都回到上电默认值 = 芯片在测量启动后被复位（2026-12-03 真机 tof diag 3/3 复现：模块供电带不动激光脉冲）。
        uint8_t irq_cfg = 0xFF, reg_tuning = 0xFF;
        const bool read_ok =
            VL53L0X_RdByte(dev, 0x0A, &irq_cfg) == VL53L0X_ERROR_NONE &&
            VL53L0X_RdByte(dev, 0x24, &reg_tuning) == VL53L0X_ERROR_NONE;
        const TofFailReason reason =
            TofClassifyStartFailure(data_init_ok, static_cast<int>(st), read_ok, irq_cfg, reg_tuning);
        fail_reason_.store(static_cast<int>(reason));
        if (reason != TofFailReason::kOther) {
            ESP_LOGW(TAG, "未就绪归因：%s", TofFailReasonText(reason));
        }
        // 失败也要把传感器送回干净状态，否则下一次重试会接着失败（真机：连续重试时 SPAD 一直报 -20）
        VL53L0X_StopMeasurement(dev);   // 内部把模式切回单次测距（standby）
        tof_i2c::Close(impl_->i2c);
        impl_.reset();
        return false;
    }
    fail_reason_.store(static_cast<int>(TofFailReason::kOk));   // 初始化链全过：归因清零（此后若降级，归因由降级路径自己写）

    // ③ GPIO 中断脚：输入 + 内部上拉（模块已有 47 kΩ 上拉到 VDD；内部上拉抬高高电平余量），下降沿 = GPIO1 拉低
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << TOF_INT_GPIO;
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.intr_type = GPIO_INTR_NEGEDGE;
    e = gpio_config(&io);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "INT 脚 GPIO%d 配置失败: %s（TOF 不可用）", static_cast<int>(TOF_INT_GPIO), esp_err_to_name(e));
        Teardown();
        return false;
    }
    // GPIO ISR 服务全局只能装一次；按钮/红外/W5500 也可能装过 → 容忍 INVALID_STATE
    e = gpio_install_isr_service(0);
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "GPIO ISR 服务安装失败: %s（TOF 不可用）", esp_err_to_name(e));
        Teardown();
        return false;
    }
    queue_ = xQueueCreate(kQueueLen, sizeof(Edge));
    mutex_ = xSemaphoreCreateRecursiveMutex();
    if (queue_ == nullptr || mutex_ == nullptr) {
        ESP_LOGW(TAG, "TOF 队列/互斥锁创建失败（内存不足；TOF 不可用）");
        Teardown();
        return false;
    }
    {
        Lock();
        params_ = p;
        // 自愈重启时**不重建**过滤器：TofFallFilter 的计数/统计/冷却基准都在成员里，重建会把 count 清零
        // （旧实现每次 Start 都 filter_ = TofFallFilter(p)，评审里"计数保留"的日志与实现不符）
        if (!filter_inited_) {
            filter_ = TofFallFilter(p);
            filter_.SetEventCallback([this](const TofFallEvent& ev) { OnFilterEvent(ev); });
            filter_inited_ = true;
        } else {
            filter_.SetParams(p);
        }
        Unlock();
    }
    // 先起任务再挂中断：队列里的事件永远有消费者
    if (xTaskCreate(&TofSensor::TaskEntry, "tof_fall", kTaskStack, this, kTaskPrio, &task_) != pdPASS) {
        ESP_LOGW(TAG, "TOF 任务创建失败（内存不足；TOF 不可用）");
        Teardown();
        return false;
    }
    // 无帧监督任务：与 TOF 任务**分离** —— 传感器静默或 TOF 任务本身卡死时，它仍能判停滞并请求恢复
    if (xTaskCreate(&TofSensor::WatchEntry, "tof_watch", kWatchStack, this, kTaskPrio - 1, &watch_task_) != pdPASS) {
        ESP_LOGW(TAG, "TOF 监督任务创建失败（无帧停滞不会自动恢复；其余功能不受影响）");
        watch_task_ = nullptr;
    }

    // ④ 启动背靠背连续测距（StartMeasurement 内部按阈值模式检查是否需要整表；两阈值 ≤255 → 不灌表，20 ms 预算保住）
    if (Step("StartMeasurement", VL53L0X_StartMeasurement(dev)) != VL53L0X_ERROR_NONE) {
        Teardown();
        return false;
    }
    impl_->measuring = true;

    // ⑤ 基线帧：等第一帧完成读一次。开机时已有物体在区内 → 过滤器记为序号 0（不计数），离开后才计新的一次
    //
    // ⚠ 基线帧同时是「就绪的验收」：GPIO1（新测量就绪，低有效）必须在 kBootFirstFrameTimeoutMs 内拉低。
    // 2026-12-03 真机：芯片被复位/不测距时初始化链仍可能"走完"，旧实现只打一句「基线帧读取失败」就宣布就绪，
    // 1.5 s 后被停滞看门狗打回「降级」→ 页面在"就绪/降级"之间来回跳、永远没有一帧。现在首帧不来 = 不就绪。
    bool int_dropped = false;
    for (int ms = 0; ms < kBootFirstFrameTimeoutMs && !int_dropped; ++ms) {
        int_dropped = gpio_get_level(TOF_INT_GPIO) == 0;
        if (!int_dropped) vTaskDelay(pdMS_TO_TICKS(1));
    }
    bool below0 = false;
    VL53L0X_Error s2 = int_dropped ? VL53L0X_ERROR_NONE : VL53L0X_ERROR_TIME_OUT;
    if (int_dropped) {
        VL53L0X_RangingMeasurementData_t d{};
        s2 = VL53L0X_GetRangingMeasurementData(dev, &d);
        if (s2 == VL53L0X_ERROR_NONE) {
            const int mm0 = static_cast<int>(d.RangeMilliMeter);
            // 与 ReadFrame 同一口径：状态 0 + 量程内 + 回波 ≥ 门限才算"看到"（纯函数 TofFrameTrusted）
            const int sig0_x100 = static_cast<int>(static_cast<int64_t>(d.SignalRateRtnMegaCps) * 100 / 65536);
            const bool valid0 = TofFrameTrusted(d.RangeStatus, mm0, sig0_x100, p.min_sig_x100);
            below0 = valid0 && mm0 >= p.near_mm && mm0 <= p.threshold_mm;
            Lock();
            last_mm_ = valid0 ? mm0 : 0;   // 对外：无目标 = 0（用户要求）
            last_status_ = d.RangeStatus;
            last_valid_ = valid0;
            last_sig_ = static_cast<float>(d.SignalRateRtnMegaCps) / 65536.0f;
            last_amb_ = static_cast<float>(d.AmbientRateRtnMegaCps) / 65536.0f;
            last_spads_ = d.EffectiveSpadRtnCount;
            Unlock();
        }
        s2 = (s2 == VL53L0X_ERROR_NONE) ? VL53L0X_ClearInterruptMask(dev, 0) : s2;
    }
    if (s2 != VL53L0X_ERROR_NONE) {
        // 首帧没来 / 读不到：不能算就绪。归因后直接失败（纯函数 TofClassifyStartFailure，口径与初始化失败一致）
        uint8_t irq_cfg = 0xFF, reg_tuning = 0xFF;
        const bool read_ok =
            VL53L0X_RdByte(dev, 0x0A, &irq_cfg) == VL53L0X_ERROR_NONE &&
            VL53L0X_RdByte(dev, 0x24, &reg_tuning) == VL53L0X_ERROR_NONE;
        const TofFailReason reason =
            TofClassifyStartFailure(true, static_cast<int>(s2), read_ok, irq_cfg, reg_tuning);
        fail_reason_.store(static_cast<int>(reason));
        ESP_LOGW(TAG, "首帧验收失败（GPIO1 %s；错误码 %d）→ 不宣布就绪。归因：%s",
                 int_dropped ? "已拉低但读不到数据" : "始终没拉低 = 芯片不测距", static_cast<int>(s2),
                 TofFailReasonText(reason));
        VL53L0X_StopMeasurement(dev);
        Teardown();
        return false;
    }
    {
        Lock();
        filter_.SyncInitial(esp_timer_get_time(), below0);
        Unlock();
    }

    // ⑥ 挂中断（基线之后：之前 GPIO1 若已拉低，挂上后会立刻来一个沿，读到的是当前真实帧，无害）
    e = gpio_isr_handler_add(TOF_INT_GPIO, &TofSensor::Isr, this);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "INT 脚 GPIO%d 中断注册失败: %s（TOF 不可用）", static_cast<int>(TOF_INT_GPIO),
                 esp_err_to_name(e));
        Teardown();
        return false;
    }
    handler_added_ = true;
    xQueueReset(queue_);
    // 停滞判定的起点：就绪时刻 + 最近帧 = 现在（此后 1.5 s 没有新帧才会判，2 s 守卫内不判）
    {
        const int64_t now_us = esp_timer_get_time();
        ready_since_us_.store(now_us);
        last_frame_us_.store(now_us);
    }
    ready_.store(true);
    ESP_LOGI(TAG,
             "TOF 就绪：SDA=G%d SCL=G%d INT=G%d(下降沿)，型号 0x%02X rev %d.%d，SPAD %u%s，预算 %d µs，"
             "窗口 %d~%d mm，连续 %d 帧，冷却 %d ms，合并窗口 %d ms，触发=%s；开机基线 %s（%d mm）",
             static_cast<int>(TOF_I2C_SDA_GPIO), static_cast<int>(TOF_I2C_SCL_GPIO),
             static_cast<int>(TOF_INT_GPIO), model_id_, rev_major_, rev_minor_, static_cast<unsigned>(spad_count),
             is_aperture ? "(光圈)" : "", TOF_TIMING_BUDGET_US, p.near_mm, p.threshold_mm, p.confirm_frames, p.cooldown_ms,
             p.gap_merge_ms, p.trigger ? "开" : "关", below0 ? "已有物体在区内" : "畅通", last_mm_);
    if (below0) ESP_LOGW(TAG, "开机时区内已有物体：等它离开，这一次不计（序号 0）");
    // prime：把基线读之后传感器再次拉低的 INT 清干净（否则 GPIO1 常低、没有下一个下降沿）
    ReadFrame(esp_timer_get_time());
    return true;
}

// 环境探针：校准失败时手动做一次单次测距，把传感器的"所见"打出来，让下一次失败自己说明原因
// （强光直射 → 环境光远高于平时的 ~0.05 Mcps；物体贴着 → 距离 < 30 mm；传感器不开始测量 → 单次测距也报错）。
// 探针可能把设备留在单次测距模式，Start() 随后会 SetDeviceMode(CONTINUOUS) 覆盖。
void TofSensor::EnvironmentProbe(void* devp) {
    VL53L0X_DEV dev = static_cast<VL53L0X_DEV>(devp);
    VL53L0X_RangingMeasurementData_t d{};
    const VL53L0X_Error st = VL53L0X_PerformSingleRangingMeasurement(dev, &d);
    if (st != VL53L0X_ERROR_NONE) {
        ESP_LOGW(TAG, "环境探针：单次测距失败（错误码 %d，I2C 失败累计 %u）→ 传感器不开始测量，与校准失败同源",
                 static_cast<int>(st), tof_i2c::Errors());
        // 总线都不通（-20 = CONTROL_INTERFACE = I2C 事务失败）时再往下探没有意义：
        // 每次读会走 3×50 ms 重试，100 轮能把初始化拖长 30 s（2026-12-03 真机踩到，I2C 失败累计从 11 涨到 220）。
        if (st == VL53L0X_ERROR_CONTROL_INTERFACE) {
            ESP_LOGW(TAG, "环境探针：总线层面就失败 → 跳过寄存器轨迹（查接线/供电/上拉，不是传感器内部问题）");
            return;
        }
        // 决定性探针：手动启动一次测量，逐毫秒读 **RESULT__INTERRUPT_STATUS(0x13)** 与
        // RESULT__RANGE_STATUS(0x14)，看测量到底有没有完成。
        //   0x13 bit0..2 非 0 = 有新测量（ST API 的 GetMeasurementDataReady 就看它：当 GPIO 配成
        //   NEW_SAMPLE_READY 时走中断掩码分支，要求 0x13&0x07 == 0x01；否则看 0x14 bit0）；
        //   0x13 与 0x14 都不动 = 传感器真的没测完（激光器/供电）。
        //   ⚠ 旧版这里读的是 0x54（读错寄存器），"就绪于从未"的结论不作数 —— 2026-12-03 修正。
        (void)VL53L0X_WrByte(dev, 0x00, 0x00);   // SYSTEM__MODE_START = 0（空闲）
        (void)VL53L0X_WrByte(dev, 0x0B, 0x01);   // 清「新测量就绪」：否则会读到上一次测量留下的就绪位，误判成"完成了"
        vTaskDelay(pdMS_TO_TICKS(2));
        (void)VL53L0X_WrByte(dev, 0x00, 0x01);   // 启动一次测量
        int ready_at = -1, nonzero_at = -1, reads_ok = 0, range_bit0_at = -1, read_fails = 0;
        uint8_t last13 = 0xFF, last14 = 0xFF;
        for (int ms = 0; ms < 100; ++ms) {
            uint8_t v13 = 0, v14 = 0;
            if (VL53L0X_RdByte(dev, 0x13, &v13) == VL53L0X_ERROR_NONE) {
                ++reads_ok;
                read_fails = 0;
                last13 = v13;
                if (v13 && nonzero_at < 0) nonzero_at = ms;
                if ((v13 & 0x07) != 0 && ready_at < 0) ready_at = ms;
            } else if (++read_fails >= 3) {
                ESP_LOGW(TAG, "环境探针：连续 3 次读 0x13 失败（I2C 失败累计 %u）→ 提前结束（总线问题，不是测距问题）",
                         tof_i2c::Errors());
                break;
            }
            if (VL53L0X_RdByte(dev, 0x14, &v14) == VL53L0X_ERROR_NONE) {
                last14 = v14;
                // 前 5 ms 内的"就绪"不可能是这次测量（预算 ≥ 20 ms），只可能是残留标志 → 不计
                if ((v14 & 0x01) && range_bit0_at < 0 && ms >= 5) range_bit0_at = ms;
            }
            if (ready_at >= 0) break;
            vTaskDelay(pdMS_TO_TICKS(1));
        }
        uint8_t irq_cfg = 0, irq_mask = 0;
        (void)VL53L0X_RdByte(dev, 0x0A, &irq_cfg);      // SYSTEM__INTERRUPT_CONFIG_GPIO
        (void)VL53L0X_RdByte(dev, 0x60, &irq_mask);     // SYSTEM__INTERRUPT_MASK
        ESP_LOGW(TAG,
                 "环境探针：启动测量后 100 ms 内读 0x13 %d/100 次成功 → 就绪位(0x13&0x07)于 %d ms、首个非零于 %d ms；"
                 "0x14 bit0 于 %d ms；末值 0x13=0x%02X 0x14=0x%02X（中断配置 0x0A=0x%02X 掩码 0x60=0x%02X）%s",
                 reads_ok, ready_at, nonzero_at, range_bit0_at, last13, last14, irq_cfg, irq_mask,
                 (ready_at < 0 && range_bit0_at < 0 && reads_ok > 90)
                     ? " → 两个状态位都不动 = 测量从不完成（用 tof diag 区分：供电复位 / 模块损坏）"
                     : (ready_at < 0 && range_bit0_at >= 0)
                           ? " → 测量其实完成了，只是中断状态位不符合 ST API 的期望值（0x13&0x07==0x01）→ 软件侧问题"
                           : "");
        (void)VL53L0X_WrByte(dev, 0x00, 0x00);
        (void)VL53L0X_ClearInterruptMask(dev, 0);
        return;
    }
    ESP_LOGW(TAG,
             "环境探针：状态 %d，距离 %d mm，回波 %.2f Mcps，环境光 %.2f Mcps，SPAD %d"
             "（环境光远高于平时的 ~0.05 Mcps = 强光直射；距离 < 30 mm = 有物体贴着）",
             static_cast<int>(d.RangeStatus), static_cast<int>(d.RangeMilliMeter),
             static_cast<double>(d.SignalRateRtnMegaCps) / 65536.0,
             static_cast<double>(d.AmbientRateRtnMegaCps) / 65536.0, static_cast<int>(d.EffectiveSpadRtnCount));
    (void)VL53L0X_ClearInterruptMask(dev, 0);
}

void TofSensor::HardwareReset() {
    // 用 volatile 变量避免 "1ULL << -1" 被常量折叠成 -Werror=shift-count-negative（TOF_XSHUT_GPIO 常为 -1）
    volatile int pin = TOF_XSHUT_GPIO;
    if (pin < 0) return;
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << pin;
    io.mode = GPIO_MODE_OUTPUT;
    io.pull_up_en = GPIO_PULLUP_DISABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&io);
    gpio_set_level(static_cast<gpio_num_t>(TOF_XSHUT_GPIO), 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(static_cast<gpio_num_t>(TOF_XSHUT_GPIO), 1);
    vTaskDelay(pdMS_TO_TICKS(3));   // 手册 tBOOT ≈ 1.2 ms
}

void TofSensor::Teardown() {
    ready_.store(false);
    if (task_ != nullptr) {
        vTaskDelete(task_);
        task_ = nullptr;
    }
    if (watch_task_ != nullptr) {
        vTaskDelete(watch_task_);
        watch_task_ = nullptr;
    }
    if (handler_added_) {
        gpio_isr_handler_remove(TOF_INT_GPIO);
        handler_added_ = false;
    }
    if (impl_) {
        if (impl_->measuring) {
            VL53L0X_StopMeasurement(&impl_->dev);   // 尽力而为：设备即将销毁
            impl_->measuring = false;
        }
        tof_i2c::Close(impl_->i2c);
        impl_.reset();
    }
    if (queue_ != nullptr) {
        vQueueDelete(queue_);
        queue_ = nullptr;
    }
    if (mutex_ != nullptr) {
        vSemaphoreDelete(mutex_);
        mutex_ = nullptr;
    }
}

TofSensor::TofSensor() = default;

TofSensor::~TofSensor() { Teardown(); }

// ============================================================================
// 任务：先清空队列逐个喂帧（铁律 38：到期 tick 只能在队列清空之后），再按过滤器到期时刻等待
// ============================================================================
void TofSensor::TaskEntry(void* arg) { static_cast<TofSensor*>(arg)->TaskLoop(); }

void TofSensor::TaskLoop() {
    Edge e;
    // 队列里的每一条都要**真正处理**：kind=1 是 tofsim 注入帧，kind=0 是 ISR 沿（读一帧）
    // ⚠ ISR 沿要过**读闸门**（2026-12-02 真机三层事实）：
    //   ① 不处理沿 → 帧全靠 INT 常低自愈 50 ms 轮询，只有 ~22 fps，且 tofsim 永远不通过；
    //   ② 每个沿都读 → 233 fps（20 ms 预算物理上限 50 fps）：一次拉低弹跳出多个沿；
    //   ③ 只合并"读完成前"的沿 → 仍 69 fps（= 每周期 ≈14 ms ≈ 一次 ST API 读帧的 I2C 总时长）：
    //      **每次 I2C 事务都在 INT 线上耦合出一个毛刺沿** → 立刻再读 → 再耦合，自持循环，
    //      最终 I2C 超时 → 降级。
    //   判据：两次真实「测量就绪」间隔 ≥ 时序预算 → 距上次读开始不足 kTofMinReadGapUs 的沿一律忽略。
    auto handle = [&](const Edge& ev) {
        if (ev.kind == 1) {
            FeedFrame(ev.t_us, ev.mm, ev.valid != 0);
            return;
        }
        if (ev.t_us < read_gate_us_.load()) return;   // 毛刺/重复沿：距上次读开始太近
        ReadFrame(ev.t_us);
    };
    for (;;) {
        // 每个沿 = 一帧（阈值模式下传感器每帧最多触发一次；清中断后下一帧才会再触发）
        while (xQueueReceive(queue_, &e, 0) == pdTRUE) handle(e);
        // 自愈（2026-12-02 真机踩到）：基线读之后传感器会马上再次拉低 INT，若那一下的沿丢失
        // （挂 ISR 窗口 / 队列 reset），GPIO1 就常低、再也不来下降沿 → 任务永久阻塞。
        // 这里兜底：INT 已拉低但 >50 ms 没读到新帧 → 主动读一帧并清中断。
        if (ready_.load() && !injecting_.load() && gpio_get_level(static_cast<gpio_num_t>(TOF_INT_GPIO)) == 0) {
            const int64_t now_us = esp_timer_get_time();
            if (now_us - last_frame_us_.load() > 50 * 1000) {
                ReadFrame(now_us);
                continue;
            }
        }
        int64_t deadline = -1;
        if (Lock()) {
            deadline = filter_.NextDeadlineUs();
            Unlock();
        }
        const int64_t now = esp_timer_get_time();
        if (deadline >= 0 && deadline <= now) {
            Tick();
            continue;
        }
        // ⚠ 等待上限 50 ms：自愈检查在循环顶部，若这里睡到死（portMAX_DELAY）就永远轮不到自愈
        //   （2026-12-02 真机：INT 卡低 + 无沿 → 任务永久阻塞、流式一行不出）
        TickType_t ticks = pdMS_TO_TICKS(50);
        if (deadline >= 0) {
            const int64_t wait_us = deadline - now;
            const uint32_t wait_ms = static_cast<uint32_t>((wait_us + 999) / 1000);
            if (wait_ms < 50) ticks = wait_ms == 0 ? 1 : pdMS_TO_TICKS(wait_ms);
            if (ticks == 0) ticks = 1;
        }
        // ⚠ 阻塞接收成功 = 元素**已经被取走**，必须在这里处理，不能"回到①再取"。
        //   旧写法丢弃返回值，等于把每一个唤醒任务的沿都吞掉：真实帧全靠上面 INT 常低自愈在 50 ms 粒度
        //   轮询才出得来（实测只有 ~22 fps），而 tofsim 的注入沿不会拉低 INT → 永远没人救，真机上
        //   tofsim 从来没通过（2026-12-02 评审 tof-stall-and-page-fix P4）。
        //   处理完仍回到循环顶部：先清空队列再算到期（铁律 38）。
        if (xQueueReceive(queue_, &e, ticks) == pdTRUE) handle(e);   // 超时则由"已到期"分支 tick
    }
}

// ============================================================================
// 无帧监督：独立任务，500 ms 检查一次「距最近一帧多久」
// ============================================================================
void TofSensor::WatchEntry(void* arg) { static_cast<TofSensor*>(arg)->WatchLoop(); }

void TofSensor::WatchLoop() {
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(500));
        if (!ready_.load() || injecting_.load()) continue;   // 未就绪 / tofsim 自检中不判
        const int64_t now = esp_timer_get_time();
        const int64_t last = last_frame_us_.load();
        if (!TofFrameStalled(now, last, ready_since_us_.load(), kTofStallGuardUs, kTofStallUs)) continue;
        ++stalls_;
        OnStall((now - last) / 1000);
    }
}

// 判为静默停滞：**不取锁、不做 I2C** —— TOF 任务可能正卡在 I2C/互斥锁上，这里只能标记 + 请求恢复。
void TofSensor::OnStall(int64_t age_ms) {
    if (degraded_.exchange(true)) return;   // 已在降级/自愈流程里
    ready_.store(false);
    ESP_LOGE(TAG,
             "TOF 停滞：%lld ms 没有新帧（INT 电平=%d，帧 %u，I2C 失败累计 %u）→ 传感器可能被电源跌落/总线毛刺"
             "打进不测距状态（I2C 仍应答，所以不会触发 I2C 失败降级）；准备硬复位重试。抽奖/打印/网络不受影响",
             (long long)age_ms, gpio_get_level(static_cast<gpio_num_t>(TOF_INT_GPIO)),
             static_cast<unsigned>(frames_.load()), static_cast<unsigned>(tof_i2c::Errors()));
    if (handler_added_) {
        gpio_isr_handler_remove(TOF_INT_GPIO);
        handler_added_ = false;
    }
    RequestRecoverTask();
}

// 创建一次恢复任务（Teardown + Start；Start 会先拉 XSHUT 硬复位）。并发请求只保留一个。
void TofSensor::RequestRecoverTask(uint32_t delay_ms) {
    recover_delay_ms_.store(delay_ms);
    if (recover_requested_.exchange(true)) return;
    if (xTaskCreate(&TofSensor::RecoverEntry, "tof_recover", 4608, this, kTaskPrio, nullptr) != pdPASS) {
        recover_requested_.store(false);
        ESP_LOGW(TAG, "TOF 自愈任务创建失败（保持降级；重启可恢复）");
        return;
    }
    if (TOF_XSHUT_GPIO >= 0) {
        ESP_LOGW(TAG, "TOF %u ms 后自动硬复位重试（XSHUT=G%d）", delay_ms, static_cast<int>(TOF_XSHUT_GPIO));
    } else {
        ESP_LOGW(TAG, "TOF %u ms 后软件重新初始化（本板无 XSHUT，卡死的传感器可能仍需断电）", delay_ms);
    }
}

void TofSensor::ReadFrame(int64_t t_us) {
    if (!impl_ || !ready_.load()) return;
    // 读闸门从读**开始**算：读期间（I2C 事务耦合）和读完瞬间冒出来的沿都落在这道门里
    read_gate_us_.store(esp_timer_get_time() + kTofMinReadGapUs);
    VL53L0X_RangingMeasurementData_t data{};
    bool ok = false;
    VL53L0X_Error st = VL53L0X_ERROR_NONE;
    if (Lock()) {
        st = VL53L0X_GetRangingMeasurementData(&impl_->dev, &data);
        if (st == VL53L0X_ERROR_NONE) st = VL53L0X_ClearInterruptMask(&impl_->dev, 0);
        Unlock();
    } else {
        return;
    }
    if (st != VL53L0X_ERROR_NONE) {
        // 读帧/清中断失败：不喂过滤器（无信息），连续 ≥5 次 → 降级（传感器被拔/总线挂死）
        const uint32_t streak = i2c_fail_streak_.fetch_add(1) + 1;
        if (streak >= static_cast<uint32_t>(kMaxI2cFailStreak)) {
            ESP_LOGE(TAG, "读帧/清中断连续失败 %u 次（最后错误码 %d，I2C 失败累计 %u）",
                     static_cast<unsigned>(streak), static_cast<int>(st), tof_i2c::Errors());
            Degrade("I2C 连续失败");
        }
        return;
    }
    i2c_fail_streak_.store(0);
    ok = true;
    // 一帧是否「看到了物体」= 状态 0 + 距离在量程窗口内 + 回波 ≥ 门限（纯函数 TofFrameTrusted）：
    //  - 无目标时芯片返回 0 mm（状态仍 0）或 8190/8191，必须当"畅通"（真机 16 s 数出 49 次假落体）；
    //  - 芯片「有效」只表示回波 ≥ 0.1 Mcps，内部串扰 0.10~0.29 会被标成有效并配随机距离
    //    （2026-12-03 真机：面前无物每分钟误计 1 次）→ 回波门限把它挡掉。
    const int mm = static_cast<int>(data.RangeMilliMeter);
    const int sig_x100 = static_cast<int>(static_cast<int64_t>(data.SignalRateRtnMegaCps) * 100 / 65536);
    int min_sig_x100 = kDefaults.min_sig_x100;
    if (Lock()) {
        min_sig_x100 = params_.min_sig_x100;
        Unlock();
    }
    const bool valid = TofFrameTrusted(data.RangeStatus, mm, sig_x100, min_sig_x100);
    if (Lock()) {
        // 对外报出：有效 = 实测距离；无效（无目标/超量程，芯片回 0/8190/8191）= 0（用户要求"没探测到就为零"）。
        // 过滤器仍拿原始 mm + valid 自己判窗，不受影响。
        last_mm_ = valid ? mm : 0;
        last_status_ = data.RangeStatus;
        last_valid_ = valid;
        last_sig_ = static_cast<float>(data.SignalRateRtnMegaCps) / 65536.0f;
        last_amb_ = static_cast<float>(data.AmbientRateRtnMegaCps) / 65536.0f;
        last_spads_ = data.EffectiveSpadRtnCount;
        Unlock();
    }
    if (ok) FeedFrame(t_us, mm, valid);
}

void TofSensor::FeedFrame(int64_t t_us, int mm, bool valid) {
    frames_.fetch_add(1, std::memory_order_relaxed);
    last_frame_us_.store(esp_timer_get_time());
    if (!Lock()) return;
    filter_.OnFrame(t_us, mm, valid);   // 事件回调 OnFilterEvent 在此处被调（持锁）
    const bool stream = stream_.load();
    const int near = params_.near_mm;
    const int thr = params_.threshold_mm;
    const int st = valid ? 0 : -1;   // 无效帧（无目标/超量程）统一显示 -1
    const float sig = last_sig_, amb = last_amb_;
    const int spads = last_spads_;
    Unlock();
    if (stream) {
        ESP_LOGI(TAG, "TOF t=%lld mm=%d st=%d(%s) sig=%.2f amb=%.2f spad=%d below=%d", (long long)t_us, mm, st,
                 RangeStatusName(st), (double)sig, (double)amb, spads,
                 (valid && mm >= near && mm <= thr) ? 1 : 0);
    }
}

void TofSensor::Tick() {
    if (!Lock()) return;
    filter_.OnTick(esp_timer_get_time());
    Unlock();
}

// ============================================================================
// 事件：中文日志 + 转发（过滤器回调；持锁、任务上下文）
// ============================================================================
void TofSensor::OnFilterEvent(const TofFallEvent& ev) {
    switch (ev.kind) {
        case TofFallEvent::Kind::kFallStart:
            ESP_LOGI(TAG, "落体 #%" PRId64 " 确认：%d 帧，首帧 %d mm 最近 %d mm，历时 %" PRId64 " ms%s", ev.pass_index,
                     ev.frames, ev.first_mm, ev.min_mm, ev.duration_us / 1000, ev.want_trigger ? "，→ 触发抽奖" : "");
            break;
        case TofFallEvent::Kind::kFallEnd:
            ESP_LOGI(TAG, "落体 #%" PRId64 " 结束：%d 帧，最近 %d mm，历时 %" PRId64 " ms", ev.pass_index, ev.frames,
                     ev.min_mm, ev.duration_us / 1000);
            break;
        case TofFallEvent::Kind::kSuppressedCooldown:
            ESP_LOGI(TAG, "冷却期内（< %d ms）：本次只计数不触发", params_.cooldown_ms);
            break;
        case TofFallEvent::Kind::kGlitch:
            ESP_LOGD(TAG, "毛刺：%d 帧（首帧 %d mm）", ev.frames, ev.first_mm);   // D 级：环境噪声下可能较多
            break;
        default:
            break;
    }
    if (fall_cb_) {
        TofFallEvent fwd = ev;
        if (stream_.load() || injecting_.load()) fwd.want_trigger = false;   // 流式/自检：绝不触发
        fall_cb_(fwd);
    }
}

// ============================================================================
// 降级（规则 7：只关自己，不碰别人）
// ============================================================================
void TofSensor::Degrade(const char* why) {
    if (degraded_.exchange(true)) return;
    ready_.store(false);
    ESP_LOGE(TAG, "TOF 降级：%s（I2C 失败累计 %u，中断 %u 次，帧 %u）→ 关中断、停止测距；抽奖/打印/网络不受影响",
             why, tof_i2c::Errors(), static_cast<unsigned>(interrupts_.load()), static_cast<unsigned>(frames_.load()));
    if (handler_added_) {
        gpio_isr_handler_remove(TOF_INT_GPIO);
        handler_added_ = false;
    }
    if (Lock()) {
        if (impl_ && impl_->measuring) {
            VL53L0X_StopMeasurement(&impl_->dev);
            impl_->measuring = false;
        }
        Unlock();
    }
    // 不关总线、不删任务：Status 仍能报降级原因；任务阻塞在空队列上，零 CPU
    // 自愈（2026-12-02 真机：模块 I2C 偶发超时 → 降级后不恢复就只能人工拔电）：
    // 3 s 后整机重建（Teardown + Start），Start 会先拉 XSHUT 硬复位传感器
    RequestRecoverTask();
}

void TofSensor::RecoverEntry(void* arg) {
    auto* self = static_cast<TofSensor*>(arg);
    vTaskDelay(pdMS_TO_TICKS(self->recover_delay_ms_.load() ? self->recover_delay_ms_.load() : 3000));
    ESP_LOGW(TAG, "TOF 自愈：拉 XSHUT 硬复位 + 重新初始化…");
    self->Teardown();          // 删旧任务/队列/锁、关总线（此时旧任务已阻塞在空队列上）
    self->recover_requested_.store(false);
    if (self->Start(self->params_)) {
        self->degraded_.store(false);
        self->recover_fails_.store(0);
        ESP_LOGI(TAG, "TOF 自愈成功：已恢复测距（计数保留）");
    } else {
        // ⚠ 自愈失败必须**标降级 + 退避重试**（2026-12-03 真机：旧实现失败后既不标降级也不再试，
        //   TOF 从此永久停在"未就绪"直到重启；页面显示含糊、也没有任何日志提示）。
        //   退避：3 s、3 s、10 s、30 s、之后 60 s 封顶；成功一次即归零。
        self->degraded_.store(true);
        const uint32_t n = self->recover_fails_.fetch_add(1) + 1;
        static constexpr uint32_t kBackoff[] = {3000, 3000, 10000, 30000, 60000};
        const uint32_t delay = kBackoff[(n - 1) < 5 ? (n - 1) : 4];
        ESP_LOGW(TAG, "TOF 自愈失败（第 %u 次）：%u ms 后再试（抽奖/打印/网络不受影响；可查接线/供电）", n, delay);
        self->RequestRecoverTask(delay);
    }
    vTaskDelete(nullptr);
}

// ============================================================================
// 参数 / 状态 / 流式 / 注入
// ============================================================================
bool TofSensor::ApplyParams(const TofFallParams& p) {
    if (TofParamsCheck(p) != TofParamIssue::kOk) return false;
    if (mutex_ == nullptr) {   // 未启动：无任务并发，只存参数（供状态展示）
        params_ = p;
        return true;
    }
    if (!Lock()) return false;
    bool ok = true;
    // 窗口参数只在软件过滤器里生效（硬件每帧中断，不涉及阈值寄存器）→ 直接更新
    if (ok) {
        filter_.SetParams(p);
        params_ = p;
    }
    Unlock();
    if (ok) {
        ESP_LOGI(TAG, "TOF 参数：窗口 %d~%d mm，连续 %d 帧，冷却 %d ms，合并窗口 %d ms，回波门限 %d.%02d Mcps，触发=%s",
                 p.near_mm, p.threshold_mm, p.confirm_frames, p.cooldown_ms, p.gap_merge_ms, p.min_sig_x100 / 100,
                 p.min_sig_x100 % 100, p.trigger ? "开" : "关");
    } else {
        ESP_LOGW(TAG, "TOF 阈值写入失败（I2C 失败累计 %u），参数未改", tof_i2c::Errors());
    }
    return ok;
}

TofFallParams TofSensor::Params() const {
    if (mutex_ == nullptr) return params_;   // 未启动：无任务并发，直接读
    if (!Lock()) return kDefaults;
    TofFallParams p = params_;
    Unlock();
    return p;
}

TofSensor::TofStatus TofSensor::Status() const {
    TofStatus s;
    s.ready = ready_.load();
    s.degraded = degraded_.load();
    s.sda = TOF_I2C_SDA_GPIO;
    s.scl = TOF_I2C_SCL_GPIO;
    s.pin_int = TOF_INT_GPIO;
    s.interrupts = interrupts_.load();
    s.frames = frames_.load();
    s.i2c_errors = tof_i2c::Errors();
    s.i2c_retries = tof_i2c::Retries();
    s.queue_overflow = overflow_.load();
    s.stalls = stalls_.load();
    s.recover_fails = recover_fails_.load();
    s.fail_reason = fail_reason_.load();
    s.cal_fallback = cal_fallback_.load();
    {
        const int64_t lf = last_frame_us_.load();
        s.last_frame_age_ms = (lf > 0) ? (esp_timer_get_time() - lf) / 1000 : -1;
    }
    s.stream = stream_.load();
    s.injecting = injecting_.load();
    s.int_level = int_level_.load();
    if (task_ != nullptr) {
        s.stack_high_water = static_cast<unsigned>(uxTaskGetStackHighWaterMark(task_)) * sizeof(StackType_t);
        s.task_state = static_cast<int>(eTaskGetState(task_));
    }
    if (queue_ != nullptr) s.queue_waiting = static_cast<int>(uxQueueMessagesWaiting(queue_));
    if (mutex_ != nullptr && Lock()) {
        s.params = params_;
        s.pass = filter_.Snapshot();
        s.model_id = model_id_;
        s.rev_major = rev_major_;
        s.rev_minor = rev_minor_;
        s.last_mm = last_mm_;
        s.last_status = last_status_;
        s.last_sig_mcps = last_sig_;
        s.last_amb_mcps = last_amb_;
        s.last_spads = last_spads_;
        s.last_valid = last_valid_;
        Unlock();
    } else {
        // 未启动/启动失败：无任务并发，直接读内存参数；过滤器从默认值起步
        s.params = params_;
        s.pass = TofFallSnapshot{};
    }
    return s;
}

void TofSensor::ResetCounter() {
    if (mutex_ == nullptr) return;   // 未启动：没有可清的实时状态
    if (!Lock()) return;
    filter_.Reset();
    Unlock();
}

bool TofSensor::SetStream(bool on) {
    if (!ready_.load() || !impl_) return false;
    if (!Lock()) return false;
    // 中断恒为"每帧"（NEW_MEASURE_READY）：窗口判定在软件里（支持 >255 mm 的窗口）。
    // 流式开关只控制"每帧打日志"与"禁止触发"，不改变中断模式。
    bool ok = false;
    if (Step("SetGpioConfig(stream)",
             VL53L0X_SetGpioConfig(&impl_->dev, 0, VL53L0X_DEVICEMODE_CONTINUOUS_RANGING,
                                   VL53L0X_GPIOFUNCTIONALITY_NEW_MEASURE_READY,
                                   VL53L0X_INTERRUPTPOLARITY_LOW)) == VL53L0X_ERROR_NONE) {
        stream_.store(on);   // SetGpioConfig 内部已 ClearInterruptMask
        ok = true;
    }
    Unlock();
    ESP_LOGI(TAG, "TOF 流式模式%s（%s）", on ? "开：每帧打一行，触发强制关闭" : "关：回到阈值中断", ok ? "ok" : "失败");
    return ok;
}

bool TofSensor::StopRangingForTest() {
    if (!ready_.load() || !impl_) return false;
    if (!Lock()) return false;
    bool ok = false;
    if (impl_->measuring) {
        ok = VL53L0X_StopMeasurement(&impl_->dev) == VL53L0X_ERROR_NONE;
        impl_->measuring = false;
    }
    Unlock();
    ESP_LOGW(TAG, "自检：已主动停止测距（%s）→ 期望 ~1.5 s 后判停滞、3 s 后自动恢复（观察 tof 停滞次数 +1）",
             ok ? "ok" : "失败");
    return ok;
}

bool TofSensor::InjectFrame(int mm, bool valid) {
    if (queue_ == nullptr || !ready_.load()) return false;
    Edge e{};
    e.t_us = esp_timer_get_time();
    e.kind = 1;
    e.mm = mm;
    e.valid = valid ? 1 : 0;
    if (xQueueSend(queue_, &e, 0) != pdTRUE) {
        overflow_.fetch_add(1);
        return false;
    }
    return true;
}

bool TofSensor::BeginInjection() {
    if (!ready_.load() || injecting_.exchange(true)) return false;
    if (handler_added_) {
        gpio_isr_handler_remove(TOF_INT_GPIO);   // 暂停真实中断（评审 46/39：自检与真实沿隔离）
        handler_added_ = false;
    }
    if (Lock()) {
        filter_.SyncInitial(esp_timer_get_time(), false);   // 从畅通重新起步（计数保留）
        xQueueReset(queue_);
        Unlock();
    }
    ESP_LOGI(TAG, "tofsim 开始：真实中断已暂停，过滤器从畅通重新起步（计数保留）");
    return true;
}

void TofSensor::EndInjection() {
    if (!injecting_.exchange(false)) return;
    if (!handler_added_ && ready_.load()) {
        esp_err_t e = gpio_isr_handler_add(TOF_INT_GPIO, &TofSensor::Isr, this);
        if (e == ESP_OK) {
            handler_added_ = true;
        } else {
            ESP_LOGW(TAG, "tofsim 结束后恢复中断失败: %s（串口 tof 可查；重启可恢复）", esp_err_to_name(e));
        }
    }
    ESP_LOGI(TAG, "tofsim 结束：真实中断已恢复");
}

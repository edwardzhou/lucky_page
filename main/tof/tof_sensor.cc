// TofSensor 实现 —— 见 tof_sensor.h。
//
// 2026-12-03 重写（评审 2026-12-03-tof-stability）：把「GPIO1 每帧中断 → 队列 → 任务读帧」换成
// **单任务轮询状态机**（节拍 = kPollPeriodMs，2026-12-03 用户定为 20 ms）。原因（真机证据）：
//   ① 读帧失败 → 清不掉中断 → INT 常低 → 再也没有下降沿 → 帧流静默停住，页面"已 N 秒没有新帧"；
//   ② 每次 I2C 事务都会在 INT 线上耦合一个毛刺沿 → 需要"读闸门"，仍会 70 fps 自持；
//   ③ 中断丢失只能靠"INT 常低 50 ms 兜底读"打补丁 —— 补丁越多，状态越难推理。
// 现在只要芯片活着，每个节拍都会问一次"有数据吗"，与 INT 引脚彻底解耦；INT 只作诊断（可用 `tof int` 验证）。
//
// 稳定性要点（与头文件注释对应）：
//   · 所有芯片 I2C 只在 tof 任务里做（控制台/HTTP 只读 Status、改原子标志）；
//   · 停滞/连续失败 → 原地恢复（XSHUT + 重初始化，带退避），不拆任务、不重建状态；
//   · 断流 >300 ms 后恢复 → 过滤器按开机基线重新起步（不把断流算成"物体离开又回来"）；
//   · 初始化链带 2.5 s 截止；每帧只做最少事务（读结果 + 1 次清中断）。
#include "tof/tof_sensor.h"

#include <algorithm>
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
static_assert(TofSensor::kDefaults.near_mm == TOF_NEAR_MM, "TofSensor::kDefaults.near_mm 必须等于 TOF_NEAR_MM（第 5 个字段）");
static_assert(TofSensor::kDefaults.threshold_mm == TOF_THRESHOLD_MM, "TOF 出厂外边界必须等于 TOF_THRESHOLD_MM");
static_assert(TofSensor::kDefaults.confirm_frames == TOF_CONFIRM_FRAMES, "TOF 出厂确认帧数必须等于 TOF_CONFIRM_FRAMES");
static_assert(TofSensor::kDefaults.cooldown_ms == TOF_COOLDOWN_MS, "TOF 出厂冷却必须等于 TOF_COOLDOWN_MS");
static_assert(TofSensor::kDefaults.trigger == (TOF_TRIGGER_DEFAULT != 0),
              "TOF 出厂触发开关必须等于 TOF_TRIGGER_DEFAULT");
static_assert(TofSensor::kDefaults.gap_merge_ms == TOF_GAP_MERGE_MS, "TOF 出厂 merge 窗口必须等于 TOF_GAP_MERGE_MS（第 6 个字段）");
static_assert(TofSensor::kDefaults.min_sig_x100 == TOF_MIN_SIG_X100, "TOF 出厂回波门限必须等于 TOF_MIN_SIG_X100（第 7 个字段）");
static_assert(TOF_RANGE_MIN_VALID_MM == kTofRangeMinValidMm && TOF_RANGE_MAX_VALID_MM == kTofRangeMaxValidMm,
              "TOF_RANGE_MIN/MAX_VALID_MM 必须与 tof_fall_filter.h 的 kTofRangeMin/MaxValidMm 一致");

namespace {

// Adafruit configSensor(VL53L0X_SENSE_HIGH_SPEED) 的门限（FixPoint1616 = 值 × 65536）
constexpr FixPoint1616_t kSignalRateMinFp = 6554;   // 回波 ≥ 0.1 Mcps（留作 LimitCheck；对外门限见 min_sig_x100）
constexpr FixPoint1616_t kSigmaMaxFp = 32u << 16;   // σ ≤ 32 mm

// 用到的寄存器（驱动只碰这几个，其余全走 ST API）
constexpr uint8_t kRegInterruptStatus = 0x13;   // RESULT__INTERRUPT_STATUS：低 3 位非 0 = 有新测量
constexpr uint8_t kRegInterruptClear = 0x0B;    // SYSTEM__INTERRUPT_CLEAR（写 0x01 清 range 中断）
constexpr uint8_t kRegInterruptConfig = 0x0A;   // SYSTEM__INTERRUPT_CONFIG_GPIO（DataInit 后 = 0x04）
constexpr uint8_t kRegTuningMarker = 0x24;      // 调优表写的寄存器（DataInit 后 = 0x01；上电默认 0x00）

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

/// ST API 一步调用：失败打 W（含步骤名）并原样返回错误码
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

TofSensor::TofSensor() = default;
TofSensor::~TofSensor() { Teardown(); }

// ============================================================================
// XSHUT 硬复位 / 回收
// ============================================================================
void TofSensor::HardwareReset() {
    volatile int pin = TOF_XSHUT_GPIO;   // volatile：避免 -1 参与常量移位（-Wshift-count-negative）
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
    vTaskDelay(pdMS_TO_TICKS(5));   // 手册 tBOOT ≈ 1.2 ms
}

void TofSensor::Teardown() {
    ready_.store(false);
    state_.store(0);
    if (task_ != nullptr) {
        vTaskDelete(task_);
        task_ = nullptr;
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
    if (io_mutex_ != nullptr) {
        vSemaphoreDelete(io_mutex_);
        io_mutex_ = nullptr;
    }
    if (msg_q_ != nullptr) {
        vQueueDelete(msg_q_);
        msg_q_ = nullptr;
    }
    if (cmd_q_ != nullptr) {
        vQueueDelete(cmd_q_);
        cmd_q_ = nullptr;
    }
}

// ============================================================================
// 初始化链（Start 与原地恢复共用；带截止时间，坏总线不会长时间挂住）
// ============================================================================
bool TofSensor::InitChip(int64_t deadline_us) {
    if (!impl_) return false;
    // 整条初始化链独占总线（递归锁：内部还会再取，例如 Params()/EnvironmentProbe 的调用方）
    struct IoGuard {
        TofSensor* self;
        bool held;
        ~IoGuard() {
            if (held) self->IoUnlock();
        }
    };
    if (!IoLock()) return false;
    IoGuard guard{this, true};
    impl_->measuring = false;
    cal_fallback_.store(false);
    HardwareReset();

    VL53L0X_DEV dev = &impl_->dev;
    const auto overdue = [deadline_us]() { return esp_timer_get_time() > deadline_us; };
    const auto step = [&overdue](const char* name, VL53L0X_Error s) -> VL53L0X_Error {
        if (s == VL53L0X_ERROR_NONE && overdue()) {
            ESP_LOGW(TofSensor::kLogTag, "VL53L0X 初始化超时（%s 之后超过截止时间，按失败处理）", name);
            return VL53L0X_ERROR_TIME_OUT;
        }
        return Step(name, s);
    };

    uint32_t spad_count = 0;
    uint8_t is_aperture = 0, vhv = 0, phase = 0;
    VL53L0X_Error st = VL53L0X_ERROR_NONE;
    bool data_init_ok = false;
    do {
        if ((st = step("DataInit", VL53L0X_DataInit(dev))) != VL53L0X_ERROR_NONE) break;
        data_init_ok = true;
        if ((st = step("GetDeviceInfo", VL53L0X_GetDeviceInfo(dev, &impl_->info))) != VL53L0X_ERROR_NONE) break;
        // ⚠ 型号在 ProductType（0xC0 读出的字节）；ProductId 是 "VL53L0X" 字符串，取 [0] 得到 'V' = 0x56
        model_id_ = static_cast<uint8_t>(impl_->info.ProductType);
        rev_major_ = impl_->info.ProductRevisionMajor;
        rev_minor_ = impl_->info.ProductRevisionMinor;
        if (model_id_ != TOF_MODEL_ID) {
            ESP_LOGW(TAG, "型号寄存器 0x%02X ≠ 0x%02X（不是 VL53L0X 或 I2C 线噪声）→ TOF 不可用", model_id_,
                     TOF_MODEL_ID);
            st = VL53L0X_ERROR_INVALID_PARAMS;
            break;
        }
        if (rev_major_ != 1 || rev_minor_ != 1) {
            ESP_LOGW(TAG, "VL53L0X 版本 %d.%d（Adafruit 期望 1.1），继续", rev_major_, rev_minor_);
        }
        if ((st = step("StaticInit", VL53L0X_StaticInit(dev))) != VL53L0X_ERROR_NONE) break;
        if ((st = step("PerformRefSpadManagement",
                       VL53L0X_PerformRefSpadManagement(dev, &spad_count, &is_aperture))) !=
            VL53L0X_ERROR_NONE) {
            // SPAD 校准失败不致命（Adafruit 同样不中止）：继续用 StaticInit 的默认 SPAD，精度略降但能测距
            ESP_LOGW(TAG, "SPAD 校准失败（错误码 %d，I2C 失败累计 %u）→ 用默认 SPAD 继续", static_cast<int>(st),
                     tof_i2c::Errors());
            st = VL53L0X_ERROR_NONE;
        }
        // 参考校准（VHV/相位）：失败则原地重试 1 次，仍失败就用默认校准值继续（规则 7：降级不 abort）
        bool cal_ok = false;
        for (int attempt = 1; attempt <= 2 && !overdue(); ++attempt) {
            st = VL53L0X_PerformRefCalibration(dev, &vhv, &phase);
            if (st == VL53L0X_ERROR_NONE) {
                cal_ok = true;
                break;
            }
            ESP_LOGW(TAG, "参考校准第 %d/2 次失败（错误码 %d，I2C 失败累计 %u）", attempt, static_cast<int>(st),
                     tof_i2c::Errors());
            vTaskDelay(pdMS_TO_TICKS(30));
        }
        if (!cal_ok) {
            ESP_LOGE(TAG, "参考校准失败（错误码 %d）→ ⚠ 用默认校准值继续（精度可能略降）", static_cast<int>(st));
            EnvironmentProbe(dev);
            cal_fallback_.store(true);
            st = VL53L0X_ERROR_NONE;
        }
        if ((st = step("LimitCheck sigma en",
                       VL53L0X_SetLimitCheckEnable(dev, VL53L0X_CHECKENABLE_SIGMA_FINAL_RANGE, 1))) !=
            VL53L0X_ERROR_NONE) {
            break;
        }
        if ((st = step("LimitCheck signal en",
                       VL53L0X_SetLimitCheckEnable(dev, VL53L0X_CHECKENABLE_SIGNAL_RATE_FINAL_RANGE, 1))) !=
            VL53L0X_ERROR_NONE) {
            break;
        }
        if ((st = step("LimitCheck signal val",
                       VL53L0X_SetLimitCheckValue(dev, VL53L0X_CHECKENABLE_SIGNAL_RATE_FINAL_RANGE,
                                                  kSignalRateMinFp))) != VL53L0X_ERROR_NONE) {
            break;
        }
        if ((st = step("LimitCheck sigma val",
                       VL53L0X_SetLimitCheckValue(dev, VL53L0X_CHECKENABLE_SIGMA_FINAL_RANGE, kSigmaMaxFp))) !=
            VL53L0X_ERROR_NONE) {
            break;
        }
        if ((st = step("TimingBudget", VL53L0X_SetMeasurementTimingBudgetMicroSeconds(dev, TOF_TIMING_BUDGET_US))) !=
            VL53L0X_ERROR_NONE) {
            break;
        }
        if ((st = step("DeviceMode", VL53L0X_SetDeviceMode(dev, VL53L0X_DEVICEMODE_CONTINUOUS_RANGING))) !=
            VL53L0X_ERROR_NONE) {
            break;
        }
        // 每帧就绪中断（NEW_MEASURE_READY）：读帧改成轮询后**不再依赖**它，但仍配置 —— 它给 INT 脚
        // 一个可读的诊断电平，同时把 0x0A 写成 0x04（芯片复位侦测的标记寄存器）。
        if ((st = step("GpioConfig", VL53L0X_SetGpioConfig(dev, 0, VL53L0X_DEVICEMODE_CONTINUOUS_RANGING,
                                                           VL53L0X_GPIOFUNCTIONALITY_NEW_MEASURE_READY,
                                                           VL53L0X_INTERRUPTPOLARITY_LOW))) !=
            VL53L0X_ERROR_NONE) {
            break;
        }
    } while (false);

    if (st != VL53L0X_ERROR_NONE) {
        ESP_LOGW(TAG, "VL53L0X 初始化失败（I2C 失败累计 %u）→ TOF 暂不可用，不影响抽奖/打印", tof_i2c::Errors());
        uint8_t irq_cfg = 0xFF, reg_tuning = 0xFF;
        const bool read_ok = VL53L0X_RdByte(dev, kRegInterruptConfig, &irq_cfg) == VL53L0X_ERROR_NONE &&
                             VL53L0X_RdByte(dev, kRegTuningMarker, &reg_tuning) == VL53L0X_ERROR_NONE;
        const TofFailReason reason =
            TofClassifyStartFailure(data_init_ok, static_cast<int>(st), read_ok, irq_cfg, reg_tuning);
        fail_reason_.store(static_cast<int>(reason));
        ESP_LOGW(TAG, "未就绪归因：%s", TofFailReasonText(reason));
        (void)VL53L0X_StopMeasurement(dev);
        PublishState();
        return false;
    }

    // INT 脚：只作诊断输入（读电平），不挂 ISR —— 读帧靠轮询
    if (TOF_INT_GPIO >= 0) {
        gpio_config_t io = {};
        io.pin_bit_mask = 1ULL << TOF_INT_GPIO;
        io.mode = GPIO_MODE_INPUT;
        io.pull_up_en = GPIO_PULLUP_ENABLE;
        io.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io.intr_type = GPIO_INTR_DISABLE;
        (void)gpio_config(&io);
    }

    if ((st = Step("StartMeasurement", VL53L0X_StartMeasurement(dev))) != VL53L0X_ERROR_NONE) {
        fail_reason_.store(static_cast<int>(TofFailReason::kBus));
        return false;
    }
    impl_->measuring = true;

    // 首帧验收：必须真的测出第一帧，否则"就绪"是假的（2026-12-03：校准回退会让不测距的芯片先就绪）
    const int64_t t0 = esp_timer_get_time();
    bool first_ready = false;
    while (!first_ready && (esp_timer_get_time() - t0) < kFirstFrameTimeoutMs * 1000LL) {
        uint8_t v = 0;
        if (VL53L0X_RdByte(dev, kRegInterruptStatus, &v) == VL53L0X_ERROR_NONE && (v & 0x07) != 0) {
            first_ready = true;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    if (!first_ready) {
        uint8_t irq_cfg = 0xFF, reg_tuning = 0xFF;
        const bool read_ok = VL53L0X_RdByte(dev, kRegInterruptConfig, &irq_cfg) == VL53L0X_ERROR_NONE &&
                             VL53L0X_RdByte(dev, kRegTuningMarker, &reg_tuning) == VL53L0X_ERROR_NONE;
        const TofFailReason reason =
            TofClassifyStartFailure(true, static_cast<int>(VL53L0X_ERROR_TIME_OUT), read_ok, irq_cfg, reg_tuning);
        fail_reason_.store(static_cast<int>(reason));
        ESP_LOGW(TAG, "首帧验收失败（%d ms 内没有新测量）→ 不宣布就绪。归因：%s", kFirstFrameTimeoutMs,
                 TofFailReasonText(reason));
        (void)VL53L0X_StopMeasurement(dev);
        impl_->measuring = false;
        return false;
    }

    // 基线帧：开机/恢复时区内已有物体 → 过滤器记为序号 0（不计数），离开后才计新的一次
    bool below0 = false;
    {
        VL53L0X_RangingMeasurementData_t d{};
        if (VL53L0X_GetRangingMeasurementData(dev, &d) == VL53L0X_ERROR_NONE) {
            const int mm0 = static_cast<int>(d.RangeMilliMeter);
            const int sig0_x100 = static_cast<int>(static_cast<int64_t>(d.SignalRateRtnMegaCps) * 100 / 65536);
            int min_sig = kDefaults.min_sig_x100;
            Lock();
            min_sig = params_.min_sig_x100;
            Unlock();
            const bool valid0 = TofFrameTrusted(d.RangeStatus, mm0, sig0_x100, min_sig);
            below0 = valid0 && mm0 >= Params().near_mm && mm0 <= Params().threshold_mm;
            Lock();
            last_mm_ = valid0 ? mm0 : 0;
            last_status_ = d.RangeStatus;
            last_valid_ = valid0;
            last_sig_ = static_cast<float>(d.SignalRateRtnMegaCps) / 65536.0f;
            last_amb_ = static_cast<float>(d.AmbientRateRtnMegaCps) / 65536.0f;
            last_spads_ = d.EffectiveSpadRtnCount;
            Unlock();
        }
        (void)VL53L0X_WrByte(dev, kRegInterruptClear, 0x01);
    }
    {
        Lock();
        filter_.SyncInitial(esp_timer_get_time(), below0);
        Unlock();
    }

    const int64_t now = esp_timer_get_time();
    last_frame_us_.store(now);
    last_ok_io_us_.store(now);
    fail_streak_.store(0);
    fail_reason_.store(static_cast<int>(TofFailReason::kOk));
    ready_.store(true);
    degraded_.store(false);
    state_.store(1);
    PublishState();
    ESP_LOGI(TAG,
             "TOF 就绪：SDA=G%d SCL=G%d INT=G%d(仅诊断)，型号 0x%02X rev %d.%d，SPAD %u%s，预算 %d µs，"
             "窗口 %d~%d mm，连续 %d 帧，冷却 %d ms，合并窗口 %d ms，触发=%s；开机基线 %s（%d mm）",
             static_cast<int>(TOF_I2C_SDA_GPIO), static_cast<int>(TOF_I2C_SCL_GPIO), static_cast<int>(TOF_INT_GPIO),
             model_id_, rev_major_, rev_minor_, static_cast<unsigned>(spad_count), is_aperture ? "(光圈)" : "",
             TOF_TIMING_BUDGET_US, Params().near_mm, Params().threshold_mm, Params().confirm_frames,
             Params().cooldown_ms, Params().gap_merge_ms, Params().trigger ? "开" : "关",
             below0 ? "已有物体在区内" : "畅通", last_mm_);
    if (below0) ESP_LOGW(TAG, "开机/恢复时区内已有物体：等它离开，这一次不计（序号 0）");
    return true;
}

// ============================================================================
// 启动
// ============================================================================
bool TofSensor::Start(const TofFallParams& params) {
    if (ready_.load()) return true;
    if (init_busy_.exchange(true)) return false;
    struct InitGuard {
        std::atomic<bool>& f;
        ~InitGuard() { f.store(false); }
    } guard{init_busy_};

    TofFallParams p = params;
    const TofParamIssue issue = TofParamsCheck(p);
    if (issue != TofParamIssue::kOk) {
        ESP_LOGW(TAG, "保存的 TOF 参数非法（%s），回落板级默认", TofParamIssueText(issue));
        p = kDefaults;
    }

    if (mutex_ == nullptr) mutex_ = xSemaphoreCreateRecursiveMutex();
    if (io_mutex_ == nullptr) io_mutex_ = xSemaphoreCreateRecursiveMutex();
    if (queue_ == nullptr) queue_ = xQueueCreate(kQueueLen, sizeof(Edge));
    if (msg_q_ == nullptr) msg_q_ = xQueueCreate(kMsgQueueLen, sizeof(TofMsg));
    if (cmd_q_ == nullptr) cmd_q_ = xQueueCreate(kCmdQueueLen, sizeof(TofCmd));
    if (mutex_ == nullptr || io_mutex_ == nullptr || queue_ == nullptr || msg_q_ == nullptr || cmd_q_ == nullptr) {
        ESP_LOGW(TAG, "TOF 队列/互斥锁创建失败（内存不足）→ TOF 不可用");
        return false;
    }
    {
        Lock();
        if (!filter_inited_) {
            filter_ = TofFallFilter(p);
            filter_.SetEventCallback([this](const TofFallEvent& ev) { OnFilterEvent(ev); });
            filter_inited_ = true;
        } else {
            filter_.SetParams(p);
        }
        params_ = p;
        Unlock();
    }
    if (task_ == nullptr &&
        xTaskCreate(&TofSensor::TaskEntry, "tof_fall", kTaskStack, this, kTaskPrio, &task_) != pdPASS) {
        task_ = nullptr;
        ESP_LOGW(TAG, "TOF 任务创建失败（内存不足）→ TOF 不可用");
        return false;
    }

    if (!impl_) {
        impl_ = std::make_unique<Impl>();
        const esp_err_t e = tof_i2c::Open(TOF_I2C_SDA_GPIO, TOF_I2C_SCL_GPIO, TOF_I2C_HZ, TOF_I2C_ADDR, &impl_->i2c);
        if (e != ESP_OK) {
            ESP_LOGW(TAG, "I2C 总线/设备 0x%02X 探测失败: %s（SDA=G%d SCL=G%d；稍后自动重试）", TOF_I2C_ADDR,
                     esp_err_to_name(e), static_cast<int>(TOF_I2C_SDA_GPIO), static_cast<int>(TOF_I2C_SCL_GPIO));
            impl_.reset();
            fail_reason_.store(static_cast<int>(TofFailReason::kBus));
            next_retry_us_.store(esp_timer_get_time() + static_cast<int64_t>(kBackoffMs[0]) * 1000);
            return false;
        }
        impl_->dev.I2cDevAddr = TOF_I2C_ADDR;
        impl_->dev.i2c = impl_->i2c;
        impl_->dev.comms_speed_khz = static_cast<uint16_t>(TOF_I2C_HZ / 1000);
    }

    // 先排下一次重试（成功会覆盖为 0）：避免任务与本次调用之间出现"立即重试"的空窗
    next_retry_us_.store(esp_timer_get_time() + static_cast<int64_t>(kBackoffMs[0]) * 1000);
    if (!InitChip(esp_timer_get_time() + kInitDeadlineMs * 1000LL)) {
        ready_.store(false);
        state_.store(0);
        if (recover_streak_.load() == 0) recover_streak_.store(1);
        ESP_LOGW(TAG, "TOF 暂不可用（后台每 %u ms 起按退避自动重试；抽奖/打印/网络不受影响）", kBackoffMs[0]);
        return false;
    }
    next_retry_us_.store(0);
    recover_streak_.store(0);
    degraded_.store(false);
    return true;
}

// ============================================================================
// 任务：kPollPeriodMs 节拍轮询状态机
// ============================================================================
void TofSensor::TaskEntry(void* arg) { static_cast<TofSensor*>(arg)->TaskLoop(); }

void TofSensor::TaskLoop() {
    TickType_t last_wake = xTaskGetTickCount();
    for (;;) {
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(kPollPeriodMs));
        int_level_.store(TOF_INT_GPIO >= 0 ? gpio_get_level(static_cast<gpio_num_t>(TOF_INT_GPIO)) : -1);
        // 注入帧（tofsim）：与真实帧共用 FeedFrame
        Edge e;
        while (queue_ != nullptr && xQueueReceive(queue_, &e, 0) == pdTRUE) {
            if (e.kind == 1) FeedFrame(e.t_us, e.mm, e.valid != 0);
        }
        // 消费者（HTTP/串口）投递的命令：在任务上下文里执行，调用方不直接碰驱动
        if (cmd_q_ != nullptr) {
            TofCmd c;
            while (xQueueReceive(cmd_q_, &c, 0) == pdTRUE) {
                switch (static_cast<TofCmdKind>(c.kind)) {
                    case TofCmdKind::kApplyParams:
                        (void)ApplyParams(c.params);
                        break;
                    case TofCmdKind::kResetCount:
                        ResetCounter();
                        break;
                    case TofCmdKind::kSetStream:
                        (void)SetStream(c.on != 0);
                        break;
                    case TofCmdKind::kStopRangeTest:
                        (void)StopRangingForTest();
                        break;
                    case TofCmdKind::kRestart:
                        force_recover_.store(true);   // 交给主循环：下一轮执行原地重启（不阻塞投递方）
                        break;
                }
            }
        }
        // 周期状态消息（500 ms）：参数/统计/就绪状态，没帧的时候消费者也能拿到最新快照
        {
            const int64_t n = esp_timer_get_time();
            if (n - last_pub_status_us_ >= 500000) {
                last_pub_status_us_ = n;
                PublishStatus();
            }
        }
        if (force_recover_.exchange(false)) {
            RecoverChip("外部请求重启");
        }
        if (diag_hold_.load()) {   // 诊断占用总线（tof diag）：任务不碰 I2C
            Tick();
            continue;
        }
        if (injecting_.load()) {
            Tick();
            continue;
        }
        if (state_.load() != 1) {
            MaybeRetry();
            Tick();
            continue;
        }
        ServiceRun();
        Tick();
    }
}

void TofSensor::ServiceRun() {
    // 全部芯片 I2C 都在 io_mutex 下：控制台 `tof restart`/`tof diag` 与任务不会同时碰总线
    if (!IoLock()) return;
    if (ReadDataReady()) {
        ready_hits_.fetch_add(1);
        (void)ReadOneFrame(esp_timer_get_time());   // 失败已在内部记账（连败 → 总线复位/恢复）
    }
    IoUnlock();
    CheckHealth();
}

bool TofSensor::ReadDataReady() {
    uint8_t v = 0;
    if (!impl_ || VL53L0X_RdByte(&impl_->dev, kRegInterruptStatus, &v) != VL53L0X_ERROR_NONE) {
        OnFrameIoFail("读数据就绪");
        return false;
    }
    return (v & 0x07) != 0;
}

bool TofSensor::ReadOneFrame(int64_t now_us) {
    VL53L0X_DEV dev = &impl_->dev;
    VL53L0X_RangingMeasurementData_t d{};
    VL53L0X_Error st = VL53L0X_GetRangingMeasurementData(dev, &d);
    if (st == VL53L0X_ERROR_NONE) {
        // 清中断：手册/ST API 的做法都是先写 0x01（清 range 中断位）再写 0x00（清选择），共 2 次写
        st = VL53L0X_WrByte(dev, kRegInterruptClear, 0x01);
        if (st == VL53L0X_ERROR_NONE) st = VL53L0X_WrByte(dev, kRegInterruptClear, 0x00);
    }
    if (st != VL53L0X_ERROR_NONE) {
        OnFrameIoFail("读帧/清中断");
        return false;
    }
    fail_streak_.store(0);
    const int64_t prev_ok = last_ok_io_us_.exchange(now_us);
    const int64_t outage_us = (prev_ok != 0) ? now_us - prev_ok : 0;

    // 断流恢复：帧流中断超过 300 ms 才恢复 → 按"开机基线"重新起步，避免把断流算成"物体离开又回来"
    const int mm = static_cast<int>(d.RangeMilliMeter);
    const int sig_x100 = static_cast<int>(static_cast<int64_t>(d.SignalRateRtnMegaCps) * 100 / 65536);
    TofFallParams p = Params();
    const bool valid = TofFrameTrusted(d.RangeStatus, mm, sig_x100, p.min_sig_x100);
    const bool below = valid && mm >= p.near_mm && mm <= p.threshold_mm;
    if (outage_us > kOutageRebaselineUs) {
        RebaselineAfterOutage(now_us, outage_us, below);
    }

    Lock();
    last_mm_ = valid ? mm : 0;   // 对外：无目标 = 0（用户要求）
    last_status_ = d.RangeStatus;
    last_valid_ = valid;
    last_sig_ = static_cast<float>(d.SignalRateRtnMegaCps) / 65536.0f;
    last_amb_ = static_cast<float>(d.AmbientRateRtnMegaCps) / 65536.0f;
    last_spads_ = d.EffectiveSpadRtnCount;
    Unlock();
    FeedFrame(now_us, mm, valid);
    // 帧消息：节流到 ~10 Hz（页面 200 ms 轮询，不需要 50 Hz 全量；也避免把消息队列当高速通道）
    if (now_us - last_pub_frame_us_ >= 100000) {
        last_pub_frame_us_ = now_us;
        TofMsg msg;
        msg.kind = static_cast<uint8_t>(TofMsgKind::kFrame);
        msg.t_us = now_us;
        msg.mm = mm;
        msg.sig_x100 = sig_x100;
        msg.amb_x100 = static_cast<int32_t>(static_cast<int64_t>(d.AmbientRateRtnMegaCps) * 100 / 65536);
        msg.last_spads = static_cast<int32_t>(d.EffectiveSpadRtnCount);   // 8.8 格式 uint16（曾用 int16 截断成负数）
        msg.range_status = d.RangeStatus;
        if (valid) msg.flags |= kTofFlagValid;
        if (below) msg.flags |= kTofFlagBelow;
        Publish(msg);
    }
    return true;
}

void TofSensor::OnFrameIoFail(const char* what) {
    read_fails_.fetch_add(1);
    const int streak = fail_streak_.fetch_add(1) + 1;
    const int64_t now = esp_timer_get_time();
    const int64_t last_log = last_log_us_.load();
    if (streak == 1 || (last_log != 0 && now - last_log >= 2 * 1000000LL)) {
        last_log_us_.store(now);
        ESP_LOGW(TAG, "读帧失败（%s；连续 %d 次，I2C 失败累计 %u，重试吸收 %u）→ 继续轮询，必要时自动恢复", what,
                 streak, static_cast<unsigned>(tof_i2c::Errors()), static_cast<unsigned>(tof_i2c::Retries()));
    }
    if (streak == kFailStreakBusReset) {
        const esp_err_t r = tof_i2c::Reset();   // 打 9 个时钟解锁被拉死的总线
        ESP_LOGW(TAG, "I2C 连续失败 %d 次 → 总线复位 %s", streak, esp_err_to_name(r));
    }
    if (streak >= kFailStreakRecover) {
        fail_streak_.store(0);
        RecoverChip("I2C 连续读失败");
    }
}

void TofSensor::CheckHealth() {
    const int64_t now = esp_timer_get_time();
    const int64_t last_frame = last_frame_us_.load();
    const int64_t last_ok = last_ok_io_us_.load();
    const int64_t ref = std::max(last_frame, last_ok);
    if (ref != 0 && now - ref <= kStallUs) return;
    if (test_stopped_.load()) test_stopped_.store(false);   // 自检停止测距：照常走恢复
    stalls_.fetch_add(1);
    ESP_LOGW(TAG, "停滞：%lld ms 没有新帧（INT=%d，帧 %u，I2C 失败累计 %u）→ 原地重新初始化", (long long)((now - ref) / 1000),
             int_level_.load(), static_cast<unsigned>(frames_.load()), static_cast<unsigned>(tof_i2c::Errors()));
    RecoverChip("停滞（无新帧）");
}

void TofSensor::RecoverChip(const char* why) {
    if (init_busy_.exchange(true)) return;   // 已有初始化在跑
    struct InitGuard {
        std::atomic<bool>& f;
        ~InitGuard() { f.store(false); }
    } guard{init_busy_};
    (void)why;
    const bool was_ready = ready_.exchange(false);
    state_.store(0);
    if (was_ready) degraded_.store(true);
    PublishState();   // 立刻告诉消费者"我不就绪了"，不等 500 ms 周期
    const int n = recover_streak_.load() + 1;
    const int64_t now = esp_timer_get_time();
    const int64_t last_log = last_recover_log_us_.load();
    if (last_log == 0 || now - last_log >= 5 * 1000000LL) {
        last_recover_log_us_.store(now);
        ESP_LOGW(TAG, "TOF 原地恢复（第 %d 次；原因：%s）→ XSHUT 硬复位 + 重新初始化…", n, why);
    }
    if (!impl_) {
        impl_ = std::make_unique<Impl>();
        if (tof_i2c::Open(TOF_I2C_SDA_GPIO, TOF_I2C_SCL_GPIO, TOF_I2C_HZ, TOF_I2C_ADDR, &impl_->i2c) != ESP_OK) {
            impl_.reset();
            fail_reason_.store(static_cast<int>(TofFailReason::kBus));
            recover_streak_.store(n);
            const uint32_t delay = kBackoffMs[std::min(n - 1, kBackoffN - 1)];
            next_retry_us_.store(esp_timer_get_time() + static_cast<int64_t>(delay) * 1000);
            ESP_LOGW(TAG, "TOF 恢复失败（连续第 %d 次）：0x%02X 无应答 → %u ms 后再试", n, TOF_I2C_ADDR, delay);
            return;
        }
        impl_->dev.I2cDevAddr = TOF_I2C_ADDR;
        impl_->dev.i2c = impl_->i2c;
        impl_->dev.comms_speed_khz = static_cast<uint16_t>(TOF_I2C_HZ / 1000);
    }
    // 初始化链要独占总线：与任务里的读帧互斥（InitChip 自己会取 io_mutex，递归锁可再进）
    const bool ok = InitChip(esp_timer_get_time() + kInitDeadlineMs * 1000LL);
    if (ok) {
        recover_streak_.store(0);
        recoveries_.fetch_add(1);
        degraded_.store(false);
        next_retry_us_.store(0);
        ESP_LOGI(TAG, "TOF 已恢复测距（累计恢复 %u 次；计数保留）", static_cast<unsigned>(recoveries_.load()));
        return;
    }
    recover_streak_.store(n);
    const uint32_t delay = kBackoffMs[std::min(n - 1, kBackoffN - 1)];
    next_retry_us_.store(esp_timer_get_time() + static_cast<int64_t>(delay) * 1000);
    ESP_LOGW(TAG, "TOF 恢复失败（连续第 %d 次）→ %u ms 后再试（抽奖/打印/网络不受影响）", n, delay);
}

void TofSensor::MaybeRetry() {
    if (init_busy_.load()) return;
    const int64_t next = next_retry_us_.load();
    if (next != 0 && esp_timer_get_time() < next) return;
    RecoverChip("定时重试");
}

void TofSensor::RebaselineAfterOutage(int64_t now_us, int64_t outage_us, bool below) {
    outages_.fetch_add(1);
    Lock();
    filter_.SyncInitial(now_us, below);
    Unlock();
    ESP_LOGW(TAG, "帧流中断 %lld ms 后恢复 → 重新基线（当前%s窗口内，本次不计数；累计断流 %u 次）",
             (long long)outage_us / 1000, below ? "有物体在" : "无物体在", static_cast<unsigned>(outages_.load()));
}

void TofSensor::FeedFrame(int64_t t_us, int mm, bool valid) {
    frames_.fetch_add(1);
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


// ============================================================================
// 消息/命令（与 HTTP 解耦：传感器只写消息，HTTP 只读消息 + 投递命令）
// ============================================================================
bool TofSensor::DrainMessage(TofMsg* out) {
    if (msg_q_ == nullptr || out == nullptr) return false;
    return xQueueReceive(msg_q_, out, 0) == pdTRUE;   // 不阻塞、不碰 I2C、不取锁
}

bool TofSensor::PostCommand(const TofCmd& cmd) {
    if (cmd_q_ == nullptr) return false;
    return xQueueSend(cmd_q_, &cmd, 0) == pdTRUE;     // 满了返回 false（命令不能悄悄丢）
}

void TofSensor::Publish(const TofMsg& m) {
    if (msg_q_ == nullptr) return;
    if (xQueueSend(msg_q_, &m, 0) == pdTRUE) return;
    // 队列有长度上限：满了**自动丢弃最旧的一条**（drop-oldest）→ 消费者读到的永远是最新状态
    TofMsg drop;
    (void)xQueueReceive(msg_q_, &drop, 0);
    msg_drops_.fetch_add(1);
    if (xQueueSend(msg_q_, &m, 0) != pdTRUE) msg_drops_.fetch_add(1);
}

void TofSensor::PublishState() {
    TofMsg m;
    m.kind = static_cast<uint8_t>(TofMsgKind::kState);
    m.t_us = esp_timer_get_time();
    if (ready_.load()) m.flags |= kTofFlagReady;
    if (degraded_.load()) m.flags |= kTofFlagDegraded;
    if (cal_fallback_.load()) m.flags |= kTofFlagCalFallback;
    if (stream_.load()) m.flags |= kTofFlagStream;
    m.fail_reason = fail_reason_.load();
    m.model_id = model_id_;
    m.rev_major = rev_major_;
    m.rev_minor = rev_minor_;
    m.params = Params();
    Publish(m);
}

void TofSensor::PublishStatus() {
    TofMsg m;
    m.kind = static_cast<uint8_t>(TofMsgKind::kStatus);
    m.t_us = esp_timer_get_time();
    if (ready_.load()) m.flags |= kTofFlagReady;
    if (degraded_.load()) m.flags |= kTofFlagDegraded;
    if (cal_fallback_.load()) m.flags |= kTofFlagCalFallback;
    if (stream_.load()) m.flags |= kTofFlagStream;
    m.model_id = model_id_;
    m.rev_major = rev_major_;
    m.rev_minor = rev_minor_;
    m.i2c_errors = static_cast<int32_t>(tof_i2c::Errors());
    m.i2c_retries = static_cast<int32_t>(tof_i2c::Retries());
    m.queue_overflow = static_cast<int32_t>(overflow_.load());
    m.stalls = static_cast<int32_t>(stalls_.load());
    m.recover_fails = recover_streak_.load();
    m.recoveries = static_cast<int32_t>(recoveries_.load());
    m.ready_hits = static_cast<int32_t>(ready_hits_.load());
    m.msg_drops = static_cast<int32_t>(msg_drops_.load());
    m.fail_reason = fail_reason_.load();
    if (mutex_ != nullptr && Lock()) {
        const TofFallSnapshot snap = filter_.Snapshot();
        m.state = static_cast<uint8_t>(snap.state);
        m.count = static_cast<int32_t>(snap.count);
        m.passes_ended = static_cast<int32_t>(snap.passes_ended);
        m.glitches = static_cast<int32_t>(snap.glitches);
        m.suppressed = static_cast<int32_t>(snap.suppressed);
        m.frames_total = static_cast<int32_t>(snap.frames_total);
        m.confirm_seen = snap.confirm_seen;
        m.last_start_us = snap.last_start_us;
        m.last_duration_us = snap.last_duration_us;
        m.first_mm = static_cast<int16_t>(snap.last_first_mm);
        m.min_mm = static_cast<int16_t>(snap.last_min_mm);
        m.frames_in_fall = static_cast<int16_t>(snap.last_frames);
        m.params = params_;
        Unlock();
    } else {
        m.params = Params();
    }
    Publish(m);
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
            ESP_LOGD(TAG, "毛刺：%d 帧（首帧 %d mm）", ev.frames, ev.first_mm);
            break;
        default:
            break;
    }
    {
        // 事件消息：计数以 pass_index 为准（ConfirmFall 里与 count 同步 +1）→ 页面闪动不漏
        TofMsg m;
        m.t_us = ev.now_us;
        switch (ev.kind) {
            case TofFallEvent::Kind::kFallStart:
                m.kind = static_cast<uint8_t>(TofMsgKind::kFallStart);
                m.count = static_cast<int32_t>(ev.pass_index);
                m.state = static_cast<uint8_t>(TofFallState::kInFall);
                m.first_mm = static_cast<int16_t>(ev.first_mm);
                m.min_mm = static_cast<int16_t>(ev.min_mm);
                m.frames_in_fall = static_cast<int16_t>(ev.frames);
                if (ev.want_trigger) m.flags |= kTofFlagWantTrigger;
                break;
            case TofFallEvent::Kind::kFallEnd:
                m.kind = static_cast<uint8_t>(TofMsgKind::kFallEnd);
                m.state = static_cast<uint8_t>(TofFallState::kIdle);
                m.first_mm = static_cast<int16_t>(ev.first_mm);
                m.min_mm = static_cast<int16_t>(ev.min_mm);
                m.frames_in_fall = static_cast<int16_t>(ev.frames);
                m.last_duration_us = ev.duration_us;
                break;
            case TofFallEvent::Kind::kGlitch:
                m.kind = static_cast<uint8_t>(TofMsgKind::kGlitch);
                m.glitches = static_cast<int32_t>(filter_.Snapshot().glitches);
                break;
            case TofFallEvent::Kind::kSuppressedCooldown:
                m.kind = static_cast<uint8_t>(TofMsgKind::kSuppressed);
                m.suppressed = static_cast<int32_t>(filter_.Snapshot().suppressed);
                break;
            default:
                m.kind = 0xFF;   // 不发
                break;
        }
        if (m.kind != 0xFF) Publish(m);
    }
    if (fall_cb_) {
        TofFallEvent fwd = ev;
        if (stream_.load() || injecting_.load()) fwd.want_trigger = false;   // 流式/自检：绝不触发
        fall_cb_(fwd);
    }
}

// ============================================================================
// 参数 / 状态 / 流式 / 注入 / 诊断
// ============================================================================
bool TofSensor::ApplyParams(const TofFallParams& p) {
    if (TofParamsCheck(p) != TofParamIssue::kOk) return false;
    if (mutex_ == nullptr) {   // 未启动：无任务并发，只存参数
        params_ = p;
        return true;
    }
    if (!Lock()) return false;
    filter_.SetParams(p);
    params_ = p;
    Unlock();
    ESP_LOGI(TAG, "TOF 参数：窗口 %d~%d mm，连续 %d 帧，冷却 %d ms，合并窗口 %d ms，回波门限 %d.%02d Mcps，触发=%s",
             p.near_mm, p.threshold_mm, p.confirm_frames, p.cooldown_ms, p.gap_merge_ms, p.min_sig_x100 / 100,
             p.min_sig_x100 % 100, p.trigger ? "开" : "关");
    return true;
}

TofFallParams TofSensor::Params() const {
    if (mutex_ == nullptr) return params_;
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
    s.interrupts = ready_hits_.load();
    s.frames = frames_.load();
    s.i2c_errors = tof_i2c::Errors();
    s.i2c_retries = tof_i2c::Retries();
    s.queue_overflow = overflow_.load();
    s.stalls = stalls_.load();
    s.recover_fails = static_cast<uint32_t>(recover_streak_.load());
    s.recoveries = recoveries_.load();
    s.outages = outages_.load();
    s.read_fails = read_fails_.load();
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
        s.params = params_;
        s.pass = TofFallSnapshot{};
    }
    return s;
}

void TofSensor::ResetCounter() {
    if (mutex_ == nullptr) return;
    if (!Lock()) return;
    filter_.Reset();
    Unlock();
}

bool TofSensor::SetStream(bool on) {
    stream_.store(on);
    ESP_LOGI(TAG, "TOF 流式模式%s（读帧本来就是逐帧轮询；%s）", on ? "开：每帧打一行，触发强制关闭" : "关",
             ready_.load() ? "传感器就绪" : "传感器未就绪");
    return true;
}

bool TofSensor::StopRangingForTest() {
    if (!ready_.load() || !impl_) return false;
    if (!IoLock()) return false;
    bool ok = false;
    if (impl_->measuring) {
        ok = VL53L0X_StopMeasurement(&impl_->dev) == VL53L0X_ERROR_NONE;
        impl_->measuring = false;
    }
    IoUnlock();
    test_stopped_.store(true);
    ESP_LOGW(TAG, "自检：已主动停止测距（%s）→ 期望 ~1.5 s 后判停滞并原地重新初始化（观察 tof 停滞次数 +1）",
             ok ? "ok" : "失败");
    return ok;
}

bool TofSensor::Restart() {
    if (init_busy_.load()) {
        ESP_LOGW(TAG, "TOF 正在初始化/恢复中，tof restart 被拒绝（稍后再试）");
        return false;
    }
    if (task_ == nullptr) return Start(Params());
    RecoverChip("手动重启");
    return ready_.load();
}

bool TofSensor::InjectFrame(int mm, bool valid) {
    if (queue_ == nullptr || (!ready_.load() && !injecting_.load())) return false;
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
    // 注入只需要"驱动任务在跑"，**不要求传感器就绪** —— 模块坏掉时正好用 tofsim 验证计数/触发逻辑
    if (task_ == nullptr || injecting_.exchange(true)) return false;
    if (Lock()) {
        filter_.SyncInitial(esp_timer_get_time(), false);   // 从畅通重新起步（计数保留）
        if (queue_ != nullptr) xQueueReset(queue_);
        Unlock();
    }
    ESP_LOGI(TAG, "tofsim 开始：暂停真实读帧，过滤器从畅通重新起步（计数保留）");
    return true;
}

bool TofSensor::DiagBegin() {
    if (task_ == nullptr || io_mutex_ == nullptr) return false;
    if (diag_hold_.exchange(true)) return false;
    if (!IoLock()) {
        diag_hold_.store(false);
        return false;
    }
    // 任务从此跳过所有 I2C（只做 Tick）；当前正在进行的读帧已经等它做完
    return true;
}

void TofSensor::DiagEnd() {
    if (!diag_hold_.exchange(false)) return;
    IoUnlock();
}

void TofSensor::EndInjection() {
    if (!injecting_.exchange(false)) return;
    // 恢复后重新基线：自检期间的时间跨度不该被算成"物体离开"
    if (ready_.load()) {
        if (Lock()) {
            filter_.SyncInitial(esp_timer_get_time(), false);
            Unlock();
        }
        last_ok_io_us_.store(esp_timer_get_time());
        fail_streak_.store(0);
    }
    ESP_LOGI(TAG, "tofsim 结束：真实读帧已恢复");
}

// 环境探针：校准失败时手动做一次单次测距，把传感器的"所见"打出来（距离/回波/环境光/SPAD）
void TofSensor::EnvironmentProbe(void* devp) {
    VL53L0X_DEV dev = static_cast<VL53L0X_DEV>(devp);
    VL53L0X_RangingMeasurementData_t d{};
    if (VL53L0X_PerformSingleRangingMeasurement(dev, &d) == VL53L0X_ERROR_NONE) {
        ESP_LOGW(TAG,
                 "环境探针：状态 %d，距离 %d mm，回波 %.2f Mcps，环境光 %.2f Mcps，SPAD %d"
                 "（环境光远高于平时的 ~0.05 Mcps = 强光直射；距离 < 30 mm = 有物体贴着）",
                 static_cast<int>(d.RangeStatus), static_cast<int>(d.RangeMilliMeter),
                 static_cast<double>(d.SignalRateRtnMegaCps) / 65536.0,
                 static_cast<double>(d.AmbientRateRtnMegaCps) / 65536.0, static_cast<int>(d.EffectiveSpadRtnCount));
    } else {
        uint8_t v = 0;
        int ready_ms = -1, reads_ok = 0, read_fails = 0;
        (void)VL53L0X_WrByte(dev, 0x00, 0x00);
        (void)VL53L0X_WrByte(dev, kRegInterruptClear, 0x01);
        vTaskDelay(pdMS_TO_TICKS(2));
        (void)VL53L0X_WrByte(dev, 0x00, 0x01);
        for (int ms = 0; ms < 100; ++ms) {
            if (VL53L0X_RdByte(dev, kRegInterruptStatus, &v) == VL53L0X_ERROR_NONE) {
                ++reads_ok;
                read_fails = 0;
                if ((v & 0x07) != 0) {
                    ready_ms = ms;
                    break;
                }
            } else if (++read_fails >= 3) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(1));
        }
        uint8_t irq_cfg = 0, mask = 0;
        (void)VL53L0X_RdByte(dev, kRegInterruptConfig, &irq_cfg);
        (void)VL53L0X_RdByte(dev, 0x60, &mask);
        ESP_LOGW(TAG,
                 "环境探针：单次测距失败；启动测量后读 0x13 %d 次成功，就绪于 %d ms；末值 0x13=0x%02X"
                 "（中断配置 0x0A=0x%02X 掩码 0x60=0x%02X）",
                 reads_ok, ready_ms, v, irq_cfg, mask);
        (void)VL53L0X_WrByte(dev, 0x00, 0x00);
    }
    (void)VL53L0X_ClearInterruptMask(dev, 0);
}

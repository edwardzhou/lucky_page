// tof_diag.cc —— VL53L0X「为何未就绪」深诊断。接口说明见 tof_diag.h。
//
// 判据设计（每一步都要"可测"，不留"看起来像"）：
//   ① 空闲电平    —— I2C 空闲时两根线必须恒为高。悬空读低 = 模块外部上拉没起作用；采样出现低 = 有东西拉线。
//   ② 总线完整性  —— 不重试，每个速率连读 100 次 MODEL_ID：读错值/事务失败的比例就是"总线真实质量"。
//   ③ 写读回      —— 调优表/DataInit 全靠写寄存器，写路径必须验证（ST API 不校验写回）。
//   ④⑤ 快照      —— XSHUT 复位后的「上电快照」与 DataInit 后的「初始化快照」；之后每次测量再拍一张：
//                    测后 = 上电值 → **芯片在测量中被复位**（供电）；测后不变但没完成 → 芯片内部故障。
//   ⑥ 原始单次测距 —— 绕开 ST API，直接写 0x00=0x01、逐毫秒读 0x13，看测量到底完不完成、期间 I2C 是否掉线。
//   ⑦ 真正失败的那一步 —— PerformRefCalibration，带复位侦测。
#include "tof/tof_diag.h"

#include <stdio.h>
#include <string.h>

#include <memory>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "boards/board_config.h"
#include "tof/tof_i2c_bus.h"
#include "vl53l0x_api.h"

namespace tof_diag {
namespace {

constexpr int kRawTimeoutMs = 20;    // 原始事务超时（不重试：这里要的就是"总线真实成功率"）
constexpr int kReadsPerSpeed = 100;  // 每个速率读 MODEL_ID 的次数
constexpr int kWrLoops = 20;         // 写读回次数
constexpr int kAttempts = 6;         // 原始单次测距试验次数
constexpr int kPollMs = 400;         // 单次测距最长等待（上电默认预算 + 全序列远小于此）
constexpr int kIdleSamples = 500;    // 空闲电平采样次数（间隔 100 µs）

// 用于"芯片是否被复位"比对的 page0 配置寄存器：DataInit/ST 调优表会把其中若干个改成非上电默认值
// （0x0A 中断配置由 DataInit 写成 0x04；0x24/0x25/0x51/0x52 来自调优表）。只读，安全。
constexpr uint8_t kImageRegs[] = {0x01, 0x09, 0x0A, 0x24, 0x25, 0x51, 0x52};
constexpr int kImageN = static_cast<int>(sizeof(kImageRegs) / sizeof(kImageRegs[0]));
constexpr int kIdxIntCfg = 2;  // 0x0A 在 kImageRegs 里的下标

esp_err_t RawRead(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t* val) {
    return i2c_master_transmit_receive(dev, &reg, 1, val, 1, kRawTimeoutMs);
}

esp_err_t RawWrite(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t val) {
    const uint8_t buf[2] = {reg, val};
    return i2c_master_transmit(dev, buf, 2, kRawTimeoutMs);
}

/// 寄存器快照：bad[i] = 该寄存器这次没读到（不能参与比对，0xFF 本身是合法值）
struct Image {
    uint8_t v[kImageN] = {};
    bool bad[kImageN] = {};
    int errors = 0;
};

Image Snap(i2c_master_dev_handle_t dev) {
    Image im;
    for (int i = 0; i < kImageN; ++i) {
        if (RawRead(dev, kImageRegs[i], &im.v[i]) != ESP_OK) {
            im.bad[i] = true;
            ++im.errors;
        }
    }
    return im;
}

/// a 中所有读到的寄存器，在 b 里是否都读到且相等（b 读不到的不算相等）；a 全没读到 → false（无从判断）
bool MatchesAllReadable(const Image& a, const Image& b) {
    if (a.errors >= kImageN) return false;
    for (int i = 0; i < kImageN; ++i) {
        if (a.bad[i]) continue;
        if (b.bad[i] || a.v[i] != b.v[i]) return false;
    }
    return true;
}

void AppendImage(char* out, size_t cap, const Image& im) {
    out[0] = 0;
    size_t n = 0;
    for (int i = 0; i < kImageN && n + 10 < cap; ++i) {
        n += static_cast<size_t>(snprintf(out + n, cap - n, " %02X=%s", static_cast<unsigned>(kImageRegs[i]), im.bad[i] ? "XX" : "  "));
        if (!im.bad[i]) snprintf(out + n - 2, 3, "%02X", static_cast<unsigned>(im.v[i]));
    }
}

/// 把"测后快照"的归属说清楚：上电值（复位）/ 与测前相同（不变）/ 列出变化的寄存器
void DescribePost(const Image& post, const Image& pre, const Image& por, bool por_equals_init, char* out,
                  size_t cap) {
    if (!por_equals_init && MatchesAllReadable(post, por)) {
        snprintf(out, cap, "= 上电默认值 → ⚠ 芯片在测量中被复位！");
        return;
    }
    if (MatchesAllReadable(post, pre) && MatchesAllReadable(pre, post)) {
        snprintf(out, cap, "与测前相同（未复位）");
        return;
    }
    size_t n = static_cast<size_t>(snprintf(out, cap, "有变化但不是上电值："));
    for (int i = 0; i < kImageN && n + 14 < cap; ++i) {
        if (post.bad[i] || pre.bad[i] || post.v[i] == pre.v[i]) continue;
        n += static_cast<size_t>(snprintf(out + n, cap - n, " %02X:%02X→%02X", static_cast<unsigned>(kImageRegs[i]),
                                          static_cast<unsigned>(pre.v[i]), static_cast<unsigned>(post.v[i])));
    }
}

struct Idle {
    int sda_float = 0, scl_float = 0, sda_pu = 0, scl_pu = 0, low_sda = 0, low_scl = 0;
};

/// 两根线先复位成浮空输入读一次（外部上拉是否起作用），再开内部上拉（与 i2c_master 驱动的默认一致）采样
Idle SampleIdleLines() {
    const gpio_num_t pins[2] = {static_cast<gpio_num_t>(TOF_I2C_SDA_GPIO),
                                static_cast<gpio_num_t>(TOF_I2C_SCL_GPIO)};
    for (const gpio_num_t p : pins) {
        gpio_reset_pin(p);
        gpio_set_direction(p, GPIO_MODE_INPUT);
        gpio_set_pull_mode(p, GPIO_FLOATING);
    }
    vTaskDelay(pdMS_TO_TICKS(5));
    Idle r;
    r.sda_float = gpio_get_level(pins[0]);
    r.scl_float = gpio_get_level(pins[1]);
    for (const gpio_num_t p : pins) gpio_set_pull_mode(p, GPIO_PULLUP_ONLY);
    vTaskDelay(pdMS_TO_TICKS(5));
    r.sda_pu = gpio_get_level(pins[0]);
    r.scl_pu = gpio_get_level(pins[1]);
    for (int i = 0; i < kIdleSamples; ++i) {
        if (gpio_get_level(pins[0]) == 0) ++r.low_sda;
        if (gpio_get_level(pins[1]) == 0) ++r.low_scl;
        esp_rom_delay_us(100);
    }
    return r;
}

struct Integrity {
    int ok = 0, wrong = 0, err = 0;
    uint8_t first_wrong = 0;
    int Bad() const { return wrong + err; }
};

Integrity ReadModel(i2c_master_dev_handle_t dev) {
    Integrity r;
    for (int i = 0; i < kReadsPerSpeed; ++i) {
        uint8_t v = 0;
        const esp_err_t e = RawRead(dev, 0xC0, &v);
        if (e != ESP_OK) {
            ++r.err;
        } else if (v == TOF_MODEL_ID) {
            ++r.ok;
        } else {
            if (r.wrong == 0) r.first_wrong = v;
            ++r.wrong;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    return r;
}

struct WrTest {
    int err = 0, mismatch = 0;
};

WrTest WriteReadback(i2c_master_dev_handle_t dev) {
    WrTest r;
    for (int i = 0; i < kWrLoops; ++i) {
        const uint8_t want = (i % 2 == 0) ? 0x04 : 0x00;
        if (RawWrite(dev, 0x0A, want) != ESP_OK) ++r.err;
        uint8_t got = 0;
        if (RawRead(dev, 0x0A, &got) != ESP_OK) ++r.err;
        else if (got != want) ++r.mismatch;
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    (void)RawWrite(dev, 0x0A, 0x00);  // 复原默认
    return r;
}

void XshutReset() {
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
    vTaskDelay(pdMS_TO_TICKS(5));  // 手册 tBOOT ≈ 1.2 ms
}

struct Attempt {
    int ready_ms = -1;   // 首次读到就绪位的毫秒数（-1 = 等满 kPollMs 也没就绪）
    int read_errs = 0;   // 轮询期间读失败的次数（芯片掉线/NACK/超时）
    int first_err_ms = -1;  // 首次读失败的毫秒数（= 芯片开始掉线的时刻）
    int max_err_run = 0;    // 最长连续读失败次数（≈ 芯片离线时长，ms）
    uint8_t st13 = 0, st14 = 0;
};

/// 绕开 ST API 的单次测距：清中断 → 启动 → 逐毫秒读 RESULT__INTERRUPT_STATUS(0x13)
Attempt SingleShot(i2c_master_dev_handle_t dev) {
    Attempt a;
    (void)RawWrite(dev, 0x0B, 0x01);  // SYSTEM__INTERRUPT_CLEAR：清"新测量就绪"
    (void)RawWrite(dev, 0x00, 0x00);  // 停
    vTaskDelay(pdMS_TO_TICKS(2));
    (void)RawWrite(dev, 0x00, 0x01);  // 单次测距
    int run = 0;
    for (int ms = 0; ms < kPollMs; ++ms) {
        uint8_t v = 0;
        if (RawRead(dev, 0x13, &v) == ESP_OK) {
            a.st13 = v;
            run = 0;
            if ((v & 0x07) != 0) {
                a.ready_ms = ms;
                break;
            }
        } else {
            ++a.read_errs;
            if (a.first_err_ms < 0) a.first_err_ms = ms;
            if (++run > a.max_err_run) a.max_err_run = run;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    if (RawRead(dev, 0x14, &a.st14) != ESP_OK) ++a.read_errs;
    (void)RawWrite(dev, 0x00, 0x00);
    (void)RawWrite(dev, 0x0B, 0x01);
    return a;
}

const char* RangeStatusName(uint8_t s) {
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

void SpeedLabel(uint32_t hz, char* out, size_t cap) {
    if (hz % 1000 == 0) snprintf(out, cap, "%u kHz", static_cast<unsigned>(hz / 1000));
    else snprintf(out, cap, "%.1f kHz", static_cast<double>(hz) / 1000.0);
}

}  // namespace

void Run() {
    char label[24];
    SpeedLabel(TOF_I2C_HZ, label, sizeof(label));
    printf("==== TOF 深诊断（占用 I2C 约 3~6 s；SDA=G%d SCL=G%d，驱动速率 %s）====\n",
           static_cast<int>(TOF_I2C_SDA_GPIO), static_cast<int>(TOF_I2C_SCL_GPIO), label);
    printf("开机以来 I2C：失败 %u 次、被重试吸收 %u 次（被吸收 = 总线已经临界）\n",
           static_cast<unsigned>(tof_i2c::Errors()), static_cast<unsigned>(tof_i2c::Retries()));
    // 驱动把总线常开着（恢复时复用同一条总线）→ 串口侧先 `DiagBegin()` 暂停驱动并持住 I/O 锁再进来。
    // 这里只判断「总线是不是本次诊断自己建的」：自己建的才做空闲电平采样、才在结束时关掉。
    const bool own_bus = !tof_i2c::Ready();

    // ---------- ① 空闲电平（只有自己建总线时才做：驱动持有总线时引脚归 I2C，不能重新配置成 GPIO） ----------
    Idle idle;
    if (own_bus) {
        idle = SampleIdleLines();
        printf("① 空闲线路：SDA(G%d) 悬空=%c 内部上拉=%c；SCL(G%d) 悬空=%c 内部上拉=%c；开上拉采样 %d 次：SDA 低 %d 次、SCL 低 %d 次\n",
               static_cast<int>(TOF_I2C_SDA_GPIO), idle.sda_float ? 'H' : 'L', idle.sda_pu ? 'H' : 'L',
               static_cast<int>(TOF_I2C_SCL_GPIO), idle.scl_float ? 'H' : 'L', idle.scl_pu ? 'H' : 'L',
               kIdleSamples, idle.low_sda, idle.low_scl);
    } else {
        printf("① 空闲电平：驱动持有 I2C 总线（引脚归 I2C），跳过线路采样\n");
    }
    if (own_bus && (idle.sda_float == 0 || idle.scl_float == 0)) {
        printf("   ⚠ 悬空读不到高：模块的外部上拉没起作用（模块没供电，或上拉接在没电的 VIN 上）\n");
    }
    if (own_bus && (idle.low_sda != 0 || idle.low_scl != 0)) {
        printf("   ⚠ 空闲时出现低电平：有东西在拉线（接触不良 / 短路 / 别的器件）—— I2C 必然间歇失败\n");
    }

    // ---------- ②③ 总线完整性 + 写读回 ----------
    esp_err_t e = own_bus ? tof_i2c::OpenBus(TOF_I2C_SDA_GPIO, TOF_I2C_SCL_GPIO, TOF_I2C_HZ) : ESP_OK;
    if (e != ESP_OK) {
        printf("建 I2C 总线失败：%s（两根线被拉死时驱动建不起来）\n", esp_err_to_name(e));
        return;
    }
    printf("② 总线完整性（不重试；每个速率读 %d 次 MODEL_ID(0xC0)，期望 0x%02X）：\n", kReadsPerSpeed,
           static_cast<unsigned>(TOF_MODEL_ID));
    const uint32_t speeds[] = {10000, TOF_I2C_HZ, 100000, 400000};
    Integrity at[4] = {};
    for (int s = 0; s < 4; ++s) {
        SpeedLabel(speeds[s], label, sizeof(label));
        i2c_master_dev_handle_t dv = nullptr;
        if (tof_i2c::AddDevice(TOF_I2C_ADDR, speeds[s], &dv) != ESP_OK) {
            printf("   %s: 建设备句柄失败\n", label);
            at[s].err = kReadsPerSpeed;
            continue;
        }
        at[s] = ReadModel(dv);
        tof_i2c::RemoveDevice(dv);
        char wrong_txt[24] = "";
        if (at[s].wrong != 0) snprintf(wrong_txt, sizeof(wrong_txt), "（首见 0x%02X）", static_cast<unsigned>(at[s].first_wrong));
        printf("   %s: 成功 %d/%d  读错值 %d%s  事务失败 %d\n", label, at[s].ok, kReadsPerSpeed,
               at[s].wrong, wrong_txt, at[s].err);
    }
    WrTest wr{};
    i2c_master_dev_handle_t dev = nullptr;
    if (tof_i2c::AddDevice(TOF_I2C_ADDR, TOF_I2C_HZ, &dev) == ESP_OK) {
        wr = WriteReadback(dev);
        tof_i2c::RemoveDevice(dev);
    }
    SpeedLabel(TOF_I2C_HZ, label, sizeof(label));
    printf("③ 写读回（0x0A 交替写 0x04/0x00 共 %d 次 @%s）：事务失败 %d、读回不符 %d → %s\n", kWrLoops, label,
           wr.err, wr.mismatch,
           (wr.err == 0 && wr.mismatch == 0) ? "写路径可靠" : "⚠ 写路径不可靠（初始化写的调优表可能没写对）");
    if (own_bus) tof_i2c::CloseBus();   // 驱动自己建的总线不能关：它随后还要用

    // ---------- ④ XSHUT 硬复位 → 上电快照 ----------
    XshutReset();
    e = own_bus ? tof_i2c::OpenBus(TOF_I2C_SDA_GPIO, TOF_I2C_SCL_GPIO, TOF_I2C_HZ) : ESP_OK;
    if (e != ESP_OK) {
        printf("④ XSHUT 复位后建 I2C 总线失败：%s\n", esp_err_to_name(e));
        return;
    }
    dev = nullptr;
    if (tof_i2c::AddDevice(TOF_I2C_ADDR, TOF_I2C_HZ, &dev) != ESP_OK) {
        printf("④ XSHUT 复位后 0x%02X 无应答（模块没起来：XSHUT 接线/供电/模块坏）\n", static_cast<unsigned>(TOF_I2C_ADDR));
        if (own_bus) tof_i2c::CloseBus();
        return;
    }
    const Image por = Snap(dev);
    uint8_t st13 = 0, st14 = 0;
    (void)RawRead(dev, 0x13, &st13);
    (void)RawRead(dev, 0x14, &st14);
    char buf[192];
    AppendImage(buf, sizeof(buf), por);
    printf("④ XSHUT 复位后的上电快照：%s；0x13=0x%02X 0x14=0x%02X\n", buf, st13, st14);

    // ---------- ⑤ ST 初始化链（与驱动 Start() 同序，走到 StaticInit） ----------
    auto sd = std::make_unique<VL53L0X_Dev_t>();
    sd->I2cDevAddr = TOF_I2C_ADDR;
    sd->i2c = dev;
    sd->comms_speed_khz = static_cast<uint16_t>(TOF_I2C_HZ / 1000);
    VL53L0X_DeviceInfo_t info{};
    const VL53L0X_Error s1 = VL53L0X_DataInit(sd.get());
    const VL53L0X_Error s2 = (s1 == VL53L0X_ERROR_NONE) ? VL53L0X_GetDeviceInfo(sd.get(), &info) : s1;
    const VL53L0X_Error s3 = (s2 == VL53L0X_ERROR_NONE) ? VL53L0X_StaticInit(sd.get()) : s2;
    const Image init = Snap(dev);
    AppendImage(buf, sizeof(buf), init);
    printf("⑤ ST 初始化链：DataInit=%d GetDeviceInfo=%d（型号 0x%02X 版本 %u.%u）StaticInit=%d\n",
           static_cast<int>(s1), static_cast<int>(s2), static_cast<unsigned>(info.ProductType),
           static_cast<unsigned>(info.ProductRevisionMajor), static_cast<unsigned>(info.ProductRevisionMinor),
           static_cast<int>(s3));
    printf("   初始化后快照：%s\n", buf);
    printf("   0x0A 中断配置 = 0x%02X（DataInit 成功且没被复位时应为 0x04；读到 0x00 = 芯片刚被复位 或 写没进去）\n",
           init.bad[kIdxIntCfg] ? 0xFF : init.v[kIdxIntCfg]);
    const bool por_equals_init = MatchesAllReadable(por, init) && MatchesAllReadable(init, por);
    if (por_equals_init) {
        printf("   ⚠ 上电快照与初始化快照完全相同：本组寄存器对这块芯片没有区分度，下面的「复位」判定不可靠\n");
    }

    // ---------- ⑥ 原始单次测距 ----------
    int completed = 0, resets = 0, lost = 0;
    if (s3 == VL53L0X_ERROR_NONE) {
        printf("⑥ 原始单次测距 ×%d（写 0x00=0x01 后逐毫秒读 0x13；就绪 = 低 3 位非 0）：\n", kAttempts);
        for (int k = 0; k < kAttempts; ++k) {
            const Image pre = Snap(dev);
            const Attempt a = SingleShot(dev);
            const Image post = Snap(dev);
            DescribePost(post, pre, por, por_equals_init, buf, sizeof(buf));
            const bool reset = (!por_equals_init) && MatchesAllReadable(post, por);
            const uint8_t status = static_cast<uint8_t>((a.st14 >> 3) & 0x0F);
            if (a.ready_ms >= 0) {
                ++completed;
                printf("   #%d ✅ 完成（就绪于 %d ms，距离状态=%u %s）", k + 1, a.ready_ms, status,
                       RangeStatusName(status));
            } else {
                printf("   #%d ✗ 未完成（等满 %d ms，0x13=0x%02X）", k + 1, kPollMs, a.st13);
            }
            printf("；轮询读失败 %d 次", a.read_errs);
            if (a.read_errs > 0) printf("（首次于 %d ms、最长连续 %d 次 ≈ 离线 %d ms）", a.first_err_ms, a.max_err_run, a.max_err_run);
            printf("；测后快照 %s\n", buf);
            if (a.read_errs > 0) ++lost;
            if (reset) {
                ++resets;
                printf("   → 已确认芯片在测量中复位；后面的试验会落在未初始化的芯片上，到此为止\n");
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }

    // ---------- ⑦ 启动链里真正报错的那一步 ----------
    int cal_code = 0;
    bool cal_reset = false;
    if (resets == 0 && s3 == VL53L0X_ERROR_NONE) {
        uint8_t vhv = 0, phase = 0;
        const Image pre = Snap(dev);
        const VL53L0X_Error sc = VL53L0X_PerformRefCalibration(sd.get(), &vhv, &phase);
        const Image post = Snap(dev);
        cal_code = static_cast<int>(sc);
        cal_reset = (!por_equals_init) && MatchesAllReadable(post, por);
        DescribePost(post, pre, por, por_equals_init, buf, sizeof(buf));
        printf("⑦ PerformRefCalibration（启动链里报错的这一步）：错误码 %d（-7=等不到测量完成；VHV=%u 相位=0x%02X）；测后快照 %s\n",
               cal_code, static_cast<unsigned>(vhv), static_cast<unsigned>(phase), buf);
    }
    (void)RawWrite(dev, 0x00, 0x00);
    // 先删设备句柄再删总线（总线上还挂着设备时 i2c_del_master_bus 会失败并泄漏总线）；驱动建的总线不关
    tof_i2c::RemoveDevice(dev);
    if (own_bus) tof_i2c::CloseBus();

    // ---------- 结论 ----------
    SpeedLabel(TOF_I2C_HZ, label, sizeof(label));
    const bool idle_bad = own_bus && (idle.low_sda != 0 || idle.low_scl != 0 || idle.sda_float == 0 || idle.scl_float == 0);
    const bool bus_bad = idle_bad || wr.err != 0 || wr.mismatch != 0 || at[1].Bad() >= 5;
    printf("==== 结论 ====\n");
    if (at[0].Bad() == 0 && at[1].Bad() >= 5) {
        printf("· 总线：10 kHz 全好、%s 有 %d/%d 次出错 → 速率余量不足（线太长/上拉太弱/地线太细）\n", label,
               at[1].Bad(), kReadsPerSpeed);
    } else if (bus_bad) {
        printf("· 总线：⚠ 不可靠（空闲低电平/读错值/事务失败/写读回不符，见 ①②③）→ 先理线：缩短 SDA/SCL/GND、确认模块 VIN 供电与上拉\n");
    } else {
        printf("· 总线：✅ 空闲时可靠（100 次读全对、写读回全对）；若 ①②③ 全绿而运行期仍出错，出错发生在测量期间（见下）\n");
    }
    if (s3 != VL53L0X_ERROR_NONE) {
        printf("· 芯片：初始化链在 %s 就失败（错误码 %d），无法继续测距试验；多半仍是总线/供电问题，按上一条处理\n",
               s1 != VL53L0X_ERROR_NONE ? "DataInit" : (s2 != VL53L0X_ERROR_NONE ? "GetDeviceInfo" : "StaticInit"),
               static_cast<int>(s3));
    } else if (resets > 0 || cal_reset) {
        printf("· 芯片：⚠ **测量过程中寄存器回到上电默认值 = 芯片在发激光时被复位**（供电跌落）。与固件无关。\n");
        printf("  处置：万用表/示波器看模块 VIN 在测量瞬间的带载电压；VIN 就近并 100 µF 电解 + 100 nF；\n");
        printf("        模块换独立 3V3/5V 电源并共地；换短而粗的供电线；仍复位则换模块。\n");
    } else if (completed == kAttempts && cal_code == 0) {
        printf("· 芯片：✅ 此刻连续 %d 次测量全部完成、校准也通过 —— 传感器是好的，「未就绪」是间歇性的。\n",
               kAttempts);
        printf("  多半是供电在临界（冷机/热机、WiFi 发射时 VIN 跌落）：给模块加去耦并等它自己恢复（后台每 60 s 重试）。\n");
    } else if (lost > 0) {
        printf("· 芯片：⚠ 测量期间 I2C 掉线 %d 次、但寄存器没有回到上电值 → 芯片在测量中失去应答\n", lost);
        printf("  （供电跌到欠压但没到复位 / 测量时总线被拉死）。处置同上：先查供电与接线。\n");
    } else {
        printf("· 芯片：✗ 不复位、总线也通，但测量从不完成（PerformRefCalibration=%d）→ 模块内部测距核心故障，换模块。\n",
               cal_code);
    }
}

}  // namespace tof_diag

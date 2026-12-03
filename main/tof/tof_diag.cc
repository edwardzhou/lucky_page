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

#include <atomic>
#include <memory>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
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


// ---------- INT 通路验证用：ISR 只做计数（不在 ISR 里取时间/打日志） ----------
std::atomic<uint32_t> s_int_edges{0};
void IRAM_ATTR IntEdgeIsr(void* arg) {
    (void)arg;
    s_int_edges.fetch_add(1, std::memory_order_relaxed);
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


// ============================================================================
// GPIO38（INT）中断通路验证（串口 `tof int [ms]`；调用前驱动已 DiagBegin 暂停）
//
// 判据（可测、不靠猜）：
//   · 芯片在连续测距时，每完成一次测量 → INT 脚拉低（NEW_MEASURE_READY，低有效）；
//     主机清中断（0x0B=0x01/0x00）后 → INT 回高；下一次测量完成 → 再一个**下降沿**。
//   · 所以：装下降沿 ISR 收到的**边沿数** 应当 ≈ 读到并清掉的**帧数**。
//   边沿数正常 = GPIO38 这条线真的能把中断送进 ESP32（接线/极性/模块 INT 配置都对）。
// ============================================================================
void RunIntTest(int duration_ms) {
    if (duration_ms < 500) duration_ms = 500;
    if (duration_ms > 15000) duration_ms = 15000;
    const auto pin = static_cast<gpio_num_t>(TOF_INT_GPIO);
    printf("==== TOF INT 验证（GPIO%d，采样 %d ms）====\n", static_cast<int>(TOF_INT_GPIO), duration_ms);
    printf("说明：驱动已被暂停（DiagBegin），本测试独占 I2C；ISR 只计数，读帧/清中断在任务里做\n");

    // ① 先把 INT 配成普通输入，看看当前电平（空闲应高；低 = 正有"新测量就绪"未清）
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << TOF_INT_GPIO;
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.intr_type = GPIO_INTR_DISABLE;
    (void)gpio_config(&io);
    int low = 0;
    for (int i = 0; i < 100; ++i) {
        if (gpio_get_level(pin) == 0) ++low;
        esp_rom_delay_us(1000);
    }
    printf("① 初始电平：100 次采样里低 %d 次（INT 低有效：空闲高；低=有一次中断没被清）\n", low);

    // ② 装下降沿中断（ISR 只做 ++）
    const esp_err_t srv = gpio_install_isr_service(0);
    if (srv != ESP_OK && srv != ESP_ERR_INVALID_STATE) {
        printf("② gpio_install_isr_service 失败：%s → 无法验证中断\n", esp_err_to_name(srv));
        return;
    }
    s_int_edges.store(0);
    (void)gpio_set_intr_type(pin, GPIO_INTR_NEGEDGE);
    if (gpio_isr_handler_add(pin, IntEdgeIsr, nullptr) != ESP_OK) {
        printf("② gpio_isr_handler_add 失败 → 无法验证中断\n");
        (void)gpio_set_intr_type(pin, GPIO_INTR_DISABLE);
        return;
    }
    (void)gpio_intr_enable(pin);
    printf("② 已装下降沿中断（GPIO_INTR_NEGEDGE）\n");
    int self_edges = -1;   // ESP32 侧自测收到的边沿数（-1 = 没做）
    // ③ 设备句柄（总线上已有驱动建好的总线；诊断只加/删设备）
    i2c_master_dev_handle_t dev = nullptr;
    if (tof_i2c::AddDevice(TOF_I2C_ADDR, TOF_I2C_HZ, &dev) != ESP_OK) {
        printf("③ 建 I2C 设备句柄失败：0x%02X 不应答（模块没起来）→ 无法验证中断\n",
               static_cast<unsigned>(TOF_I2C_ADDR));
        (void)gpio_isr_handler_remove(pin);
        (void)gpio_set_intr_type(pin, GPIO_INTR_DISABLE);
        return;
    }

    uint8_t mode = 0xFF, irq_cfg = 0xFF, int_status = 0xFF;
    (void)RawRead(dev, 0x00, &mode);
    (void)RawRead(dev, 0x0A, &irq_cfg);
    (void)RawRead(dev, 0x13, &int_status);
    printf("③ 芯片：0x00(模式)=0x%02X 0x0A(中断配置)=0x%02X 0x13(中断状态)=0x%02X\n",
           static_cast<unsigned>(mode), static_cast<unsigned>(irq_cfg), static_cast<unsigned>(int_status));
    printf("   （NEW_MEASURE_READY 时 0x0A 低 3 位应为 0x04；0x13 低 3 位非 0 = 有数据就绪）\n");


    const auto clear_int = [dev]() {
        (void)RawWrite(dev, 0x0B, 0x01);
        (void)RawWrite(dev, 0x0B, 0x00);
    };
    clear_int();   // 先清一次：模块有数据未清时 INT 是常低，自测拉不出下降沿

    // ④ 保证芯片在连续测距：若是上电默认状态（驱动没初始化成功过）先走最小初始化链；
    //    已配置过就先清中断等一次就绪；等不到再主动启动连续测距。
    std::unique_ptr<VL53L0X_Dev_t> sd;
    bool inited_here = false;
    if ((irq_cfg & 0x07) != 0x04) {
        auto d = std::make_unique<VL53L0X_Dev_t>();
        d->I2cDevAddr = TOF_I2C_ADDR;
        d->i2c = dev;
        d->comms_speed_khz = static_cast<uint16_t>(TOF_I2C_HZ / 1000);
        VL53L0X_DeviceInfo_t info{};
        const VL53L0X_Error e0 = VL53L0X_DataInit(d.get());
        const VL53L0X_Error e1 = (e0 == VL53L0X_ERROR_NONE) ? VL53L0X_GetDeviceInfo(d.get(), &info) : e0;
        const VL53L0X_Error e2 = (e1 == VL53L0X_ERROR_NONE) ? VL53L0X_StaticInit(d.get()) : e1;
        const VL53L0X_Error e3 = (e2 == VL53L0X_ERROR_NONE)
                                     ? VL53L0X_SetMeasurementTimingBudgetMicroSeconds(d.get(), TOF_TIMING_BUDGET_US)
                                     : e2;
        const VL53L0X_Error e4 =
            (e3 == VL53L0X_ERROR_NONE)
                ? VL53L0X_SetGpioConfig(d.get(), 0, VL53L0X_DEVICEMODE_CONTINUOUS_RANGING,
                                        VL53L0X_GPIOFUNCTIONALITY_NEW_MEASURE_READY, VL53L0X_INTERRUPTPOLARITY_LOW)
                : e3;
        printf("④b 芯片是未初始化状态 → 跑最小初始化链：DataInit=%d GetDeviceInfo=%d(型号 0x%02X) "
               "StaticInit=%d TimingBudget=%d GpioConfig=%d\n",
               static_cast<int>(e0), static_cast<int>(e1), static_cast<unsigned>(info.ProductType),
               static_cast<int>(e2), static_cast<int>(e3), static_cast<int>(e4));
        if (e4 == VL53L0X_ERROR_NONE) {
            inited_here = true;
            sd = std::move(d);
            (void)VL53L0X_SetDeviceMode(sd.get(), VL53L0X_DEVICEMODE_CONTINUOUS_RANGING);
            (void)VL53L0X_StartMeasurement(sd.get());
            esp_rom_delay_us(50000);
        } else {
            printf("   ⚠ 初始化没走通 → 这次测不出模块 INT（先按 `tof diag` 结论修硬件）\n");
        }
    }

    bool started_here = false;
    clear_int();
    bool ready_now = false;
    for (int i = 0; i < 150 && !ready_now; ++i) {
        uint8_t v = 0;
        if (RawRead(dev, 0x13, &v) == ESP_OK && (v & 0x07) != 0) ready_now = true;
        else esp_rom_delay_us(2000);
    }
    if (!ready_now) {
        (void)RawWrite(dev, 0x00, 0x00);
        clear_int();
        (void)RawWrite(dev, 0x00, 0x01);   // 0x00=0x01 连续测距
        started_here = true;
        printf("④ 芯片当前没在测距 → 已写 0x00=0x01 启动（诊断结束会停掉并交还驱动）\n");
        esp_rom_delay_us(30000);
        clear_int();
    } else {
        printf("④ 芯片正在连续测距（0x13 已报数据就绪）\n");
    }

    // ⑤ 采样：每 1 ms 看一次 ISR 计数（记录边沿间隔），读到数据就绪就清中断
    const int64_t t0 = esp_timer_get_time();
    const int64_t dur_us = static_cast<int64_t>(duration_ms) * 1000;
    uint32_t last_edges = s_int_edges.load();
    uint32_t edges = 0, frames = 0, clear_errs = 0;
    int intervals[64] = {};
    int n_int = 0;
    int64_t last_edge_us = 0;
    int level_low = 0, level_n = 0;
    while ((esp_timer_get_time() - t0) < dur_us) {
        if (gpio_get_level(pin) == 0) ++level_low;
        ++level_n;
        const uint32_t e = s_int_edges.load();
        if (e != last_edges) {
            const int64_t now_us = esp_timer_get_time();
            if (last_edge_us != 0 && n_int < 64) {
                intervals[n_int++] = static_cast<int>((now_us - last_edge_us) / 1000);
            }
            last_edge_us = now_us;
            edges += e - last_edges;
            last_edges = e;
        }
        uint8_t v = 0;
        if (RawRead(dev, 0x13, &v) == ESP_OK && (v & 0x07) != 0) {
            ++frames;
            (void)RawWrite(dev, 0x0B, 0x01);
            if (RawWrite(dev, 0x0B, 0x00) != ESP_OK) ++clear_errs;
        }
        esp_rom_delay_us(1000);
    }
    edges += s_int_edges.load() - last_edges;   // 收尾：最后一批边沿
    const int64_t elapsed_ms = (esp_timer_get_time() - t0) / 1000;

    int min_ms = 0, max_ms = 0, sum_ms = 0;
    for (int i = 0; i < n_int; ++i) {
        if (i == 0 || intervals[i] < min_ms) min_ms = intervals[i];
        if (i == 0 || intervals[i] > max_ms) max_ms = intervals[i];
        sum_ms += intervals[i];
    }
    const double avg_ms = n_int > 0 ? static_cast<double>(sum_ms) / n_int : 0.0;
    const double hz = elapsed_ms > 0 ? static_cast<double>(edges) * 1000.0 / elapsed_ms : 0.0;

    printf("⑤ 采样 %lld ms：ISR 下降沿 %u 个、读到并清掉的帧 %u 个、清中断失败 %u 次\n",
           static_cast<long long>(elapsed_ms), static_cast<unsigned>(edges), static_cast<unsigned>(frames),
           static_cast<unsigned>(clear_errs));
    printf("   INT 采样低电平比例 %d/%d；边沿间隔 %d 段：最小 %d ms / 平均 %.1f ms / 最大 %d ms → 约 %.1f Hz\n",
           level_low, level_n, n_int, min_ms, avg_ms, max_ms, hz);

    // ②b ESP32 侧自测（放在模块实测之后：自测必须让模块先把 INT 释放成高，否则拉不出下降沿）
    //    G38 是开漏输入，模块 INT 也是开漏 —— 把 G38 临时当开漏输出自拉 5 个下降沿，
    //    验证「引脚 → GPIO 矩阵 → ISR」整条路。模块 INT 同为开漏，推低不会与它打架。
    (void)RawWrite(dev, 0x00, 0x00);   // 先停测距，否则模块每 ~20 ms 又把 INT 拉低
    clear_int();
    for (int i = 0; i < 100 && gpio_get_level(pin) == 0; ++i) esp_rom_delay_us(1000);
    const bool line_high = gpio_get_level(pin) != 0;
    if (!line_high) {
        printf("②b ESP32 侧自测：跳过（模块仍把 INT 拉在低电平，无法自拉自测）\n");
    } else {
        gpio_config_t od = {};
        od.pin_bit_mask = 1ULL << TOF_INT_GPIO;
        od.mode = GPIO_MODE_INPUT_OUTPUT_OD;   // 输出同时保留输入（否则读不到自己拉的电平、也收不到中断）
        od.pull_up_en = GPIO_PULLUP_ENABLE;
        od.pull_down_en = GPIO_PULLDOWN_DISABLE;
        od.intr_type = GPIO_INTR_DISABLE;
        (void)gpio_config(&od);
        (void)gpio_set_intr_type(pin, GPIO_INTR_NEGEDGE);   // gpio_config 会把中断关掉，这里重新开
        (void)gpio_intr_enable(pin);
        const uint32_t self0 = s_int_edges.load();
        for (int i = 0; i < 5; ++i) {
            (void)gpio_set_level(pin, 0);
            esp_rom_delay_us(3000);
            (void)gpio_set_level(pin, 1);
            esp_rom_delay_us(3000);
        }
        self_edges = static_cast<int>(s_int_edges.load() - self0);
        printf("②b ESP32 侧自测（开漏自拉 5 个下降沿）：ISR 收到 %d 个 → %s\n", self_edges,
               self_edges >= 3 ? "✅ 引脚 + ISR 通路正常" : "⚠ 边沿太少（GPIO 矩阵/中断服务异常）");
        // 还原成输入 + 重新开中断
        (void)gpio_config(&io);
        (void)gpio_set_intr_type(pin, GPIO_INTR_NEGEDGE);
        (void)gpio_intr_enable(pin);
    }
    (void)RawWrite(dev, 0x00, 0x01);   // 恢复连续测距（驱动 DiagEnd 后继续轮询）
    esp_rom_delay_us(30000);
    // ⑥ 结论
    printf("==== 结论 ====\n");
    if (edges >= 3) {
        // 模块实测已经证明整条通路（ISR 收到的是模块的真实中断沿），自测反而常被模块占线干扰
        printf("· ESP32 侧（G%d + ISR）：✅ 已由模块实测证明（ISR 真收到 %u 个模块中断沿；开漏自测 %s）\n",
               static_cast<int>(TOF_INT_GPIO), static_cast<unsigned>(edges),
               self_edges < 0 ? "因模块占线跳过" : "受模块占线影响，仅供参考");
    } else if (self_edges >= 0) {
        printf("· ESP32 侧（G%d + ISR）：%s（开漏自拉 5 个下降沿，ISR 收到 %d 个；模块侧没测到数据）\n",
               static_cast<int>(TOF_INT_GPIO), self_edges >= 3 ? "✅ 引脚与中断服务通路正常" : "⚠ 异常（中断收不到）",
               self_edges);
    } else {
        printf("· ESP32 侧（G%d + ISR）：本次无法判定（模块占着 INT 低、且模块侧也没数据）\n",
               static_cast<int>(TOF_INT_GPIO));
    }
    if (edges >= 3 && frames >= 3 && edges * 2 >= frames && frames * 2 >= edges) {
        printf("· GPIO%d 中断通路：✅ 正常 —— 收到 %u 个下降沿，与清掉的 %u 帧匹配（≈%.1f Hz），"
               "说明模块 INT 真的送到了 G%d\n",
               static_cast<int>(TOF_INT_GPIO), static_cast<unsigned>(edges), static_cast<unsigned>(frames), hz,
               static_cast<int>(TOF_INT_GPIO));
    } else if (edges == 0 && frames > 0) {
        printf("· GPIO%d 中断通路：⚠ 帧读得到、但一个下降沿都没有 —— INT 线没接到 G%d / 模块 INT 未配置"
               "（0x0A=0x%02X，低 3 位应为 0x04）/ 极性不是低有效 / 引脚接错\n",
               static_cast<int>(TOF_INT_GPIO), static_cast<int>(TOF_INT_GPIO), static_cast<unsigned>(irq_cfg));
    } else if (edges > 0 && frames == 0) {
        printf("· 有中断沿但读不到数据就绪 → 0x13/清中断异常，先跑 `tof diag` 看芯片是否在测量中复位\n");
    } else {
        printf("· 中断与帧都没有：芯片没在测距（多半是模块复位/未供电）→ 先按 tof diag 结论修硬件，再复测 INT\n");
    }

    // ⑦ 还原：删 ISR、INT 还原成"只做诊断电平的输入"、停掉测试启动的测距、删设备句柄
    (void)gpio_isr_handler_remove(pin);
    (void)gpio_set_intr_type(pin, GPIO_INTR_DISABLE);
    gpio_config_t restore = {};
    restore.pin_bit_mask = 1ULL << TOF_INT_GPIO;
    restore.mode = GPIO_MODE_INPUT;
    restore.pull_up_en = GPIO_PULLUP_ENABLE;
    restore.pull_down_en = GPIO_PULLDOWN_DISABLE;
    restore.intr_type = GPIO_INTR_DISABLE;
    (void)gpio_config(&restore);
    if (inited_here && sd) (void)VL53L0X_StopMeasurement(sd.get());
    if (started_here) (void)RawWrite(dev, 0x00, 0x00);
    tof_i2c::RemoveDevice(dev);
    printf("⑦ 已还原：ISR 已删、INT 恢复成诊断输入%s\n", started_here ? "、测试启动的测距已停止" : "");
}

}  // namespace tof_diag

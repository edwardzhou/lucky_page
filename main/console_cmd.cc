// console_cmd.cc — 串口排障命令（设计 §8.3）
//   draw / ptest / pstatus / pprobe / ppins / pscan / pdump /
//   preceipt / ptmpl / pflow / pswap / prizes / gbtest
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_rom_sys.h"   // esp_rom_delay_us（irsim 的微秒级波形忙等）
#include "esp_vfs_dev.h"
// ESP-IDF v6：esp_vfs_usb_serial_jtag.h 移除，VFS 行结尾设置改用 USB-Serial-JTAG 驱动的新 API
// （esp_vfs_dev_usb_serial_jtag_* → usb_serial_jtag_vfs_*，见迁移指引 6.0/storage）
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_wifi.h"   // esp_wifi_statis_dump（wstat）
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "application.h"
#include "ir/ir_sensor.h"
#include "lottery/prize_pool.h"
#include "printer/gbk_encoder.h"
#include "printer/printer_uart.h"
#include "printer/printer_probe.h"
#include "tof/tof_diag.h"
#include "tof_fail_reason.h"
#include "tof/tof_i2c_bus.h"
#include "lottery/time_source.h"
#include "wifi/wifi_config.h"
#include "network/ethernet.h"
#include "network/net_tuning.h"
#include "web/web_server.h"
#include "wifi/wifi_manager.h"
#include "speaker/speaker_service.h"
#include "printer/receipt_defaults.h"
#include "printer/receipt_render.h"
#include "printer/receipt_template.h"
#include "settings.h"
#include "network_reset.h"

#define TAG "Console"

// ============================ 抽奖/打印 ============================
static void CmdDraw() {
    Application::GetInstance().Schedule([]() {
        if (!Application::GetInstance().controller().Trigger()) {
            printf("busy（状态 %s）\n", Application::GetInstance().controller().StateName());
        } else {
            printf("started\n");
        }
    });
}

// psample —— 用**当前保存的版式**打一张样张（走真实出票链路）
static void CmdPsample() {
    ReceiptTemplateV3 t = LoadTemplateFromSettings();
    std::string err = t.Validate();
    if (!err.empty()) {
        printf("当前版式非法: %s\n", err.c_str());
        return;
    }
    printf("按当前版式打样：%u 块, 纸宽 %d 列, 页面模式=%s\n", (unsigned)t.blocks.size(),
           t.paper_cols, Settings::GetInstance().printer_pagemode() ? "开" : "关");
    Application::GetInstance().Schedule([t]() { Application::GetInstance().PrintTemplateForTest(t); });
    printf("已入队（1 秒后开始打印）\n");
}

static void CmdPtest() {
    Application::GetInstance().Schedule(
        []() { Application::GetInstance().PrintTestTicket(); });
    printf("queued\n");
}

static const char* FlowName(int m) {
    switch (m) {
        case 1: return "cts ";   // 打印机→ESP32（仅状态回读）
        case 2: return "rts ";   // ESP32→打印机（打印方向）
        case 3: return "both";
        default: return "off ";
    }
}

// 在位状态名（pstatus / penable 共用）：present 1/0/-1 + 是否强制
static const char* PresentName(int present, bool forced) {
    switch (present) {
        case 1: return forced ? "在线(强制)" : "在线";
        case 0: return "探测中";
        default: return forced ? "无信号(强制禁用)" : "无信号(已禁用)";
    }
}

// penable —— 打印在位强制开关（设计 specs/2026-12-02-printer-presence.md §5）
//   on   = 强制视为在线（不支持状态查询的机型用）；off = 强制禁用；auto = 清除强制并立即重探
static void CmdPenable(const char* arg) {
    auto& p = Application::GetInstance().printer();
    auto& s = Settings::GetInstance();
    if (strcmp(arg, "on") == 0) {
        p.SetPresent(1, true);
        s.set_printer_pres_force(1);
        s.SaveSync();
        printf("在位强制在线（已持久化，重启仍生效；不支持状态查询的机型用）\n");
    } else if (strcmp(arg, "off") == 0) {
        p.SetPresent(-1, true);
        s.set_printer_pres_force(2);
        s.SaveSync();
        printf("在位强制禁用（已持久化）\n");
    } else if (strcmp(arg, "auto") == 0) {
        p.SetPresent(0, false);
        s.set_printer_pres_force(0);
        s.SaveSync();
        p.ReprobeNow();
        printf("已恢复自动探测（已持久化）\n");
    } else {
        printf("用法: penable on|off|auto   （当前: %s）\n", PresentName(p.present(), p.present_forced()));
        return;
    }
    printf("在位: %s  打印%s\n", PresentName(p.present(), p.present_forced()),
           p.printing_enabled() ? "启用" : "禁用");
}

static void CmdPstatus() {
    auto& p = Application::GetInstance().printer();
    int ok = 0, fail = 0;
    p.GetStats(&ok, &fail);
    int tx = -1, rx = -1, fp = -1;
    printer_flow_t mode = PRINTER_FLOW_OFF;
    printer_uart_get_config(&tx, &rx, &fp, &mode);
    printf("PRINTER 在位=%s 无信号跳过=%d 张%s\n", PresentName(p.present(), p.present_forced()),
           p.skipped_no_printer(), p.printing_enabled() ? "" : "  ⚠ 打印功能已禁用");
    printf("PRINTER 纸=%s 缺纸跳过=%d 张\n",
           p.paper_out() ? "⚠ 缺纸" : "有纸", p.skipped_count());
    printf("PRINTER ready=%d fault=%d ok=%d fail=%d\n", p.IsReady(), p.Fault(), ok, fail);
    printf("  接线(实际): TX=G%d  RX=G%d  流控=%s 流控脚=G%d  baud=%d\n", tx, rx,
           FlowName((int)mode), fp, Settings::GetInstance().printer_baud());
    printf("  接线(NVS) : TX=G%d  RX=G%d  mode=%d\n", Settings::GetInstance().printer_tx_pin(),
           Settings::GetInstance().printer_rx_pin(), Settings::GetInstance().printer_flow_mode());
    printf("  提示: TX 是 ESP32 侧输出；若一个字节都不打，先试 pswap，再试 pflow rts\n");
}

// pprobe —— 打印机存在性/极性探测：发 ESC/POS 状态查询并回读
static void CmdPprobe() {
    static const uint8_t kDleEot1[] = {0x10, 0x04, 0x01};
    static const uint8_t kGsR1[] = {0x1D, 0x72, 0x01};
    auto& p = Application::GetInstance().printer();
    if (!p.IsReady()) {
        printf("打印机服务未就绪\n");
        return;
    }
    uint8_t buf[32];
    int tx0 = -1, rx0 = -1, fp0 = -1;
    printer_flow_t m0 = PRINTER_FLOW_OFF;
    printer_uart_get_config(&tx0, &rx0, &fp0, &m0);
    printf("打印机探测（TX=G%d RX=G%d flow=%d）:\n", tx0, rx0, (int)m0);
    // kind: 0=DLE EOT 1（打印机状态） 1=GS r 1（纸传感器）
    probe::Probe verdicts[2] = {probe::Probe::kSilent, probe::Probe::kSilent};
    int vi = 0;
    auto probe_fn = [&](const char* name, const uint8_t* cmd, size_t n, int kind) {
        while (uart_read_bytes(PRINTER_UART_NUM, buf, sizeof(buf), 0) > 0) {}
        uart_write_bytes(PRINTER_UART_NUM, (const char*)cmd, n);
        uart_wait_tx_done(PRINTER_UART_NUM, pdMS_TO_TICKS(200));
        int got = uart_read_bytes(PRINTER_UART_NUM, buf, sizeof(buf), pdMS_TO_TICKS(400));
        printf("  %s → 回读 %d 字节", name, got);
        for (int i = 0; i < got; ++i) printf(" %02X", buf[i]);
        // 判定要严：真机状态应答是「1 字节」或很短的定长帧；
        // 悬空 RX 脚会读到大段重复噪声（真机踩坑：曾把噪声判成"打印机在线"）
        // 口度与 printer_probe.h 一致（0 无应答 / 1～4 在线 / >4 线噪），这里再按同一函数判定
        verdicts[vi++] = probe::Verdict(got);
        const char* verdict;
        if (got == 0) verdict = "  ❌ 无响应（打印机没接/没上电/RX 接错脚）";
        else if (got > 4) verdict = "  ⚠️ 疑似线噪（RX 脚悬空），不是打印机应答";
        else verdict = "  ✅ 有短应答，疑似打印机在线";
        printf("%s\n", verdict);
        // 收到单字节应答时**按位解码**（廉价机型可能不支持，故仅在拿到字节时解读）
        if (got == 1) {
            const uint8_t b = buf[0];
            if (kind == 0) {
                printf("     └ DLE EOT 1 解码: 在线=%s  纸尽=%s  出错=%s\n",
                       (b & 0x08) ? "否(离线)" : "是", (b & 0x20) ? "⚠ 是" : "否(有纸)",
                       (b & 0x40) ? "⚠ 是" : "否");
            } else {
                const int end_bits = (b >> 2) & 0x03;   // bit2..3
                printf("     └ GS r 1 解码: 纸传感器=%s  纸将尽=%s\n",
                       end_bits == 0x03 ? "⚠ 纸尽" : "有纸", (b & 0x03) ? "⚠ 是" : "否");
            }
        }
    };
    probe_fn("DLE EOT 1", kDleEot1, sizeof(kDleEot1), 0);
    probe_fn("GS r 1   ", kGsR1, sizeof(kGsR1), 1);
    // 回写在位状态（手动探测 = 权威，清除 penable 强制态并持久化，否则下次重启又变回强制值）
    const bool online = probe::Online(probe::Combine(verdicts[0], verdicts[1]));
    p.SetPresent(online ? 1 : -1, false);
    Settings::GetInstance().set_printer_pres_force(0);
    Settings::GetInstance().SaveSync();
    printf("在位判定: %s → 打印%s（已清除强制态）\n", PresentName(p.present(), false),
           p.printing_enabled() ? "启用" : "禁用");
    printf("提示: 先跑 ppins 确认脚上有外部驱动（悬空=没接上）。\n"
           "      再把 TX/RX 对调试 pswap，流控方向试 pflow rts / pflow cts。\n");
}

// ppins —— 决定性电平测量：判断打印机是否真的接在这几个脚上
// ⚠ 测量脚按解析后的实际接线（NVS → 板级护栏），不再写死 G9/G10/G11：
//   S3-ETH 上 G9~G11 是 W5500 的 RST/INT/MOSI，gpio_reset_pin 会把网口复位（2026-12-02 修正，同 pscan 的教训）
static void CmdPpins() {
    auto& s = Settings::GetInstance();
    const PrinterPins resolved = ResolvePrinterPins(s.printer_tx_pin(), s.printer_rx_pin(), s.printer_flow_pin());
    const int pins[3] = {resolved.tx, resolved.rx, resolved.flow};
    const char* names[3] = {"ESP32 TX", "ESP32 RX", "打印机 CTS"};
    printf("电平测量（H=高 L=低；「外部驱动」= 抗住内部上下拉）：\n");
    printf("  %-16s %-6s %-6s %-6s %s\n", "引脚", "悬空", "上拉", "下拉", "判读");
    for (int i = 0; i < 3; ++i) {
        if (pins[i] < 0) {
            printf("  G%-2d %-12s %s\n", pins[i], names[i], "（本板未配置该脚）");
            continue;
        }
        int lv[3];
        const gpio_pull_mode_t modes[3] = {GPIO_FLOATING, GPIO_PULLUP_ONLY, GPIO_PULLDOWN_ONLY};
        for (int m = 0; m < 3; ++m) {
            gpio_reset_pin((gpio_num_t)pins[i]);
            gpio_set_direction((gpio_num_t)pins[i], GPIO_MODE_INPUT);
            gpio_set_pull_mode((gpio_num_t)pins[i], modes[m]);
            vTaskDelay(pdMS_TO_TICKS(20));
            lv[m] = gpio_get_level((gpio_num_t)pins[i]);
        }
        const char* verdict = "悬空（无外部驱动）";
        if (lv[2] == 1) verdict = "外部驱动=高（有器件接着）";
        else if (lv[1] == 0) verdict = "外部驱动=低（有器件接着）";
        printf("  G%-2d %-12s %-6s %-6s %-6s %s\n", pins[i], names[i], lv[0] ? "H" : "L", lv[1] ? "H" : "L",
               lv[2] ? "H" : "L", verdict);
    }
    printer_uart_set_pins(resolved.tx, resolved.rx);
    printf("说明: 打印机 TX 脚应见「外部驱动=高」(UART 空闲高)。\n");
}

// pscan —— 扫描本板安全空闲脚（kBoardScanCandidates），找出打印机实际接在哪
// ⚠ 候选表必须按板型给：S3-ETH 上 G9~G14 是 W5500，gpio_reset_pin 会把网口复位
static void CmdPscan() {
    const int n = sizeof(kBoardScanCandidates) / sizeof(kBoardScanCandidates[0]);
    printf("扫描空闲脚（找外部驱动；候选表按板型）：\n");
    int found = 0;
    for (int i = 0; i < n; ++i) {
        const int pin = kBoardScanCandidates[i];
        if (pin < 0) continue;   // 表里 -1 = 本板没有可安全扫描的脚（S3-ETH：13 个可用脚全分配了）
        int lv[3];
        const gpio_pull_mode_t modes[3] = {GPIO_FLOATING, GPIO_PULLUP_ONLY, GPIO_PULLDOWN_ONLY};
        for (int m = 0; m < 3; ++m) {
            gpio_reset_pin((gpio_num_t)pin);
            gpio_set_direction((gpio_num_t)pin, GPIO_MODE_INPUT);
            gpio_set_pull_mode((gpio_num_t)pin, modes[m]);
            vTaskDelay(pdMS_TO_TICKS(10));
            lv[m] = gpio_get_level((gpio_num_t)pin);
        }
        const char* verdict = nullptr;
        if (lv[2] == 1) verdict = "外部驱动=高 ← 有器件接着";
        else if (lv[1] == 0) verdict = "外部驱动=低 ← 有器件接着";
        if (verdict) {
            printf("  G%-2d  悬空=%s 上拉=%s 下拉=%s  %s\n", pin, lv[0] ? "H" : "L",
                   lv[1] ? "H" : "L", lv[2] ? "H" : "L", verdict);
            ++found;
        }
        gpio_reset_pin((gpio_num_t)pin);
    }
    if (found == 0) {
        printf("  （无任何空闲脚检测到外部驱动 → 打印机没接上，或没上电/没共地）\n");
    } else {
        printf("  共 %d 个脚有外部驱动。打印机 TX 应为「外部驱动=高」\n", found);
    }
    auto& s = Settings::GetInstance();
    const PrinterPins resolved = ResolvePrinterPins(s.printer_tx_pin(), s.printer_rx_pin(), s.printer_flow_pin());
    printer_uart_set_pins(resolved.tx, resolved.rx);
}

static void CmdPdump() {
    size_t len = 0;
    const uint8_t* tx = printer_uart_last_tx(&len);
    printf("PTX %zu bytes:\n", len);
    for (size_t i = 0; i < len; ++i) {
        printf("%02X ", tx[i]);
        if ((i + 1) % 16 == 0) printf("\n");
    }
    if (len % 16 != 0) printf("\n");
}

// preceipt [win|lose] [page]：在板上渲染样例小票并全量 hex 输出（无需打印机）
static void CmdPreceipt(int page, bool lose) {
    ReceiptTemplateV3 t = LoadTemplateFromSettings();
    ReceiptParams p = MakeSampleParams();
    p.page = page;
    p.is_lose = lose;
    if (lose) p.prize = p.lose_title;
    int unknown = 0;
    std::string preview = ReceiptRender::RenderPreviewText(t, p, &unknown);
    auto bytes = ReceiptRender::Render(t, p, nullptr);
    printf("RECEIPT %zu bytes (page=%d lose=%d unknown=%d):\n", bytes.size(), page + 1,
           (int)lose, unknown);
    for (size_t i = 0; i < bytes.size(); ++i) {
        printf("%02X ", (unsigned char)bytes[i]);
        if ((i + 1) % 16 == 0) printf("\n");
    }
    if (bytes.size() % 16 != 0) printf("\n");
    printf("--- 预览文本 ---\n%s\n", preview.c_str());
}

// ptmpl <json>：用给定模板 JSON 渲染预览（不落库），用于离线核对模板
static void CmdPtmpl(const char* json) {
    std::string err;
    auto t = ReceiptTemplateV3::FromJson(json, &err);
    if (!err.empty()) {
        printf("模板非法: %s\n", err.c_str());
        return;
    }
    int unknown = 0;
    printf("--- 模板预览（%zu 块）---\n%s\n", t.blocks.size(),
           ReceiptRender::RenderPreviewText(t, MakeSampleParams(), &unknown).c_str());
    if (unknown > 0) printf("⚠ %d 个未知参数（已原样保留）\n", unknown);
}

// pflow off|cts|rts|both —— 现场试流控方向（持久化，免重烧）
static void CmdPflow(const char* arg) {
    int mode = -1;
    if (strcmp(arg, "off") == 0) mode = 0;
    else if (strcmp(arg, "cts") == 0) mode = 1;
    else if (strcmp(arg, "rts") == 0) mode = 2;
    else if (strcmp(arg, "both") == 0) mode = 3;
    if (mode < 0) {
        printf("用法: pflow off|cts|rts|both\n"
               "  rts  = ESP32 RTS 输出 → 打印机 CTS（打印方向，优先试）\n"
               "  cts  = 打印机 RTS 输出 → ESP32 CTS（仅状态回读）\n");
        return;
    }
    auto& s = Settings::GetInstance();
    const PrinterPins pins = ResolvePrinterPins(s.printer_tx_pin(), s.printer_rx_pin(), s.printer_flow_pin());
    if (mode != PRINTER_FLOW_OFF && pins.flow < 0) {
        printf("本板未配置打印机流控脚（S3-ETH 的 G38 已给 TOF 中断，PRINTER_FLOW_PIN=-1），只能 pflow off\n");
        return;
    }
    esp_err_t err = printer_uart_set_flow(pins.flow, (printer_flow_t)mode);
    if (err == ESP_OK) {
        s.set_printer_flow_mode(mode);
        s.SaveSync();
        printf("流控已设为 %s（脚 G%d）并持久化\n", FlowName(mode), pins.flow);
    } else {
        printf("设置失败: %s\n", esp_err_to_name(err));
    }
}

// pswap —— 交换 TX/RX（接线接反的最快补救，持久化）。
// 新引脚必须过本板护栏（BOARD_PRINTER_PIN_OK），否则拒绝且不落库
static void CmdPswap() {
    auto& s = Settings::GetInstance();
    const PrinterPins cur = ResolvePrinterPins(s.printer_tx_pin(), s.printer_rx_pin(), s.printer_flow_pin());
    const int tx = cur.rx;
    const int rx = cur.tx;
    if (!BOARD_PRINTER_PIN_OK(tx) || !BOARD_PRINTER_PIN_OK(rx)) {
        printf("拒绝：交换后 TX=G%d RX=G%d 在本板不可用（板载资源占用），未改动\n", tx, rx);
        return;
    }
    esp_err_t err = printer_uart_set_pins(tx, rx);
    if (err == ESP_OK) {
        s.set_printer_tx_pin(tx);
        s.set_printer_rx_pin(rx);
        s.SaveSync();
        printf("TX/RX 已交换: TX=G%d RX=G%d（已持久化）\n", tx, rx);
    } else {
        printf("交换失败: %s\n", esp_err_to_name(err));
    }
}

// pdemo <1|2|3> —— 安装内置演示模板（持久化），便于现场快速确认版式
static void CmdPdemo(const char* arg) {
    int n = atoi(arg);
    if (n < 1 || n > 5) {
        printf("用法: pdemo 1|2|3|4|5（1 经典 / 2 简洁 / 3 促销 / 4 并排 / 5 水印）\n");
        return;
    }
    ReceiptTemplateV3 t = BuiltinTemplate(n);
    std::string err = t.Validate();
    if (!err.empty()) {
        printf("内置模板异常（不该发生）: %s\n", err.c_str());
        return;
    }
    auto& s = Settings::GetInstance();
    s.set_receipt_tmpl(t.ToJson());
    bool ok = s.SaveSync();
    printf("已安装演示模板 #%d（%zu 块）%s\n", n, t.blocks.size(), ok ? "" : " ⚠保存失败");
    int unknown = 0;
    printf("--- 预览 ---\n%s\n",
           ReceiptRender::RenderPreviewText(t, MakeSampleParams(), &unknown).c_str());
    if (unknown > 0) printf("⚠ %d 个未知参数\n", unknown);
}

// ptime <epoch> —— 串口校时（现场无网络/无浏览器时用）
static void CmdPtime(const char* arg) {
    long long ep = atoll(arg);
    if (ep <= 0) {
        printf("用法: ptime <epoch秒>（例 1790663527）；查看当前用 pstatus 或 preceipt\n");
        return;
    }
    if (TimeSource::GetInstance().SetFromWeb((time_t)ep)) {
        printf("已校时: %lld\n", ep);
    } else {
        printf("校时被拒（合理区间 2020..2100）\n");
    }
}

// wifi [scan|set <ssid> <pass>|off] —— WiFi STA 状态与配置（设计 §8.1b）
static void CmdWifi(const char* arg) {
    if (strncmp(arg, "scan", 4) == 0) {
        std::vector<WifiScanEntry> list;
        std::string err;
        printf("扫描中…\n");
        if (!wifi_manager::Scan(&list, &err)) {
            printf("扫描失败: %s\n", err.c_str());
            return;
        }
        printf("找到 %zu 个网络:\n", list.size());
        for (auto& e : list) {
            printf("  %-32s %4d dBm  %s\n", e.ssid.c_str(), e.rssi, e.secure ? "🔒" : "  ");
        }
        return;
    }
    if (strncmp(arg, "set ", 4) == 0) {
        char ssid[64] = "", pass[80] = "";
        int n = sscanf(arg + 4, "%63s %79s", ssid, pass);
        if (n < 1) {
            printf("用法: wifi set <ssid> [password]\n");
            return;
        }
        // 连上才保存（与网页同一条路径）：密码错不会落盘，用 wifi 查看失败分类
        std::string err;
        if (wifi_manager::ConnectTo(ssid, n >= 2 ? pass : "", &err)) {
            printf("已发起连接: %s（拿到 IP 才保存；用 wifi 查看结果，wifi cancel 取消）\n", ssid);
        } else {
            printf("失败: %s\n", err.c_str());
        }
        return;
    }
    // wifi cancel —— 取消进行中的连接 / 清除上次失败结果
    if (strncmp(arg, "cancel", 6) == 0) {
        wifi_manager::CancelConnect();
        printf("已取消连接（有已保存网络则后台自动连回，凭据未保存）\n");
        return;
    }
    if (strncmp(arg, "off", 3) == 0) {
        wifi_manager::ForgetSta();
        printf("已忘记网络，回到 AP-only\n");
        return;
    }
    // wifi disc —— 断开但**保留凭据**（学习 artnet 的「断开连接」）；
    // 断开后 HTTP 不可达，这条命令就是唯一的救援通道（配合 wifi on 恢复）
    if (strncmp(arg, "disc", 4) == 0) {
        std::string err;
        if (wifi_manager::DisconnectSta(&err)) {
            printf("已断开路由器（凭据保留）；用 wifi on 可重新连接\n");
        } else {
            printf("断开失败: %s\n", err.c_str());
        }
        return;
    }
    // wifi on —— 用已保存的最高优先网络重连（解除"用户主动断开"状态）
    if (strncmp(arg, "on", 2) == 0) {
        std::string err;
        if (wifi_manager::ReconnectSta(&err)) {
            printf("已发起重连（用 wifi 查看结果）\n");
        } else {
            printf("重连失败: %s\n", err.c_str());
        }
        return;
    }
    // wifi ascan —— 走**异步扫描**路径（与网页同一条代码：StartAsyncScan + PollScan），
    // 用于在"设备已连 STA、HTTP 会按白名单拒绝扫描"时也能验证该路径
    if (strncmp(arg, "ascan", 5) == 0) {
        std::string err;
        if (!wifi_manager::StartAsyncScan(&err)) {
            printf("异步扫描启动失败: %s\n", err.c_str());
            return;
        }
        std::vector<WifiScanEntry> list;
        bool running = false;
        for (int i = 0; i < 12; ++i) {
            vTaskDelay(pdMS_TO_TICKS(500));
            err.clear();
            if (!wifi_manager::PollScan(&list, &running, &err)) {
                printf("轮询失败: %s\n", err.c_str());
                return;
            }
            if (!running) break;
        }
        if (running) {
            printf("扫描超时（仍在进行）\n");
            return;
        }
        if (!err.empty()) {
            printf("扫描出错: %s\n", err.c_str());
            return;
        }
        printf("异步扫描完成，找到 %zu 个网络:\n", list.size());
        for (auto& e : list) {
            printf("  %-32s %4d dBm  %s\n", e.ssid.c_str(), e.rssi, e.secure ? "🔒" : "  ");
        }
        return;
    }
    // wifi resetnet —— **与硬件恢复按钮同一条代码路径**（按钮长按 5 秒调用它）
    if (strncmp(arg, "resetnet", 8) == 0) {
        ResetNetworkConfigToDefault("串口 wifi resetnet");
        printf("已恢复网络默认配置（热点名/密码 + 已保存网络 + DHCP）；用户数据未改动\n");
        return;
    }
    // wifi appass <密码> —— 改本机热点密码（空 = 复原默认 12345678）
    if (strncmp(arg, "appass", 6) == 0) {
        const char* pass = (arg[6] == ' ') ? arg + 7 : "";
        std::string err;
        if (wifi_manager::SetApPassword(pass, &err)) {
            printf("热点密码已%s；已连接热点的客户端需重连\n", pass[0] ? "更新" : "复原为默认");
            printf("（当前生效密码: %s）\n", wifi_manager::ApPasswordForConsole().c_str());
        } else {
            printf("设置失败: %s\n", err.c_str());
        }
        return;
    }
    // wifi ap <name> —— 改本机热点名（学习 artnet）
    if (strncmp(arg, "ap ", 3) == 0) {
        std::string err;
        if (wifi_manager::SetApSsid(arg + 3, &err)) {
            printf("热点名已改为: %s（已连接客户端需重连）\n", arg + 3);
        } else {
            printf("改名失败: %s\n", err.c_str());
        }
        return;
    }
    // wifi dhcp / wifi ip <ip> <mask> <gw> —— 静态 IP 配置（配错也不会丢热点）
    if (strncmp(arg, "dhcp", 4) == 0) {
        std::string err;
        wifi_manager::UseDhcp(&err);
        printf("已切回 DHCP\n");
        return;
    }
    if (strncmp(arg, "ip ", 3) == 0) {
        char ip[20] = "", mask[20] = "", gw[20] = "";
        if (sscanf(arg + 3, "%19s %19s %19s", ip, mask, gw) < 3) {
            printf("用法: wifi ip <ip> <mask> <gateway>\n");
            return;
        }
        std::string err;
        if (wifi_manager::SetStaticIp(ip, mask, gw, &err)) {
            printf("已设静态 IP %s/%s gw %s\n", ip, mask, gw);
        } else {
            printf("设置失败: %s\n", err.c_str());
        }
        return;
    }
    // 无参数 = 打印状态
    auto s = wifi_manager::Status();
    printf("WiFi 状态: 模式=%s 已配置=%d STA已连=%d 信号=%d(%u格) IP=%s 时间已同步=%d AP客户端=%u\n",
           s.mode_is_apsta ? "APSTA" : "AP", s.configured, s.sta_connected, (int)s.rssi,
           (unsigned)WifiRssiToBars(s.rssi), s.ip[0] ? s.ip : "-", s.time_synced,
           (unsigned)s.ap_clients);
    // 串口是**物理接触**的救援通道：这里打印真实 AP 密码（HTTP 层绝不回显，强制规则 9）
    printf("  本机热点: SSID=%s 密码=%s%s IP=192.168.4.1 信道=%u（%s）\n", s.ap_ssid,
           wifi_manager::ApPasswordForConsole().c_str(),
           Settings::GetInstance().ap_pass().empty() ? "（默认）" : "（自定义）",
           (unsigned)s.ap_channel, s.ap_up ? "广播中" : "未启动");
    auto saved = wifi_manager::SavedNetworks();
    printf("  已存网络(%zu 个, 按优先级):", saved.size());
    for (size_t i = 0; i < saved.size(); ++i) {
        printf(" %s%s", saved[i].ssid.c_str(), saved[i].password.empty() ? "(开放)" : "");
    }
    printf("%s  后台自动重连\n", saved.empty() ? "（无 → 仅热点模式）" : "");
    // 以太网（S3-ETH 板型）：没有的板不显示，避免让人以为丢了功能
    if (ethernet::Supported()) {
        const auto eth = ethernet::Status();
        printf("  以太网: %s 模式=%s IP=%s/%s gw=%s（eth 查看详情 / eth dhcp / eth ip <ip> <mask> <gw>）\n",
               eth.link_up ? "链路已连接" : "链路断开", eth.use_dhcp ? "DHCP" : "静态",
               eth.ip.empty() ? "-" : eth.ip.c_str(), eth.netmask.empty() ? "-" : eth.netmask.c_str(),
               eth.gw.empty() ? "-" : eth.gw.c_str());
    }
    // 用户发起的连接：进行中 / 上次失败的分类与原因码（密码错 → auth，排查建议见网页）
    if (s.connect_pending) {
        printf("  用户连接: 进行中 → 「%s」（wifi cancel 取消）\n", s.connect_target);
    } else if (s.connect_error != 0) {
        printf("  用户连接: 上次连接「%s」失败 → %s (reason=%d)；凭据未保存\n", s.connect_target,
               WifiConnectErrorName((WifiConnectError)s.connect_error), (int)s.connect_error_reason);
    }
    printf("  用法: wifi scan | wifi set <ssid> <pass> | wifi off\n");
    printf("        wifi disc（断开留凭据）| wifi on（重连）| wifi cancel（取消连接）| wifi ascan（异步扫描）\n");
    printf("        wifi ap <名> | wifi appass <密码> | wifi resetnet（= 长按恢复按钮）\n");
    printf("        wifi ip <ip> <mask> <gw> | wifi dhcp     rstbtn | rstmon [秒]（引脚监视）\n");
    printf("        btbtn（抽奖按钮自检：触发电平/去抖/限流/当前电平/统计）\n");
}

// eth [dhcp | ip <ip> <mask> <gw>] —— 以太网状态与配置（S3-ETH 板型；配错静态 IP 时靠 WiFi 热点救援）
static void CmdEth(const char* arg) {
    if (!ethernet::Supported()) {
        printf("本板没有以太网（仅 Waveshare ESP32-S3-ETH 板型有板载 W5500）\n");
        return;
    }
    if (strncmp(arg, "dhcp", 4) == 0) {
        std::string err;
        printf(ethernet::UseDhcp(&err) ? "以太网已切回 DHCP\n" : "失败: %s\n", err.c_str());
        return;
    }
    if (strncmp(arg, "ip ", 3) == 0) {
        char ip[20] = "", mask[20] = "", gw[20] = "";
        int n = sscanf(arg + 3, "%19s %19s %19s", ip, mask, gw);
        if (n < 1) {
            printf("用法: eth ip <ip> [mask] [gw]（掩码默认 255.255.255.0，网关默认自动算）\n");
            return;
        }
        std::string err;
        const bool applied = ethernet::SetStaticIp(ip, n >= 2 ? mask : "", n >= 3 ? gw : "", &err);
        if (applied) {
            printf("已设静态 IP %s（%s）\n", ip, ethernet::LinkUp() ? "链路已连接，立即生效" : "链路未起，插网线后生效");
        } else if (err.empty()) {
            printf("已保存静态 IP %s，但未能立即应用（重启后生效；或用 eth dhcp 回退）\n", ip);
        } else {
            printf("失败: %s（未保存）\n", err.c_str());
        }
        return;
    }
    const auto st = ethernet::Status();
    printf("以太网: %s %s 模式=%s\n", st.enabled ? "W5500" : "无", st.link_up ? "链路已连接" : "链路断开",
           st.use_dhcp ? "DHCP" : "静态");
    printf("  当前 IP=%s 掩码=%s 网关=%s\n", st.ip.empty() ? "-" : st.ip.c_str(),
           st.netmask.empty() ? "-" : st.netmask.c_str(), st.gw.empty() ? "-" : st.gw.c_str());
    printf("  持久化: 静态 %s / %s gw %s\n", st.static_ip.empty() ? "-" : st.static_ip.c_str(),
           st.static_mask.c_str(), st.static_gw.empty() ? "(自动)" : st.static_gw.c_str());
    printf("  用法: eth dhcp | eth ip <ip> [mask] [gw]    配错静态 IP 可连 WiFi 热点 192.168.4.1 改回\n");
}

// netcfg —— 网络负载配置与内存余量（设计 specs/2026-11-28-net-load-tuning.md）
// 用途：① 验证"defaults 写了"是否真的在设备上生效（已生成的 sdkconfig 不会随 defaults 更新，别信文件）；
//       ② 并发压测前后各读一次，内部 RAM 不应明显下降（没有泄漏）。
// 打印的都是编译期常量 + 运行期堆，不触发任何网络操作。
static void CmdNetCfg() {
    const TaskHandle_t httpd = WebServer::HttpdTaskHandle();
    const unsigned stack_free = httpd != nullptr ? (unsigned)uxTaskGetStackHighWaterMark2(httpd) : 0;
    printf("网络负载配置（编译期生效值；改 sdkconfig.defaults 后要删 sdkconfig 重建才生效）\n");
    printf("  httpd: 会话 %d / backlog %d / 收 %ds 发 %ds / 静态分块 %d B / 任务栈余量 %u B\n",
           net_tuning::kHttpdSessions, net_tuning::kHttpdBacklog, net_tuning::kRecvTimeoutS,
           net_tuning::kSendTimeoutS, net_tuning::kFileChunkBytes, stack_free);
    printf("  lwip: socket %d / 活动TCP %d / 监听 %d / accept队列 %d / recv队列 %d / 窗口 %d B\n",
           CONFIG_LWIP_MAX_SOCKETS, CONFIG_LWIP_MAX_ACTIVE_TCP, CONFIG_LWIP_MAX_LISTENING_TCP,
           CONFIG_LWIP_TCP_ACCEPTMBOX_SIZE, CONFIG_LWIP_TCP_RECVMBOX_SIZE, CONFIG_LWIP_TCP_WND_DEFAULT);
    printf("  UDP: PCB %d / 收包队列 %d    热点: 接入 %d / DHCP池 %d\n",
           CONFIG_LWIP_MAX_UDP_PCBS, CONFIG_LWIP_UDP_RECVMBOX_SIZE, net_tuning::kApMaxClients,
           CONFIG_LWIP_DHCPS_MAX_STATION_NUM);
    printf("  wifi: RX缓冲 静态 %d 动态 %d / 缓冲优先进PSRAM: %s\n",
           CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM, CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM,
#ifdef CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP
           "是"
#else
           "否"
#endif
    );
    printf("内存: 内部RAM 余 %u KB（历史最低 %u KB / 最大空闲块 %u KB）  PSRAM 余 %u KB\n",
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024),
           (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024),
           (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024),
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    printf("  预算: 会话 %d + 其它socket %d ≤ socket %d；热点接入 %d ≤ DHCP池 %d（net_tuning.h 编译期断言）\n",
           net_tuning::kHttpdSessions, net_tuning::kOtherSockets, CONFIG_LWIP_MAX_SOCKETS,
           net_tuning::kApMaxClients, CONFIG_LWIP_DHCPS_MAX_STATION_NUM);
}

// wstat —— WiFi 驱动统计（收发包/缓冲丢弃计数，由 esp_wifi_statis_dump 打到日志）。
// 用途：大流量下设备"失聪"（ping 不通、TCP 等不到 ACK）时，看是驱动层丢了还是链路问题。
static void CmdWifiStat() {
    const esp_err_t e = esp_wifi_statis_dump(WIFI_STATIS_BUFFER | WIFI_STATIS_RXTX);
    printf("WiFi 驱动统计: %s（明细见上方日志）\n", esp_err_to_name(e));
}

// ethdbg —— 读 W5500 寄存器原始值（链路一直断时用它区分"PHY 无链路"与"驱动没起来"）
static void CmdEthDbg() {
    printf("W5500: %s\n", ethernet::DebugInfo().c_str());
    // SPI 各脚的 IO 配置（方向/上拉/矩阵信号），打印到控制台
    printf("--- W5500 相关 GPIO 配置（G9~G14）---\n");
    gpio_dump_io_configuration(stdout, (1ULL << 9) | (1ULL << 10) | (1ULL << 11) | (1ULL << 12) |
                                            (1ULL << 13) | (1ULL << 14));
}

// rstmon [秒] —— 监视恢复按钮引脚电平变化（排查"没人按却被触发"）
// 每 50ms 采样一次，只在电平变化时打印时间戳与电平，结束时给出下降沿计数。
static void CmdRstMon(const char* arg) {
    int secs = (arg && arg[0]) ? atoi(arg) : 30;
    if (secs < 1) secs = 1;
    if (secs > 600) secs = 600;
    gpio_config_t io = {};
    io.pin_bit_mask = (1ULL << RESET_BUTTON_GPIO);
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    gpio_config(&io);
    printf("监视 GPIO%d %d 秒（每 50ms 采样；只在变化时打印）：\n", (int)RESET_BUTTON_GPIO, secs);
    int last = gpio_get_level(RESET_BUTTON_GPIO);
    int lows = 0, changes = 0;
    int64_t t0 = esp_timer_get_time();
    printf("  t=0ms 初始电平=%d\n", last);
    while ((esp_timer_get_time() - t0) / 1000 < (int64_t)secs * 1000) {
        vTaskDelay(pdMS_TO_TICKS(50));
        int lv = gpio_get_level(RESET_BUTTON_GPIO);
        if (lv != last) {
            ++changes;
            if (lv == 0) ++lows;
            printf("  t=%lldms 电平 %d → %d%s\n", (long long)((esp_timer_get_time() - t0) / 1000),
                   last, lv, lv == 0 ? "（按下/被拉低！）" : "（松开）");
            last = lv;
        }
    }
    printf("监视结束：变化 %d 次，下降沿 %d 次（0 = 该引脚全程稳定，没人按也没被拉低）\n", changes,
           lows);
}

// btbtn —— 抽奖按钮自检：触发电平/去抖/限流/**当前电平** + 闸门统计
// 用途：现场确认接线的触发电平（上拉未按下应为 1），并按一下看计数变化
// ——**不需要真的出票**就能确认按钮与去抖/限流是否生效。
static void CmdBtBtn() {
    const Application::ButtonStats st = Application::GetInstance().ButtonStatsSnapshot();
    gpio_config_t io = {};
    io.pin_bit_mask = (1ULL << BUTTON_MODULE_GPIO);
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = (BUTTON_MODULE_ACTIVE_LEVEL == 0) ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE;
    io.pull_down_en = (BUTTON_MODULE_ACTIVE_LEVEL == 0) ? GPIO_PULLDOWN_DISABLE : GPIO_PULLDOWN_ENABLE;
    gpio_config(&io);
    const int lv = gpio_get_level(BUTTON_MODULE_GPIO);
    printf("抽奖按钮: GPIO%d %s 去抖 %d ms 限流 %d ms\n", (int)BUTTON_MODULE_GPIO,
           BUTTON_MODULE_ACTIVE_LEVEL == 0 ? "active_low（按下=0）" : "active_high（按下=1）",
           BUTTON_MODULE_DEBOUNCE_MS, BUTTON_MODULE_COOLDOWN_MS);
    printf("  当前电平=%d（%s）\n", lv,
           BUTTON_MODULE_ACTIVE_LEVEL == 0 ? (lv ? "未按下/上拉正常" : "正在按下或被拉低")
                                           : (lv ? "正在按下" : "未按下"));
    printf("  闸门统计: 抽奖 接受 %d / 去抖吞 %d / 限流忽略 %d%s", st.draw_accepted,
           st.draw_debounce, st.draw_cooldown,
           st.draw_last_ms >= 0 ? "" : "（尚未触发过）\n");
    if (st.draw_last_ms >= 0) printf("，上次接受于开机 %lld ms\n", (long long)st.draw_last_ms);
    printf("  自检 接受 %d / 去抖吞 %d / 限流忽略 %d\n", st.page_accepted, st.page_debounce,
           st.page_cooldown);
}

// rstbtn —— 恢复按钮自检：引脚号/有效电平/长按阈值/**当前电平**（上拉未按下应为 1）
static void CmdRstBtn() {
    gpio_config_t io = {};
    io.pin_bit_mask = (1ULL << RESET_BUTTON_GPIO);
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    gpio_config(&io);
    printf("恢复按钮: GPIO%d active_low 长按 %d ms\n", (int)RESET_BUTTON_GPIO, RESET_BUTTON_LONG_MS);
    printf("  当前电平=%d（1=未按下/上拉正常，0=正在按下）\n", gpio_get_level(RESET_BUTTON_GPIO));
    printf("  触发动作: 复位网络配置（等价于 wifi resetnet）\n");    {
        auto& app = Application::GetInstance();
        const int phantom = app.ResetPhantomRejects();
        printf("  幽灵长按拒绝次数=%d%s\n", phantom,
               phantom ? "（有驱动误报！看日志里的 E App 行）" : "（无）");
        printf("  可信性要求: 见过按下事件 + 引脚连续 8 次采样全为低 + 已过开机守卫\n");        const auto tr = app.ResetPinTraceSnapshot();
        printf("  引脚黑匣子: 累计跳变=%d 次，累计低电平=%lld ms，最近跳变=%lld ms，当前电平=%d\n",
               tr.edges, (long long)tr.low_ms_total, (long long)tr.last_edge_ms, tr.last_level);
        printf("  （若无按键操作却看到跳变>0，说明引脚被电气干扰拉低过 —— 看日志的 W App 行）\n");
    }
}

// ir [reset | debug on|off] —— 红外避障物体经过计数：状态/统计/接线自检
// 当前电平用于现场核对极性：遮挡=低时，光束畅通应读到 1；若畅通时读到 0 说明极性反了或模块未接好。
// 软件 I2C（约 10 kHz，开漏 + 内部上拉）只做地址探测：START + addr<<1 + ACK + STOP。
// 用来区分"硬件 I2C 100 kHz 下边沿太慢/信号完整性差"与"从机真的不应答"。
static bool BitBangProbe(int sda, int scl, uint8_t addr7) {
    gpio_config_t io = {};
    io.pin_bit_mask = (1ULL << sda) | (1ULL << scl);
    io.mode = GPIO_MODE_INPUT_OUTPUT_OD;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    gpio_config(&io);
    const auto dly = [] { esp_rom_delay_us(50); };   // 半周期 50 µs ≈ 10 kHz
    const auto sda_set = [sda](int v) { gpio_set_level(static_cast<gpio_num_t>(sda), v); };
    const auto scl_set = [scl](int v) { gpio_set_level(static_cast<gpio_num_t>(scl), v); };
    sda_set(1);
    scl_set(1);
    dly();
    sda_set(0);   // START：SCL 高时 SDA 下降
    dly();
    scl_set(0);
    dly();
    const uint8_t b = static_cast<uint8_t>(addr7 << 1);   // 写
    for (int i = 7; i >= 0; --i) {
        sda_set((b >> i) & 1);
        dly();
        scl_set(1);
        dly();
        scl_set(0);
        dly();
    }
    sda_set(1);   // 释放 SDA 等 ACK
    dly();
    scl_set(1);
    dly();
    const int ack = gpio_get_level(static_cast<gpio_num_t>(sda));   // 0 = ACK
    scl_set(0);
    dly();
    sda_set(0);   // STOP：SCL 高时 SDA 上升
    dly();
    scl_set(1);
    dly();
    sda_set(1);
    dly();
    gpio_reset_pin(static_cast<gpio_num_t>(sda));
    gpio_reset_pin(static_cast<gpio_num_t>(scl));
    return ack == 0;
}

// tof scan —— I2C 诊断（TOF 未就绪时用）：正接/交换各探 0x29 + 全地址扫描，
// 一次区分「没供电 / SDA-SCL 接反 / 模块地址不是 0x29」。类比 pscan，但走 I2C。
static void CmdTofScan() {
    if (tof_i2c::Ready()) {
        // 2026-12-03 起驱动常开总线（原地恢复复用同一条总线），scan 需要独占引脚（会重新配置成 GPIO）
        printf("I2C 总线由 TOF 驱动持有（驱动常开总线）→ 用 `tof diag`（会暂停驱动）；要测总线上还有哪些地址请重启后立刻 scan\n");
        return;
    }
    // 先测线路电平（ppins 式）：模块在且有 10k 上拉时「悬空」应读到高；线没接实则悬空为低/飘
    auto level_of = [](int pin, const char* name) {
        gpio_reset_pin(static_cast<gpio_num_t>(pin));
        gpio_set_direction(static_cast<gpio_num_t>(pin), GPIO_MODE_INPUT);
        gpio_set_pull_mode(static_cast<gpio_num_t>(pin), GPIO_FLOATING);
        vTaskDelay(pdMS_TO_TICKS(5));
        const int fl = gpio_get_level(static_cast<gpio_num_t>(pin));
        gpio_set_pull_mode(static_cast<gpio_num_t>(pin), GPIO_PULLUP_ONLY);
        vTaskDelay(pdMS_TO_TICKS(5));
        const int pu = gpio_get_level(static_cast<gpio_num_t>(pin));
        gpio_set_pull_mode(static_cast<gpio_num_t>(pin), GPIO_PULLDOWN_ONLY);
        vTaskDelay(pdMS_TO_TICKS(5));
        const int pd = gpio_get_level(static_cast<gpio_num_t>(pin));
        gpio_set_pull_mode(static_cast<gpio_num_t>(pin), GPIO_FLOATING);
        printf("  %s(G%d): 悬空=%s 上拉=%s 下拉=%s → %s\n", name, pin, fl ? "H" : "L", pu ? "H" : "L",
               pd ? "H" : "L", fl ? "读到高（有外部上拉，模块可能接着）" : "读到低/飘（线没接实或模块没供电）");
    };
    // 自驱回读：驱 0 后回读自己应为 L、驱 1 应为 H（验证引脚输出通路真的在工作；被外力强拉/驱动失效会异常）
    auto drive_readback = [](int pin, const char* name) {
        gpio_reset_pin(static_cast<gpio_num_t>(pin));
        gpio_set_direction(static_cast<gpio_num_t>(pin), GPIO_MODE_INPUT_OUTPUT);   // 必须保留输入通路才能回读
        gpio_set_level(static_cast<gpio_num_t>(pin), 0);
        vTaskDelay(pdMS_TO_TICKS(2));
        const int low = gpio_get_level(static_cast<gpio_num_t>(pin));
        gpio_set_level(static_cast<gpio_num_t>(pin), 1);
        vTaskDelay(pdMS_TO_TICKS(2));
        const int high = gpio_get_level(static_cast<gpio_num_t>(pin));
        gpio_reset_pin(static_cast<gpio_num_t>(pin));
        printf("  自驱回读 %s(G%d): 驱0→%s 驱1→%s %s\n", name, pin, low ? "H" : "L", high ? "H" : "L",
               (low == 0 && high == 1) ? "正常" : "⚠ 引脚被外力强拉或驱动失效");
    };
    printf("引脚自检：\n");
    drive_readback((int)TOF_I2C_SDA_GPIO, "SDA");
    drive_readback((int)TOF_I2C_SCL_GPIO, "SCL");
    if (TOF_INT_GPIO >= 0) drive_readback((int)TOF_INT_GPIO, "INT");
    printf("线路电平：\n");
    level_of((int)TOF_I2C_SDA_GPIO, "SDA");
    level_of((int)TOF_I2C_SCL_GPIO, "SCL");
    // 短路检测：拉低一根线，看另一根是否跟着低（读到低 = 两线短接；I2C 必然失败）
    auto short_test = [](int drive_pin, int read_pin) {
        gpio_reset_pin(static_cast<gpio_num_t>(drive_pin));
        gpio_set_direction(static_cast<gpio_num_t>(drive_pin), GPIO_MODE_OUTPUT);
        gpio_set_level(static_cast<gpio_num_t>(drive_pin), 0);
        gpio_reset_pin(static_cast<gpio_num_t>(read_pin));
        gpio_set_direction(static_cast<gpio_num_t>(read_pin), GPIO_MODE_INPUT);
        gpio_set_pull_mode(static_cast<gpio_num_t>(read_pin), GPIO_PULLUP_ONLY);
        vTaskDelay(pdMS_TO_TICKS(3));
        const int lv = gpio_get_level(static_cast<gpio_num_t>(read_pin));
        gpio_reset_pin(static_cast<gpio_num_t>(drive_pin));
        gpio_reset_pin(static_cast<gpio_num_t>(read_pin));
        return lv;
    };
    const int sda_low_scl = short_test((int)TOF_I2C_SDA_GPIO, (int)TOF_I2C_SCL_GPIO);
    const int scl_low_sda = short_test((int)TOF_I2C_SCL_GPIO, (int)TOF_I2C_SDA_GPIO);
    printf("短路检测: 拉低SDA→SCL=%s  拉低SCL→SDA=%s → %s\n", sda_low_scl ? "H" : "L",
           scl_low_sda ? "H" : "L",
           (sda_low_scl && scl_low_sda) ? "两条线独立（正常）" : "⚠ 两线短接（查接线/焊点）");
    // 软件 I2C 慢速探测：验证"信号完整性/边沿慢"假设（10 kHz 能 ACK = 硬件 I2C 100 kHz 太勉强）
    printf("软件 I2C(10kHz) 探测 0x29: 正接=%s  交换=%s\n",
           BitBangProbe((int)TOF_I2C_SDA_GPIO, (int)TOF_I2C_SCL_GPIO, TOF_I2C_ADDR) ? "✅ ACK" : "无应答",
           BitBangProbe((int)TOF_I2C_SCL_GPIO, (int)TOF_I2C_SDA_GPIO, TOF_I2C_ADDR) ? "✅ ACK" : "无应答");
    struct Pair {
        int sda, scl;
        const char* label;
    };
    const Pair pairs[] = {{(int)TOF_I2C_SDA_GPIO, (int)TOF_I2C_SCL_GPIO, "正接"},
                          {(int)TOF_I2C_SCL_GPIO, (int)TOF_I2C_SDA_GPIO, "交换 SDA/SCL"}};
    for (const auto& pr : pairs) {
        esp_err_t e = tof_i2c::OpenBus(pr.sda, pr.scl, TOF_I2C_HZ);
        if (e != ESP_OK) {
            printf("  %s: 建总线失败 %s\n", pr.label, esp_err_to_name(e));
            continue;
        }
        const bool ok29 = tof_i2c::Probe(TOF_I2C_ADDR) == ESP_OK;
        printf("  %s: SDA=G%d SCL=G%d → 0x%02X %s\n", pr.label, pr.sda, pr.scl, TOF_I2C_ADDR,
               ok29 ? "✅ 有应答（就是它！）" : "无应答");
        // 原始寄存器读：确认 0xC0 型号/0xC1 版本/0xC2 模块类型（区分"总线/速率问题"与"芯片不是 VL53L0X"）
        if (ok29) {
            i2c_master_dev_handle_t dev = nullptr;
            if (tof_i2c::AddDevice(TOF_I2C_ADDR, TOF_I2C_HZ, &dev) == ESP_OK) {
                uint8_t model = 0, rev = 0, modtype = 0;
                uint8_t r0 = 0xC0, r1 = 0xC1, r2 = 0xC2;
                tof_i2c::WriteRead(dev, &r0, 1, &model, 1);
                tof_i2c::WriteRead(dev, &r1, 1, &rev, 1);
                tof_i2c::WriteRead(dev, &r2, 1, &modtype, 1);
                tof_i2c::RemoveDevice(dev);
                printf("    寄存器: MODEL_ID(0xC0)=0x%02X  REV(0xC1)=0x%02X  TYPE(0xC2)=0x%02X（0xEE = VL53L0X）\n",
                       model, rev, modtype);
            }
        }
        // 连探 3 次：区分"总线创建后第一次事务失败"（第 2/3 次应答）与"总线真不通"（全无应答）
        for (int k = 0; k < 3; ++k) {
            printf("    连探 %d/3: %s\n", k + 1,
                   tof_i2c::Probe(TOF_I2C_ADDR) == ESP_OK ? "✅ 有应答" : "无应答");
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        if (!ok29) {
            printf("    全地址扫描(0x08~0x77): ");
            bool any = false;
            for (int a = 0x08; a <= 0x77; ++a) {
                if (tof_i2c::Probe((uint8_t)a) == ESP_OK) {
                    printf("0x%02X ", a);
                    any = true;
                }
            }
            printf("%s\n", any ? "" : "（没有任何 I2C 设备 → 查 VIN/GND 供电与接线）");
        }
        tof_i2c::CloseBus();
    }
}

// tof xchk —— XSHUT 有效性判定（2026-12-03 排查「硬复位自愈无效」时加）
//
// 判据只有一个、且不可伪造：**XSHUT 拉低时设备必须从 I2C 总线上消失**。
//   · 拉低后仍 ACK → XSHUT 没接到模块（或接错脚）→ 驱动里每次自愈的「XSHUT 硬复位」都是空操作，
//     模块内部一旦卡死只能靠断电（VIN）恢复，这也解释了"每次重试都同样的 -7"。
//   · 拉低后无应答、释放后重新 ACK → 接线有效，并且刚刚做过一次真正的模块复位（可用来抢救卡死状态）。
// 保持低电平 220 ms：足够模块电源脚电容放完，等效一次短断电。
static void CmdTofXshutCheck() {
    volatile int xshut_pin = TOF_XSHUT_GPIO;
    if (xshut_pin < 0) {
        printf("本板未接 TOF XSHUT（TOF_XSHUT_GPIO=-1）\n");
        return;
    }
    if (tof_i2c::Ready()) {
        printf("I2C 总线被 TOF 驱动占用（正在初始化的窗口内），稍后再试或先重启\n");
        return;
    }
    esp_err_t e = tof_i2c::OpenBus(TOF_I2C_SDA_GPIO, TOF_I2C_SCL_GPIO, TOF_I2C_HZ);
    if (e != ESP_OK) {
        printf("建总线失败 %s\n", esp_err_to_name(e));
        return;
    }
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << xshut_pin;
    io.mode = GPIO_MODE_OUTPUT;
    gpio_config(&io);

    const bool ack_before = tof_i2c::Probe(TOF_I2C_ADDR) == ESP_OK;
    printf("① 拉低前：0x%02X %s\n", TOF_I2C_ADDR, ack_before ? "✅ ACK" : "无应答");

    gpio_set_level(static_cast<gpio_num_t>(TOF_XSHUT_GPIO), 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    const bool ack_low = tof_i2c::Probe(TOF_I2C_ADDR) == ESP_OK;
    printf("② XSHUT(G%d) 低电平 20 ms 后：0x%02X %s\n", (int)TOF_XSHUT_GPIO, TOF_I2C_ADDR,
           ack_low ? "仍 ACK" : "无应答（符合预期）");

    vTaskDelay(pdMS_TO_TICKS(200));   // 合计低电平 220 ms，等效短断电
    gpio_set_level(static_cast<gpio_num_t>(TOF_XSHUT_GPIO), 1);
    vTaskDelay(pdMS_TO_TICKS(10));    // 手册：XSHUT 释放后 ≤1.2 ms 可访问
    const bool ack_after = tof_i2c::Probe(TOF_I2C_ADDR) == ESP_OK;
    printf("③ 释放 10 ms 后：0x%02X %s\n", TOF_I2C_ADDR,
           ack_after ? "✅ ACK（已重新上线）" : "无应答（模块没起来：损坏/供电异常）");
    if (ack_after) {
        uint8_t reg = 0xC0, model = 0;
        i2c_master_dev_handle_t dev = nullptr;
        if (tof_i2c::AddDevice(TOF_I2C_ADDR, TOF_I2C_HZ, &dev) == ESP_OK) {
            tof_i2c::WriteRead(dev, &reg, 1, &model, 1);
            tof_i2c::RemoveDevice(dev);
        }
        printf("   型号 0xC0=0x%02X（0xEE=VL53L0X）\n", model);
    }
    tof_i2c::CloseBus();

    if (!ack_before) {
        printf("判定：拉低前就不应答 → 模块没供电/没接线（先查 VIN/GND/SDA/SCL 与 0x29）\n");
    } else if (ack_low) {
        printf("判定：⚠ XSHUT 拉低时设备仍在应答 → XSHUT 没接到模块（或接错脚）。\n"
               "      后果：「XSHUT 硬复位自愈」是空操作，模块卡死后只能拔 USB 断电恢复。\n");
    } else if (ack_after) {
        printf("判定：✅ XSHUT 接线有效（拉低即掉线、释放即上线）；刚才已做过一次真正的模块复位，"
               "等后台重试（≤60 s）或重启看能否就绪。\n");
    } else {
        printf("判定：XSHUT 有效但模块复位后没起来 → 供电/模块本身有问题\n");
    }
}

// tof xshut —— 用 XSHUT 硬复位传感器后再探 0x29：验证 XSHUT 接线/复位有效性
static void CmdTofXshut() {
    volatile int xshut_pin = TOF_XSHUT_GPIO;   // volatile：避免 -1 参与常量移位（-Wshift-count-negative）
    if (xshut_pin < 0) {
        printf("本板未接 TOF XSHUT（TOF_XSHUT_GPIO=-1）\n");
        return;
    }
    if (tof_i2c::Ready()) {
        printf("I2C 总线由 TOF 驱动持有 → 用 `tof diag`（它的 ④ 步会用 XSHUT 复位并探 0x29，效果与 xchk 相同）\n");
        return;
    }
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << xshut_pin;
    io.mode = GPIO_MODE_OUTPUT;
    gpio_config(&io);
    printf("XSHUT(G%d) 复位前电平=%d → 拉低 15 ms …\n", (int)TOF_XSHUT_GPIO,
           gpio_get_level(static_cast<gpio_num_t>(TOF_XSHUT_GPIO)));
    gpio_set_level(static_cast<gpio_num_t>(TOF_XSHUT_GPIO), 0);
    vTaskDelay(pdMS_TO_TICKS(15));
    gpio_set_level(static_cast<gpio_num_t>(TOF_XSHUT_GPIO), 1);
    vTaskDelay(pdMS_TO_TICKS(10));
    printf("XSHUT 已释放（电平=%d），探测 0x29 …\n", gpio_get_level(static_cast<gpio_num_t>(TOF_XSHUT_GPIO)));
    esp_err_t e = tof_i2c::OpenBus(TOF_I2C_SDA_GPIO, TOF_I2C_SCL_GPIO, TOF_I2C_HZ);
    if (e != ESP_OK) {
        printf("建总线失败 %s\n", esp_err_to_name(e));
        return;
    }
    const bool ack = tof_i2c::Probe(TOF_I2C_ADDR) == ESP_OK;
    uint8_t reg = 0xC0, model = 0;
    i2c_master_dev_handle_t dev = nullptr;
    if (ack && tof_i2c::AddDevice(TOF_I2C_ADDR, TOF_I2C_HZ, &dev) == ESP_OK) {
        tof_i2c::WriteRead(dev, &reg, 1, &model, 1);
        tof_i2c::RemoveDevice(dev);
    }
    tof_i2c::CloseBus();
    printf("结果：0x%02X %s，型号 0x%02X（0xEE=VL53L0X）\n", TOF_I2C_ADDR, ack ? "✅ ACK" : "无应答", model);
    if (!ack) printf("→ XSHUT(G%d) 没接到模块 / 模块供电断 / 模块坏（用 tof xchk 判定 XSHUT 是否有效）\n",
                     (int)TOF_XSHUT_GPIO);
}

// tof set <内边界mm> <外边界mm> <确认帧> <冷却ms> [0|1 触发] [合并窗口ms] [回波门限x100]
// 现场调参：落 NVS；传感器就绪时立即生效。**未就绪也照样写 Settings** —— 传感器坏了/在自愈时
// 恰恰最需要改参数（旧实现直接回「TOF 未就绪」把命令丢掉，2026-12-03 踩到）。
static void CmdTofSet(const char* arg) {
    TofSensor* tof = Application::GetInstance().tof_sensor();
    const bool ready = (tof != nullptr && tof->ready());
    auto& s = Settings::GetInstance();
    // 基准值：就绪用驱动里生效的，未就绪用 Settings（与 GET /api/tof 同口径）
    TofFallParams base{};
    if (ready) {
        base = tof->Params();
    } else {
        base.near_mm = s.tof_near_mm();
        base.threshold_mm = s.tof_thr_mm();
        base.confirm_frames = s.tof_confirm();
        base.cooldown_ms = s.tof_cool_ms();
        base.gap_merge_ms = s.tof_gap_ms();
        base.min_sig_x100 = s.tof_sig_x100();
        base.trigger = s.tof_trigger() != 0;
    }
    int near = 0, far = 0, frames = 0, cool = 0, trig = -1, gap = -1, sig = -1;
    const int n = sscanf(arg, "%d %d %d %d %d %d %d", &near, &far, &frames, &cool, &trig, &gap, &sig);
    if (n < 4) {
        printf("用法: tof set <内边界mm> <外边界mm> <确认帧> <冷却ms> [0|1 触发] [合并窗口ms] [回波门限x100]\n");
        printf("  当前 窗口 %d~%d mm / 连续 %d 帧 / 冷却 %d ms / 触发=%d / 合并窗口 %d ms / 回波门限 %d.%02d Mcps%s\n",
               base.near_mm, base.threshold_mm, base.confirm_frames, base.cooldown_ms, base.trigger ? 1 : 0,
               base.gap_merge_ms, base.min_sig_x100 / 100, base.min_sig_x100 % 100,
               ready ? "" : "（传感器未就绪，以上是 NVS 里的值）");
        return;
    }
    TofFallParams p = base;
    p.near_mm = near;
    p.threshold_mm = far;
    p.confirm_frames = frames;
    p.cooldown_ms = cool;
    if (trig >= 0) p.trigger = trig != 0;
    if (gap >= 0) p.gap_merge_ms = gap;
    if (sig >= 0) p.min_sig_x100 = sig;
    const TofParamIssue issue = TofParamsCheck(p);
    if (issue != TofParamIssue::kOk) {
        printf("参数非法：%s（窗口须 0≤内<外≤2000 mm、帧数 1~10、冷却 0~10000 ms、合并窗口 100~10000 ms、"
               "回波门限 0~2000）\n",
               TofParamIssueText(issue));
        return;
    }
    if (ready && !tof->ApplyParams(p)) {
        printf("驱动拒绝该参数（取锁失败或校验不过），未保存\n");
        return;
    }
    s.set_tof_near_mm(p.near_mm);
    s.set_tof_thr_mm(p.threshold_mm);
    s.set_tof_confirm(p.confirm_frames);
    s.set_tof_cool_ms(p.cooldown_ms);
    s.set_tof_gap_ms(p.gap_merge_ms);
    s.set_tof_sig_x100(p.min_sig_x100);
    s.set_tof_trigger(p.trigger ? 1 : 0);
    s.SaveSync();
    printf("已保存%s: 窗口 %d~%d mm / 连续 %d 帧 / 冷却 %d ms / 合并窗口 %d ms / 回波门限 %d.%02d Mcps / 触发=%s\n",
           ready ? "并生效" : "（传感器未就绪，已落 NVS，重启后生效）", p.near_mm, p.threshold_mm, p.confirm_frames,
           p.cooldown_ms, p.gap_merge_ms, p.min_sig_x100 / 100, p.min_sig_x100 % 100, p.trigger ? "开" : "关");
}

// tof —— VL53L0X 落体检测：状态 / tof stream on|off（真机标定）/ tof reset / tof trigger on|off
static void CmdTof(const char* arg) {
    TofSensor* tof = Application::GetInstance().tof_sensor();
    if (strncmp(arg, "scan", 4) == 0) {
        CmdTofScan();
        return;
    }
    if (strncmp(arg, "xchk", 4) == 0) {
        CmdTofXshutCheck();
        return;
    }
    if (strncmp(arg, "diag", 4) == 0) {
        // 驱动把总线常开着（恢复复用同一条总线）→ 先暂停驱动、持住 I/O 锁，再诊断；成对释放
        TofSensor* t = Application::GetInstance().tof_sensor();
        if (t == nullptr) {
            printf("TOF 未启动（看启动日志 TofFall）\n");
            return;
        }
        if (!t->DiagBegin()) {
            printf("TOF 诊断占用失败（已有诊断在跑 / 驱动未启动）\n");
            return;
        }
        tof_diag::Run();
        t->DiagEnd();
        return;
    }
    if (strncmp(arg, "int", 3) == 0 && (arg[3] == 0 || arg[3] == ' ')) {
        // `tof int [ms]`：验证 G38（INT）中断通路 —— 装下降沿 ISR 计数 + 读帧清中断，比较两者
        TofSensor* t = Application::GetInstance().tof_sensor();
        if (t == nullptr) {
            printf("TOF 未启动（看启动日志 TofFall）\n");
            return;
        }
        int ms = 3000;
        const int v = atoi(arg + 4);
        if (v > 0) ms = v;
        if (!t->DiagBegin()) {
            printf("TOF 诊断占用失败（已有诊断在跑 / 驱动未启动）\n");
            return;
        }
        tof_diag::RunIntTest(ms);
        t->DiagEnd();
        return;
    }
    if (strncmp(arg, "xshut", 5) == 0) {
        CmdTofXshut();
        return;
    }
    if (strncmp(arg, "simstall", 8) == 0) {
        if (tof == nullptr || !tof->ready()) {
            printf("TOF 未就绪（看启动日志 TofFall）\n");
            return;
        }
        if (!tof->StopRangingForTest()) {
            printf("自检失败（未就绪 / 取锁失败）\n");
            return;
        }
        printf("已主动停止测距：约 1.5 s 后应判停滞，3 s 后自动硬复位恢复；用 tof 看「停滞自愈」+1\n");
        return;
    }
    if (strncmp(arg, "restart", 7) == 0) {
        if (tof == nullptr) {
            printf("TOF 未启动（看启动日志 TofFall）\n");
            return;
        }
        printf(tof->Restart() ? "TOF 已重启并就绪（计数保留）\n"
                              : "TOF 重启失败或被拒绝（原因见上方 TofFall 日志；跑 tof 看归因）\n");
        return;
    }
    if (strncmp(arg, "set", 3) == 0) {
        CmdTofSet(arg + 3);
        return;
    }
    if (strncmp(arg, "stream", 6) == 0) {
        if (tof == nullptr || !tof->ready()) {
            printf("TOF 未就绪（看启动日志 TofFall）\n");
            return;
        }
        const bool on = (strstr(arg, "off") == nullptr);
        printf("%s", on ? "流式模式：每帧打一行 t/mm/状态/回波/SPAD，触发强制关闭。丢实物看连续 ≥3 帧跌破阈值 → 再定阈值。\n"
                        : "回到阈值中断模式。\n");
        tof->SetStream(on);
        return;
    }
    if (strncmp(arg, "reset", 5) == 0) {
        if (tof == nullptr || !tof->ready()) {
            printf("TOF 未就绪（看启动日志 TofFall）\n");
            return;
        }
        tof->ResetCounter();
        printf("TOF 计数已清零（进行中的下落不打断）\n");
        return;
    }
    if (strncmp(arg, "trigger", 7) == 0) {
        auto& s = Settings::GetInstance();
        int trig = s.tof_trigger();
        if (strstr(arg, "on") != nullptr) {
            trig = 1;
        } else if (strstr(arg, "off") != nullptr) {
            trig = 0;
        } else {
            printf("用法: tof trigger on|off   （当前: %s）\n", trig ? "开" : "关");
            return;
        }
        if (tof != nullptr && tof->ready()) {
            TofFallParams p = tof->Params();
            p.trigger = trig != 0;
            if (!tof->ApplyParams(p)) {
                printf("应用失败（看 TofFall 日志）\n");
                return;
            }
        }
        s.set_tof_trigger(trig);
        s.SaveSync();
        printf("TOF 触发抽奖已%s并持久化%s\n", trig ? "开" : "关",
               trig ? "（⚠ 落体会翻页+出票；守卫：开机 3 s / 连续 N 帧 / 冷却）" : "");
        return;
    }
    if (tof == nullptr) {
        printf("TOF 未启动（看启动日志 TofFall；不影响抽奖/打印）\n");
        return;
    }
    const TofSensor::TofStatus st = tof->Status();
    const TofFallSnapshot& p = st.pass;
    if (!st.ready) {
        printf("TOF 未就绪%s：SDA=G%d SCL=G%d INT=G%d，I2C 失败累计 %lld（重试吸收 %lld；查接线/供电/地址 0x29；看启动日志 TofFall）\n",
               st.degraded ? "（运行中降级）" : "", st.sda, st.scl, st.pin_int, (long long)st.i2c_errors,
               (long long)st.i2c_retries);
        if (st.fail_reason != static_cast<int>(TofFailReason::kOk)) printf("  归因：%s\n", TofFailReasonText(static_cast<TofFailReason>(st.fail_reason)));
        printf("  → 跑 `tof diag`（约 5 s）可直接判定：总线 / 供电复位 / 模块损坏\n");
        return;
    }
    printf("TOF: SDA=G%d SCL=G%d INT=G%d(电平 %d)  型号 0x%02X rev %d.%d  预算 %d µs%s\n", st.sda, st.scl,
           st.pin_int, st.int_level, st.model_id, st.rev_major, st.rev_minor, TOF_TIMING_BUDGET_US,
           st.stream ? "  【流式模式：每帧打日志，触发关闭】" : "");
    const bool custom = st.params.near_mm != TOF_NEAR_MM || st.params.threshold_mm != TOF_THRESHOLD_MM ||
                        st.params.confirm_frames != TOF_CONFIRM_FRAMES ||
                        st.params.cooldown_ms != TOF_COOLDOWN_MS || st.params.gap_merge_ms != TOF_GAP_MERGE_MS ||
                        st.params.min_sig_x100 != TOF_MIN_SIG_X100;
    printf("  参数: 窗口 %d~%d mm%s  连续 %d 帧  冷却 %d ms  合并窗口 %d ms  回波门限 %d.%02d Mcps  触发=%s%s\n",
           st.params.near_mm, st.params.threshold_mm, custom ? "（已自定义）" : "", st.params.confirm_frames,
           st.params.cooldown_ms, st.params.gap_merge_ms, st.params.min_sig_x100 / 100, st.params.min_sig_x100 % 100,
           st.params.trigger ? "开" : "关",
           st.cal_fallback ? "  ⚠ 本次启动参考校准失败、用默认校准值（精度可能略降，看日志「环境探针」）" : "");
    if (custom) {
        printf("        出厂 %d~%d mm / %d 帧 / %d ms / 合并 %d ms / 门限 %d.%02d；网页「红外测距」页或 tof set 可改\n",
               TOF_NEAR_MM, TOF_THRESHOLD_MM, TOF_CONFIRM_FRAMES, TOF_COOLDOWN_MS, TOF_GAP_MERGE_MS,
               TOF_MIN_SIG_X100 / 100, TOF_MIN_SIG_X100 % 100);
    }
    printf("  状态=%s  计数=%lld  已结束=%lld  待确认帧=%d  本次下落帧=%lld  毛刺=%lld  冷却抑制=%lld  帧总数=%lld  中断=%lld\n",
           TofFallStateName(p.state), (long long)p.count, (long long)p.passes_ended, p.confirm_seen,
           (long long)p.in_fall_frames, (long long)p.glitches, (long long)p.suppressed, (long long)st.frames,
           (long long)st.interrupts);
    const bool in_window = st.last_valid && st.last_mm >= st.params.near_mm && st.last_mm <= st.params.threshold_mm;
    printf("  最近一帧: %d mm  %s  回波 %.2f Mcps  环境 %.2f Mcps  SPAD %d%s\n", st.last_mm,
           st.last_status < 0 ? "未读" : (st.last_valid ? "有效" : "无效（无目标/超量程）"),
           (double)st.last_sig_mcps, (double)st.last_amb_mcps, st.last_spads,
           in_window ? "  ← 在触发窗口内" : "");
    if (p.last_start_us >= 0) {
        printf("  上次下落: 开机 %lld.%03lld s 起，%d 帧，首帧 %d mm 最近 %d mm，历时 %lld ms\n",
               (long long)(p.last_start_us / 1000000), (long long)((p.last_start_us / 1000) % 1000), p.last_frames,
               p.last_first_mm, p.last_min_mm, (long long)(p.last_duration_us / 1000));
    } else {
        printf("  上次下落: 尚无\n");
    }
    printf("  I2C 失败累计=%lld  重试吸收=%lld  队列溢出=%lld  任务栈余量=%u B%s\n", (long long)st.i2c_errors,
           (long long)st.i2c_retries, (long long)st.queue_overflow, st.stack_high_water,
           st.queue_overflow ? "（>0：任务被卡）" : "");
    if (st.last_frame_age_ms >= 0) {
        printf("  最近帧年龄=%lld ms%s  停滞自愈=%u 次  自愈失败=%u 次\n", (long long)st.last_frame_age_ms,
               st.last_frame_age_ms > (kTofStallUs / 1000) ? "（⚠ 已停滞）" : "", (unsigned)st.stalls,
               (unsigned)st.recover_fails);
    } else {
        printf("  最近帧年龄=未读  停滞自愈=%u 次\n", (unsigned)st.stalls);
    }
    printf("  队列待处理=%d  任务状态=%d（0=运行 1=就绪 2=阻塞 3=挂起 4=已删）\n", st.queue_waiting, st.task_state);
    printf("  用法: tof stream on|off（真机标定）| tof reset | tof trigger on|off | tof scan | tof xchk（XSHUT 有效性）| tof int [ms]（GPIO38 中断通路验证）"
           "| tof xshut | tof simstall（停滞自愈自检）\n");
    printf("        tofsim drop|glitch|double|hold（注入模拟帧序列自检计数逻辑，不接模块也能验）\n");
}

// tofsim <波形> —— 往**与 ISR 同一条队列**注入模拟帧序列（20 ms 一帧），不接模块也能验证判定逻辑。
// 自检期间真实中断暂停、触发强制关闭。每项打印「期望 vs 实际」；期望值见设计 specs/2026-12-02-vl53l0x-tof.md §8。
static void CmdTofSim(const char* arg) {
    TofSensor* tof = Application::GetInstance().tof_sensor();
    if (tof == nullptr) {
        printf("TOF 未启动（看启动日志 TofFall）\n");
        return;
    }
    // 2026-12-03：注入只需要驱动任务在跑（不需要传感器就绪）—— 模块坏掉时正好用 tofsim 验证计数/触发逻辑
    struct Wave {
        const char* name;
        const char* desc;
    };
    // 期望值在下面按**当前参数**现算（不再写死在表里）：
    //   2026-12-02 真机：表里写死 150~200 mm 是旧窗口 [0,250] 的距离，换成现场窗口 200~500 后 hold 一个都落不进窗；
    //   glitch 的「毛刺 +1」只对 confirm ≥ 2 成立 —— confirm=1 时单帧 below 按设计就该计数。
    static const Wave waves[] = {
        {"drop", "N 帧窗内（中点附近递减）@20 ms，然后静默 → 一次下落"},
        {"glitch", "1 帧窗内 + 1 帧窗外 → confirm≥2 算毛刺；confirm=1 首帧即计 1 次"},
        {"double", "两次下落间隔 = 合并窗口 + 100 ms（> 窗口 → 两个物体；< 冷却）→ 计 2、第二次触发被抑制"},
        {"hold", "N+6 帧窗内持续 → 只计 1 次"},
    };
    const Wave* w = nullptr;
    for (const auto& x : waves) {
        if (strcmp(arg, x.name) == 0) w = &x;
    }
    if (w == nullptr) {
        const TofFallParams pu = tof->Params();
        printf("用法: tofsim <波形>（当前参数：窗口 %d~%d mm / 连续 %d 帧 / 冷却 %d ms）：\n", pu.near_mm,
               pu.threshold_mm, pu.confirm_frames, pu.cooldown_ms);
        for (const auto& x : waves) printf("  tofsim %-7s %s\n", x.name, x.desc);
        return;
    }
    const TofFallParams prm = tof->Params();
    const int confirm = prm.confirm_frames;
    const int n = confirm + 2 > 4 ? confirm + 2 : 4;   // below 帧数：至少 4，且比确认帧数多 2
    // 距离一律按**当前窗口**取：中点附近递减，步长 ≤ 窗宽/8，保证 n 帧都落在 [near, far] 内
    const int near_mm = prm.near_mm, far_mm = prm.threshold_mm;
    const int mid = near_mm + (far_mm - near_mm) / 2;
    const int step = (far_mm - near_mm) / 8 < 10 ? (far_mm - near_mm) / 8 : 10;
    const int above = far_mm + 100;                        // 有效但在窗外
    // 期望值（按当前 confirm 现算）
    int expect_count = 1, expect_glitches = 0;
    if (strcmp(w->name, "glitch") == 0) {
        expect_count = confirm >= 2 ? 0 : 1;
        expect_glitches = confirm >= 2 ? 1 : 0;
    } else if (strcmp(w->name, "double") == 0) {
        expect_count = 2;
    }
    // double 的第二次 kFallStart 距第一次 ≈ n 帧 + 合并窗口 + 100 ms：只有冷却比这长才会被抑制
    const int double_span_ms = n * 20 + prm.gap_merge_ms + 100;
    const int expect_suppressed = (strcmp(w->name, "double") == 0 && prm.cooldown_ms > double_span_ms) ? 1 : 0;
    auto frame = [tof](int mm, bool valid) {
        tof->InjectFrame(mm, valid);
        vTaskDelay(pdMS_TO_TICKS(20));
    };
    auto silent = [](int ms) { vTaskDelay(pdMS_TO_TICKS(ms)); };
    // 从中点上方 2 步起每帧递减：中点 + 2·步 ≤ near + 窗宽/2 + 窗宽/4 < far，n 帧全在窗内
    auto fall = [&]() {
        const int base = (mid + step * 2 < far_mm) ? mid + step * 2 : mid;
        for (int i = 0; i < n; ++i) frame(base - i * step, true);
    };

    printf("tofsim %s：%s（注入中…，真实中断已暂停；当前窗口 %d~%d mm，连续 %d 帧）\n", w->name, w->desc, near_mm,
           far_mm, confirm);
    // 夹具纪律：上一次（现实/自检）可能正在冷却期，会串扰本波形的期望值 → 先等冷却过去再注入
    if (prm.cooldown_ms > 0) {
        vTaskDelay(pdMS_TO_TICKS(static_cast<uint32_t>(prm.cooldown_ms) + 300));
    }
    if (!tof->BeginInjection()) {
        printf("tofsim 正在进行中\n");
        return;
    }
    // ⚠ 基线快照必须在 BeginInjection **之后**取：它才暂停真实中断并把过滤器归到「畅通」。
    //   2026-12-02 真机：视场里有真实物体时，上面 2.3 s 冷却等待期间的真实落体全算进了「实际」
    //   （期望 +1 却报 +14）—— 这是夹具错，不是判定逻辑错（与评审 46 的 irsim 同一条纪律）。
    const TofSensor::TofStatus pre = tof->Status();
    if (strcmp(w->name, "drop") == 0) {
        fall();
        silent(120);
    } else if (strcmp(w->name, "glitch") == 0) {
        frame(mid, true);
        frame(above, true);
        silent(20);
    } else if (strcmp(w->name, "double") == 0) {
        fall();
        // 用户规则：间隔 ≤ 合并窗口的探测是同一个物体 → 两次下落必须隔 ≥ 合并窗口才是"两个"
        silent(prm.gap_merge_ms + 100);
        fall();
        silent(120);
    } else {   // hold
        fall();
        for (int i = 0; i < 6; ++i) frame(mid, true);
        silent(120);
    }
    tof->EndInjection();
    const TofSensor::TofStatus post = tof->Status();
    const long long dc = (long long)post.pass.count - (long long)pre.pass.count;
    const long long dg = (long long)post.pass.glitches - (long long)pre.pass.glitches;
    const long long ds = (long long)post.pass.suppressed - (long long)pre.pass.suppressed;
    const bool ok = dc == expect_count && dg == expect_glitches && ds == expect_suppressed;
    printf("期望: 计数 +%d  毛刺 +%d  抑制 +%d\n实际: 计数 +%lld  毛刺 +%lld  抑制 +%lld  → %s\n", expect_count,
           expect_glitches, expect_suppressed, dc, dg, ds, ok ? "✓ 符合" : "✗ 不符（看上方 TofFall 日志）");
}

static void CmdIr(const char* arg) {
    IrSensor* ir = Application::GetInstance().ir_sensor();
    if (ir == nullptr || !ir->ready()) {
        printf("红外避障模块未就绪（看启动日志 IrPass；不影响抽奖/打印）\n");
        return;
    }
    if (strncmp(arg, "reset", 5) == 0) {
        ir->ResetCounter();
        printf("红外计数已清零（进行中的经过不打断）\n");
        return;
    }
    if (strncmp(arg, "debug", 5) == 0) {
        const bool on = (strstr(arg, "off") == nullptr);
        esp_log_level_set(IrSensor::kLogTag, on ? ESP_LOG_DEBUG : ESP_LOG_INFO);
        printf("IrPass 明细日志（空隙/毛刺）已%s\n", on ? "打开" : "关闭");
        return;
    }
    if (strncmp(arg, "mon", 3) == 0) {
        // ir mon [ms]：引脚电平高速采样统计（默认 2000 ms，上限 10000 ms）—— 期间控制台任务忙等
        int ms = 2000;
        const char* p = arg + 3;
        while (*p == ' ') ++p;
        if (*p) ms = atoi(p);
        if (ms < 100) ms = 100;
        if (ms > 10000) ms = 10000;
        printf("ir mon：%d ms 高速采样中（约 20 kHz）…\n", ms);
        const IrLevelStats s = ir->Monitor(ms);
        const int64_t total = s.samples ? s.samples : 1;
        printf("  采样 %lld 点  遮挡电平占比 %lld.%01lld%%  电平跳变 %lld 次\n", (long long)s.samples,
               (long long)(s.low_samples * 100 / total), (long long)((s.low_samples * 1000 / total) % 10),
               (long long)s.transitions);
        printf("  最长遮挡 %lld.%01lld ms  最长畅通 %lld.%01lld ms%s\n", (long long)(s.longest_low_us / 1000),
               (long long)((s.longest_low_us % 1000) / 100), (long long)(s.longest_high_us / 1000),
               (long long)((s.longest_high_us % 1000) / 100),
               s.open_low_us ? "  ⚠ 结束时仍处于遮挡段" : "");
        printf("  已结束遮挡段 %lld 个，按宽度分桶：≤0.1ms %lld | ≤0.5ms %lld | ≤2ms %lld | ≤10ms %lld | "
               "≤100ms %lld | ≤1s %lld | >1s %lld\n",
               (long long)s.low_pulses, (long long)s.bins[0], (long long)s.bins[1], (long long)s.bins[2],
               (long long)s.bins[3], (long long)s.bins[4], (long long)s.bins[5], (long long)s.bins[6]);
        if (s.samples == 0) {
            printf("  ⚠ 无样本（参数非法）\n");
        } else if (s.transitions > 0) {
            printf("  判读：畅通时有跳变 = 线上确实有抖动（万用表看平均值看不出）。集中在 ≤2 ms 桶 → 比较器在阈值附近振荡\n"
                   "        （灵敏度电位器回退 / 模块 VIN 并 0.1µF+100µF / 远离 WiFi 天线与红外测距模块）；\n"
                   "        宽窄不一且 >10 ms → 多半是供电跌落（WiFi 发射瞬间）或环境红外源，先换独立电源共地验证。\n");
        } else {
            printf("  判读：采样期间电平稳定、无跳变 —— 引脚读数正常；若此时 ir 仍报遮挡，检查模块 OUT 的实际电平。\n");
        }
        return;
    }
    const IrSensor::IrStatus st = ir->Status();
    const IrPassSnapshot& p = st.pass;
    printf("红外避障: GPIO%d 遮挡=%s  最短有效遮挡 %lld µs  空隙合并窗口 %lld ms", (int)IR_OBSTACLE_GPIO,
           IR_OBSTACLE_BLOCKED_LEVEL == 0 ? "低电平" : "高电平", (long long)st.min_block_us,
           (long long)(st.gap_merge_us / 1000));
    const IrDetectParams dp = ir->DetectParams();
    if (IrAllParamsCheck(dp) != IrAllParamIssue::kOk || dp.min_block_us != IR_MIN_BLOCK_US ||
        dp.gap_merge_us != IR_GAP_MERGE_US || dp.cooldown_us != IR_COOLDOWN_US) {
        printf("（已自定义；网页「红外计数」或 PUT /api/ir 可改）");
    }
    printf("\n");
    printf("  计数冷却 %lld ms%s（出厂 %lld ms）  冷却抑制=%lld（冷却期内的新经过，不计数）\n",
           (long long)(st.cooldown_us / 1000), st.cooldown_us == 0 ? "（关闭）" : "",
           (long long)(IrSensor::kDetectDefaults.cooldown_us / 1000), (long long)p.suppressed);
    printf("  轮询畅通确认 %lld µs  退出安静 %lld µs  抖动判定 ≥%lld 沿/10 ms  输入异常判定 %lld s（出厂 %lld / %lld / %d / %d）\n",
           (long long)dp.clear_confirm_us, (long long)dp.quiet_exit_us, (long long)dp.chatter_edges,
           (long long)(dp.noisy_poll_us / 1000000), (long long)IrSensor::kDetectDefaults.clear_confirm_us,
           (long long)IrSensor::kDetectDefaults.quiet_exit_us, (int)IrSensor::kDetectDefaults.chatter_edges,
           (int)(IrSensor::kDetectDefaults.noisy_poll_us / 1000000));
    printf("  当前电平=%d（%s）  状态=%s  任务栈余量=%u B\n", st.raw_level,
           st.raw_level == IR_OBSTACLE_BLOCKED_LEVEL ? "遮挡中" : "畅通", IrStateName(p.state),
           st.stack_high_water);
    printf("  计数器=%lld  已结束经过=%lld  最短经过 %lld.%01lld ms  最长经过 %lld.%01lld ms\n",
           (long long)p.count, (long long)p.passes_ended, (long long)(p.shortest_pass_us / 1000),
           (long long)((p.shortest_pass_us % 1000) / 100), (long long)(p.longest_pass_us / 1000),
           (long long)((p.longest_pass_us % 1000) / 100));
    if (p.last_start_us >= 0) {
        printf("  上次经过: 开机 %lld.%03lld s 开始，经过 %lld.%01lld ms（遮挡 %lld.%01lld ms），"
               "空隙 %d 个（最大 %lld.%01lld ms）\n",
               (long long)(p.last_start_us / 1000000), (long long)((p.last_start_us / 1000) % 1000),
               (long long)(p.last_duration_us / 1000), (long long)((p.last_duration_us % 1000) / 100),
               (long long)(p.last_blocked_us / 1000), (long long)((p.last_blocked_us % 1000) / 100),
               p.last_gaps, (long long)(p.last_max_gap_us / 1000),
               (long long)((p.last_max_gap_us % 1000) / 100));
    } else {
        printf("  上次经过: 尚无\n");
    }
    printf("  毛刺(已忽略)=%lld  原始边沿(累计)=%lld\n", (long long)p.glitches,
           (long long)st.raw_edges);
    printf("  近 1 秒边沿率=%lld/s（畅通时应接近 0）  队列溢出=%lld%s%s\n", (long long)st.edge_rate,
           (long long)st.queue_overflow, st.queue_overflow ? "（>0：任务被卡）" : "",
           st.polling ? "  ◆ 轮询跟踪中（线路在抖：物体边缘属正常，线路安静 ≥20 ms 后自动回到中断）" : "");
    printf("  抖动切换轮询=%lld 次（=边沿过密次数；物体边缘的比较器抖动属正常，不计入异常）\n",
           (long long)st.storms);
    printf("  轮询回调=%lld 次  退出=%lld 次  定时器启动失败=%lld 次%s\n", (long long)st.poll_cbs,
           (long long)st.poll_exits, (long long)st.poll_start_errs, st.polling ? "  [当前轮询中]" : "");
    if (st.noisy) {
        printf("  ⚠ 输入信号异常（边沿率持续 ≥500/s，或抖动 ≥5 s 没有一次畅通）：此时计数不可信。\n");
        printf("     检查模块供电/接线；OUT 为开漏输出时加 10kΩ 上拉到 3V3；灵敏度电位器调过头会让比较器一直振荡\n");
    }
    printf("  用法: ir reset（计数清零）| ir debug on|off（空隙/毛刺明细）| ir mon [ms]（引脚高速采样统计，默认 2000）\n");
    printf("        irsim fast|glitch|gaps|chatter|slow|double|hold|cooldown（模拟波形自检，不接模块也能验）\n");
}

// irsim <波形> —— 往**与 ISR 同一条队列**注入模拟波形，不接模块也能验证计数逻辑
// （接模块时请保持光束畅通）。每项打印「期望 vs 实际」；期望值见设计 §6。
static void CmdIrSim(const char* arg) {
    IrSensor* ir = Application::GetInstance().ir_sensor();
    if (ir == nullptr || !ir->ready()) {
        printf("红外避障模块未就绪（看启动日志 IrPass）\n");
        return;
    }
    struct Wave {
        const char* name;
        const char* desc;
        int expect_count;
        int expect_gaps;      // 结束后 last_gaps
        int expect_glitches;  // 毛刺增量
        int expect_suppressed;  // 冷却抑制增量（出厂冷却 2 s）
    };
    static const Wave waves[] = {
        {"fast", "遮挡 3 ms（似自由落体）", 1, 0, 0, 0},
        {"glitch", "遮挡 0.3 ms（电子毛刺）", 0, 0, 1, 0},
        {"gaps", "10 ms / 空 20 / 10 / 空 40 / 15 ms（一个物体两个空隙）", 1, 2, 0, 0},
        {"chatter", "8 ms + 边缘 5 次 0.2 ms 抖动", 1, 0, 5, 0},
        {"slow", "600 ms / 空 300 / 400 ms（慢速物体带孔）", 1, 1, 0, 0},
        {"double", "5 ms，等 2.5 s，再 5 ms（两个物体）", 2, 0, 0, 0},
        {"hold", "持续遮挡 3 s", 1, 0, 0, 0},
        // ⚠ 间隔必须 > 合并窗口（1 s）且 < 冷却（2 s）才有意义：隔 0.5 s 会被合并窗口判成"同一物体的空隙"，
        //   根本走不到冷却判定（真机抓到：期望抑制 +1、实际空隙 +1）
        {"cooldown", "5 ms，等 1.1 s，再 5 ms（超出合并窗口、但在 2 s 冷却内 → 不计数）", 1, 0, 0, 1},
    };
    const Wave* w = nullptr;
    for (const auto& x : waves) {
        if (strcmp(arg, x.name) == 0) w = &x;
    }
    if (w == nullptr) {
        printf("用法: irsim <波形>：\n");
        for (const auto& x : waves) printf("  irsim %-8s %s → 期望计数 +%d / 冷却抑制 +%d\n", x.name, x.desc, x.expect_count, x.expect_suppressed);
        return;
    }
    // 注入工具：毫秒级用 vTaskDelay（让出 CPU），微秒级忙等
    auto block_ms = [ir](int ms) { ir->InjectLevel(true); vTaskDelay(pdMS_TO_TICKS(ms)); ir->InjectLevel(false); };
    auto block_us = [ir](uint32_t us) { ir->InjectLevel(true); esp_rom_delay_us(us); ir->InjectLevel(false); };
    auto gap_ms = [](int ms) { vTaskDelay(pdMS_TO_TICKS(ms)); };
    auto gap_us = [](uint32_t us) { esp_rom_delay_us(us); };

    printf("irsim %s：%s（注入中…）\n", w->name, w->desc);
    const IrSensor::IrStatus pre = ir->Status();
    if (pre.noisy) {
        printf("  ⚠ 输入当前有噪声（边沿率 %lld/s）：自检期间暂停真实中断，只验证判定逻辑；\n"
               "     真实物体的计数在噪声消除前不可信（见 ir 的异常提示）\n",
               (long long)pre.edge_rate);
    }
    // 自检区间：暂停真实中断 + 状态机从"畅通"起步 → 即使输入脚有噪声，结果也是确定的
    // 自检**按出厂参数**运行（含冷却）：下面的期望值表是按默认参数算的，不能随用户调参漂移；结束后还原
    const IrPassParams saved = ir->Params();
    const bool custom = saved.min_block_us != IR_MIN_BLOCK_US || saved.gap_merge_us != IR_GAP_MERGE_US ||
                        saved.cooldown_us != IR_COOLDOWN_US;
    if (custom && ir->ApplyParams(IR_MIN_BLOCK_US, IR_GAP_MERGE_US, IR_COOLDOWN_US)) {
        printf("  （自检按出厂参数运行，结束后还原你的设置 %lld µs / %lld ms / 冷却 %lld ms）\n",
               (long long)saved.min_block_us, (long long)(saved.gap_merge_us / 1000), (long long)(saved.cooldown_us / 1000));
    }
    if (!ir->BeginInjection()) {
        printf("  注入失败（模块未就绪）\n");
        return;
    }
    // ⚠ 基线必须在**暂停真实中断之后**取：否则暂停前那几毫秒的噪声毛刺会混进"增量"（真机踩到）
    const IrSensor::IrStatus before = ir->Status();
    if (strcmp(w->name, "fast") == 0) {
        block_us(3000);
    } else if (strcmp(w->name, "glitch") == 0) {
        block_us(300);
    } else if (strcmp(w->name, "gaps") == 0) {
        block_ms(10); gap_ms(20); block_ms(10); gap_ms(40); block_ms(15);
    } else if (strcmp(w->name, "chatter") == 0) {
        block_ms(8);
        for (int i = 0; i < 5; ++i) { gap_us(200); block_us(200); }
    } else if (strcmp(w->name, "slow") == 0) {
        block_ms(600); gap_ms(300); block_ms(400);
    } else if (strcmp(w->name, "double") == 0) {
        block_ms(5); gap_ms(2500); block_ms(5);
    } else if (strcmp(w->name, "cooldown") == 0) {
        block_ms(5); gap_ms(1100); block_ms(5);  // 距第一次开始 1.1 s：> 合并窗口 → 新经过；< 冷却 2 s → 抑制
    } else {  // hold
        block_ms(3000);
    }
    // 等"结束"落定（合并窗口 1 s + 余量）再比对；真实中断在比对**之后**才恢复，
    // 否则结束前的噪声又会把这次经过的空隙统计搅乱
    gap_ms(static_cast<int>(IR_GAP_MERGE_US / 1000) + 150);
    const IrSensor::IrStatus after = ir->Status();
    const int64_t dc = after.pass.count - before.pass.count;
    const int64_t dg = after.pass.glitches - before.pass.glitches;
    const int64_t ds = after.pass.suppressed - before.pass.suppressed;
    // 空隙只在新经过**已结束**时才有意义（glitch / cooldown 用例没有新的**被计数**经过，last_gaps 沿用上一次的值）
    const bool gaps_ok = (w->expect_count == 0) || (strcmp(w->name, "cooldown") == 0) || (after.pass.last_gaps == w->expect_gaps);
    const bool ok = dc == w->expect_count && gaps_ok && dg == w->expect_glitches && ds == w->expect_suppressed;
    printf("  期望 计数 +%d / 空隙 %d / 毛刺 +%d / 冷却抑制 +%d   实际 计数 +%lld / 空隙 %d / 毛刺 +%lld / 冷却抑制 +%lld   %s\n",
           w->expect_count, w->expect_gaps, w->expect_glitches, w->expect_suppressed, (long long)dc, after.pass.last_gaps,
           (long long)dg, (long long)ds, ok ? "✓" : "✗（看上方 IrPass 日志；ir debug on 看明细）");
    if (custom) (void)ir->ApplyParams(saved.min_block_us, saved.gap_merge_us, saved.cooldown_us);
    ir->EndInjection();
}

// httptest [path] —— 设备自己向本机 WebServer 发 HTTP 请求（无需外部网络，
// 用于验证静态页面/captive 跳转/接口是否真的可用；真机排障关键工具）
static void CmdHttpTest(const char* arg) {
    // 支持可选方法前缀：httptest [GET|POST|PUT|DELETE] <path>（默认 GET）。
    // 为什么需要：设备**断开路由器后**只有本机 AP 可达（192.168.4.1），
    // 这时要验证 POST/PUT 接口（如断开后重连）只能靠设备自测。
    esp_http_client_method_t method = HTTP_METHOD_GET;
    const char* method_name = "GET";
    const char* path = (arg && arg[0]) ? arg : "/";
    if (strncmp(path, "POST ", 5) == 0) {
        method = HTTP_METHOD_POST; method_name = "POST"; path += 5;
    } else if (strncmp(path, "PUT ", 4) == 0) {
        method = HTTP_METHOD_PUT; method_name = "PUT"; path += 4;
    } else if (strncmp(path, "DELETE ", 7) == 0) {
        method = HTTP_METHOD_DELETE; method_name = "DELETE"; path += 7;
    } else if (strncmp(path, "GET ", 4) == 0) {
        path += 4;
    }
    char url[128];
    snprintf(url, sizeof(url), "http://192.168.4.1%s", path);
    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.method = method;
    cfg.timeout_ms = 5000;
    cfg.disable_auto_redirect = true;   // 要看到 302 本身，不自动跟随
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (cli == nullptr) {
        printf("HTTP 客户端创建失败\n");
        return;
    }
    // POST/PUT 发一个空 JSON 体（本机接口对空体与 {} 都是合法输入；坏 JSON 才 400）
    const char* payload = (method == HTTP_METHOD_POST || method == HTTP_METHOD_PUT) ? "{}" : nullptr;
    esp_err_t err = esp_http_client_open(cli, payload ? (int)strlen(payload) : 0);
    if (err != ESP_OK) {
        printf("%s %s 连接失败: %s\n", method_name, url, esp_err_to_name(err));
        esp_http_client_cleanup(cli);
        return;
    }
    // ⚠ open(cli, len) 只是**声明** Content-Length；body 必须真的 write 出去。
    // 漏掉这一步时 httpd 会一直等 body，最终回 "HTTP 408 Server closed this connection"
    // （真机实测踩到）——这不是接口的问题，而是自测工具没发 body。
    if (payload != nullptr) {
        int written = esp_http_client_write(cli, payload, strlen(payload));
        if (written < 0) {
            printf("发送请求体失败\n");
            esp_http_client_close(cli);
            esp_http_client_cleanup(cli);
            return;
        }
    }
    int hdr = esp_http_client_fetch_headers(cli);
    int status = esp_http_client_get_status_code(cli);
    printf("%s %s → HTTP %d (content_length=%d)\n", method_name, url, status, hdr);
    char* loc = nullptr;   // esp_http_client_get_header 需要 char**
    if (esp_http_client_get_header(cli, "Location", &loc) == ESP_OK && loc != nullptr) {
        printf("  Location: %s\n", loc);
    }
    char body[161];
    int n = esp_http_client_read(cli, body, 160);
    if (n > 0) {
        body[n] = 0;
        for (int i = 0; i < n; ++i) {
            if (body[i] == '\n') body[i] = ' ';
        }
        printf("  body: %.150s\n", body);
    } else {
        printf("  body: （空）\n");
    }
    esp_http_client_close(cli);
    esp_http_client_cleanup(cli);
}

// pbg —— 打「背景叠加」样张并切换页面模式开关
// 用法: pbg [on|off]   不带参数 = 打样张
static void CmdBgTest(const char* arg) {
    auto& s = Settings::GetInstance();
    if (arg && strncmp(arg, "on", 2) == 0) {
        s.set_printer_pagemode(true); s.SaveSync();
        printf("页面模式已开启（背景叠加生效）\n");
        return;
    }
    if (arg && strncmp(arg, "off", 3) == 0) {
        s.set_printer_pagemode(false); s.SaveSync();
        printf("页面模式已关闭（退回行式：图与字上下排列）\n");
        return;
    }
    // 样张：二维码作背景 + 三行文字叠加其上 + 一行在下方
    ReceiptTemplateV3 t;
    t.paper_cols = s.paper_cols();
    ReceiptBlock qr;
    qr.type = BlockType::kQr; qr.text = "BG-OVERLAY-{ticket}"; qr.row = 1; qr.col = 8;
    qr.qr_size = 4; qr.qr_ecc = 49; qr.bg = true;
    ReceiptBlock l1;
    l1.type = BlockType::kLine; l1.text = "背景叠加测试"; l1.row = 1; l1.col = 0;
    l1.size = 2; l1.bold = true;
    ReceiptBlock l2;
    l2.type = BlockType::kLine; l2.text = "文字应压在二维码上"; l2.row = 3; l2.col = 0;
    ReceiptBlock l3;
    l3.type = BlockType::kLine; l3.text = "行式打印做不到这种效果"; l3.row = 4; l3.col = 0;
    ReceiptBlock l4;
    l4.type = BlockType::kLine; l4.text = "（下方是普通文字）"; l4.row = 8; l4.col = 0;
    t.blocks = {qr, l1, l2, l3, l4};
    std::string err = t.Validate();
    if (!err.empty()) { printf("样张模板非法: %s\n", err.c_str()); return; }
    printf("页面模式: %s\n", s.printer_pagemode() ? "开" : "关（本张为行式对照）");
    printf("注: 本机（58mm 热敏）实测【不支持】页面模式：ESC L/ESC W/ESC FF 发出后\n"
           "    机器忽略，仍按行式输出 → 真正叠加做不到，只能图带独占若干行、\n"
           "    文字排在其上下方。页面模式代码保留，换支持该指令的机型即可复用。\n");
    Application::GetInstance().Schedule([t]() { Application::GetInstance().PrintTemplateForTest(t); });
    if (true) {
        printf("样张已入队，请看纸面：\n  若支持页面模式 → 文字与二维码重叠在同一片区域\n"
               "  若不支持 → 二维码与文字上下分离，或出现乱码\n"
               "确认支持后用 pbg on 开启；不支持用 pbg off 退回行式\n");
    } else {
        printf("入队失败（打印机忙？）\n");
    }
}

static void CmdPrizes() {
    auto& pool = Application::GetInstance().pool();
    auto probs = pool.DisplayProbabilities();
    printf("奖池（total_pages=%d policy=%d）\n", pool.total_pages(), (int)pool.policy());
    for (size_t i = 0; i < pool.tiers().size(); ++i) {
        const auto& t = pool.tiers()[i];
        printf("  L%d P%-3d w=%-5" PRIu32 " p=%5.1f%% qty=%-4d left=%-4d %s %s\n", t.level,
               t.page + 1, t.weight, probs[i] * 100, t.quantity,
               t.quantity < 0 ? -1 : t.remaining, t.name.c_str(), t.note.c_str());
    }
}

// sndplay —— 重播开机欢迎音（喇叭真机验证用，2026-10-25）
static void CmdSndPlay() {
    auto& svc = speaker::SpeakerService::GetInstance();
    if (!svc.PlayWelcome()) {
        printf("播放失败：I2S 未就绪或素材损坏（看 SpeakerSvc 日志）\n");
        return;
    }
    printf("欢迎音播放中（BCLK=G15 LRCK=G16 DOUT=G7）\n");
}

static void CmdGbtest(const char* text) {
    auto r = GbkEncoder::Encode(text);
    printf("UTF-8(%zu B) → GBK(%zu B): ", strlen(text), r.bytes.size());
    for (unsigned char c : r.bytes) printf("%02X ", c);
    printf("%s(replaced=%zu fallback=%zu)\n", (r.replaced || r.fallback) ? " ⚠" : "", r.replaced,
           r.fallback);
}

// ============================ 任务与分发 ============================
// 处理一整行命令（ConsoleTask 只在收到换行后才调用）
static void ProcessLine(char* line) {
    // 修剪行尾 CR/LF 与空格：不同输入方式（逐键回车 vs 一次性写入 "cmd\n"）
    // 到达这里时可能带换行符，不修剪会被 strcmp 判成未知命令（真机事故 2026-10-26）
    size_t n = strlen(line);
    while (n > 0 && (line[n - 1] == '\r' || line[n - 1] == '\n' || line[n - 1] == ' '))
        line[--n] = '\0';
    if (n == 0) return;
    {

        if (strcmp(line, "help") == 0) {
            printf("draw|ptest|pstatus|pdump|preceipt [win|lose|<页码>]|prizes|gbtest <中文>\n"
                   "pflow off|cts|rts|both  pswap  pprobe  ppins  pscan  penable on|off|auto\n"
                   "ptmpl <json>  pdemo 1|2|3  ptime <epoch>  wifi [scan|set|off]\n"
                   "httptest [GET|POST|PUT|DELETE] [path]  （板内自测 WebServer）\n"
                   "netcfg  （网络负载配置 + 内存余量）  wstat  （WiFi 驱动收发/丢包统计）\n"
                   "ir  （红外避障物体计数：状态/统计；ir reset 清零；ir debug on|off 明细；ir mon [ms] 引脚高速采样）\n"
                   "irsim fast|glitch|gaps|chatter|slow|double|hold|cooldown  （注入模拟波形自检计数逻辑）\n"
                   "tof [stream on|off|reset|restart|trigger on|off|scan|diag|xchk|xshut|simstall]  tofsim drop|glitch|double|hold  （VL53L0X 落体检测）\n"
                   "sndplay  sndwin  sndlose  sndtest [Hz] [ms]  sndvol <1-100>\n");
        } else if (strcmp(line, "draw") == 0) CmdDraw();
        else if (strcmp(line, "psample") == 0) CmdPsample();
        else if (strcmp(line, "ptest") == 0) CmdPtest();
        else if (strcmp(line, "pstatus") == 0) CmdPstatus();
        else if (strcmp(line, "pprobe") == 0) CmdPprobe();
        else if (strncmp(line, "penable", 7) == 0) CmdPenable(line[7] ? line + 8 : "");
        else if (strcmp(line, "ppins") == 0) CmdPpins();
        else if (strcmp(line, "pscan") == 0) CmdPscan();
        else if (strcmp(line, "pdump") == 0) CmdPdump();
        else if (strcmp(line, "pswap") == 0) CmdPswap();
        else if (strncmp(line, "pflow ", 6) == 0) CmdPflow(line + 6);
        else if (strncmp(line, "ptmpl ", 6) == 0) CmdPtmpl(line + 6);
        else if (strncmp(line, "preceipt", 8) == 0) {
            int page = 2;
            bool lose = false;
            char arg[32] = "";
            if (sscanf(line + 8, "%31s", arg) == 1) {
                if (strcmp(arg, "lose") == 0) lose = true;
                else if (strcmp(arg, "win") == 0) lose = false;
                else page = atoi(arg) - 1;
            }
            CmdPreceipt(page, lose);
        } else if (strncmp(line, "pdemo ", 6) == 0) CmdPdemo(line + 6);
        else if (strncmp(line, "ptime ", 6) == 0) CmdPtime(line + 6);
        else if (strncmp(line, "wifi", 4) == 0) CmdWifi(line[4] ? line + 5 : "");
        else if (strcmp(line, "netcfg") == 0) CmdNetCfg();
        else if (strcmp(line, "wstat") == 0) CmdWifiStat();
        else if (strncmp(line, "ethdbg", 6) == 0) CmdEthDbg();
        else if (strncmp(line, "eth", 3) == 0) CmdEth(line[3] ? line + 4 : "");
        else if (strncmp(line, "rstbtn", 6) == 0) CmdRstBtn();
        else if (strncmp(line, "btbtn", 5) == 0) CmdBtBtn();
        else if (strncmp(line, "rstmon", 6) == 0) CmdRstMon(line[6] ? line + 7 : "");
        else if (strncmp(line, "irsim", 5) == 0) CmdIrSim(line[5] ? line + 6 : "");   // 必须排在 "ir" 之前
        else if (strncmp(line, "ir", 2) == 0) CmdIr(line[2] ? line + 3 : "");
        else if (strncmp(line, "tofsim", 6) == 0) CmdTofSim(line[6] ? line + 7 : "");  // 必须排在 "tof" 之前
        else if (strncmp(line, "tof", 3) == 0) CmdTof(line[3] ? line + 4 : "");
        else if (strncmp(line, "httptest", 8) == 0) CmdHttpTest(line[8] ? line + 9 : "");
        else if (strncmp(line, "pbg", 3) == 0) CmdBgTest(line[3] ? line + 4 : "");
        else if (strcmp(line, "prizes") == 0) CmdPrizes();
        else if (strncmp(line, "gbtest ", 7) == 0) CmdGbtest(line + 7);
        else if (strcmp(line, "sndplay") == 0) CmdSndPlay();
        else if (strcmp(line, "sndlose") == 0) {
            if (!speaker::SpeakerService::GetInstance().PlayLose())
                printf("播放失败：I2S 未就绪（看 SpeakerSvc 日志）\n");
            else printf("落空音效播放中\n");
        } else if (strcmp(line, "sndwin") == 0) {
            if (!speaker::SpeakerService::GetInstance().PlayChime())
                printf("播放失败：I2S 未就绪（看 SpeakerSvc 日志）\n");
            else printf("中奖音效播放中\n");
        }
        else if (strncmp(line, "sndvol ", 7) == 0) {
            int v = atoi(line + 7);
            speaker::SpeakerService::GetInstance().SetVolume(v);
            printf("音量 → %d%%（再 sndtest/sndplay 对比失真是否随幅度变化）\n",
                   speaker::SpeakerService::GetInstance().volume_percent());
        } else if (strncmp(line, "sndtest", 7) == 0) {
            unsigned hz = 440, ms = 2000;
            sscanf(line + 7, "%u %u", &hz, &ms);
            speaker::SpeakerService::GetInstance().PlayTone(hz, ms);
            printf("正弦测试音 %uHz %ums 播放中\n", hz, ms);
        }
        else printf("未知命令（help 查看）\n");
        fflush(stdout);
    }
}

// 逐字符累积到换行才执行（2026-10-26 真机事故：终端逐键发送时，USB-Serial-JTAG
// 的 VFS 非阻塞，fgets 读到一个字符后下一次 read 返回 0 被当作 EOF →
// 半个单词就被当成一条命令 → 每敲一个键都回「未知命令」。改为自己累积：
// 只有收到 \r/\n 才分发；EOF/无数据只让出 CPU；支持退格回显。）
static void ConsoleTask(void*) {
    char line[1024];   // 长模板 JSON 用
    size_t len = 0;
    while (true) {
        int c = fgetc(stdin);
        if (c == EOF) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (c == '\r' || c == '\n') {
            if (len == 0) continue;
            line[len] = '\0';
            ProcessLine(line);
            len = 0;
            continue;
        }
        if (c == 0x7f || c == 0x08) {          // 退格：删一个字符并回显
            if (len > 0) {
                len--;
                printf("\b \b");
                fflush(stdout);
            }
            continue;
        }
        if (len < sizeof(line) - 1) {
            line[len++] = (char)c;
        } else {
            len = 0;                            // 超长行丢弃，避免状态错乱
            printf("\n命令过长，已丢弃\n");
        }
    }
}

extern "C" void console_cmd_start() {
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    usb_serial_jtag_vfs_set_rx_line_endings(ESP_LINE_ENDINGS_CR);
    usb_serial_jtag_vfs_set_tx_line_endings(ESP_LINE_ENDINGS_CRLF);
#else
    // ESP-IDF v6：esp_vfs_dev_uart_port_set_* → uart_vfs_dev_port_set_*（driver/uart_vfs.h）
    uart_vfs_dev_port_set_rx_line_endings(0, ESP_LINE_ENDINGS_CR);
    uart_vfs_dev_port_set_tx_line_endings(0, ESP_LINE_ENDINGS_CRLF);
#endif
    // 控制台任务栈 4096 → 8192：wifi resetnet 整条链（Settings 落盘 + 改热点名/密码 + DHCP +
    // 以太网 ApplyIpSettings 的字符串解析 + 日志 vprintf）都在本任务里跑，4K 时在 S3-ETH 真机上
    // 栈溢出重启（2026-11-28 回归抓到）。控制台是救援通道，宁可多给栈。
    xTaskCreate(ConsoleTask, "console", 8192, nullptr, 3, nullptr);
    ESP_LOGI(TAG, "串口命令就绪：draw/ptest/pstatus/pprobe/ppins/pscan/pdump/preceipt/ptmpl/prizes/gbtest");
}

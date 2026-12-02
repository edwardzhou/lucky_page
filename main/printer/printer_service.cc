#include "printer/printer_service.h"

#include <cstring>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/task.h"

#include "printer/printer_uart.h"
#include "printer/asset_store.h"
#include "printer/page_content.h"
#include "printer/receipt_defaults.h"
#include "printer/receipt_render.h"
#include "printer/logo_store.h"
#include "settings.h"
#include "printer/printer_logo.h"
#include "raw_printer.h"

#define TAG "PrinterSvc"

static constexpr int kTaskPrio = 5;
static constexpr int kTaskStack = 4096;
static constexpr int kMaxRetry = 2;          // 失败自动重试（R8）
static constexpr int kRetryDelayMs = 300;
static constexpr int kFaultThreshold = 3;    // 连续失败 ≥3 → printer_fault

bool PrinterService::Init(int tx_pin, int rx_pin, int baud) {
    if (printer_uart_init(tx_pin, rx_pin, baud) != ESP_OK) {
        ESP_LOGE(TAG, "打印机 UART 初始化失败 (TX=%d RX=%d %d)", tx_pin, rx_pin, baud);
        return false;
    }
    // 在位强制态（penable 持久化）：0 自动探测 / 1 强制在线 / 2 强制禁用。
    // 必须在建任务之前设置，ProbeOnStart 会据此跳过探测
    const int force = Settings::GetInstance().printer_pres_force();
    if (force == 1) {
        present_.store(1);
        forced_.store(true);
        ESP_LOGI(TAG, "在位状态：强制在线（NVS printer_pforce=1；不支持状态查询的机型用）");
    } else if (force == 2) {
        present_.store(-1);
        forced_.store(true);
        ESP_LOGI(TAG, "在位状态：强制禁用（NVS printer_pforce=2；penable auto 恢复自动探测）");
    }
    mutex_ = xSemaphoreCreateMutex();
    if (mutex_ == nullptr) return false;
    if (xTaskCreate(TaskEntry, "printer_svc", kTaskStack, this, kTaskPrio, &task_) != pdPASS) {
        ESP_LOGE(TAG, "创建打印任务失败");
        return false;
    }
    ready_ = true;
    ESP_LOGI(TAG, "打印机服务就绪 (UART2 TX=%d RX=%d %d 8N1)，正在探测在位…", tx_pin, rx_pin, baud);
    return true;
}

bool PrinterService::Enqueue(const ReceiptTemplateV3& tmpl, const ReceiptParams& params) {
    if (mutex_ == nullptr) return false;
    // 在位门禁（设计 specs/2026-12-02-printer-presence.md §5）：无信号 → 直接拒绝，不渲染、不入队。
    // 控制器对"入队失败"已有 kSkipped → 立即 EnterDone 的路径，开奖不会被拖慢。
    if (!printing_enabled()) {
        skipped_no_printer_.fetch_add(1);
        ESP_LOGW(TAG, "打印机无信号（已禁用）→ 本张跳过（累计 %d 张；串口 pprobe 重探 / penable on 强制）",
                 skipped_no_printer_.load());
        return false;
    }
    if (xSemaphoreTake(mutex_, 0) != pdTRUE) return false;   // 忙即拒（单飞 D4）
    bool accepted = false;
    if (!has_pending_) {
        pending_.tmpl = tmpl;        // 真正的 C++ 拷贝构造，不是字节 memcpy
        pending_.params = params;
        has_pending_ = true;
        accepted = true;
    }
    xSemaphoreGive(mutex_);
    if (accepted && task_ != nullptr) {
        xTaskNotify(task_, kNotifyNewJob, eSetBits);
    }
    return accepted;
}

void PrinterService::SetPresent(int present, bool forced) {
    if (present > 1) present = 1;
    if (present < -1) present = -1;
    present_.store(present);
    forced_.store(forced);
    ESP_LOGW(TAG, "在位状态手动设为 %s（%s）", present == 1 ? "在线" : present == 0 ? "探测中" : "无信号/禁用",
             forced ? "强制，自动重探不覆盖" : "自动");
}

int PrinterService::ReprobeNow() {
    if (!ready_.load()) return present_.load();
    const int v = printer_uart_probe_presence();
    present_.store(v == static_cast<int>(probe::Probe::kPresent) ? 1 : -1);
    forced_.store(false);
    if (present_.load() == 1) {
        ESP_LOGI(TAG, "手动重探：打印机在线 → 打印启用");
    } else {
        ESP_LOGW(TAG, "手动重探：%s → 打印禁用", v == static_cast<int>(probe::Probe::kNoise) ? "只有线噪（RX 悬空？）" : "无应答");
    }
    return v;
}

void PrinterService::ProbeOnStart() {
    if (forced_.load()) {   // penable 强制态：不做探测（否则会把用户的选择覆盖掉）
        ESP_LOGI(TAG, "在位状态为强制（%s），跳过启动探测", present_.load() == 1 ? "在线" : "禁用");
        return;
    }
    for (int attempt = 1; attempt <= kProbeAttempts; ++attempt) {
        const int v = printer_uart_probe_presence();
        if (v == static_cast<int>(probe::Probe::kPresent)) {
            present_.store(1);
            ESP_LOGI(TAG, "打印机在位（第 %d 次探测应答）", attempt);
            return;
        }
        if (attempt < kProbeAttempts) {
            // 等下一轮。⚠ 清除位都填 0：这里**不消费**入队通知，只是"看一眼有没有任务"——
            // 有任务就中止探测去处理，主循环的 xTaskNotifyWait 仍能收到同一个通知位。
            uint32_t bits = 0;
            if (xTaskNotifyWait(0, 0, &bits, pdMS_TO_TICKS(kProbeGapMs)) == pdTRUE) {
                present_.store(0);   // 仍未知 → 允许打印，走原路径（纸尽探测照旧）
                ESP_LOGW(TAG, "打印机尚未应答（第 %d 次），先处理入队任务，探测中止", attempt);
                return;
            }
        }
    }
    present_.store(-1);
    ESP_LOGW(TAG, "打印机无应答（%d 次探测）→ 打印功能已禁用（串口 pprobe 重探 / penable on 强制；空闲每 %d s 自动重探）",
             kProbeAttempts, kReprobeMs / 1000);
}

bool PrinterService::InitDeliveryForTest() {
    if (mutex_ == nullptr) mutex_ = xSemaphoreCreateMutex();
    // 测试专用：只测投递层（不碰 UART、不建任务、不做在位探测）→ 视为"服务就绪、探测中"（present 默认 0 = 允许打印），
    // 否则 2026-12-02 加的在位门禁会把投递层测试也拦掉（片上单测抓到）
    if (mutex_ != nullptr) ready_.store(true);
    return mutex_ != nullptr;
}

bool PrinterService::TakePendingForTest(ReceiptTemplateV3* tmpl, ReceiptParams* params) {
    if (mutex_ == nullptr) return false;
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) return false;
    bool has = has_pending_;
    if (has) {
        if (tmpl) *tmpl = pending_.tmpl;
        if (params) *params = pending_.params;
        has_pending_ = false;   // Take = 消费语义（与 PrintTask 取走一致）
    }
    xSemaphoreGive(mutex_);
    return has;
}

bool PrinterService::EnqueueTestTicket() {
    // 用当前配置的模板 + 固定样例数据：自检页必须能反映商家名/票头票尾/纸宽/二维码开关
    return Enqueue(LoadTemplateFromSettings(), MakeSampleParams());
}

bool PrinterService::SendOne(const PrintJob& job) {
    raw_printer_t* prn = printer_uart_ctx();
    if (prn == nullptr) return false;

    // 出票前探测纸尽：缺纸就**跳过本张**并告警（抽奖主流程不受影响）。
    // 为什么必须探测：写路径是"只写不读"，缺纸时 UART 写入照样成功 → 会静默打出空票/半张票
    // （真机事故：32KB 的边框票打到一半没纸，系统全程显示 ok=1）
    if (printer_uart_paper_end()) {
        paper_out_.store(true);
        skipped_count_.fetch_add(1);
        ESP_LOGE(TAG, "打印机缺纸 → 本张跳过（抽奖照常，换纸后可重打；累计跳过 %d 张）",
                 skipped_count_.load());
        return false;
    }

    // Logo 按需加载为渲染信息；由模板里的 kLogo 块决定位置（v3 设计 §7.3b）。
    // 任何异常都只跳过 Logo、不阻断打票（D15）。
    LogoRenderInfo logo_info;
    // 缓冲放 PSRAM：高度上限提到 672 点后需 ~47KB，静态 DRAM 太贵。
    // 只分配一次（首次打印时），失败则本轮不出 logo（不影响打票，D15）。
    static uint8_t* logo_buf = nullptr;
    if (logo_buf == nullptr) {
        logo_buf = (uint8_t*)heap_caps_malloc(PrinterLogo::kMaxLogoBytes, MALLOC_CAP_SPIRAM);
        if (logo_buf == nullptr) {
            ESP_LOGW(TAG, "PSRAM 分配 logo 缓冲失败（%d 字节），本轮不出 logo",
                     (int)PrinterLogo::kMaxLogoBytes);
        }
    }
    // v3 起**模板是唯一真相**：模板里有 kLogo 块就出 logo，没有就不出。
    // 原先还叠了一个 v2 遗留的全局开关 logo_enabled，导致"模板里明明放了 logo 块，
    // 打出来却没有图"（真机踩坑：水印版式打出来没有水印）。
    if (LogoStore::Exists()) {
        LogoInfo info = LogoStore::ReadInfo();
        size_t logo_len = 0;
        if (logo_buf != nullptr && info.valid &&
            LogoStore::Load(logo_buf, PrinterLogo::kMaxLogoBytes, &logo_len)) {
            logo_info.data = logo_buf;
            logo_info.len = logo_len;
            logo_info.width_dots = info.width_dots;
            logo_info.height_dots = info.height_dots;
            logo_info.valid = true;
        } else {
            ESP_LOGW(TAG, "logo 不可用（%s），跳过（不阻断打票，D15）",
                     info.error ? info.error : "读取失败");
        }
    }

    // 每页打印内容（2026-10-26）：按本次开奖页号取当页文字 + 图片素材
    PageRenderInfo page_info;
    {
        std::vector<page_content::Item> items;
        std::string perr;
        if (page_content::FromJson(Settings::GetInstance().page_content(), &items, &perr)) {
            const page_content::Item* it = page_content::Find(items, job.params.page);
            if (it != nullptr) {
                page_info.text = it->text;
                if (it->asset >= 0) {
                    static uint8_t* page_img = nullptr;
                    if (page_img == nullptr) {
                        page_img = (uint8_t*)heap_caps_malloc(
                            PrinterLogo::kMaxLogoBytes, MALLOC_CAP_SPIRAM);
                    }
                    size_t got = 0;
                    if (page_img != nullptr &&
                        asset_store::Load(it->asset, page_img,
                                          PrinterLogo::kMaxLogoBytes, &got) &&
                        got >= 8) {
                        page_info.image = page_img;
                        page_info.image_len = got;
                        page_info.width_dots = (int)(page_img[4] | (page_img[5] << 8));
                        page_info.height_dots = (int)(page_img[6] | (page_img[7] << 8));
                        page_info.image_valid = page_info.width_dots > 0 &&
                                                (page_info.width_dots % 8) == 0 &&
                                                page_info.height_dots > 0;
                    } else {
                        ESP_LOGW(TAG, "第 %d 页素材 %d 读取失败 → 本张不打页面图片",
                                 job.params.page, it->asset);
                    }
                }
            }
        }
    }

    std::string bytes = ReceiptRender::Render(job.tmpl, job.params,
                                              logo_info.valid ? &logo_info : nullptr,
                                              &page_info);
    // 打印整帧字节数与 logo 是否参与 —— 排障关键（pdump 只留最后 1024B，看不到帧头的大图）
    ESP_LOGI(TAG, "整帧 %u 字节（logo %s）", (unsigned)bytes.size(),
             logo_info.valid ? "已包含" : "未包含");
    // ⚠ 必须用 raw_send 并给足超时：
    //   raw_printer_raw_write 内部是 append(..., 1000) —— 硬编码 1000ms 超时；
    //   帧超过 512B 暂存缓冲时会直发，而 115200 下 15KB 需 ~1.3s，
    //   于是半途超时掐断 → 打印机收到残缺字节流 → **整张小票乱码**（真机事故根因）。
    // 115200 baud ≈ 11.5 字节/ms，给 3 倍余量 + 500ms 固定开销。
    const uint32_t tx_timeout_ms = 500 + (uint32_t)((uint64_t)bytes.size() * 3 / 11);
    printer_status_t st = raw_printer_raw_send(prn, (const uint8_t*)bytes.data(),
                                               (uint16_t)bytes.size(), tx_timeout_ms);
    if (st == PRINTER_OK) {
        st = raw_printer_flush(prn, tx_timeout_ms);
    }
    // 打印后再探一次：捕捉"打到一半纸用尽"（这张可能不完整，必须让商家知道）
    if (st == PRINTER_OK) {
        if (printer_uart_paper_end()) {
            paper_out_.store(true);
            ESP_LOGW(TAG, "打印过程中纸用尽 —— 本张可能不完整，请换纸后重打");
        } else {
            paper_out_.store(false);
        }
    }
    return st == PRINTER_OK;
}


void PrinterService::PrintTask() {
    int consecutive_fail = 0;
    ProbeOnStart();
    while (true) {
        // 等新任务通知（无超时阻塞，不占 CPU）。
        // 禁用中（无信号且未强制）→ 每 kReprobeMs 醒来重探一次：打印机后来接上也能自动恢复（热插拔）
        uint32_t bits = 0;
        const bool reprobe = present_.load() == -1 && !forced_.load();
        const TickType_t wait = reprobe ? pdMS_TO_TICKS(kReprobeMs) : portMAX_DELAY;
        if (xTaskNotifyWait(0, kNotifyNewJob, &bits, wait) != pdTRUE) {
            if (printer_uart_probe_presence() == static_cast<int>(probe::Probe::kPresent)) {
                present_.store(1);
                ESP_LOGI(TAG, "空闲重探：打印机已应答 → 打印恢复");
            }
            continue;   // 超时且仍无信号：继续等（有任务入队则通知位已置，下一轮立即处理）
        }

        PrintJob job;
        {
            if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) continue;
            job = pending_;          // C++ 拷贝构造（安全）
            pending_ = PrintJob{};   // 释放服务持有的副本
            has_pending_ = false;
            xSemaphoreGive(mutex_);
        }

        bool ok = false;
        for (int attempt = 0; attempt <= kMaxRetry && !ok; ++attempt) {
            ok = SendOne(job);
            if (!ok && attempt < kMaxRetry) {
                ESP_LOGW(TAG, "打印失败（第 %d 次），%d ms 后重试", attempt + 1, kRetryDelayMs);
                vTaskDelay(pdMS_TO_TICKS(kRetryDelayMs));
            }
        }

        if (ok) {
            ok_count_++;
            consecutive_fail = 0;
            if (printer_fault_.exchange(false)) {
                ESP_LOGI(TAG, "打印恢复，清除故障标志");
            }
            ESP_LOGI(TAG, "打印完成 (ok=%d fail=%d)", ok_count_.load(), fail_count_.load());
        } else {
            fail_count_++;
            if (++consecutive_fail >= kFaultThreshold) {
                printer_fault_ = true;
                ESP_LOGE(TAG, "连续 %d 次失败，置 printer_fault（检查纸张/连线）",
                         consecutive_fail);
            }
        }

        if (done_cb_) done_cb_(ok);   // 由 Application 注入 Schedule → 主线程
    }
}

void PrinterService::TaskEntry(void* arg) {
    static_cast<PrinterService*>(arg)->PrintTask();
}

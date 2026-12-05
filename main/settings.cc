#include "settings.h"

#include <cstdint>
#include <vector>

#include "boards/board_config.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_saver.h"

#define TAG "Settings"

// 红外计数参数的出厂默认只认 board_common.h 一处：字段表/成员初值若与它漂移，这里编译不过
static_assert(IR_MIN_BLOCK_US == 1000 && IR_GAP_MERGE_US == 1000000 && IR_COOLDOWN_US == 2000000,
              "Settings 里红外参数默认值须与 board_common.h 的 IR_MIN_BLOCK_US / IR_GAP_MERGE_US / IR_COOLDOWN_US 一致");
// 窗口（near/threshold）直接引用 board_common.h 的宏（字段表同一来源），成员初值走 Settings::kDefaultTof* 常量；
// 其余非窗口参数的初值是字面量，靠这条断言与宏锁死。
static_assert(Settings::kDefaultTofNearMm == TOF_NEAR_MM &&
                  Settings::kDefaultTofThresholdMm == TOF_THRESHOLD_MM,
              "Settings 的 TOF 窗口默认值须与 board_common.h 的 TOF_NEAR_MM / TOF_THRESHOLD_MM 一致");
static_assert(TOF_CONFIRM_FRAMES == 2 && TOF_COOLDOWN_MS == 2000 && TOF_TRIGGER_DEFAULT == 0 &&
                  TOF_GAP_MERGE_MS == 1000 && TOF_MIN_SIG_X100 == 100,
              "Settings 里 TOF 非窗口参数默认值须与 board_common.h 的 TOF_* 宏一致");

Settings& Settings::GetInstance() {
    static Settings instance;
    return instance;
}

// ============================================================================
// 字段描述表（设计 D22）——Load()/SaveAll() 的唯一数据源。
// ⚠️ 新增字段三步：① settings.h 加成员+getter/setter ② 下表加一行 ③ 完成。
//    不进这张表的字段【不会】被 Load/Save 覆盖——这正是 page-player 踩过的坑。
// ============================================================================

namespace {

struct IntField {
    const char* key;
    int Settings::*storage;
    int defval;
};

struct I64Field {
    const char* key;
    int64_t Settings::*storage;
    int64_t defval;
};

struct StrField {
    const char* key;
    std::string Settings::*storage;
    const char* defval;
};

}  // namespace（表访问器需要全局作用域以匹配 settings.h 的 friend 声明）

struct SettingsFieldAccess {
static const std::vector<IntField>& IntFields() {
    static const std::vector<IntField> kFields = {
        {"cur_page",         &Settings::current_page_,        0},
        {"total_pages",      &Settings::total_pages_,         30},
        {"step_speed",       &Settings::step_speed_,          60},
        {"paging_ch_cnt",    &Settings::paging_channel_count_, 7},
        {"dmx_start_addr",   &Settings::dmx_start_addr_,      1},
        {"stroke_min_dmx",   &Settings::stroke_min_dmx_,      0},
        {"stroke_max_dmx",   &Settings::stroke_max_dmx_,      255},
        {"min_page_gap",    &Settings::min_page_gap_dmx_,    8},   // ≤15（NVS 限制）
        {"depletion_pol",   &Settings::depletion_policy_,    0},   // ≤15（NVS 限制）
        {"tmpl_mode",        &Settings::active_tmpl_mode_, 0},   // 当前生效模式
        {"pagemode",         &Settings::printer_pagemode_,     0},   // 键 <=14 字符
        {"total_draws",      &Settings::total_draws_,        0},    // 累计开奖（持久化）
        {"printer_baud",     &Settings::printer_baud_,        115200},
        // 打印机引脚可在串口 pswap 后持久化；默认值取**本板**板级宏（曾写死 9/10/11 = lucky 板，
        // 在 S3-ETH 板上那是 W5500 的 RST/INT/MOSI —— 真机踩到）
        {"printer_tx_pin",   &Settings::printer_tx_pin_,      (int)PRINTER_TX_PIN},   // ESP32 TX
        {"printer_rx_pin",   &Settings::printer_rx_pin_,      (int)PRINTER_RX_PIN},   // ESP32 RX
        {"printer_flpin",    &Settings::printer_flow_pin_,    (int)PRINTER_FLOW_PIN}, // 打印机 CTS
        {"printer_flmod",    &Settings::printer_flow_mode_,   0},    // 0关/1CTS/2RTS/3双向
        {"paper_cols",       &Settings::paper_cols_,          32},
        {"qr_enabled",       &Settings::qr_enabled_,          1},
        {"logo_enabled",     &Settings::logo_enabled_,        0},
        {"auto_return_ms",   &Settings::auto_return_ms_,      1500},
        {"serial_daily",     &Settings::serial_daily_,        0},
        {"validity_days",    &Settings::validity_days_,       7},
        {"ip_mode",          &Settings::ip_mode_,          0},   // 0=DHCP / 1=静态 IP（学习 artnet）
        {"net_rst_cnt",    &Settings::net_reset_count_,  0},
        {"eth_dhcp",         &Settings::eth_dhcp_,          1},   // 以太网 1=DHCP / 0=静态（S3-ETH 板型）
        {"ir_min_blk_us",    &Settings::ir_min_block_us_,   1000},      // 红外最短有效遮挡（µs）
        {"ir_gap_mrg_us",    &Settings::ir_gap_merge_us_,   1000000},   // 红外空隙合并窗口（µs）
        {"ir_clr_cfm_us",    &Settings::ir_clear_confirm_us_, 3000},    // 红外轮询畅通确认（µs）
        {"ir_quiet_us",      &Settings::ir_quiet_exit_us_,  20000},     // 红外轮询退出安静时间（µs）
        {"ir_chtr_edges",    &Settings::ir_chatter_edges_,  150},       // 红外抖动判定：10 ms 窗口内边沿数
        {"ir_noisy_us",      &Settings::ir_noisy_poll_us_,  5000000},   // 红外输入异常判定时长（µs）
        {"ir_cool_us",       &Settings::ir_cooldown_us_,    2000000},   // 红外计数冷却（µs，2026-12-04）：冷却内的新经过不计数
        {"tof_thr_mm",      &Settings::tof_thr_mm_,         TOF_THRESHOLD_MM},  // TOF 窗口外边界（远）mm
        {"tof_near_mm",     &Settings::tof_near_mm_,        TOF_NEAR_MM},       // TOF 窗口内边界（近）mm
        {"tof_confirm",     &Settings::tof_confirm_,        2},        // TOF 连续确认帧数
        {"tof_cool_ms",     &Settings::tof_cool_ms_,        2000},     // TOF 冷却 ms
        {"tof_gap_ms",      &Settings::tof_gap_ms_,         1000},     // TOF 空隙合并窗口 ms（1 s 内再看到 = 同一物体）
        {"tof_sig_x100",    &Settings::tof_sig_x100_,       100},      // TOF 回波门限 ×0.01 Mcps（低于 = 没看到）
        {"tof_trig",        &Settings::tof_trigger_,        0},        // TOF 触发抽奖 0关/1开（出厂关）
        {"printer_pforce",  &Settings::printer_pres_force_, 0},        // 打印机在位强制 0自动/1强制开/2强制关
    };
    return kFields;
}

static const std::vector<I64Field>& I64Fields() {
    static const std::vector<I64Field> kFields = {
        {"last_known_ep", &Settings::last_known_epoch_, 0},   // ≤15 字符（NVS_KEY_LEN_MAX，真机踩坑）
        {"net_rst_epoch",  &Settings::net_reset_epoch_,  0},
    };
    return kFields;
}

static const std::vector<StrField>& StrFields() {
    static const std::vector<StrField> kFields = {
        {"prize_pool",        &Settings::prize_pool_,        ""},
        {"prize_pool_bak",  &Settings::prize_pool_backup_, ""},    // ≤15（NVS 限制）
        {"wifi_list",        &Settings::wifi_list_,          ""},
        {"wifi_ssid",        &Settings::wifi_ssid_,          ""},
        {"wifi_pass",        &Settings::wifi_pass_,          ""},
        {"ap_ssid",          &Settings::ap_ssid_,          ""},   // 自定义热点名
        {"ap_pass",          &Settings::ap_pass_,          ""},   // 自定义热点密码（键 ≤15）
        {"st_ip",            &Settings::static_ip_,        ""},   // 静态 IP（键 ≤15）
        {"st_mask",          &Settings::static_mask_,      ""},
        {"st_gw",            &Settings::static_gw_,        ""},
        {"eth_ip",           &Settings::eth_ip_,          ""},   // 以太网静态 IP（S3-ETH 板型）
        {"eth_mask",         &Settings::eth_mask_,        "255.255.255.0"},
        {"eth_gw",           &Settings::eth_gw_,          ""},   // 空 = 自动算
        {"ticket_prefix",     &Settings::ticket_prefix_,     ""},
        {"serial_date",       &Settings::serial_date_,       ""},
        {"shop_name",         &Settings::shop_name_,         "幸运翻页机"},
        {"win_title",         &Settings::win_title_,         "恭喜中奖"},
        {"lose_title",        &Settings::lose_title_,        "感谢参与"},
        {"receipt_tmpl",      &Settings::receipt_tmpl_,      ""},   // flow 模板（沿用旧键）
        {"tmpl_canvas",       &Settings::tmpl_canvas_,       ""},   // canvas 模板
        {"tmpl_banner",       &Settings::tmpl_banner_,       ""},   // banner 模板
        {"page_content",      &Settings::page_content_,      ""},   // 每页文字/图片（JSON）
        {"receipt_header",    &Settings::receipt_header_,
         "{shop}{nl}=================={nl}"},   // ⚠️ 勿用 ═（GBK 无此码位）
        {"receipt_footer",    &Settings::receipt_footer_,
         "------------------------{nl}请凭此票到服务台领奖{nl}有效期至：{validity}{nl}"},
        {"timezone",          &Settings::timezone_str_,      "CST-8"},
    };
    return kFields;
}

};  // struct SettingsFieldAccess

// ----------------------------------------------------------------------------
// 通用 key-value（低频路径）
// ----------------------------------------------------------------------------

bool Settings::GetString(const std::string& key, std::string& value,
                         const std::string& default_value) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open("settings", NVS_READONLY, &handle);
    if (err != ESP_OK) {
        value = default_value;
        return false;
    }
    size_t required_size = 0;
    err = nvs_get_str(handle, key.c_str(), nullptr, &required_size);
    if (err == ESP_OK) {
        char* buffer = new (std::nothrow) char[required_size];
        if (buffer) {
            err = nvs_get_str(handle, key.c_str(), buffer, &required_size);
            if (err == ESP_OK) value.assign(buffer);
            delete[] buffer;
        } else {
            err = ESP_ERR_NO_MEM;
        }
    }
    nvs_close(handle);
    if (err != ESP_OK) {
        value = default_value;
        return false;
    }
    return true;
}

int Settings::GetInt(const std::string& key, int default_value) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open("settings", NVS_READONLY, &handle);
    if (err != ESP_OK) return default_value;
    int32_t value = 0;
    err = nvs_get_i32(handle, key.c_str(), &value);
    nvs_close(handle);
    return (err == ESP_OK) ? static_cast<int>(value) : default_value;
}

bool Settings::SetInt(const std::string& key, int value) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open("settings", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS 打开失败: %s", esp_err_to_name(err));
        return false;
    }
    err = nvs_set_i32(handle, key.c_str(), static_cast<int32_t>(value));
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_set_i32(%s) 失败: %s", key.c_str(), esp_err_to_name(err));
        return false;
    }
    return true;
}

bool Settings::SetString(const std::string& key, const std::string& value) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open("settings", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS 打开失败: %s", esp_err_to_name(err));
        return false;
    }
    err = nvs_set_str(handle, key.c_str(), value.c_str());
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_set_str(%s) 失败: %s", key.c_str(), esp_err_to_name(err));
        return false;
    }
    return true;
}

// ----------------------------------------------------------------------------
// Load / SaveAll（字段表驱动）
// ----------------------------------------------------------------------------

bool Settings::Load() {
    for (const auto& f : SettingsFieldAccess::IntFields())
        this->*f.storage = GetInt(f.key, f.defval);
    for (const auto& f : SettingsFieldAccess::I64Fields()) {
        nvs_handle_t handle;
        if (nvs_open("settings", NVS_READONLY, &handle) == ESP_OK) {
            int64_t v = f.defval;
            if (nvs_get_i64(handle, f.key, &v) == ESP_OK) this->*f.storage = v;
            nvs_close(handle);
        } else {
            this->*f.storage = f.defval;
        }
    }
    for (const auto& f : SettingsFieldAccess::StrFields()) {
        std::string v;
        GetString(f.key, v, f.defval);
        this->*f.storage = std::move(v);
    }

    // R2.1（Task 0.3 Step 2c）：cell_count 恒为 1，提前到加载期强制。
    // lucky-page 无 direct_rows/cols（单机），无需检查。

    ESP_LOGI(TAG, "配置加载: pages=%d speed=%d paging_ch=%d dmx_addr=%d "
                  "stroke=[%d,%d] gap=%d printer=%d(baud)%d/%d flow=%d paper=%d "
                  "qr=%d logo=%d depletion=%d",
             total_pages_, step_speed_, paging_channel_count_, dmx_start_addr_,
             stroke_min_dmx_, stroke_max_dmx_, min_page_gap_dmx_,
             printer_baud_, printer_tx_pin_, printer_rx_pin_, printer_flow_mode_, paper_cols_,
             qr_enabled_, logo_enabled_, depletion_policy_);
    return true;
}

bool Settings::SaveAll() {
    // 陷阱日志：已存网络"凭空消失"过（真机事故）。若内存为空而 NVS 里有，
    // 说明是某处把 RAM 里的值清了再落盘 —— 这里喊一声，避免再查半天。
    {
        std::string on_disk;
        if (wifi_list_.empty() && GetString("wifi_list", on_disk, "") && !on_disk.empty()) {
            ESP_LOGW(TAG, "⚠ wifi_list 将被清空（NVS 中原本有 %zu 字节）—— 谁改的请看此处调用栈",
                     on_disk.size());
        }
    }
    nvs_handle_t handle;
    esp_err_t err = nvs_open("settings", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS 打开失败: %s", esp_err_to_name(err));
        return false;
    }
    bool ok = true;
    for (const auto& f : SettingsFieldAccess::IntFields())
        if (nvs_set_i32(handle, f.key, static_cast<int32_t>(this->*f.storage)) != ESP_OK) ok = false;
    for (const auto& f : SettingsFieldAccess::I64Fields())
        if (nvs_set_i64(handle, f.key, this->*f.storage) != ESP_OK) ok = false;
    for (const auto& f : SettingsFieldAccess::StrFields())
        if (nvs_set_str(handle, f.key, (this->*f.storage).c_str()) != ESP_OK) ok = false;
    if (nvs_commit(handle) != ESP_OK) ok = false;
    nvs_close(handle);
    if (!ok) ESP_LOGE(TAG, "SaveAll: 部分字段写入失败");
    return ok;
}

std::vector<std::string> Settings::DebugAllKeys() {
    std::vector<std::string> keys;
    for (const auto& f : SettingsFieldAccess::IntFields()) keys.push_back(f.key);
    for (const auto& f : SettingsFieldAccess::I64Fields()) keys.push_back(f.key);
    for (const auto& f : SettingsFieldAccess::StrFields()) keys.push_back(f.key);
    return keys;
}

void Settings::ResetNetworkConfig() {
    // 只回"网络"这一组：热点名/密码 + 已保存的 STA 网络与凭据 + IP 模式 + 以太网 IP 模式。
    // 字段清单在 ResetNetworkFields()（头文件内联，单测宿主无 NVS 也能测）。
    // 用户在页面上做过的任何内容（奖池/模板/标定/计数）都必须原封不动。
    ResetNetworkFields();
    SaveSync();
    ESP_LOGW("Settings", "网络配置已恢复默认（热点名/密码 + 已保存网络 + WiFi/以太网 DHCP）；用户数据未改动");
}

void Settings::RequestSave() {
    NvsSaver::GetInstance().RequestSave();
}

bool Settings::SaveSync() {
    return SaveAll();   // D22：同步路径直接全量写（单次 open/commit）
}

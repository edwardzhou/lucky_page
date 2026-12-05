#ifndef _SETTINGS_H_
#define _SETTINGS_H_

#include <string>
#include <vector>

struct SettingsFieldAccess;  // 字段描述表访问器（settings.cc 内部用）

/// lucky-page 配置管理（数据驱动字段表，设计 D22）。
///
/// ⚠️ 本文件与 page-player 的 Settings 有本质区别（评审 BLOCKER B3 的修复）：
/// page-player 的 NvsSaver::DoSave() 是硬编码字段清单，新增字段不会落盘；
/// lucky-page 用【字段描述表】统一驱动 Load()/SaveAll()——
/// 新增字段只需：①加成员 ②在 .cc 的字段表里加一行，Load/Save 自动覆盖。
///
/// 同步/异步划分（D22）：
/// - 库存、票号流水 → SaveSync()（低频、要求强持久化）
/// - current_page 等高频状态 → RequestSave()（可容忍丢失）
class Settings {
public:
    static Settings& GetInstance();

    bool Load();
    /// 全字段写 NVS（单次 open/commit 批量写）
    bool SaveAll();

    void RequestSave();   // 异步（队列满静默丢弃——仅用于可容忍丢失的字段）
    bool SaveSync();      // 同步阻塞写盘（库存/票号必须走这条）

    // ---- 通用 key-value（Web/RDM 等低频路径用；不走字段表） ----
    bool GetString(const std::string& key, std::string& value, const std::string& default_value = "");
    bool SetString(const std::string& key, const std::string& value);
    int GetInt(const std::string& key, int default_value = 0);
    bool SetInt(const std::string& key, int value);

    // ---- 翻页 ----
    int current_page() const { return current_page_; }
    void set_current_page(int v) { current_page_ = v; }
    int total_pages() const { return total_pages_; }
    void set_total_pages(int v) { total_pages_ = v; }
    int step_speed() const { return step_speed_; }
    void set_step_speed(int v) { step_speed_ = v; }
    int paging_channel_count() const { return paging_channel_count_; }
    void set_paging_channel_count(int v) { paging_channel_count_ = v; }
    int dmx_start_addr() const { return dmx_start_addr_; }
    void set_dmx_start_addr(int v) { dmx_start_addr_ = v; }

    /// lucky-page 恒为单机（R2.1）。设置其他值会被强制纠正并记日志。
    int cell_count() const { return 1; }

    // ---- 行程跨度（设计 §4.2b / D21） ----
    int stroke_min_dmx() const { return stroke_min_dmx_; }
    void set_stroke_min_dmx(int v) { stroke_min_dmx_ = v; }
    int stroke_max_dmx() const { return stroke_max_dmx_; }
    void set_stroke_max_dmx(int v) { stroke_max_dmx_ = v; }
    int min_page_gap_dmx() const { return min_page_gap_dmx_; }
    void set_min_page_gap_dmx(int v) { min_page_gap_dmx_ = v; }

    // ---- 奖池（JSON，见设计 §7.2） ----
    const std::string& prize_pool() const { return prize_pool_; }
    void set_prize_pool(const std::string& v) { prize_pool_ = v; }
    const std::string& prize_pool_backup() const { return prize_pool_backup_; }
    void set_prize_pool_backup(const std::string& v) { prize_pool_backup_ = v; }
    int depletion_policy() const { return depletion_policy_; }
    void set_depletion_policy(int v) { depletion_policy_ = v; }

    // ---- 打印机 ----
    bool printer_pagemode() const { return printer_pagemode_ != 0; }
    void set_printer_pagemode(bool v) { printer_pagemode_ = v ? 1 : 0; }
    int total_draws() const { return total_draws_; }
    void set_total_draws(int v) { total_draws_ = v; }
    int printer_baud() const { return printer_baud_; }
    void set_printer_baud(int v) { printer_baud_ = v; }
    /// ⚠️ D18：默认 G9=TX / G10=RX / G11=CTS（设计 §4.3 实物标定值）。
    /// G43/G44 是板上 TX0/RX0（接 USB-UART 桥），禁止占用。
    int printer_tx_pin() const { return printer_tx_pin_; }
    void set_printer_tx_pin(int v) { printer_tx_pin_ = v; }
    int printer_rx_pin() const { return printer_rx_pin_; }
    int printer_flow_pin() const { return printer_flow_pin_; }
    int printer_flow_mode() const { return printer_flow_mode_; }
    void set_printer_flow_pin(int v) { printer_flow_pin_ = v; }
    void set_printer_flow_mode(int v) { printer_flow_mode_ = v; }
    void set_printer_rx_pin(int v) { printer_rx_pin_ = v; }
    int paper_cols() const { return paper_cols_; }
    void set_paper_cols(int v) { paper_cols_ = v; }
    bool qr_enabled() const { return qr_enabled_ != 0; }
    void set_qr_enabled(bool v) { qr_enabled_ = v ? 1 : 0; }
    bool logo_enabled() const { return logo_enabled_ != 0; }
    void set_logo_enabled(bool v) { logo_enabled_ = v ? 1 : 0; }

    // ---- 小票文案（设计 §7.3 占位符模板） ----
    const std::string& shop_name() const { return shop_name_; }
    void set_shop_name(const std::string& v) { shop_name_ = v; }
    const std::string& win_title() const { return win_title_; }
    void set_win_title(const std::string& v) { win_title_ = v; }
    const std::string& lose_title() const { return lose_title_; }
    void set_lose_title(const std::string& v) { lose_title_ = v; }
    const std::string& wifi_list() const { return wifi_list_; }
    void set_wifi_list(const std::string& v) { wifi_list_ = v; }
    const std::string& wifi_ssid() const { return wifi_ssid_; }
    void set_wifi_ssid(const std::string& v) { wifi_ssid_ = v; }
    const std::string& wifi_pass() const { return wifi_pass_; }
    void set_wifi_pass(const std::string& v) { wifi_pass_ = v; }
    // 联网进阶（学习 artnet）
    const std::string& ap_ssid() const { return ap_ssid_; }
    void set_ap_ssid(const std::string& v) { ap_ssid_ = v; }
    const std::string& ap_pass() const { return ap_pass_; }
    void set_ap_pass(const std::string& v) { ap_pass_ = v; }
    int ip_mode() const { return ip_mode_; }                 // 0=DHCP / 1=静态
    void set_ip_mode(int v) { ip_mode_ = v; }
    int net_reset_count() const { return net_reset_count_; }
    void set_net_reset_count(int v) { net_reset_count_ = v; }
    int64_t net_reset_epoch() const { return net_reset_epoch_; }
    void set_net_reset_epoch(int64_t v) { net_reset_epoch_ = v; }
    const std::string& static_ip() const { return static_ip_; }
    void set_static_ip(const std::string& v) { static_ip_ = v; }
    const std::string& static_mask() const { return static_mask_; }
    void set_static_mask(const std::string& v) { static_mask_ = v; }
    const std::string& static_gw() const { return static_gw_; }
    void set_static_gw(const std::string& v) { static_gw_ = v; }
    // 以太网（S3-ETH 板型，W5500）：1=DHCP / 0=静态；静态三项在 eth_dhcp_==0 时生效
    int eth_dhcp() const { return eth_dhcp_; }
    void set_eth_dhcp(int v) { eth_dhcp_ = v ? 1 : 0; }
    const std::string& eth_ip() const { return eth_ip_; }
    void set_eth_ip(const std::string& v) { eth_ip_ = v; }
    const std::string& eth_mask() const { return eth_mask_; }
    void set_eth_mask(const std::string& v) { eth_mask_ = v; }
    const std::string& eth_gw() const { return eth_gw_; }
    void set_eth_gw(const std::string& v) { eth_gw_ = v; }
    // 红外计数时间参数（µs；设计 specs/2026-11-28-ir-params-ui.md §2）。运行期由 IrSensor 读取并过
    // IrParamsCheck；范围/关系校验在写入侧（HTTP/串口），Settings 只存。不属于网络配置：恢复默认不碰。
    int ir_min_block_us() const { return ir_min_block_us_; }
    void set_ir_min_block_us(int v) { ir_min_block_us_ = v; }
    int ir_gap_merge_us() const { return ir_gap_merge_us_; }
    void set_ir_gap_merge_us(int v) { ir_gap_merge_us_ = v; }
    // 2026-12-03 新增 4 项（抖动轮询跟踪 / 抖动判定 / 输入异常判定），默认值 = IrDetectParams 出厂值
    int ir_clear_confirm_us() const { return ir_clear_confirm_us_; }
    void set_ir_clear_confirm_us(int v) { ir_clear_confirm_us_ = v; }
    int ir_quiet_exit_us() const { return ir_quiet_exit_us_; }
    void set_ir_quiet_exit_us(int v) { ir_quiet_exit_us_ = v; }
    int ir_chatter_edges() const { return ir_chatter_edges_; }
    void set_ir_chatter_edges(int v) { ir_chatter_edges_ = v; }
    int ir_noisy_poll_us() const { return ir_noisy_poll_us_; }
    void set_ir_noisy_poll_us(int v) { ir_noisy_poll_us_ = v; }
    // 2026-12-04 第 7 项：计数冷却（specs/2026-12-04-ir-cooldown.md），0 = 关闭
    int ir_cooldown_us() const { return ir_cooldown_us_; }
    void set_ir_cooldown_us(int v) { ir_cooldown_us_ = v; }
    // TOF 落体检测参数（2026-12-02，设计 specs/2026-12-02-vl53l0x-tof.md §11）。运行期由 TofSensor 读取并过
    // TofParamsCheck；范围校验在写入侧（HTTP/串口）。不属于网络配置：恢复默认不碰。tof_trigger 出厂 0（安全）。
    // 出厂窗口：与 board_common.h 的 TOF_NEAR_MM / TOF_THRESHOLD_MM 同值（settings.cc 的 static_assert 锁死）
    static constexpr int kDefaultTofNearMm = 100;       ///< 窗口内边界（近）出厂值 mm（= 10 cm）
    static constexpr int kDefaultTofThresholdMm = 200;  ///< 窗口外边界（远）出厂值 mm（= 20 cm）
    int tof_thr_mm() const { return tof_thr_mm_; }
    void set_tof_thr_mm(int v) { tof_thr_mm_ = v; }
    int tof_near_mm() const { return tof_near_mm_; }   ///< 窗口内边界（近，mm）；0 = 不设下限
    void set_tof_near_mm(int v) { tof_near_mm_ = v; }
    int tof_confirm() const { return tof_confirm_; }
    void set_tof_confirm(int v) { tof_confirm_ = v; }
    int tof_cool_ms() const { return tof_cool_ms_; }
    void set_tof_cool_ms(int v) { tof_cool_ms_ = v; }
    int tof_gap_ms() const { return tof_gap_ms_; }
    void set_tof_gap_ms(int v) { tof_gap_ms_ = v; }
    int tof_sig_x100() const { return tof_sig_x100_; }
    void set_tof_sig_x100(int v) { tof_sig_x100_ = v; }
    int tof_trigger() const { return tof_trigger_; }
    void set_tof_trigger(int v) { tof_trigger_ = v; }
    // 打印机在位强制态（2026-12-02）：0=自动探测 / 1=强制在线（不支持状态查询的机型）/ 2=强制禁用。
    // 由串口 penable 持久化；不属于网络配置（恢复默认不碰）
    int printer_pres_force() const { return printer_pres_force_; }
    void set_printer_pres_force(int v) { printer_pres_force_ = v; }
    const std::string& receipt_tmpl() const { return receipt_tmpl_; }
    void set_receipt_tmpl(const std::string& v) { receipt_tmpl_ = v; }
    const std::string& tmpl_canvas() const { return tmpl_canvas_; }
    void set_tmpl_canvas(const std::string& v) { tmpl_canvas_ = v; }
    const std::string& tmpl_banner() const { return tmpl_banner_; }
    void set_tmpl_banner(const std::string& v) { tmpl_banner_ = v; }
    const std::string& page_content() const { return page_content_; }
    void set_page_content(const std::string& v) { page_content_ = v; }
    int active_tmpl_mode() const { return active_tmpl_mode_; }
    void set_active_tmpl_mode(int v) { active_tmpl_mode_ = v; }
    /// 按模式取模板槽（0=flow 1=canvas 2=banner）——设计 §7.3d
    const std::string& tmpl_slot(int mode) const {
        if (mode == 1) return tmpl_canvas_;
        if (mode == 2) return tmpl_banner_;
        return receipt_tmpl_;
    }
    void set_tmpl_slot(int mode, const std::string& v) {
        if (mode == 1) tmpl_canvas_ = v;
        else if (mode == 2) tmpl_banner_ = v;
        else receipt_tmpl_ = v;
    }
    const std::string& receipt_header() const { return receipt_header_; }
    void set_receipt_header(const std::string& v) { receipt_header_ = v; }
    const std::string& receipt_footer() const { return receipt_footer_; }
    void set_receipt_footer(const std::string& v) { receipt_footer_ = v; }
    int validity_days() const { return validity_days_; }
    void set_validity_days(int v) { validity_days_ = v; }
    const std::string& ticket_prefix() const { return ticket_prefix_; }
    void set_ticket_prefix(const std::string& v) { ticket_prefix_ = v; }

    // ---- 抽奖运行时 ----
    int auto_return_ms() const { return auto_return_ms_; }
    void set_auto_return_ms(int v) { auto_return_ms_ = v; }
    int serial_daily() const { return serial_daily_; }
    void set_serial_daily(int v) { serial_daily_ = v; }
    const std::string& serial_date() const { return serial_date_; }
    void set_serial_date(const std::string& v) { serial_date_ = v; }
    int64_t last_known_epoch() const { return last_known_epoch_; }
    void set_last_known_epoch(int64_t v) { last_known_epoch_ = v; }
    const std::string& timezone() const { return timezone_str_; }
    void set_timezone(const std::string& v) { timezone_str_ = v; }

    Settings(const Settings&) = delete;
    Settings& operator=(const Settings&) = delete;

    /// 恢复**网络相关**默认配置（硬件恢复按钮 / 串口 wifi resetnet 用）= 复位内存字段 + 立即落盘。
    ///
    /// ⚠ 只允许动这几项：ap_ssid / ap_pass / ip_mode / st_ip / st_mask / st_gw /
    ///   wifi_ssid / wifi_pass / wifi_list / eth_dhcp / eth_ip / eth_mask / eth_gw。
    ///   **绝不许碰用户数据**（奖池、三种小票模板、标定偏移、累计开奖数、票号、店铺名…）
    ///   —— 有单测用哨兵值锁死这条不变量。
    void ResetNetworkConfig();

    /// 只复位网络字段的内存值（不落盘）。单测宿主无 NVS 时只测这一半；
    /// `ResetNetworkConfig()` = 本函数 + `SaveSync()`。
    void ResetNetworkFields() {
        ap_ssid_.clear();        // → 默认 lucky-page-XXXX
        ap_pass_.clear();        // → 默认 12345678
        ip_mode_ = 0;            // → DHCP
        static_ip_.clear();
        static_mask_.clear();
        static_gw_.clear();
        wifi_ssid_.clear();      // 忘记当前网络
        wifi_pass_.clear();
        wifi_list_.clear();      // 忘记全部已保存网络
        eth_dhcp_ = 1;           // 以太网也回 DHCP（"网络配置全部回默认"）
        eth_ip_.clear();
        eth_mask_ = "255.255.255.0";
        eth_gw_.clear();
    }

    /// 字段表全部 key（防复发单测用：断言每个 ≤ NVS_KEY_LEN_MAX-1）
    static std::vector<std::string> DebugAllKeys();

private:
    Settings() = default;
    friend struct SettingsFieldAccess;  // 允许字段表通过成员指针读写

    // ---- 整型字段 ----
    int current_page_ = 0;
    int total_pages_ = 30;        // R6.1 默认 30 页
    int step_speed_ = 60;
    int paging_channel_count_ = 7;
    int dmx_start_addr_ = 1;
    int stroke_min_dmx_ = 0;      // D21 行程跨度
    int stroke_max_dmx_ = 255;
    int min_page_gap_dmx_ = 8;
    int depletion_policy_ = 0;    // 0=kFallbackToLose, 1=kRefuse
    int printer_pagemode_ = 0;        // 页面模式（背景叠加）开关 0/1（NVS 整数表统一用 int）
    int total_draws_ = 0;         // 累计开奖次数（持久化；界面"累计"用它）
    int printer_baud_ = 115200;
    int printer_tx_pin_ = 9;    // ESP32 TX（接打印机 RX）；禁止 43/44
    int printer_rx_pin_ = 10;   // ESP32 RX（接打印机 TX）
    int printer_flow_pin_ = 11;  // 打印机 CTS→G11
    int printer_flow_mode_ = 0;  // 0关/1CTS/2RTS(打印方向)/3双向
    int paper_cols_ = 32;         // 58mm=32, 80mm=48
    int qr_enabled_ = 1;
    int logo_enabled_ = 0;        // 默认关（未上传时不出票头）
    int auto_return_ms_ = 1500;
    int serial_daily_ = 0;
    int validity_days_ = 7;
    int64_t last_known_epoch_ = 0;  // 时间基准回退（Task 2.4）
    // ---- 联网进阶（学习 artnet：AP 名可改 / 静态 IP 可配）----
    int ip_mode_ = 0;             // 0=DHCP / 1=静态 IP
    // 网络恢复默认的持久化证据（排查"没人按却被清"这类事故：看次数与时间）
    int net_reset_count_ = 0;     // 复位次数
    int64_t net_reset_epoch_ = 0; // 上次复位时间（epoch 秒）
    // ---- 以太网（S3-ETH 板型，W5500；WiFi 板型保留字段但不生效）----
    int eth_dhcp_ = 1;            // 1=DHCP / 0=静态 IP
    // ---- 红外计数时间参数（µs）；默认值须与 board_common.h 的 IR_MIN_BLOCK_US / IR_GAP_MERGE_US 一致
    //      （settings.cc 有 static_assert 锁死；这里不 include 板级头，保持 Settings 与硬件无关）----
    int ir_min_block_us_ = 1000;
    int ir_gap_merge_us_ = 1000000;
    int ir_clear_confirm_us_ = 3000;     // 轮询畅通确认（µs）
    int ir_quiet_exit_us_ = 20000;       // 轮询退出安静时间（µs）
    int ir_chatter_edges_ = 150;         // 10 ms 窗口内边沿 ≥ 此值 → 切轮询
    int ir_noisy_poll_us_ = 5000000;     // 轮询中无一次确认畅通 ≥ 此值 → 输入异常
    int ir_cooldown_us_ = 2000000;       // 计数冷却（µs）：上一次经过开始后此时长内的新经过不计数
    // ---- TOF 落体检测参数；默认值须与 board_common.h 的 TOF_THRESHOLD_MM / TOF_CONFIRM_FRAMES / TOF_COOLDOWN_MS /
    //      TOF_TRIGGER_DEFAULT 一致（settings.cc 有 static_assert 锁死；窗口两个值走下面的 kDefaultTof* 常量）----
    int tof_thr_mm_ = kDefaultTofThresholdMm;   // 窗口外边界（远）
    int tof_near_mm_ = kDefaultTofNearMm;       // 窗口内边界（近）
    int tof_confirm_ = 2;
    int tof_cool_ms_ = 2000;
    int tof_gap_ms_ = 1000;       // 空隙合并窗口（ms）
    int tof_sig_x100_ = 100;      // 回波门限（×0.01 Mcps）
    int tof_trigger_ = 0;
    int printer_pres_force_ = 0;   // 打印机在位强制态 0/1/2（penable 持久化）

    // ---- 字符串字段 ----
    std::string prize_pool_;            // JSON（设计 §7.2）
    std::string prize_pool_backup_;     // 三级兜底第二级（Task 2.1c）
    std::string wifi_list_;   // 多网络 JSON（含密码；借鉴 page-player SsidManager）
    std::string wifi_ssid_;   // 当前/最近使用的 SSID（空 = 仅 AP）
    std::string wifi_pass_;   // 明文存 NVS；接口/日志绝不回显
    std::string ap_ssid_;     // 自定义热点名（空 = 用默认 lucky-page-XXXX）
    std::string ap_pass_;     // 自定义热点密码（空 = 用默认 12345678；接口绝不回显）
    std::string static_ip_;   // 静态 IP（ip_mode_==1 时生效）
    std::string static_mask_; // 子网掩码
    std::string static_gw_;   // 网关
    std::string eth_ip_;      // 以太网静态 IP（eth_dhcp_==0 时生效）
    std::string eth_mask_ = "255.255.255.0";
    std::string eth_gw_;      // 空 = 自动算 (ip & mask) | 1
    std::string ticket_prefix_;
    std::string serial_date_;
    std::string shop_name_ = "幸运翻页机";
    std::string win_title_ = "恭喜中奖";
    std::string lose_title_ = "感谢参与";
    std::string receipt_header_ = "{shop}{nl}=================={nl}";   // ⚠️ 勿用 ═/─（GBK 无此码位，会打成 ?）
    std::string receipt_tmpl_;        // flow（纯文字）模板 JSON（沿用旧键 receipt_tmpl）
    std::string tmpl_canvas_;         // canvas（画布）模板 JSON —— 设计 §7.3d 按模式分槽
    std::string tmpl_banner_;
    std::string page_content_;   // 每页打印内容 JSON（page_content.cc 编解码）         // banner（花边）模板 JSON
    int active_tmpl_mode_ = 0;        // 当前生效模式 0=flow 1=canvas 2=banner
    std::string receipt_footer_ =
        "------------------------{nl}请凭此票到服务台领奖{nl}有效期至：{validity}{nl}";
    std::string timezone_str_ = "CST-8";
};

#endif  // _SETTINGS_H_

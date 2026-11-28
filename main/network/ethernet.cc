// ethernet.cc — 以太网服务：S3-ETH 板型（板载 W5500）实现 + 其它板型的桩
//（设计 specs/2026-11-28-s3-eth.md；驱动与默认路由策略移植自 esp32-dmx-relay boards/esp32s3_eth）
#include "network/ethernet.h"

#include "settings.h"
#include "sdkconfig.h"
#include "wifi/wifi_config.h"

#if !defined(CONFIG_BOARD_TYPE_ETH)

// ============================================================================
// 桩：本板没有以太网。不引用任何 ESP 头文件 —— 单测宿主（g++）也能编译。
// ============================================================================
namespace ethernet {

bool Supported() { return false; }
bool Start() { return false; }
bool LinkUp() { return false; }
EthStatus Status() { return EthStatus{}; }

bool UseDhcp(std::string* error) {
    if (error) *error = "本板没有以太网";
    return false;
}

bool SetStaticIp(const std::string& ip, const std::string& mask, const std::string& gw,
                 std::string* error) {
    (void)ip;
    (void)mask;
    (void)gw;
    if (error) *error = "本板没有以太网";
    return false;
}

bool ApplyIpSettings() { return false; }

std::string DebugInfo() { return "本板没有以太网"; }

}  // namespace ethernet

#else  // CONFIG_BOARD_TYPE_ETH

#include <atomic>
#include <cstring>

#include "esp_event.h"
#include "esp_eth.h"
#include "esp_eth_mac_w5500.h"
#include "esp_eth_netif_glue.h"
#include "esp_eth_phy_w5500.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lwip/ip_addr.h"

#include "boards/board_config.h"
#include "lottery/time_source.h"

#define TAG "Eth"

namespace {

SemaphoreHandle_t s_lock = nullptr;
esp_eth_handle_t s_eth = nullptr;
esp_eth_mac_t* s_mac = nullptr;   // 仅供 ethdbg 读寄存器（生命周期随 s_eth）
esp_netif_t* s_netif = nullptr;
esp_eth_netif_glue_handle_t s_glue = nullptr;
esp_event_handler_instance_t s_ev = nullptr;
esp_event_handler_instance_t s_ev_ip = nullptr;
bool s_spi_inited = false;
std::atomic<bool> s_link_up{false};

void Lock() {
    if (s_lock != nullptr) xSemaphoreTake(s_lock, portMAX_DELAY);
}
void Unlock() {
    if (s_lock != nullptr) xSemaphoreGive(s_lock);
}

bool EthHasIp() {
    if (s_netif == nullptr) return false;
    esp_netif_ip_info_t ip = {};
    return esp_netif_get_ip_info(s_netif, &ip) == ESP_OK && ip.ip.addr != 0;
}

void RestoreWifiDefaultNetif() {
    // ① WiFi STA 有 IP → 默认路由给 STA
    esp_netif_t* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t sta_ip = {};
    if (sta != nullptr && esp_netif_get_ip_info(sta, &sta_ip) == ESP_OK && sta_ip.ip.addr != 0) {
        esp_netif_set_default_netif(sta);
        ESP_LOGI(TAG, "默认路由切回 WiFi STA");
        return;
    }
    // ② 默认路由已经不在以太网上时**不要**重复 set_default_netif(AP)：
    //    否则会把 AP 标成"手动默认"，阻断 WiFi STA 拿到 IP 后的自动接管（源项目真机踩过）
    if (esp_netif_get_default_netif() != s_netif) return;
    esp_netif_t* ap = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    if (ap != nullptr) {
        esp_netif_set_default_netif(ap);
        ESP_LOGI(TAG, "默认路由切回 WiFi AP");
    }
}

/// 以太网事件：链路 up/down（驱动层事实）
void EthEventHandler(void*, esp_event_base_t, int32_t id, void*) {
    switch (id) {
        case ETHERNET_EVENT_START:
            ESP_LOGI(TAG, "以太网驱动已启动");
            break;
        case ETHERNET_EVENT_STOP:
            ESP_LOGI(TAG, "以太网驱动已停止");
            break;
        case ETHERNET_EVENT_CONNECTED:
            ESP_LOGI(TAG, "以太网链路已连接");
            s_link_up.store(true);
            // 静态 IP 在链路建立前已写进 netif：链路 up 后补设默认接口
            if (EthHasIp()) {
                esp_netif_set_default_netif(s_netif);
                ESP_LOGI(TAG, "以太网已设为默认网络接口");
            }
            break;
        case ETHERNET_EVENT_DISCONNECTED:
            ESP_LOGW(TAG, "以太网链路断开，回退 WiFi");
            s_link_up.store(false);
            RestoreWifiDefaultNetif();
            break;
        default:
            break;
    }
}

/// IP 事件：以太网拿 IP → 成为默认路由；WiFi STA 拿 IP → 仅在以太网不是主接口时接管
void EthIpEventHandler(void*, esp_event_base_t, int32_t id, void* data) {
    switch (id) {
        case IP_EVENT_ETH_GOT_IP: {
            auto* e = static_cast<ip_event_got_ip_t*>(data);
            s_link_up.store(true);
            if (e != nullptr) {
                esp_netif_set_default_netif(e->esp_netif);
                ESP_LOGI(TAG, "ETH IP: " IPSTR "（已设为默认网络接口）", IP2STR(&e->ip_info.ip));
            }
            // 有线通了也重新发起 SNTP（与 WiFi GOT_IP 同一条路径）
            TimeSource::GetInstance().KickSntp();
            break;
        }
        case IP_EVENT_ETH_LOST_IP:
            ESP_LOGW(TAG, "以太网丢失 IP，回退 WiFi");
            s_link_up.store(false);
            RestoreWifiDefaultNetif();
            break;
        case IP_EVENT_STA_GOT_IP:
            if (!(s_link_up.load() && EthHasIp())) {
                esp_netif_t* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
                if (sta != nullptr) {
                    esp_netif_set_default_netif(sta);
                    ESP_LOGI(TAG, "默认路由切回 WiFi STA");
                }
            }
            break;
        case IP_EVENT_STA_LOST_IP: {
            esp_netif_t* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
            if (sta != nullptr && esp_netif_get_default_netif() == sta) {
                esp_netif_t* ap = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
                if (ap != nullptr) {
                    esp_netif_set_default_netif(ap);
                    ESP_LOGW(TAG, "WiFi STA 丢失 IP，默认路由切回 WiFi AP");
                }
            }
            break;
        }
        default:
            break;
    }
}

void StopEthernet() {
    if (s_eth != nullptr) esp_eth_stop(s_eth);
    if (s_ev != nullptr) {
        esp_event_handler_instance_unregister(ETH_EVENT, ESP_EVENT_ANY_ID, s_ev);
        s_ev = nullptr;
    }
    if (s_ev_ip != nullptr) {
        esp_event_handler_instance_unregister(IP_EVENT, ESP_EVENT_ANY_ID, s_ev_ip);
        s_ev_ip = nullptr;
    }
    if (s_glue != nullptr) {
        esp_eth_del_netif_glue(s_glue);
        s_glue = nullptr;
    }
    if (s_netif != nullptr) {
        esp_netif_destroy(s_netif);
        s_netif = nullptr;
    }
    if (s_eth != nullptr) {
        esp_eth_driver_uninstall(s_eth);
        s_eth = nullptr;
    }
    s_mac = nullptr;
    if (s_spi_inited) {
        spi_bus_free(ETH_SPI_HOST);
        s_spi_inited = false;
    }
    s_link_up.store(false);
}

/// 启动 W5500（SPI2 20MHz、INT 中断、PHY 地址 1）；任何一步失败只记日志并回退（规则 7）
bool StartEthernet() {
    if (s_lock == nullptr) s_lock = xSemaphoreCreateMutex();

    spi_bus_config_t buscfg = {};
    buscfg.mosi_io_num = ETH_SPI_MOSI_GPIO;
    buscfg.miso_io_num = ETH_SPI_MISO_GPIO;
    buscfg.sclk_io_num = ETH_SPI_SCLK_GPIO;
    buscfg.quadwp_io_num = -1;
    buscfg.quadhd_io_num = -1;
    buscfg.max_transfer_sz = 2048;
    esp_err_t err = spi_bus_initialize(ETH_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "SPI 总线初始化失败: %s（继续使用 WiFi）", esp_err_to_name(err));
        return false;
    }
    s_spi_inited = (err == ESP_OK);

    // W5500 用 GPIO 中断通知收包；ISR 服务可能已被按钮等组件装过
    const esp_err_t isr = gpio_install_isr_service(0);
    if (isr != ESP_OK && isr != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "GPIO ISR 服务安装失败: %s", esp_err_to_name(isr));
        StopEthernet();
        return false;
    }

    spi_device_interface_config_t devcfg = {};
    devcfg.command_bits = 16;
    devcfg.address_bits = 8;
    devcfg.mode = 0;
    devcfg.clock_speed_hz = ETH_SPI_CLOCK_HZ;
    devcfg.spics_io_num = ETH_SPI_CS_GPIO;
    devcfg.queue_size = 20;

    eth_w5500_config_t w5500_config = ETH_W5500_DEFAULT_CONFIG(ETH_SPI_HOST, &devcfg);
    w5500_config.base.int_gpio_num = ETH_SPI_INT_GPIO;
    // 驱动要求 INT 与轮询**互斥**（同时给会创建 MAC 失败）：走 INT（与源项目一致）。
    // 链路排查用串口 ethdbg 读寄存器原始值。
    w5500_config.base.poll_period_ms = 0;

    eth_mac_config_t mac_config = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_config = ETH_PHY_DEFAULT_CONFIG();
    phy_config.phy_addr = 1;
    phy_config.reset_gpio_num = ETH_PHY_RST_GPIO;

    esp_eth_mac_t* mac = esp_eth_mac_new_w5500(&w5500_config, &mac_config);
    if (mac == nullptr) {
        ESP_LOGE(TAG, "创建 W5500 MAC 失败（继续使用 WiFi）");
        StopEthernet();
        return false;
    }
    esp_eth_phy_t* phy = esp_eth_phy_new_w5500(&phy_config);
    if (phy == nullptr) {
        ESP_LOGE(TAG, "创建 W5500 PHY 失败（继续使用 WiFi）");
        mac->del(mac);
        StopEthernet();
        return false;
    }

    esp_eth_config_t eth_config = ETH_DEFAULT_CONFIG(mac, phy);
    err = esp_eth_driver_install(&eth_config, &s_eth);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "以太网驱动安装失败: %s（继续使用 WiFi）", esp_err_to_name(err));
        mac->del(mac);
        phy->del(phy);
        s_eth = nullptr;
        StopEthernet();
        return false;
    }
    s_mac = mac;
    {
        // 驱动本版本不做芯片校验（w5500_verify_id 只定义未调用）：读一次版本寄存器当"芯片应答"证据
        uint32_t v = 0;
        s_mac->read_phy_reg(s_mac, 1, 0x39 << 16, &v);
        ESP_LOGI(TAG, "W5500 VERSIONR=0x%02X（期望 0x04）", (unsigned)(v & 0xFF));
    }

    // 用芯片 eFuse 里的以太网 MAC；读不到就用 WiFi STA MAC（保证全球唯一）
    uint8_t eth_mac[6] = {};
    if (esp_read_mac(eth_mac, ESP_MAC_ETH) != ESP_OK) {
        ESP_LOGW(TAG, "读取 ETH MAC 失败，回退 WiFi STA MAC");
        esp_read_mac(eth_mac, ESP_MAC_WIFI_STA);
    }
    if (esp_eth_ioctl(s_eth, ETH_CMD_S_MAC_ADDR, eth_mac) != ESP_OK) {
        ESP_LOGW(TAG, "设置以太网 MAC 失败（用驱动默认值）");
    }

    esp_netif_config_t netif_config = ESP_NETIF_DEFAULT_ETH();
    s_netif = esp_netif_new(&netif_config);
    if (s_netif == nullptr) {
        ESP_LOGE(TAG, "创建以太网 netif 失败（继续使用 WiFi）");
        StopEthernet();
        return false;
    }
    s_glue = esp_eth_new_netif_glue(s_eth);
    if (s_glue == nullptr || esp_netif_attach(s_netif, s_glue) != ESP_OK) {
        ESP_LOGE(TAG, "挂接以太网 netif 失败（继续使用 WiFi）");
        StopEthernet();
        return false;
    }
    esp_netif_set_hostname(s_netif, "lucky-page");

    if (esp_event_handler_instance_register(ETH_EVENT, ESP_EVENT_ANY_ID, &EthEventHandler, nullptr,
                                            &s_ev) != ESP_OK ||
        esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID, &EthIpEventHandler, nullptr,
                                            &s_ev_ip) != ESP_OK) {
        ESP_LOGE(TAG, "注册以太网事件失败（继续使用 WiFi）");
        StopEthernet();
        return false;
    }

    err = esp_eth_start(s_eth);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "启动以太网驱动失败: %s（继续使用 WiFi）", esp_err_to_name(err));
        StopEthernet();
        return false;
    }

    ESP_LOGI(TAG, "W5500 以太网已启动 (SPI%d MOSI=%d MISO=%d SCLK=%d CS=%d RST=%d INT=%d)",
             (int)ETH_SPI_HOST + 1, (int)ETH_SPI_MOSI_GPIO, (int)ETH_SPI_MISO_GPIO,
             (int)ETH_SPI_SCLK_GPIO, (int)ETH_SPI_CS_GPIO, (int)ETH_PHY_RST_GPIO,
             (int)ETH_SPI_INT_GPIO);
    return true;
}

}  // namespace

namespace ethernet {

bool Supported() { return true; }

bool Start() {
    if (!StartEthernet()) return false;
    // 应用持久化的 DHCP / 静态 IP
    ApplyIpSettings();
    return true;
}

bool LinkUp() { return s_link_up.load() && EthHasIp(); }

EthStatus Status() {
    EthStatus st;
    st.enabled = true;
    auto& s = Settings::GetInstance();
    st.use_dhcp = s.eth_dhcp() != 0;
    st.static_ip = s.eth_ip();
    st.static_mask = s.eth_mask();
    st.static_gw = s.eth_gw();
    Lock();
    st.link_up = s_link_up.load();
    if (s_netif != nullptr) {
        esp_netif_ip_info_t ip = {};
        if (esp_netif_get_ip_info(s_netif, &ip) == ESP_OK && ip.ip.addr != 0) {
            char buf[16];
            esp_ip4addr_ntoa(&ip.ip, buf, sizeof(buf));
            st.ip = buf;
            esp_ip4addr_ntoa(&ip.netmask, buf, sizeof(buf));
            st.netmask = buf;
            esp_ip4addr_ntoa(&ip.gw, buf, sizeof(buf));
            st.gw = buf;
            st.has_ip = true;
        }
        // 实际生效模式以 netif 的 DHCP 状态为准（启动时静态配置可能回退过 DHCP）
        esp_netif_dhcp_status_t dhcp = ESP_NETIF_DHCP_INIT;
        if (esp_netif_dhcpc_get_status(s_netif, &dhcp) == ESP_OK) {
            st.use_dhcp = (dhcp != ESP_NETIF_DHCP_STOPPED);
        }
    }
    Unlock();
    return st;
}

bool ApplyIpSettings() {
    if (s_netif == nullptr) {
        ESP_LOGW(TAG, "应用 IP 配置：以太网 netif 未就绪");
        return false;
    }
    auto& s = Settings::GetInstance();
    auto fallback_dhcp = []() {
        esp_err_t e = esp_netif_dhcpc_start(s_netif);
        if (e != ESP_OK && e != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED) {
            ESP_LOGE(TAG, "回退 DHCP 失败: %s", esp_err_to_name(e));
        }
        if (!EthHasIp()) RestoreWifiDefaultNetif();
    };

    if (s.eth_dhcp() != 0) {
        esp_err_t e = esp_netif_dhcpc_start(s_netif);
        if (e != ESP_OK && e != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED) {
            ESP_LOGE(TAG, "启动以太网 DHCP 失败: %s", esp_err_to_name(e));
            return false;
        }
        ESP_LOGI(TAG, "以太网 DHCP 模式");
        if (!EthHasIp()) RestoreWifiDefaultNetif();
        return true;
    }

    // 静态 IP：用本项目的严格校验（掩码连续、网关同网段），非法则回退 DHCP 并告警
    std::string mask, gw, err;
    if (!ResolveEthStaticConfig(s.eth_ip(), s.eth_mask(), s.eth_gw(), &mask, &gw, &err)) {
        ESP_LOGW(TAG, "以太网静态 IP 配置非法（%s），已回退 DHCP（可通过 WiFi 热点进来改）",
                 err.c_str());
        fallback_dhcp();
        return false;
    }
    esp_err_t e = esp_netif_dhcpc_stop(s_netif);
    if (e != ESP_OK && e != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) {
        ESP_LOGW(TAG, "停止以太网 DHCP 失败: %s", esp_err_to_name(e));
    }
    uint32_t a = 0, m = 0, g = 0;
    ParseIpv4(s.eth_ip(), &a);
    ParseIpv4(mask, &m);
    ParseIpv4(gw, &g);
    // ⚠ 字节序：esp_netif_ip_info_t 是 lwIP 内部序，必须 IP4_ADDR 逐八位组（铁律 23）
    esp_netif_ip_info_t info = {};
    IP4_ADDR(&info.ip, (a >> 24) & 0xFF, (a >> 16) & 0xFF, (a >> 8) & 0xFF, a & 0xFF);
    IP4_ADDR(&info.netmask, (m >> 24) & 0xFF, (m >> 16) & 0xFF, (m >> 8) & 0xFF, m & 0xFF);
    IP4_ADDR(&info.gw, (g >> 24) & 0xFF, (g >> 16) & 0xFF, (g >> 8) & 0xFF, g & 0xFF);
    e = esp_netif_set_ip_info(s_netif, &info);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "设置以太网静态 IP 失败: %s，回退 DHCP", esp_err_to_name(e));
        fallback_dhcp();
        return false;
    }
    ESP_LOGI(TAG, "以太网静态 IP: %s / %s gw %s", s.eth_ip().c_str(), mask.c_str(), gw.c_str());
    // 链路未起时不抢默认路由；链路 up 后由 ETHERNET_EVENT_CONNECTED 补设
    if (s_link_up.load()) {
        esp_netif_set_default_netif(s_netif);
    } else {
        RestoreWifiDefaultNetif();
    }
    return true;
}

bool UseDhcp(std::string* error) {
    if (s_netif == nullptr) {
        if (error) *error = "以太网未就绪";
        return false;
    }
    Settings::GetInstance().set_eth_dhcp(1);
    return ApplyIpSettings();
}

bool SetStaticIp(const std::string& ip, const std::string& mask, const std::string& gw,
                 std::string* error) {
    if (s_netif == nullptr) {
        if (error) *error = "以太网未就绪";
        return false;
    }
    std::string out_mask, out_gw;
    if (!ResolveEthStaticConfig(ip, mask, gw, &out_mask, &out_gw, error)) return false;   // 不落库
    auto& s = Settings::GetInstance();
    s.set_eth_dhcp(0);
    s.set_eth_ip(ip);
    s.set_eth_mask(out_mask);
    s.set_eth_gw(out_gw);
    return ApplyIpSettings();
}

std::string DebugInfo() {
    if (s_mac == nullptr) return "以太网未就绪（驱动未安装）";
    // W5500 寄存器全地址（与驱动一致）：offset<<16 | bsb<<3；通用寄存器块 bsb=0
    // ⚠ 曾按 <<8 拼成 0x2E00 → 读到全是 0，误判为芯片不应答（地址错，不是硬件错）
    uint32_t version = 0, phycfgr = 0, ir = 0, imr = 0;
    const esp_err_t e1 = s_mac->read_phy_reg(s_mac, 1, 0x39 << 16, &version);   // VERSIONR
    const esp_err_t e2 = s_mac->read_phy_reg(s_mac, 1, 0x2E << 16, &phycfgr);   // PHYCFGR
    const esp_err_t e3 = s_mac->read_phy_reg(s_mac, 1, 0x15 << 16, &ir);        // IR
    const esp_err_t e4 = s_mac->read_phy_reg(s_mac, 1, 0x16 << 16, &imr);       // IMR
    char buf[256];
    snprintf(buf, sizeof(buf),
             "VERSIONR=0x%02X(%s) PHYCFGR=0x%02X(%s) LNK=%d SPD=%s DPX=%s RST=%s | IR=0x%02X IMR=0x%02X(%s)",
             (unsigned)(version & 0xFF), e1 == ESP_OK ? "ok" : esp_err_to_name(e1),
             (unsigned)(phycfgr & 0xFF), e2 == ESP_OK ? "ok" : esp_err_to_name(e2),
             (int)(phycfgr & 0x01), (phycfgr & 0x02) ? "100M" : "10M",
             (phycfgr & 0x04) ? "全双工" : "半双工", (phycfgr & 0x80) ? "正常" : "复位中",
             (unsigned)(ir & 0xFF), (unsigned)(imr & 0xFF),
             (e3 == ESP_OK && e4 == ESP_OK) ? "ok" : esp_err_to_name(e3 != ESP_OK ? e3 : e4));
    return buf;
}

}  // namespace ethernet

#endif  // CONFIG_BOARD_TYPE_ETH

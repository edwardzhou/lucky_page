#ifndef _NETWORK_ETHERNET_H_
#define _NETWORK_ETHERNET_H_

#include <string>

/// 以太网服务（S3-ETH 板型：板载 W5500，SPI；设计 specs/2026-11-28-s3-eth.md）
///
/// 定位：驱动层硬件访问（规则 5），业务层只认这个头文件。
/// - 没有以太网的板型（默认 lucky 板）：`Supported()==false`，全部接口为桩，形状不变。
/// - 与 WiFi 的关系：**AP/STA 照旧**（配网兜底，AP 永不消失）；以太网拿到 IP 后成为默认路由，
///   链路断开自动回退 WiFi STA（已连接）或 AP。
/// - 降级（规则 7）：任何一步失败只记日志，回到纯 WiFi；抽奖/打印不受影响。
namespace ethernet {

/// 状态快照（线程安全；给接口/串口/页面用）
struct EthStatus {
    bool enabled = false;    ///< 本板带以太网（编译期决定）
    bool link_up = false;    ///< 链路已连接
    bool has_ip = false;     ///< 已拿到 IP
    bool use_dhcp = true;    ///< 当前模式：true=DHCP / false=静态
    std::string ip;          ///< 当前 IP（点分十进制，空 = 无）
    std::string netmask;
    std::string gw;
    std::string static_ip;   ///< 持久化的静态配置（展示用）
    std::string static_mask;
    std::string static_gw;
};

/// 本板是否带以太网（编译期：Kconfig BOARD_TYPE_ETH）
bool Supported();

/// 启动以太网。**必须在 wifi_manager::Start() 之后**（复用其创建的默认事件循环）。
/// 返回 false 表示未启动/失败（已打日志），设备继续用 WiFi。
bool Start();

/// 链路已连接且拿到 IP
bool LinkUp();

/// 当前状态（含持久化配置）
EthStatus Status();

/// 切回 DHCP：写 Settings + 立即应用（主线程调用）。
bool UseDhcp(std::string* error);

/// 设静态 IP：校验（掩码连续、网关同网段）→ 写 Settings + 立即应用。
/// mask/gw 可为空（默认 255.255.255.0 / 自动算）。校验失败返回 false 并写 *error，**不落库**。
bool SetStaticIp(const std::string& ip, const std::string& mask, const std::string& gw,
                 std::string* error);

/// 按当前 Settings 应用 DHCP/静态（启动与网络复位后调用）。无以太网 → false。
bool ApplyIpSettings();

/// 排障：读 W5500 的版本/PHY 配置寄存器原始值（串口 ethdbg 用）。无以太网 → 说明文字。
std::string DebugInfo();

}  // namespace ethernet

#endif  // _NETWORK_ETHERNET_H_

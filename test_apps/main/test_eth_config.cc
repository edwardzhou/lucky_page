// test_eth_config.cc — S3-ETH 板型的纯逻辑（设计 specs/2026-11-28-s3-eth.md）
// 覆盖：配网提示看以太网 / 默认网关自动计算 / 以太网静态 IP 解析与校验 /
//      Settings 四字段与网络复位 / 无以太网板型的桩行为
#include "lucky_test.h"

#include <string>

#include "network/ethernet.h"
#include "settings.h"
#include "wifi/wifi_config.h"

// ============================================================================
// 配网提示：有线已通就不再催配 WiFi（抽奖机走有线即可用）
// ============================================================================
TEST(NetSetup, EthUpSuppressesPrompt) {
    EXPECT_FALSE(NeedsNetSetup(true, false, false, true));    // 有线已通：不弹
    EXPECT_TRUE(NeedsNetSetup(true, false, false, false));    // 没有线网：与 3 参版本一致
    EXPECT_FALSE(NeedsNetSetup(false, false, false, false));  // WiFi 没起来
    EXPECT_FALSE(NeedsNetSetup(true, true, false, false));    // 已保存过 WiFi
    EXPECT_FALSE(NeedsNetSetup(true, true, true, true));
}

// ============================================================================
// 默认网关 = (ip & mask) | 1
// ============================================================================
TEST(EthGateway, DefaultGateway) {
    std::string gw;
    EXPECT_TRUE(Ipv4DefaultGateway("192.168.1.50", "255.255.255.0", &gw));
    EXPECT_STREQ("192.168.1.1", gw.c_str());
    EXPECT_TRUE(Ipv4DefaultGateway("10.0.5.7", "255.255.0.0", &gw));
    EXPECT_STREQ("10.0.0.1", gw.c_str());                      // 10.0.0.0 | 1（实算：5.7 被掩掉）
    EXPECT_TRUE(Ipv4DefaultGateway("192.168.1.50", "255.255.255.252", &gw));
    EXPECT_STREQ("192.168.1.49", gw.c_str());                  // /30 子网 .48 → .49
    // 非法输入：返回 false 且不改动 *out
    gw = "keep";
    EXPECT_FALSE(Ipv4DefaultGateway("300.1.1.1", "255.255.255.0", &gw));
    EXPECT_FALSE(Ipv4DefaultGateway("192.168.1.1", "255.0.255.0", &gw));
    EXPECT_FALSE(Ipv4DefaultGateway("", "255.255.255.0", &gw));
    EXPECT_STREQ("keep", gw.c_str());
}

// ============================================================================
// 以太网静态 IP：掩码/网关可省略（给默认值），再走本项目的严格校验
// ============================================================================
TEST(EthStatic, ResolveFillsDefaults) {
    std::string mask, gw, err;
    EXPECT_TRUE(ResolveEthStaticConfig("192.168.1.50", "", "", &mask, &gw, &err));
    EXPECT_STREQ("", err.c_str());
    EXPECT_STREQ("255.255.255.0", mask.c_str());
    EXPECT_STREQ("192.168.1.1", gw.c_str());

    EXPECT_TRUE(ResolveEthStaticConfig("10.0.5.7", "255.255.0.0", "10.0.0.254", &mask, &gw, &err));
    EXPECT_STREQ("255.255.0.0", mask.c_str());                 // 给了就保留
    EXPECT_STREQ("10.0.0.254", gw.c_str());
}

TEST(EthStatic, ResolveRejectsBadConfig) {
    std::string mask, gw, err;
    err.clear();
    EXPECT_FALSE(ResolveEthStaticConfig("", "", "", &mask, &gw, &err));
    EXPECT_NE(std::string::npos, err.find("IP"));
    err.clear();
    EXPECT_FALSE(ResolveEthStaticConfig("192.168.1.50", "255.0.255.0", "", &mask, &gw, &err));
    EXPECT_NE(std::string::npos, err.find("掩码"));
    err.clear();
    // 网关跨网段 → 配了就失联，必须拦（AGENTS.md §1.7）
    EXPECT_FALSE(ResolveEthStaticConfig("192.168.1.50", "255.255.255.0", "192.168.2.1", &mask, &gw, &err));
    EXPECT_NE(std::string::npos, err.find("网段"));
    err.clear();
    EXPECT_FALSE(ResolveEthStaticConfig("192.168.1.50", "255.255.255.0", "192.168.1.50", &mask, &gw, &err));
    EXPECT_NE(std::string::npos, err.find("网关"));             // 网关 ≠ 本机
}

// ============================================================================
// Settings：四个以太网字段 + 网络复位一并回 DHCP（恢复按钮/串口 wifi resetnet）
// ============================================================================
TEST(EthSettings, FieldsAndNetworkReset) {
    auto& s = Settings::GetInstance();
    // 出厂默认
    EXPECT_EQ(1, s.eth_dhcp());
    EXPECT_STREQ("", s.eth_ip().c_str());
    EXPECT_STREQ("255.255.255.0", s.eth_mask().c_str());
    EXPECT_STREQ("", s.eth_gw().c_str());

    s.set_eth_dhcp(0);
    s.set_eth_ip("10.1.2.3");
    s.set_eth_mask("255.255.0.0");
    s.set_eth_gw("10.1.0.1");
    EXPECT_EQ(0, s.eth_dhcp());
    EXPECT_STREQ("10.1.2.3", s.eth_ip().c_str());

    s.ResetNetworkFields();                                    // 只复位内存字段（落盘在 ResetNetworkConfig）
    EXPECT_EQ(1, s.eth_dhcp());
    EXPECT_STREQ("", s.eth_ip().c_str());
    EXPECT_STREQ("255.255.255.0", s.eth_mask().c_str());
    EXPECT_STREQ("", s.eth_gw().c_str());
}

// ============================================================================
// 无以太网的板型（单测宿主 = 默认板）：服务编译为桩，接口形状不变
// ============================================================================
TEST(Ethernet, StubWhenBoardHasNoEth) {
    EXPECT_FALSE(ethernet::Supported());
    EXPECT_FALSE(ethernet::Start());
    EXPECT_FALSE(ethernet::LinkUp());
    const auto st = ethernet::Status();
    EXPECT_FALSE(st.enabled);
    EXPECT_FALSE(st.link_up);
    EXPECT_FALSE(st.has_ip);
    EXPECT_STREQ("", st.ip.c_str());
    std::string err;
    EXPECT_FALSE(ethernet::SetStaticIp("192.168.1.5", "255.255.255.0", "192.168.1.1", &err));
    EXPECT_FALSE(err.empty());
    EXPECT_FALSE(ethernet::UseDhcp(&err));
    EXPECT_FALSE(err.empty());
}

// Settings 单测：数据驱动字段表 + 网络恢复默认的**边界**
//
// 重点：ResetNetworkConfig（硬件恢复按钮/串口 wifi resetnet 走它）只能动网络相关字段。
// 这里用"哨兵值"锁死：给用户数据字段塞入可识别的值，复位后必须原封不动 ——
// 防止以后有人往复位里加一行把用户的奖池/模板/标定清掉（数据安全事故）。
#include "lucky_test.h"
#include "settings.h"

TEST(Settings, FieldTableCoversAllKeysForSave) {
    auto& s = Settings::GetInstance();
    // 字段表是 Load/Save 的唯一数据源：key 必须非空且 ≤15 字节（NVS_KEY_LEN_MAX）
    auto keys = s.DebugAllKeys();
    EXPECT_TRUE(keys.size() > 30);
    for (const auto& k : keys) {
        EXPECT_TRUE(!k.empty());
        EXPECT_TRUE(k.size() <= 15);
    }
}

TEST(Settings, NetworkResetClearsOnlyNetworkFields) {
    auto& s = Settings::GetInstance();

    // ---- 网络字段：故意设成"非默认" ----
    s.set_ap_ssid("my-shop-ap");
    s.set_ap_pass("my-shop-pass-2026");
    s.set_ip_mode(1);
    s.set_static_ip("192.168.1.100");
    s.set_static_mask("255.255.255.0");
    s.set_static_gw("192.168.1.1");
    s.set_wifi_ssid("SomeRouter");
    s.set_wifi_pass("router-pass-123");

    // ---- 用户数据哨兵：复位后必须一模一样 ----
    const std::string sentinel_pool = "{\"tiers\":[{\"name\":\"一等奖\",\"stock\":7}]}";
    const std::string sentinel_tmpl = "{\"blocks\":[{\"type\":\"text\",\"text\":\"哨兵-flow\"}]}";
    const std::string sentinel_canvas = "{\"blocks\":[{\"type\":\"bg\",\"src\":\"sentinel\"}]}";
    const std::string sentinel_shop = "哨兵店铺名";
    s.set_prize_pool(sentinel_pool);
    s.set_receipt_tmpl(sentinel_tmpl);
    s.set_tmpl_canvas(sentinel_canvas);
    s.set_shop_name(sentinel_shop);
    const int sentinel_draws = s.total_draws() + 123;
    s.set_total_draws(sentinel_draws);
    const std::string sentinel_prefix = "SENTINEL-";
    s.set_ticket_prefix(sentinel_prefix);
    // 红外计数时间参数（2026-11-28 可配置）：属用户调参，不是网络配置 —— 复位后必须原样
    const int sentinel_ir_min = s.ir_min_block_us() + 7;
    const int sentinel_ir_gap = s.ir_gap_merge_us() + 11;
    s.set_ir_min_block_us(sentinel_ir_min);
    s.set_ir_gap_merge_us(sentinel_ir_gap);
    // TOF 落体检测参数（2026-12-02）：同属用户调参，复位后必须原样（含"触发抽奖"开关 —— 复位绝不能把它打开）
    const int sentinel_tof_near = s.tof_near_mm() == 190 ? 210 : s.tof_near_mm() + 10;
    const int sentinel_tof_thr = s.tof_thr_mm() == 500 ? 200 : s.tof_thr_mm() + 1;
    const int sentinel_tof_confirm = s.tof_confirm() == 10 ? 5 : s.tof_confirm() + 1;
    const int sentinel_tof_cool = s.tof_cool_ms() + 13;
    const int sentinel_tof_gap = s.tof_gap_ms() == 1000 ? 1500 : s.tof_gap_ms() + 7;
    const int sentinel_tof_sig = s.tof_sig_x100() == 100 ? 250 : s.tof_sig_x100() + 3;
    const int sentinel_tof_trig = s.tof_trigger() ^ 1;
    s.set_tof_near_mm(sentinel_tof_near);
    s.set_tof_thr_mm(sentinel_tof_thr);
    s.set_tof_confirm(sentinel_tof_confirm);
    s.set_tof_cool_ms(sentinel_tof_cool);
    s.set_tof_gap_ms(sentinel_tof_gap);
    s.set_tof_sig_x100(sentinel_tof_sig);
    s.set_tof_trigger(sentinel_tof_trig);

    s.ResetNetworkConfig();

    // ① 网络字段回默认
    EXPECT_STREQ("", s.ap_ssid().c_str());
    EXPECT_STREQ("", s.ap_pass().c_str());        // → 运行时等于默认密码 12345678
    EXPECT_EQ(0, s.ip_mode());                     // → DHCP
    EXPECT_STREQ("", s.static_ip().c_str());
    EXPECT_STREQ("", s.static_mask().c_str());
    EXPECT_STREQ("", s.static_gw().c_str());
    EXPECT_STREQ("", s.wifi_ssid().c_str());
    EXPECT_STREQ("", s.wifi_pass().c_str());

    // ② ⭐ 用户数据必须原封不动（这是本测试的核心）
    EXPECT_STREQ(sentinel_pool.c_str(), s.prize_pool().c_str());
    EXPECT_STREQ(sentinel_tmpl.c_str(), s.receipt_tmpl().c_str());
    EXPECT_STREQ(sentinel_canvas.c_str(), s.tmpl_canvas().c_str());
    EXPECT_STREQ(sentinel_shop.c_str(), s.shop_name().c_str());
    EXPECT_EQ(sentinel_draws, s.total_draws());
    EXPECT_STREQ(sentinel_prefix.c_str(), s.ticket_prefix().c_str());
    EXPECT_EQ(sentinel_ir_min, s.ir_min_block_us());
    EXPECT_EQ(sentinel_ir_gap, s.ir_gap_merge_us());
    EXPECT_EQ(sentinel_tof_near, s.tof_near_mm());
    EXPECT_EQ(sentinel_tof_thr, s.tof_thr_mm());
    EXPECT_EQ(sentinel_tof_confirm, s.tof_confirm());
    EXPECT_EQ(sentinel_tof_cool, s.tof_cool_ms());
    EXPECT_EQ(sentinel_tof_gap, s.tof_gap_ms());
    EXPECT_EQ(sentinel_tof_sig, s.tof_sig_x100());
    EXPECT_EQ(sentinel_tof_trig, s.tof_trigger());

    // 收尾：把两个字段还原成出厂默认，避免影响后续测试/真机数据
    s.set_shop_name("幸运翻页机");
    s.set_total_draws(sentinel_draws - 123);
    s.set_ir_min_block_us(sentinel_ir_min - 7);
    s.set_ir_gap_merge_us(sentinel_ir_gap - 11);
    s.SaveSync();
}

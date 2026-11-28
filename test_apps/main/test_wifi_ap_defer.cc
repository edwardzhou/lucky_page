// test_wifi_ap_defer.cc — 后台重连给热点让路的策略
//（设计 specs/2026-11-28-net-load-tuning.md，移植自 esp32-dmx-relay 的"AP 有客户端时推迟自动扫描/重连"）
//
// 背景：esp_wifi_connect() 未固定 BSSID 时会先扫全信道，APSTA 下这段时间 AP 不广播 beacon，
// 手机上的网页会卡死/断开；退避重连周而复始，就是现场说的"热点反复消失"。
// 规则：热点有客户端时，**后台**重连推迟；用户在页面上主动发起的连接不等。
#include "lucky_test.h"

#include "wifi/wifi_config.h"

TEST(WifiApDefer, NoClientsNeverDefers) {
    EXPECT_EQ(0, WifiRetryDeferMs(false, 0));
    // 查询失败（非 AP 模式 / WiFi 未起）返回负数：按"没有客户端"处理，绝不能因此永不重连
    EXPECT_EQ(0, WifiRetryDeferMs(false, -1));
}

TEST(WifiApDefer, BackgroundReconnectDefersWhileApHasClients) {
    EXPECT_EQ(kWifiApBusyRetryMs, WifiRetryDeferMs(false, 1));
    EXPECT_EQ(kWifiApBusyRetryMs, WifiRetryDeferMs(false, 8));
}

TEST(WifiApDefer, UserInitiatedNeverDefers) {
    // ConnectTo / reconnect：用户正在等结果，不能被热点上的其它手机拖住
    EXPECT_EQ(0, WifiRetryDeferMs(true, 0));
    EXPECT_EQ(0, WifiRetryDeferMs(true, 3));
}

TEST(WifiApDefer, IntervalIsShortEnoughToResumeQuickly) {
    // 客户端离开后最多等这么久就恢复重连：不能太短（等于没推迟），也不能太长（像掉线）
    EXPECT_GE(kWifiApBusyRetryMs, 1000);
    EXPECT_LE(kWifiApBusyRetryMs, 10000);
}

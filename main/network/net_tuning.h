#ifndef _NET_TUNING_H_
#define _NET_TUNING_H_

// 网络负载预算：常量的**单一来源** + 编译期断言锁死预算关系。
//（设计 specs/2026-11-28-net-load-tuning.md；能力移植自 esp32-dmx-relay 的 WiFi/DHCP/socket 优化）
//
// 为什么要有这个头：
//   连接容量是"一条链"—— httpd 会话数 ≤ lwip socket 数 ≤ TCP PCB 数，accept 队列 ≥ backlog，
//   AP 接入上限 ≤ DHCP 地址池。任何一环没跟上，表现都是"第 N 条连接被 RST"或"连着热点却打不开页面"，
//   而且只有并发压测才暴露（2026-11-28 真机：18 路并发只有 7~10 条成功）。
//   所以把数字集中在这里，用 static_assert 让"只改一头"在编译期就失败。
//
// ⚠ 这里的值与 sdkconfig.defaults 的 LWIP 段是一对一约定的；改任何一边都要看另一边。
// ⚠ 已生成的 sdkconfig 不会随 defaults 更新：烧录后用串口 `netcfg` 读设备实际值核对。
#include "sdkconfig.h"

namespace net_tuning {

// ---- httpd ----
constexpr int kHttpdSessions = 28;   ///< max_open_sockets：4 台手机 × 6 连接 + 余量
constexpr int kHttpdBacklog = 28;    ///< backlog_conn：与 accept 队列对齐
constexpr int kRecvTimeoutS = 6;     ///< 请求头在弱链路手机省电下也 < 2s
constexpr int kSendTimeoutS = 12;    ///< 64KB 小票页在弱链路下需要更长发送时间
constexpr int kFileChunkBytes = 4096;  ///< 静态文件分块：2KB 小于 2 个 MSS，小尾巴被 Nagle 压成"每 RTT 一块"

// ---- 热点 ----
constexpr int kApMaxClients = 8;     ///< ap.max_connection：必须 ≤ DHCP 地址池

// ---- 预算 ----
// httpd 之外的 socket：监听 1 + 捕获门户 DNS 1 + SNTP 1 + HTTP 客户端 1 + 余量 1
constexpr int kOtherSockets = 5;

// 会话 + 其它 socket 不能超过 lwip 的 socket 表，否则多出来的连接在 socket() 这一步就失败
static_assert(kHttpdSessions + kOtherSockets <= CONFIG_LWIP_MAX_SOCKETS,
              "httpd 会话数超过 lwip socket 预算：请同步调高 CONFIG_LWIP_MAX_SOCKETS（sdkconfig.defaults）");
// 每条 httpd 会话占一个活动 TCP PCB；IDF 的 lwIP 是 MEMP_MEM_MALLOC=1，这是唯一真正生效的"连接池"上限
static_assert(kHttpdSessions + 1 <= CONFIG_LWIP_MAX_ACTIVE_TCP,
              "httpd 会话数超过 lwip 活动 TCP 上限：请同步调高 CONFIG_LWIP_MAX_ACTIVE_TCP");
// accept 队列小于 backlog 时，超出部分不等 httpd 受理就被 lwip 直接 RST
static_assert(kHttpdBacklog <= CONFIG_LWIP_TCP_ACCEPTMBOX_SIZE,
              "httpd backlog 大于 lwip accept 队列：超额连接会被 RST，请调高 CONFIG_LWIP_TCP_ACCEPTMBOX_SIZE");
// 池满时 lwIP 静默删除最旧租约：手机"连着热点却打不开 192.168.4.1"，两者必须相等或池更大
static_assert(kApMaxClients <= CONFIG_LWIP_DHCPS_MAX_STATION_NUM,
              "热点接入上限超过 DHCP 地址池：旧客户端会被静默踢掉 IP，请调高 CONFIG_LWIP_DHCPS_MAX_STATION_NUM");
// 发送窗口必须能装下至少一个分块，否则每块都要等 ACK 才能发下一块（Nagle + 延迟 ACK）
static_assert(CONFIG_LWIP_TCP_SND_BUF_DEFAULT >= kFileChunkBytes,
              "TCP 发送窗口小于静态文件分块：吞吐会被压回 KB/s 级，请调高 CONFIG_LWIP_TCP_SND_BUF_DEFAULT");

#ifdef CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP
// 以下两条锁定 2026-11-28 真机压测（18 路 × 64KB）抓到的"设备失聪"：
//   现象：压测几轮后 ping/ARP/ICMP 全无应答几十秒，各 TCP 流一起等重传；串口 wstat 显示
//        **动态 RX 缓冲**（ESP_WIFI_DYNAMIC_RX_BUFFER_NUM）每轮近百次分配失败 —— 收到的 ACK 被驱动直接丢弃。
//   对照：动态 RX=16 时 4 段里 3 段崩溃；=32 时 4 段全 18/18、失败计数恒为 0。
// IDF Kconfig 原文：PSRAM 优先分配 WiFi/LWIP 内存时，Block Ack RX 窗口"默认且最小应为 16"。
static_assert(CONFIG_ESP_WIFI_RX_BA_WIN >= 16,
              "WiFi RX BA 窗口小于 IDF 规定的 PSRAM 配置下限 16，请把 CONFIG_ESP_WIFI_RX_BA_WIN 调到 ≥16");
// 每批聚合帧最多占 RX_BA_WIN 个动态 RX 缓冲；实测"动态 RX = RX_BA 窗口"（16=16）时仍每轮丢包，
// 放大到 2 倍才归零。驱动自带的检查只要求 ≥1 倍，这里按实测收紧。
static_assert(CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM >= 2 * CONFIG_ESP_WIFI_RX_BA_WIN,
              "动态 RX 缓冲不足 RX BA 窗口的 2 倍：大流量下收到的 ACK 会被丢弃、设备失聪，"
              "请调高 CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM（IDF 默认 32）");
#endif

}  // namespace net_tuning

#endif  // _NET_TUNING_H_

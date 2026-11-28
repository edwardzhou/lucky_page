#ifndef _DNS_SERVER_H_
#define _DNS_SERVER_H_

#include "esp_err.h"

/// 捕获门户 DNS（设计 §8.1b）：
/// 对所有 A 查询应答本机 AP IP，使手机连上热点后 CNA 探测被劫持到配置页。
///
/// 2026-11-28 重写（网络负载配置优化，移植自 esp32-dmx-relay；设计 specs/2026-11-28-net-load-tuning.md）：
///   - 应答由 `wifi/dns_response.h` 的 `BuildDnsResponse()` **从头构造**（纯函数，有单测），
///     不再在查询报文尾部就地追加；畸形查询（QR=1 / 多问题 / 压缩指针 / 截断）一律不应答；
///   - 任务用 1 秒收包超时周期性检查运行标志，`dns_server_stop()` 等任务自行退出后再关 fd；
///   - 不打每包日志（手机一次探测会连发多个查询，刷日志本身会拖慢应答）。
esp_err_t dns_server_start(const char* ap_ip);
void dns_server_stop();
bool dns_server_is_running();

#endif  // _DNS_SERVER_H_

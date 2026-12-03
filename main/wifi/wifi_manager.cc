// wifi_manager.cc — AP + 可选 STA（设计 §8.1b）+ 配网能力（specs/2026-11-28-wifi-provisioning.md）
//
// 真机踩过的坑（全部保留注释，避免重犯）：
//   ① esp_netif_init → esp_event_loop_create_default → esp_wifi_init → create netif
//      顺序错会 abort（缺事件循环时 wifi_default.c 内部 ESP_ERROR_CHECK 失败）
//   ② 控制台在 USB-Serial-JTAG 时，任务里 fgets 无输入会忙转饿死 IDLE
//   ③ 任何网络失败都不得 abort（抽奖机不能因为 WiFi 变砖）
//   ④ 已连接时扫描会打断 STA（状态白名单不放松）；用户连接同样受白名单约束
#include "wifi/wifi_manager.h"
#include "wifi/wifi_scan_policy.h"

#include <algorithm>

#include <cstring>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "lwip/ip_addr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "application.h"
#include "lottery/time_source.h"
#include "network/net_tuning.h"
#include "settings.h"
#include "wifi/dns_server.h"

#define TAG "WifiMgr"

static constexpr const char* kApPass = "12345678";
static constexpr int kApChannel = 6;
/// 已关联 AP 后等待 DHCP/IP 的上限；到点仍无 IP 判为 dhcp 失败，不让 pending 永久挂住
static constexpr uint64_t kDhcpTimeoutUs = 20ULL * 1000 * 1000;

namespace {

bool s_up = false;
bool s_sta_running = false;
int s_retry = 0;
uint8_t s_last_reason = 0;
SemaphoreHandle_t s_lock = nullptr;
esp_netif_t* s_ap_netif = nullptr;
esp_netif_t* s_sta_netif = nullptr;
bool s_handlers_registered = false;
WifiStaState s_state = WifiStaState::kIdle;   // 显式状态机（借鉴 page-player）
std::vector<WifiSavedNetwork> s_candidates;   // 待尝试网络（按优先级）
size_t s_cand_index = 0;
bool s_scan_running = false;
WifiStaState s_scan_state_before = WifiStaState::kIdle;   ///< 扫描开始前的状态（已连接时扫描期间/结束后都保持连接态）
bool s_scan_ready = false;
std::vector<WifiScanEntry> s_scan_cache;
std::string s_scan_error;
/// 用户主动断开（学习 artnet 的「断开连接」）：置位后退避任务**不再自动重连**，
/// 否则"断开"会在 1 秒后被后台重连回来 —— 那这个功能就是假的。
bool s_user_disconnected = false;
/// 是否有**我们自己发起的异步扫描**在等结果。
/// 关键：SCAN_DONE 事件对同步 Scan() 也会到来，若无条件在事件里 get_ap_records，
/// 就会把同步路径的结果**抢走**（串口 wifi scan 永远返回 0 个网络 —— 真机踩到）。
bool s_scan_async_pending = false;

// ---- 用户发起的连接（PUT /api/wifi → ConnectTo）：连上才保存，失败分类给页面 ----
bool s_connect_pending = false;        ///< 进行中
std::string s_connect_target;          ///< 目标 SSID（可出现在接口/日志）
std::string s_connect_password;        ///< 目标密码 —— **仅内存**，成功/失败/取消即清，绝不落盘/打日志
WifiConnectError s_connect_error = WifiConnectError::kNone;   ///< 那一次的冻结结果
int s_connect_reason = 0;              ///< 驱动断开原因码
bool s_associated = false;             ///< 本次尝试已关联 AP（等待 DHCP）
esp_timer_handle_t s_dhcp_timer = nullptr;
TaskHandle_t s_retry_task = nullptr;

void SetState(WifiStaState s) {
    if (s_state != s) {
        ESP_LOGI(TAG, "STA 状态: %s → %s", WifiStaStateName(s_state), WifiStaStateName(s));
    }
    s_state = s;
}

/// 由驱动事实刷新状态（事件是异步的，这里兜底对齐）
void WiFiApState() {
    if (!s_sta_running) {
        if (!s_scan_running) SetState(WifiStaState::kIdle);
        return;
    }
    if (s_scan_running) return;   // 扫描中不覆盖
    wifi_ap_record_t ap = {};
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        SetState(WifiStaState::kConnected);
    } else if (s_state == WifiStaState::kConnected) {
        SetState(WifiStaState::kDisconnected);
    }
}

void Lock() {
    if (s_lock != nullptr) xSemaphoreTake(s_lock, portMAX_DELAY);
}
void Unlock() {
    if (s_lock != nullptr) xSemaphoreGive(s_lock);
}

/// 驱动事实：STA 当前是否关联着 AP（调用方持锁）
bool StaConnectedNow() {
    wifi_ap_record_t ap = {};
    return s_sta_running && esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
}

/// 载入已保存网络列表为候选队列（调用方持锁）
void LoadCandidates() {
    std::string err;
    s_candidates = WifiSavedListFromJson(Settings::GetInstance().wifi_list(), &err);
    s_cand_index = 0;
}

void StopDhcpTimer() {
    if (s_dhcp_timer != nullptr) esp_timer_stop(s_dhcp_timer);   // 未在运行时返回错误，忽略
}

void FailConnect(WifiConnectError kind, int reason);   // 下方定义

/// DHCP 超时判定：已关联 AP 但迟迟拿不到 IP。创建失败只降级（界面 45s 轮询超时兜底）。
void DhcpTimeoutCb(void*) {
    Lock();
    if (!s_connect_pending) {
        Unlock();
        return;
    }
    // IP 事件与定时器可能跨任务竞争：先看 netif 实际是否已有地址，
    // 避免把刚拿到 IP 的连接误判为 DHCP 失败。
    esp_netif_ip_info_t ip = {};
    if (s_sta_netif != nullptr && esp_netif_get_ip_info(s_sta_netif, &ip) == ESP_OK &&
        ip.ip.addr != 0) {
        Unlock();
        return;
    }
    const std::string target = s_connect_target;
    Unlock();
    ESP_LOGW(TAG, "连接「%s」：已关联 AP 但 %u 秒未取得 IP", target.c_str(),
             (unsigned)(kDhcpTimeoutUs / 1000000));
    FailConnect(WifiConnectError::kDhcp, 0);
}

void EnsureDhcpTimer() {
    if (s_dhcp_timer != nullptr) return;
    esp_timer_create_args_t args = {};
    args.callback = &DhcpTimeoutCb;
    args.dispatch_method = ESP_TIMER_TASK;
    args.name = "wifi_dhcp";
    esp_err_t e = esp_timer_create(&args, &s_dhcp_timer);
    if (e != ESP_OK) {
        s_dhcp_timer = nullptr;
        ESP_LOGW(TAG, "DHCP 超时定时器创建失败: %s（退化为无超时判定）", esp_err_to_name(e));
    }
}

void FillStaIp(WifiStatusSnapshot* snap) {
    if (s_sta_netif == nullptr) return;
    esp_netif_ip_info_t ip = {};
    if (esp_netif_get_ip_info(s_sta_netif, &ip) == ESP_OK && ip.ip.addr != 0) {
        snprintf(snap->ip, sizeof(snap->ip), IPSTR, IP2STR(&ip.ip));
        snprintf(snap->netmask, sizeof(snap->netmask), IPSTR, IP2STR(&ip.netmask));
    }
}

/// 把凭据写进驱动配置（不发起连接、不落库）。调用方持锁。
esp_err_t ApplyDriverConfig(const std::string& ssid, const std::string& pass) {
    wifi_config_t wc = {};
    memcpy(wc.sta.ssid, ssid.data(), ssid.size() > 32 ? 32 : ssid.size());
    memcpy(wc.sta.password, pass.data(), pass.size() > 63 ? 63 : pass.size());
    wc.sta.threshold.authmode = pass.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
    wc.sta.pmf_cfg.capable = true;
    wc.sta.pmf_cfg.required = false;
    return esp_wifi_set_config(WIFI_IF_STA, &wc);
}

/// 用给定凭据发起 STA 连接（**不落库**；已保存路径与用户路径共用）。调用方持锁。
esp_err_t StartSta(const std::string& ssid, const std::string& pass) {
    // 模式在 Start() 里已统一设为 APSTA（扫描需要 STA 接口使能）
    esp_err_t err = ApplyDriverConfig(ssid, pass);
    if (err != ESP_OK) return err;
    s_sta_running = true;
    s_retry = 0;
    s_user_disconnected = false;   // 用户主动连接 = 解除"手动断开"状态
    s_associated = false;
    StopDhcpTimer();
    SetState(WifiStaState::kConnecting);
    err = esp_wifi_connect();
    ESP_LOGI(TAG, "STA 连接已发起: SSID=\"%s\" 密码%s", ssid.c_str(),
             pass.empty() ? "为空（开放网络）" : "已设置");
    return err;
}

void StopSta() {
    s_sta_running = false;
    s_retry = 0;
    StopDhcpTimer();
    s_associated = false;
    s_connect_pending = false;        // 进行中的用户连接一并作废（密码不保留）
    s_connect_password.clear();
    esp_wifi_disconnect();
    // 保持 APSTA 模式：STA 接口留着，WiFi 配置页才能继续扫描
    wifi_config_t empty = {};
    esp_wifi_set_config(WIFI_IF_STA, &empty);
    ESP_LOGI(TAG, "已断开路由器（AP 与扫描仍可用）");
}

/// 用户发起的那次连接结束（失败/取消）后的收尾：有已保存网络 → 恢复其驱动配置、后台自动连回；
/// 没有 → 回到仅热点。调用方不持锁。
void FinishUserAttempt() {
    Lock();
    s_cand_index = 0;
    s_associated = false;
    if (s_candidates.empty()) {
        s_sta_running = false;
        s_retry = 0;
        esp_wifi_disconnect();          // 可能停在"已关联无 IP"（dhcp 超时）状态
        wifi_config_t empty = {};
        esp_wifi_set_config(WIFI_IF_STA, &empty);
        SetState(WifiStaState::kIdle);
        Unlock();
        ESP_LOGI(TAG, "没有已保存的网络 → 回到仅热点模式（AP 与抽奖不受影响）");
        return;
    }
    const WifiSavedNetwork head = s_candidates.front();
    s_retry = 1;                        // 退避任务 1 秒后自动连回
    esp_wifi_disconnect();              // 若仍关联着失败的目标，先断开再换配置
    esp_err_t e = ApplyDriverConfig(head.ssid, head.password);
    SetState(WifiStaState::kDisconnected);
    Unlock();
    ESP_LOGI(TAG, "保留已保存的 WiFi「%s」，后台将自动重连（%s）", head.ssid.c_str(),
             esp_err_to_name(e));
}

/// 用户发起的连接判负：冻结结果（保留 target 供界面命名），**不保存凭据**。调用方不持锁。
void FailConnect(WifiConnectError kind, int reason) {
    Lock();
    s_connect_pending = false;
    s_connect_password.clear();
    s_connect_error = kind;
    s_connect_reason = reason;
    StopDhcpTimer();
    const std::string target = s_connect_target;
    Unlock();
    ESP_LOGW(TAG, "连接「%s」失败: %s (reason=%d)；凭据未保存", target.c_str(),
             WifiConnectErrorName(kind), reason);
    FinishUserAttempt();
}

/// 连上（拿到 IP）后把凭据落盘。**必须在主线程**（Settings 归主线程所有），
/// 由 GOT_IP 事件经 Application::Schedule 投递过来。
void CommitConnectedCredentials(const std::string& ssid, const std::string& password) {
    auto& s = Settings::GetInstance();
    Lock();
    LoadCandidates();
    WifiSavedAdd(&s_candidates, ssid, password);   // 最近使用排最前 / 同名覆盖密码
    const size_t count = s_candidates.size();
    const std::string list_json = WifiSavedListToJsonInternal(s_candidates);
    Unlock();
    s.set_wifi_list(list_json);
    s.set_wifi_ssid(ssid);
    s.set_wifi_pass(password);
    if (!s.SaveSync()) {
        ESP_LOGW(TAG, "WiFi 凭据落盘失败（NVS 写入异常）；本次连接保持，重启后需重配");
    } else {
        ESP_LOGI(TAG, "WiFi 凭据已保存: %s（共 %zu 个已保存网络）", ssid.c_str(), count);
    }
}

/// 热点当前的客户端数；查询失败（非 AP 模式 / WiFi 未起）返回 -1。调用方不持锁。
int ApClientCount() {
    wifi_sta_list_t stas = {};
    if (esp_wifi_ap_get_sta_list(&stas) != ESP_OK) return -1;
    return (int)stas.num;
}

/// 热点有客户端 → 睡一个让路间隔并返回 true（调用方据此跳过本轮重连）；否则返回 false。
/// *logged 保证一次连续推迟只打一条日志。
bool WaitIfApBusy(bool* logged) {
    const int defer_ms = WifiRetryDeferMs(false, ApClientCount());
    if (defer_ms <= 0) return false;
    if (!*logged) {
        ESP_LOGI(TAG, "热点上有客户端，后台重连推迟（每 %d 秒复查，客户端离开后恢复）", defer_ms / 1000);
        *logged = true;
    }
    vTaskDelay(pdMS_TO_TICKS(defer_ms));
    return true;
}

// 指数退避重连任务：连不上不刷屏、不阻塞任何人
//
// 热点让路（2026-11-28 移植自 esp32-dmx-relay，策略 WifiRetryDeferMs）：esp_wifi_connect() 未固定 BSSID
// 时会先扫全信道，这段时间 AP 不广播 beacon —— 正连着热点的手机网页卡死/断开；退避重连周而复始，
// 就是现场说的"热点反复消失"。所以**后台**重连在 AP 有客户端时推迟，客户端一离开就恢复且不重等退避；
// 用户发起的连接（ConnectTo / reconnect）不等 —— 他们正在等结果。
void RetryTask(void*) {
    bool backoff_done = false;   // 本轮退避已等完（被热点客户端推迟后只做 5s 复查，不重等退避）
    bool defer_logged = false;   // 一次推迟只打一条日志
    while (true) {
        if (!backoff_done) vTaskDelay(pdMS_TO_TICKS(1000));
        if (!s_sta_running) { backoff_done = false; continue; }
        if (s_user_disconnected) { backoff_done = false; continue; }   // 用户主动断开：不许自动连回来
        wifi_ap_record_t ap = {};
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            s_retry = 0;
            backoff_done = false;
            defer_logged = false;
            continue;   // 已连上
        }
        if (s_retry == 0) { backoff_done = false; continue; }   // 未处于失败态
        Lock();
        const bool user_pending = s_connect_pending;
        // 候选列表会在主线程被重赋值（连上落盘 / 重排 / 删除）：**按值拷贝**，不在锁外持有引用
        const size_t cand_count = s_candidates.size();
        const WifiSavedNetwork current =
            (s_cand_index < cand_count) ? s_candidates[s_cand_index] : WifiSavedNetwork{};
        Unlock();
        if (!user_pending && WaitIfApBusy(&defer_logged)) {
            backoff_done = true;
            continue;
        }
        defer_logged = false;
        int delay_s = WifiBackoffMs(s_retry) / 1000;
        // 同一网络试满 3 次仍失败 → 换下一个已保存网络（多店铺/多 SSID 场景）。
        // 用户发起的连接不换网络：它有自己的判负策略（WifiUserAttemptShouldFail）。
        if (s_retry > 3 && !user_pending && cand_count > 1) {
            Lock();
            s_cand_index = (s_cand_index + 1) % s_candidates.size();
            const WifiSavedNetwork next = s_candidates[s_cand_index];
            Unlock();
            s_retry = 1;
            ESP_LOGW(TAG, "换用下一个已保存网络：\"%s\"", next.ssid.c_str());
            ApplyDriverConfig(next.ssid, next.password);
            SetState(WifiStaState::kConnecting);
            esp_wifi_connect();
            backoff_done = false;
            continue;
        }
        if (!backoff_done) {
            ESP_LOGW(TAG, "STA 重连（第 %d 次，%d s 后，当前 \"%s\"）", s_retry, delay_s,
                     user_pending ? s_connect_target.c_str() : current.ssid.c_str());
            vTaskDelay(pdMS_TO_TICKS(WifiBackoffMs(s_retry)));
        }
        backoff_done = false;
        if (!s_sta_running) continue;
        // 等退避的这段时间热点可能有客户端连上来：发起前再看一眼
        if (!user_pending && WaitIfApBusy(&defer_logged)) {
            backoff_done = true;
            continue;
        }
        // 发起前置 kConnecting：让"连接中"状态真实，扫描/新连接的白名单才可靠
        SetState(WifiStaState::kConnecting);
        esp_wifi_connect();
    }
}

void StaEventHandler(void*, esp_event_base_t base, int32_t id, void* data) {
    if (base == WIFI_EVENT) {
        switch (id) {
            case WIFI_EVENT_STA_START:
                esp_wifi_connect();
                break;
            case WIFI_EVENT_STA_CONNECTED:
                ESP_LOGI(TAG, "STA 已关联 AP，等待 DHCP…");
                Lock();
                s_associated = true;
                if (s_dhcp_timer != nullptr) {
                    esp_timer_start_once(s_dhcp_timer, kDhcpTimeoutUs);
                }
                Unlock();
                break;
            case WIFI_EVENT_STA_DISCONNECTED: {
                auto* d = static_cast<wifi_event_sta_disconnected_t*>(data);
                s_last_reason = d ? d->reason : 0;
                Lock();
                const bool was_associated = s_associated;
                s_associated = false;
                StopDhcpTimer();
                // ---- 用户发起的连接：认证失败立即判负，其它原因最多试 3 次 ----
                if (s_connect_pending) {
                    ++s_retry;
                    const bool auth = IsWifiAuthFailure(s_last_reason);
                    if (WifiUserAttemptShouldFail(s_retry, auth)) {
                        const WifiConnectError kind =
                            ClassifyWifiDisconnect(s_last_reason, was_associated);
                        Unlock();
                        FailConnect(kind, s_last_reason);
                        break;
                    }
                    ESP_LOGW(TAG, "连接「%s」未成功（reason=%u），%d 秒后重试（第 %d/%d 次）",
                             s_connect_target.c_str(), (unsigned)s_last_reason,
                             WifiBackoffMs(s_retry) / 1000, s_retry, kWifiUserConnectAttempts);
                    SetState(WifiStaState::kDisconnected);   // 等退避任务重试
                    Unlock();
                    break;
                }
                Unlock();
                if (s_user_disconnected) {
                    // 用户主动断开：保持空闲、不累计退避、**不自动重连**
                    s_retry = 0;
                    SetState(WifiStaState::kIdle);
                    ESP_LOGI(TAG, "STA 已按用户要求断开（凭据保留，可随时重连）");
                    break;
                }
                if (s_retry < 100) ++s_retry;
                SetState(WifiStaState::kDisconnected);
                ESP_LOGW(TAG, "STA 断开（reason=%u）；AP 与抽奖不受影响，后台按退避重连",
                         (unsigned)s_last_reason);
                break;
            }
            case WIFI_EVENT_SCAN_DONE: {
                // ⚠ 同步 Scan() 也会收到本事件：它不是我们发起的异步扫描时，
                // **绝不能调用 get_ap_records**（会把同步路径的结果抢走 → 永远 0 个网络）。
                Lock();
                if (!s_scan_async_pending) {
                    s_scan_running = false;
                    WiFiApState();   // 同步扫描的事件：按驱动事实对齐（已连接不能被打回 kIdle）
                    Unlock();
                    break;
                }
                s_scan_async_pending = false;
                uint16_t n = 0;
                esp_wifi_scan_get_ap_num(&n);
                if (n > 32) n = 32;
                std::vector<wifi_ap_record_t> recs(n);
                s_scan_cache.clear();
                s_scan_error.clear();
                if (n > 0) {
                    if (esp_wifi_scan_get_ap_records(&n, recs.data()) == ESP_OK) {
                        for (uint16_t i = 0; i < n; ++i) {
                            WifiScanEntry e;
                            e.ssid = reinterpret_cast<const char*>(recs[i].ssid);
                            e.rssi = recs[i].rssi;
                            e.secure = recs[i].authmode != WIFI_AUTH_OPEN;
                            if (!e.ssid.empty()) s_scan_cache.push_back(std::move(e));
                        }
                        // 信号强 → 弱（与同步 Scan 一致）
                        std::sort(s_scan_cache.begin(), s_scan_cache.end(),
                                  [](const WifiScanEntry& a, const WifiScanEntry& b) {
                                      return a.rssi > b.rssi;
                                  });
                    } else {
                        s_scan_error = "读取扫描结果失败";
                    }
                }
                s_scan_running = false;
                s_scan_ready = true;
                SetState(WifiStaStateAfterScan(s_scan_state_before));
                WiFiApState();
                Unlock();
                ESP_LOGI(TAG, "异步扫描完成：%zu 个网络", s_scan_cache.size());
                break;
            }
            case WIFI_EVENT_AP_STACONNECTED:
                ESP_LOGI(TAG, "有客户端连上本机 AP");
                break;
            case WIFI_EVENT_AP_STADISCONNECTED:
                ESP_LOGI(TAG, "客户端离开本机 AP");
                break;
            default:
                break;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        auto* e = static_cast<ip_event_got_ip_t*>(data);
        s_retry = 0;
        SetState(WifiStaState::kConnected);
        ESP_LOGI(TAG, "STA 拿到 IP: " IPSTR "（网关 " IPSTR "）", IP2STR(&e->ip_info.ip),
                 IP2STR(&e->ip_info.gw));
        // 有网了 → 立刻重新发起 SNTP（否则要等默认 1 小时的重试间隔）
        s_last_reason = 0;   // 已连上，清掉上次失败原因（否则界面一直显示旧错误）
        TimeSource::GetInstance().KickSntp();
        Lock();
        StopDhcpTimer();
        s_associated = false;
        bool commit = false;
        std::string ssid, pass;
        if (s_connect_pending) {
            // 用户发起的连接拿到 IP = 成功 → **这时才落盘**（错密码永远不会被保存）
            wifi_ap_record_t ap = {};
            commit = esp_wifi_sta_get_ap_info(&ap) == ESP_OK &&
                     s_connect_target == reinterpret_cast<const char*>(ap.ssid);
            if (commit) {
                ssid = s_connect_target;
                pass = s_connect_password;
            }
            s_connect_pending = false;
            s_connect_password.clear();
            s_connect_target.clear();
            s_connect_error = WifiConnectError::kNone;
            s_connect_reason = 0;
        }
        Unlock();
        if (commit) {
            ESP_LOGI(TAG, "连接「%s」成功，保存凭据", ssid.c_str());
            Application::GetInstance().Schedule(
                [ssid, pass]() { CommitConnectedCredentials(ssid, pass); });
        }
    }
}

void RegisterHandlersOnce() {
    if (s_handlers_registered) return;
    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &StaEventHandler, nullptr,
                                        nullptr);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &StaEventHandler, nullptr,
                                        nullptr);
    s_handlers_registered = true;
}



/// 当前生效的 AP 密码：Settings 有值且合法 → 用它；否则用默认 kApPass。
std::string ApPasswordEffective() {
    const std::string& custom = Settings::GetInstance().ap_pass();
    if (!custom.empty() && ValidateApPassword(custom).empty()) return custom;
    return kApPass;
}

/// 应用 Settings 里的 IP 配置：ip_mode==1 → 停 DHCP 客户端 + 设静态 IP；否则保持/恢复 DHCP。
/// **降级不 abort**：任何失败只记日志，AP 与抽奖不受影响。
void ApplyStoredIpConfig() {
    if (s_sta_netif == nullptr) return;
    auto& s = Settings::GetInstance();
    if (s.ip_mode() != 1) {
        esp_err_t e = esp_netif_dhcpc_start(s_sta_netif);   // 已是 DHCP 时返回错误，忽略
        ESP_LOGI(TAG, "IP 模式: DHCP（%s）", esp_err_to_name(e));
        return;
    }
    uint32_t ip = 0, mask = 0, gw = 0;
    if (!ParseIpv4(s.static_ip(), &ip) || !ParseIpv4(s.static_mask(), &mask) ||
        !ParseIpv4(s.static_gw(), &gw)) {
        ESP_LOGW(TAG, "静态 IP 配置非法/不完整，已回退 DHCP（热点可用，可进来改）");
        esp_netif_dhcpc_start(s_sta_netif);
        return;
    }
    esp_netif_dhcpc_stop(s_sta_netif);
    // ⚠ 字节序：ParseIpv4 返回的是"大端数值"（192.168.0.252 → 0xC0A800FC），
    // 而 esp_netif_ip_info_t 用的是 lwIP 内部序 —— 直接赋 .addr 会写成 252.0.168.192
    // （真机实测：静态 IP 显示为反序，若非热点兜底就会失联）。
    // 因此必须用 IP4_ADDR 按八位组赋值（内部自动 htonl）。
    esp_netif_ip_info_t info = {};
    IP4_ADDR(&info.ip, (ip >> 24) & 0xFF, (ip >> 16) & 0xFF, (ip >> 8) & 0xFF, ip & 0xFF);
    IP4_ADDR(&info.netmask, (mask >> 24) & 0xFF, (mask >> 16) & 0xFF, (mask >> 8) & 0xFF,
             mask & 0xFF);
    IP4_ADDR(&info.gw, (gw >> 24) & 0xFF, (gw >> 16) & 0xFF, (gw >> 8) & 0xFF, gw & 0xFF);
    esp_err_t e = esp_netif_set_ip_info(s_sta_netif, &info);
    ESP_LOGI(TAG, "IP 模式: 静态 %s / %s / gw %s（%s）", s.static_ip().c_str(),
             s.static_mask().c_str(), s.static_gw().c_str(), esp_err_to_name(e));
}

}  // namespace

namespace wifi_manager {

bool IsUp() { return s_up; }

WifiStatusSnapshot Status() {
    WifiStatusSnapshot snap{};
    auto& s = Settings::GetInstance();
    const std::string& ssid = s.wifi_ssid();
    snap.configured = !ssid.empty();
    snprintf(snap.ssid, sizeof(snap.ssid), "%s", ssid.c_str());
    // 对外语义 = 是否配置了路由器（驱动内部恒为 APSTA 以便扫描，属实现细节）
    snap.mode_is_apsta = snap.configured;
    snap.last_disconnect_reason = s_last_reason;
    snap.time_synced = TimeSource::GetInstance().IsSynced();

    // 本机热点信息（UI 必须能看到，否则用户会以为"AP 不见了"）
    snap.ap_up = s_up;
    if (s_up) {
        wifi_config_t apc = {};
        if (esp_wifi_get_config(WIFI_IF_AP, &apc) == ESP_OK) {
            snprintf(snap.ap_ssid, sizeof(snap.ap_ssid), "%s", (const char*)apc.ap.ssid);
        }
        uint8_t primary = 0;
        wifi_second_chan_t second = WIFI_SECOND_CHAN_NONE;
        if (esp_wifi_get_channel(&primary, &second) == ESP_OK) snap.ap_channel = primary;
    }

    Lock();
    WiFiApState();
    wifi_ap_record_t ap = {};
    if (s_sta_running && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        snap.sta_connected = true;
        snap.rssi = (int8_t)ap.rssi;
        // 已连接时以**驱动事实**为准（Settings 的 wifi_ssid 要等主线程落盘才更新；
        // 前端靠 ssid===目标 判定本次连接成功，读 Settings 会让首次配网的成功被延迟几秒）
        snprintf(snap.ssid, sizeof(snap.ssid), "%s", reinterpret_cast<const char*>(ap.ssid));
        if (!snap.configured) snap.configured = true;   // 已连上就是"已配置"（对外语义）
    }
    snap.sta_state = (uint8_t)s_state;
    FillStaIp(&snap);
    // 用户发起的那次连接：进行中 / 目标 / 冻结的失败结果（**不含密码**）
    snap.connect_pending = s_connect_pending;
    snap.connect_error = (uint8_t)s_connect_error;
    snap.connect_error_reason = (int16_t)s_connect_reason;
    snprintf(snap.connect_target, sizeof(snap.connect_target), "%s", s_connect_target.c_str());
    wifi_sta_list_t list = {};
    if (esp_wifi_ap_get_sta_list(&list) == ESP_OK) {
        snap.ap_clients = (uint8_t)(list.num > 255 ? 255 : list.num);
    }
    Unlock();
    return snap;
}

bool Scan(std::vector<WifiScanEntry>* out, std::string* error) {
    if (!s_up) {
        if (error) *error = "WiFi 未启动";
        return false;
    }
    // 2026-12-03：已连接也允许扫描（用户要求"扫描不需要先断开"）。扫描 2~3 s 内射频离开工作信道，
    // 设备网络会短暂卡顿，连接保持；弱信号下偶发掉线由后台退避重连兜底。
    // ⚠ 已连接时扫描期间/结束都不改状态（否则页面显示掉线、还可能触发后台重连）—— 见 wifi_scan_policy。
    Lock();
    const WifiStaState st = s_state;
    if (!WifiStaCanScan(st)) {
        Unlock();
        if (error) *error = ScanRefusedText(st);
        ESP_LOGW(TAG, "拒绝扫描：当前状态 %s（正在连接/正在扫描）", WifiStaStateName(st));
        return false;
    }
    s_scan_state_before = st;
    s_scan_running = true;
    SetState(WifiStaStateDuringScan(st));
    wifi_scan_config_t cfg = {};
    cfg.show_hidden = false;
    esp_err_t err = esp_wifi_scan_start(&cfg, true);
    if (err != ESP_OK) {
        s_scan_running = false;
        SetState(WifiStaStateAfterScan(s_scan_state_before));
        Unlock();
        if (error) *error = std::string("扫描启动失败: ") + esp_err_to_name(err);
        return false;
    }
    uint16_t n = 0;
    esp_wifi_scan_get_ap_num(&n);
    if (n > 32) n = 32;
    std::vector<wifi_ap_record_t> recs(n);
    if (n > 0 && esp_wifi_scan_get_ap_records(&n, recs.data()) != ESP_OK) {
        s_scan_running = false;
        SetState(WifiStaStateAfterScan(s_scan_state_before));
        Unlock();
        if (error) *error = "读取扫描结果失败";
        return false;
    }
    s_scan_running = false;
    SetState(WifiStaStateAfterScan(s_scan_state_before));   // 已连接 → 保持 kConnected；其余回 kIdle
    WiFiApState();                                          // 用驱动事实兜底（扫描期间若真的掉线 → kDisconnected）
    Unlock();

    out->clear();
    for (uint16_t i = 0; i < n; ++i) {
        WifiScanEntry e;
        e.ssid = reinterpret_cast<const char*>(recs[i].ssid);
        if (e.ssid.empty()) continue;   // 隐藏 SSID
        bool dup = false;
        for (auto& x : *out) {
            if (x.ssid == e.ssid) {     // 同名多 AP：留信号强的
                if (recs[i].rssi > x.rssi) x.rssi = recs[i].rssi;
                dup = true;
                break;
            }
        }
        if (dup) continue;
        e.rssi = recs[i].rssi;
        e.secure = recs[i].authmode != WIFI_AUTH_OPEN;
        out->push_back(e);
    }
    for (size_t i = 1; i < out->size(); ++i) {   // 信号强→弱（插入排序，n 很小）
        WifiScanEntry key = (*out)[i];
        size_t j = i;
        while (j > 0 && (*out)[j - 1].rssi < key.rssi) {
            (*out)[j] = (*out)[j - 1];
            --j;
        }
        (*out)[j] = key;
    }
    return true;
}

bool ConnectTo(const std::string& ssid, const std::string& password, std::string* error) {
    std::string err = ValidateWifiCredentials(ssid, password);
    if (!err.empty()) {
        if (error) *error = err;
        return false;
    }
    if (!s_up) {
        if (error) *error = "WiFi 未启动";
        return false;
    }
    Lock();
    if (s_connect_pending) {
        const std::string cur = s_connect_target;
        Unlock();
        if (error) *error = "正在连接「" + cur + "」，请稍候";
        return false;
    }
    // 状态白名单与扫描同规：已连接 / 已有连接在途时拒绝（并发连接会互相打断，
    // 且在途连接的断开事件会被误判成这次的失败）。
    if (!WifiStaCanConnect(s_state)) {
        const WifiStaState st = s_state;
        wifi_ap_record_t ap = {};
        const bool conn = s_sta_running && esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
        std::string cur = conn ? reinterpret_cast<const char*>(ap.ssid) : std::string();
        Unlock();
        if (error) {
            *error = conn ? "当前已连接「" + cur + "」。更换网络请先「断开 WiFi 连接」"
                            "（凭据保留，新网络连不上会自动连回）"
                          : "正在连接中，请稍候再试";
        }
        ESP_LOGW(TAG, "拒绝连接「%s」：当前状态 %s", ssid.c_str(), WifiStaStateName(st));
        return false;
    }
    s_connect_pending = true;
    s_connect_target = ssid;
    s_connect_password = password;     // 仅内存，拿到 IP 才由主线程落盘
    s_connect_error = WifiConnectError::kNone;
    s_connect_reason = 0;
    s_last_reason = 0;
    const esp_err_t e = StartSta(ssid, password);
    if (e != ESP_OK) {
        // 发起即失败（驱动状态异常）：不留"进行中"，结果以接口错误为准；
        // 驱动配置要换回已保存网络，否则退避任务会拿失败目标的配置去重连
        s_connect_pending = false;
        s_connect_password.clear();
        s_connect_target.clear();
        SetState(WifiStaState::kIdle);
    }
    Unlock();
    if (e != ESP_OK) {
        FinishUserAttempt();
        if (error) *error = std::string("连接发起失败: ") + esp_err_to_name(e);
        return false;
    }
    ESP_LOGI(TAG, "用户请求连接「%s」（连上才保存；失败会给出分类与原因码）", ssid.c_str());
    return true;
}

bool CancelConnect() {
    Lock();
    const bool pending = s_connect_pending;
    const std::string target = s_connect_target;
    s_connect_pending = false;
    s_connect_password.clear();
    s_connect_error = WifiConnectError::kNone;
    s_connect_reason = 0;
    s_connect_target.clear();
    StopDhcpTimer();
    Unlock();
    if (!pending) {
        ESP_LOGI(TAG, "已清除上一次连接失败结果");
        return true;
    }
    ESP_LOGI(TAG, "用户取消连接「%s」", target.c_str());
    FinishUserAttempt();
    return true;
}

bool PromoteSaved(const std::string& ssid, std::string* error) {
    auto& s = Settings::GetInstance();
    Lock();
    LoadCandidates();                      // 以 Settings 为准（主线程）
    if (!WifiSavedPromote(&s_candidates, ssid)) {
        Unlock();
        if (error) *error = "该 WiFi 未保存";
        return false;
    }
    s.set_wifi_list(WifiSavedListToJsonInternal(s_candidates));
    s.set_wifi_ssid(s_candidates[0].ssid);
    s.set_wifi_pass(s_candidates[0].password);
    const bool ok = s.SaveSync();
    // 未连接、且没有用户连接在途、也不是用户主动断开 → 立即切到新首网络
    esp_err_t e = ESP_OK;
    bool applied = false;
    if (s_up && s_sta_running && !s_connect_pending && !s_user_disconnected &&
        !StaConnectedNow()) {
        e = StartSta(s_candidates[0].ssid, s_candidates[0].password);
        applied = (e == ESP_OK);
    }
    Unlock();
    if (applied) {
        ESP_LOGI(TAG, "已将「%s」设为最高优先级并发起连接", ssid.c_str());
    } else {
        ESP_LOGI(TAG, "已将「%s」设为最高优先级（%s）", ssid.c_str(),
                 e == ESP_OK ? "已连接或在途，下次重连/重启生效" : esp_err_to_name(e));
    }
    return ok;
}

std::vector<WifiSavedNetwork> SavedNetworks() {
    Lock();
    auto copy = s_candidates;
    Unlock();
    return copy;
}

bool RemoveSaved(int index) {
    auto& s = Settings::GetInstance();
    Lock();
    bool ok = WifiSavedRemove(&s_candidates, index);
    if (ok) {
        s.set_wifi_list(WifiSavedListToJsonInternal(s_candidates));
        if (s_candidates.empty()) {
            s.set_wifi_ssid("");
            s.set_wifi_pass("");
            s_cand_index = 0;
            if (s_up) StopSta();
        } else {
            s_cand_index = 0;
            // 兼容字段与列表首项保持一致（否则重启会拿旧密码去连新首网络）
            s.set_wifi_ssid(s_candidates[0].ssid);
            s.set_wifi_pass(s_candidates[0].password);
        }
        ok = s.SaveSync();
    }
    Unlock();
    ESP_LOGI(TAG, "删除已保存网络 index=%d: %s", index, ok ? "成功" : "失败");
    return ok;
}

bool ForgetSta() {
    auto& s = Settings::GetInstance();
    s.set_wifi_ssid("");
    s.set_wifi_pass("");
    s.set_wifi_list("");
    s_candidates.clear();
    s_cand_index = 0;
    bool ok = s.SaveSync();
    if (s_up) {
        Lock();
        StopSta();
        Unlock();
    }
    ESP_LOGI(TAG, "已忘记网络，回到 AP-only");
    return ok;
}

esp_err_t Start() {
    // ⚠️ 顺序不可乱（真机踩坑两次，均以 abort 形式暴露）
    esp_netif_init();
    esp_err_t el = esp_event_loop_create_default();
    if (el != ESP_OK && el != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "默认事件循环创建失败: %s（Web 不可用，抽奖照常）", esp_err_to_name(el));
        return el;
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.nvs_enable = false;   // 借鉴 page-player：驱动不写自己的 NVS 副本，省 flash 写入
    esp_err_t err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_init 失败: %s（Web 不可用，抽奖照常）", esp_err_to_name(err));
        return err;
    }

    s_ap_netif = esp_netif_create_default_wifi_ap();
    if (s_ap_netif == nullptr) {
        ESP_LOGE(TAG, "创建 AP netif 失败（Web 不可用，抽奖照常）");
        return ESP_FAIL;
    }
    // ⚠️ 即使不连路由器也要建 STA netif：否则 AP-only 下 esp_wifi_scan_start 返回
    // ESP_FAIL，"先扫描再选网络"的配置流程直接不可用（真机踩坑）。
    s_sta_netif = esp_netif_create_default_wifi_sta();
    if (s_sta_netif == nullptr) {
        ESP_LOGW(TAG, "创建 STA netif 失败：WiFi 扫描将不可用（连接照常可试）");
    }
    RegisterHandlersOnce();
    if (s_lock == nullptr) s_lock = xSemaphoreCreateMutex();
    EnsureDhcpTimer();

    // AP 配置：默认 SSID 用 MAC 后缀避免多台同名；用户可在 WiFi 页自定义（学习 artnet）
    uint8_t mac[6] = {};
    esp_wifi_get_mac(WIFI_IF_AP, mac);
    char ap_ssid[32];
    const std::string custom_ap = Settings::GetInstance().ap_ssid();
    if (!custom_ap.empty() && ValidateApSsid(custom_ap).empty()) {
        snprintf(ap_ssid, sizeof(ap_ssid), "%s", custom_ap.c_str());
    } else {
        if (!custom_ap.empty()) {
            ESP_LOGW(TAG, "自定义热点名非法，已回退默认名");
        }
        snprintf(ap_ssid, sizeof(ap_ssid), "lucky-page-%02X%02X", mac[4], mac[5]);
    }

    const std::string ap_pass = ApPasswordEffective();
    wifi_config_t apc = {};
    memcpy(apc.ap.ssid, ap_ssid, strlen(ap_ssid));
    apc.ap.ssid_len = strlen(ap_ssid);
    memcpy(apc.ap.password, ap_pass.data(), ap_pass.size());
    // ⚠️ 信道必须为 0（自动跟随 STA 信道）——借鉴 page-player：
    // 写死信道在 APSTA 下会因运行时信道切换导致 STA auth 失败（真机教训）
    apc.ap.channel = 0;
    // 同时接入上限取 net_tuning::kApMaxClients（8）：必须 ≤ DHCP 地址池，net_tuning.h 有编译期断言 ——
    // 池满时 lwIP 会静默删除最旧租约，被踢掉 IP 的手机表现为"连着热点却打不开 192.168.4.1"
    apc.ap.max_connection = net_tuning::kApMaxClients;
    apc.ap.authmode = WIFI_AUTH_WPA_WPA2_PSK;

    auto& s = Settings::GetInstance();
    const WifiMode mode = WifiDecideMode(s.wifi_ssid());

    // 统一以 APSTA 起：AP 保证 Web 可用，STA 接口使能以便扫描（是否连接看是否配了 SSID）
    err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_set_mode(APSTA) 失败: %s，退回纯 AP", esp_err_to_name(err));
        err = esp_wifi_set_mode(WIFI_MODE_AP);
        if (err != ESP_OK) return err;
    }
    if ((err = esp_wifi_set_config(WIFI_IF_AP, &apc)) != ESP_OK ||
        (err = esp_wifi_start()) != ESP_OK) {
        ESP_LOGE(TAG, "AP 启动失败: %s（Web 不可用，抽奖照常）", esp_err_to_name(err));        return err;
    }
    s_up = true;
    // 静态 IP / DHCP：启动时按 Settings 应用（学习 artnet 的静态 IP 配置）
    ApplyStoredIpConfig();
    // 把 DHCP 下发的 DNS 指向本机，客户端 captive portal（CNA）探测才会打到我们的 DNS
    // 否则手机不会自动弹配置页（借鉴 page-player wifi_board.cc）
    if (s_ap_netif != nullptr) {
        esp_netif_ip_info_t ip_info = {};
        IP4_ADDR(&ip_info.ip, 192, 168, 4, 1);
        IP4_ADDR(&ip_info.gw, 192, 168, 4, 1);
        IP4_ADDR(&ip_info.netmask, 255, 255, 255, 0);
        esp_netif_dhcps_stop(s_ap_netif);
        esp_netif_set_ip_info(s_ap_netif, &ip_info);
        ip4_addr_t dns_addr = {};
        IP4_ADDR(&dns_addr, 192, 168, 4, 1);
        esp_netif_dhcps_option(s_ap_netif, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER,
                               &dns_addr, sizeof(dns_addr));
        esp_netif_dhcps_start(s_ap_netif);
    }
    // 不省电（借鉴 page-player）：保证 HTTP/抽奖响应及时
    esp_wifi_set_ps(WIFI_PS_NONE);
    // 捕获门户 DNS：DHCP 已把客户端 DNS 指向本机，必须有服务在 53 端口应答，
    // 否则手机 CNA 探测解析失败 → 不自动弹配置页（真机问题 1）
    dns_server_start("192.168.4.1");
    ESP_LOGI(TAG, "AP 已启动: SSID=%s 密码=%s IP=192.168.4.1 模式=%s（信道自适应）", ap_ssid,
             Settings::GetInstance().ap_pass().empty() ? "默认" : "自定义（不打印，串口 wifi 可查）",
             WifiModeName(mode));

    // ---- 已保存网络：直接用列表首项连接（列表是唯一真源，不再回写兼容字段）----
    // ⚠ 原来这里走 ApplySta(wifi_ssid, wifi_pass)：删除首网络后 wifi_pass 仍是旧密码，
    //   重启时会把旧密码覆盖到新首网络上（真机会"删了一个网络后另一个也连不上"）。
    Lock();
    LoadCandidates();
    bool migrated = false;
    if (s_candidates.empty() && !s.wifi_ssid().empty()) {
        // 旧固件只有单网络字段（wifi_ssid/wifi_pass）：一次性迁入列表
        const WifiSavedNetwork legacy{s.wifi_ssid(), s.wifi_pass()};
        if (ValidateWifiCredentials(legacy.ssid, legacy.password).empty()) {
            s_candidates.push_back(legacy);
            s.set_wifi_list(WifiSavedListToJsonInternal(s_candidates));
            migrated = true;
            ESP_LOGI(TAG, "旧版单网络配置已迁入列表: %s", legacy.ssid.c_str());
        }
    }
    const bool has_saved = !s_candidates.empty();
    esp_err_t e2 = ESP_OK;
    if (has_saved) {
        if (xTaskCreate(RetryTask, "wifi_retry", 3072, nullptr, 4, &s_retry_task) != pdPASS) {
            ESP_LOGW(TAG, "重连任务创建失败（不影响 AP 与抽奖）");
        }
        e2 = StartSta(s_candidates.front().ssid, s_candidates.front().password);
    }
    Unlock();
    if (migrated) s.SaveSync();
    if (has_saved && e2 != ESP_OK) {
        ESP_LOGW(TAG, "STA 启动失败: %s（保持 AP-only，后台按退避重试）", esp_err_to_name(e2));
    }
    return ESP_OK;
}

// ============================================================================
// 学习 artnet 的进阶能力：异步扫描 / 显式断开 / 改热点名 / 静态 IP
// ============================================================================

bool StartAsyncScan(std::string* error) {
    Lock();
    if (s_scan_running) {          // 幂等：已在扫描就直接返回，避免堆叠
        Unlock();
        return true;
    }
    WifiStaState st = s_state;
    if (!WifiStaCanScan(st)) {
        Unlock();
        if (error) *error = ScanRefusedText(st);
        ESP_LOGW(TAG, "拒绝扫描：当前状态 %s（正在连接/正在扫描）", WifiStaStateName(st));
        return false;
    }
    s_scan_state_before = st;
    s_scan_running = true;
    s_scan_ready = false;
    s_scan_async_pending = true;   // 只有"我们发起的异步扫描"才在 SCAN_DONE 里取结果
    s_scan_cache.clear();
    s_scan_error.clear();
    SetState(WifiStaStateDuringScan(st));   // 已连接 → 保持 kConnected
    wifi_scan_config_t cfg = {};
    cfg.show_hidden = false;
    esp_err_t err = esp_wifi_scan_start(&cfg, false);   // false = 非阻塞（结果走 SCAN_DONE）
    if (err != ESP_OK) {
        s_scan_running = false;
        SetState(WifiStaStateAfterScan(s_scan_state_before));
        Unlock();
        if (error) *error = std::string("扫描启动失败: ") + esp_err_to_name(err);
        return false;
    }
    Unlock();
    ESP_LOGI(TAG, "异步扫描已启动（界面轮询 GET /api/wifi/scan 取结果）");
    return true;
}

bool PollScan(std::vector<WifiScanEntry>* out, bool* running, std::string* error) {
    if (running) *running = false;
    Lock();
    if (s_scan_running) {
        if (running) *running = true;
        Unlock();
        return true;                       // 仍在扫描
    }
    if (!s_scan_ready) {
        Unlock();
        if (error) *error = "尚未发起扫描";
        return false;
    }
    if (out) *out = s_scan_cache;
    if (error) *error = s_scan_error;
    s_scan_ready = false;                  // 取走即清（下次扫描重新置位）
    Unlock();
    return true;
}

bool DisconnectSta(std::string* error) {
    Lock();
    s_user_disconnected = true;            // 关键：退避任务不再自动连回来
    s_retry = 0;
    StopDhcpTimer();
    // 进行中的用户连接一并作废（否则它的判负结果会覆盖"已断开"的状态）
    s_connect_pending = false;
    s_connect_password.clear();
    esp_err_t err = esp_wifi_disconnect();
    SetState(WifiStaState::kIdle);
    Unlock();
    if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_CONNECT) {
        if (error) *error = std::string("断开失败: ") + esp_err_to_name(err);
        return false;
    }
    ESP_LOGI(TAG, "已按用户要求断开 STA（凭据保留；串口 wifi on 或页面「连接」可恢复）");
    return true;
}

bool ReconnectSta(std::string* error) {
    auto saved = SavedNetworks();
    if (saved.empty()) {
        if (error) *error = "没有已保存的网络，请先扫描并连接一个";
        return false;
    }
    Lock();
    esp_err_t e = StartSta(saved[0].ssid, saved[0].password);   // 凭据已保存，不再回写
    Unlock();
    if (e != ESP_OK) {
        if (error) *error = std::string("重连发起失败: ") + esp_err_to_name(e);
        return false;
    }
    return true;
}

bool SetApSsid(const std::string& ssid, std::string* error) {
    auto& s = Settings::GetInstance();
    std::string target = ssid;
    if (target.empty()) {
        // 传空串 = **复原默认名**（MAC 后缀）——UI 的「复原」按钮用它
        uint8_t mac[6] = {};
        esp_wifi_get_mac(WIFI_IF_AP, mac);
        char def[32];
        snprintf(def, sizeof(def), "lucky-page-%02X%02X", mac[4], mac[5]);
        target = def;
        s.set_ap_ssid("");                 // 清掉自定义（启动时回默认名）
    } else {
        std::string verr = ValidateApSsid(target);
        if (!verr.empty()) {
            if (error) *error = verr;
            return false;
        }
        s.set_ap_ssid(target);
    }
    s.SaveSync();
    if (!s_up) return true;                // 还没起来：下次启动生效
    // 立即生效（保留密码/信道/连接数；信道必须保持 0=自适应）
    Lock();
    wifi_config_t apc = {};
    esp_wifi_get_config(WIFI_IF_AP, &apc);
    memset(apc.ap.ssid, 0, sizeof(apc.ap.ssid));
    memcpy(apc.ap.ssid, target.data(), target.size());
    apc.ap.ssid_len = target.size();
    apc.ap.channel = 0;
    esp_err_t err = esp_wifi_set_config(WIFI_IF_AP, &apc);
    Unlock();
    if (err != ESP_OK) {
        if (error) *error = std::string("热点改名失败: ") + esp_err_to_name(err);
        return false;
    }
    ESP_LOGI(TAG, "热点名已改为 \"%s\"（已连接的客户端需重连）", target.c_str());
    return true;
}

bool SetApPassword(const std::string& pass, std::string* error) {
    auto& s = Settings::GetInstance();
    std::string target;
    if (pass.empty()) {
        s.set_ap_pass("");                 // 复原默认密码
        target = kApPass;
    } else {
        std::string verr = ValidateApPassword(pass);
        if (!verr.empty()) {
            if (error) *error = verr;
            return false;
        }
        s.set_ap_pass(pass);
        target = pass;
    }
    s.SaveSync();
    if (!s_up) return true;                // 还没起来：下次启动生效
    // 立即生效：保留 SSID 与信道（必须 0=自适应），只换密码与认证方式
    Lock();
    wifi_config_t apc = {};
    esp_wifi_get_config(WIFI_IF_AP, &apc);
    memset(apc.ap.password, 0, sizeof(apc.ap.password));
    memcpy(apc.ap.password, target.data(), target.size());
    apc.ap.authmode = WIFI_AUTH_WPA_WPA2_PSK;
    apc.ap.channel = 0;
    esp_err_t err = esp_wifi_set_config(WIFI_IF_AP, &apc);
    Unlock();
    if (err != ESP_OK) {
        if (error) *error = std::string("热点密码设置失败: ") + esp_err_to_name(err);
        return false;
    }
    ESP_LOGI(TAG, "热点密码已更新（%s）；已连接热点的客户端需用新密码重连",
             pass.empty() ? "复原为默认" : "自定义");
    return true;
}

std::string ApPasswordForConsole() {
    // 优先读**驱动当前生效**的配置（而不是 Settings）——这样"改完是否真的应用上"
    // 可以用串口一眼验证（Settings 里有值 ≠ 驱动接受了）。
    if (s_up) {
        Lock();
        wifi_config_t apc = {};
        esp_err_t e = esp_wifi_get_config(WIFI_IF_AP, &apc);
        Unlock();
        if (e == ESP_OK && apc.ap.password[0] != 0) {
            return std::string(reinterpret_cast<const char*>(apc.ap.password));
        }
    }
    return ApPasswordEffective();
}

bool SetStaticIp(const std::string& ip, const std::string& mask, const std::string& gw,
                 std::string* error) {
    std::string verr = ValidateStaticIp(ip, mask, gw);
    if (!verr.empty()) {
        if (error) *error = verr;
        return false;
    }
    auto& s = Settings::GetInstance();
    s.set_ip_mode(1);
    s.set_static_ip(ip);
    s.set_static_mask(mask);
    s.set_static_gw(gw);
    s.SaveSync();
    ApplyStoredIpConfig();
    ESP_LOGI(TAG, "已切换静态 IP %s/%s gw %s（配错也不会丢热点，可连 AP 进来改）", ip.c_str(),
             mask.c_str(), gw.c_str());
    return true;
}

bool IsUserDisconnected() { return s_user_disconnected; }

bool UseDhcp(std::string* error) {
    (void)error;
    auto& s = Settings::GetInstance();
    s.set_ip_mode(0);
    s.SaveSync();
    ApplyStoredIpConfig();
    ESP_LOGI(TAG, "已切回 DHCP（重启后仍然生效）");
    return true;
}

}  // namespace wifi_manager

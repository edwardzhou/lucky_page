#include "wifi/dns_server.h"

#include <cstring>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "sdkconfig.h"
#include "wifi/dns_response.h"

#define TAG "CaptiveDns"

namespace {
// 收包/应答缓冲上限：客户端查询一般 ≤ 512 字节，超出直接丢弃而不是截断
constexpr int kMaxDnsPacket = 512;

int s_sock = -1;
volatile bool s_running = false;
TaskHandle_t s_task = nullptr;
uint8_t s_answer_ip[4] = {192, 168, 4, 1};   // 网络序：A 记录的 RDLENGTH 数据原样拷贝

void DnsTask(void*) {
    // 查询与应答各用独立缓冲：应答由 BuildDnsResponse 从头构造，不再在查询报文尾部就地追加
    uint8_t query[kMaxDnsPacket];
    uint8_t reply[kMaxDnsPacket];
    while (s_running) {
        struct sockaddr_in from = {};
        socklen_t from_len = sizeof(from);
        const int n = recvfrom(s_sock, query, sizeof(query), 0, (struct sockaddr*)&from, &from_len);
        if (n <= 0) continue;   // 1 秒收包超时或临时错误：回到循环顶部检查 s_running
        if (!s_running) break;

        // 所有域名都解析到热点网关（192.168.4.1），手机的系统连通性探测才会打到本机、弹配网页。
        // 不打每包日志：手机一次探测会连发多个查询，115200 串口刷日志本身就会拖慢应答。
        const int reply_len = BuildDnsResponse(query, n, reply, sizeof(reply), s_answer_ip);
        if (reply_len > 0) {
            sendto(s_sock, reply, reply_len, 0, (struct sockaddr*)&from, from_len);
        }
    }
    s_task = nullptr;
    vTaskDelete(nullptr);
}

}  // namespace

esp_err_t dns_server_start(const char* ap_ip) {
    if (s_running) return ESP_OK;
    s_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s_sock < 0) {
        ESP_LOGE(TAG, "创建 socket 失败");
        return ESP_FAIL;
    }

    // 1 秒收包超时：让任务周期性检查 s_running，Stop() 不必强行关闭正在 recvfrom 的 fd
    struct timeval timeout;
    timeout.tv_sec = 1;
    timeout.tv_usec = 0;
    setsockopt(s_sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(53);
    if (bind(s_sock, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        ESP_LOGE(TAG, "绑定 53 端口失败（手机不会自动弹配置页）");
        close(s_sock);
        s_sock = -1;
        return ESP_FAIL;
    }
    struct in_addr answer = {};
    inet_aton(ap_ip, &answer);
    memcpy(s_answer_ip, &answer.s_addr, 4);

    s_running = true;
    if (xTaskCreate(DnsTask, "captive_dns", 3072, nullptr, 5, &s_task) != pdPASS) {
        s_running = false;
        close(s_sock);
        s_sock = -1;
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "捕获门户 DNS 已启动：所有域名 → %s", ap_ip);
    return ESP_OK;
}

void dns_server_stop() {
    if (!s_running) return;
    s_running = false;
    // 等任务在 1 秒收包超时后自行退出（最多 2 秒）再关 fd：
    // 关闭别的任务正在 recvfrom 的 fd 属于未定义行为（lwIP 上可能访问已释放的 socket）
    for (int i = 0; i < 20 && s_task != nullptr; ++i) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    s_task = nullptr;
    if (s_sock >= 0) {
        close(s_sock);
        s_sock = -1;
    }
}

bool dns_server_is_running() { return s_running; }

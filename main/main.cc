// lucky-page（幸运翻页机）— 程序入口
#include "esp_log.h"

#include "application.h"
#include "boards/board_config.h"

#define TAG "lucky-page"

extern "C" void console_cmd_start();

extern "C" void app_main(void) {
    ESP_LOGI(TAG, "==== lucky-page 幸运翻页机 ====");
    // 板型/引脚来自 boards/<板>/config.h（Kconfig BOARD_TYPE 选择），不要在这里写死某块板
    ESP_LOGI(TAG, "板型: %s（16MB Flash + 8MB Octal PSRAM）", LUCKY_BOARD_NAME);
    ESP_LOGI(TAG, "打印机: UART%d TX=G%d RX=G%d CTS=G%d（G43/44 禁用）", (int)PRINTER_UART_NUM,
             (int)PRINTER_TX_PIN, (int)PRINTER_RX_PIN, (int)PRINTER_FLOW_PIN);
    Application::GetInstance().Start();
    console_cmd_start();
}

#ifndef _BOARDS_BOARD_CONFIG_H_
#define _BOARDS_BOARD_CONFIG_H_

// 板型选择（Kconfig BOARD_TYPE，菜单「lucky-page → 开发板型号」）：
// 所有需要引脚的驱动层一律 include 本头文件，不要直接 include 某块板的 config.h。
#include "sdkconfig.h"

#if defined(CONFIG_BOARD_TYPE_ETH)
#include "boards/esp32s3_eth/config.h"
#define LUCKY_BOARD_NAME "esp32s3-eth"
#else
// 默认板型：ESP32-S3-N16R8 幸运翻页机（仅 WiFi）
#include "boards/esp32s3_lucky/config.h"
#define LUCKY_BOARD_NAME "esp32s3-n16r8"
#endif

#endif  // _BOARDS_BOARD_CONFIG_H_

# lucky-page main 组件
file(GLOB MOTION_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/motion/*.cc")
file(GLOB DMX_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/dmx512/*.cc")
file(GLOB PRINTER_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/printer/*.cc")
file(GLOB LOTTERY_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/lottery/*.cc")
file(GLOB WIFI_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/wifi/*.cc")
file(GLOB WEB_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/web/*.cc")
# 喇叭（I2S 欢迎音，2026-10-25）：speaker_service 是驱动层不上测试宿主，
# 纯逻辑 wav_data.cc 由 test_apps 单独收录
file(GLOB SPEAKER_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/speaker/*.cc")
# SD 卡服务（SPI，2026-10-28 移植自 dms-pager）
file(GLOB STORAGE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/storage/*.cc")
# 以太网服务（S3-ETH 板型 W5500 实现 / 其它板型为桩；2026-11-28 移植自 esp32-dmx-relay）
file(GLOB NETWORK_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/network/*.cc")
# 红外避障模块驱动（GPIO 中断 + 任务；2026-11-28）。纯逻辑 ir_pass_counter.cc 在根目录，由测试宿主单独收录
file(GLOB IR_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/ir/*.cc")
# VL53L0X TOF（2026-12-02）：驱动层 tof/*.cc（含 ST 平台层 vl53l0x_platform.cc + I2C 句柄 tof_i2c_bus.cc）；
# 纯逻辑 tof_fall_filter.cc 显式列在 SRCS。ST 官方 API 原文 vendor 在 tof/vl53l0x_api/（见其 README）
# ⚠ 新增 .cc 后必须 reconfigure（铁律 21）：IDF 先以脚本模式跑本文件提取依赖，CONFIGURE_DEPENDS 在该模式被拒绝，不能用
file(GLOB TOF_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/tof/*.cc")
file(GLOB TOF_API_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/tof/vl53l0x_api/core/src/*.cpp")
# ST 原文 GetGpioConfig 的 GpioFunctionality 在 switch 全覆盖后使用（default 分支置 Status、后续有 Status 守卫），
# GCC -Wmaybe-uninitialized 看不出相关性而误报；本项目把该警告当错误。不改 vendor 文件，只对这些文件放宽这一项。
# IDF 6.1 先以脚本模式跑一遍本文件提取依赖（CMAKE_BUILD_EARLY_EXPANSION=1），set_source_files_properties 不可脚本化，须守卫。
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    set_source_files_properties(${TOF_API_SOURCES} PROPERTIES COMPILE_OPTIONS "-Wno-error=maybe-uninitialized;-Wno-error=uninitialized")
endif()

set(BOARD_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/boards/common/button.cc"
)

# 板型由 Kconfig BOARD_TYPE 选择（sdkconfig / sdkconfig.eth），引脚在 boards/<板>/config.h

idf_component_register(
    SRCS
        "main.cc"
        "application.cc"
        "console_cmd.cc"
        "settings.cc"
        "network_reset.cc"
        "button_gate.cc"
        "reset_gesture.cc"
        "ir_pass_counter.cc"
        "ir_chatter_filter.cc"
        "ir_level_stats.cc"
        "tof_fall_filter.cc"
        "tof_stall_watch.cc"
        "tof_fail_reason.cc"
        "tof_link.cc"
        "nvs_saver.cc"
        "page_mapping.cc"
        "page_adjust.cc"
        ${MOTION_SOURCES}
        ${DMX_SOURCES}
        ${PRINTER_SOURCES}
        ${LOTTERY_SOURCES}
        ${WIFI_SOURCES}
        ${WEB_SOURCES}
        ${SPEAKER_SOURCES}
        ${STORAGE_SOURCES}
        ${NETWORK_SOURCES}
        ${IR_SOURCES}
        ${TOF_SOURCES}
        ${TOF_API_SOURCES}
        ${BOARD_SOURCES}
    # 点阵字库嵌入固件（图形模式用；放固件里而不是 SPIFFS，
    # 因为烧固件/OTA 会重写 SPIFFS 资源分区，用户素材会丢 —— 见评审 G3）
    # welcome.wav：开机欢迎音（welcome.ogg 一次性转换，tools/make_welcome_wav.sh）
    EMBED_FILES
        "assets/font24.bin"
        "assets/welcome.wav"
    INCLUDE_DIRS
        "."
        # ST VL53L0X API 头文件按名字互含（"vl53l0x_def.h"），必须把 vendor 目录加进搜索路径
        "tof/vl53l0x_api"
    REQUIRES
        esp_timer
        nvs_flash
        spiffs
        esp_partition
        # ESP-IDF v6 移除了内置 json 组件 → 改用组件管理器的 espressif/cjson（见 idf_component.yml）
        # ESP-IDF v6 起 driver 兼容组件只剩 i2c/touch/twai，UART/GPIO 头文件
        # （路径仍为 driver/uart.h、driver/gpio.h）由下列组件提供，须显式声明
        esp_driver_uart
        esp_driver_gpio
        # console_cmd.cc 的 USB-Serial-JTAG VFS 行结尾设置（v6 起为独立驱动组件）
        esp_driver_usb_serial_jtag
        # 喇叭 I2S 新驱动（v6 起独立组件，speaker_service.cc 用）
        esp_driver_i2s
        # SD 卡（SPI + FAT）：storage/sd_card.cc 用
        esp_driver_spi
        # VL53L0X TOF（I2C 新驱动；v6 起独立组件，tof/vl53l0x_platform.cc + tof/tof_i2c_bus.cc 用）
        esp_driver_i2c
        fatfs
        sdmmc
        # 以太网（S3-ETH 板型 W5500；W5500 驱动本身来自组件管理器 espressif/w5500，见 idf_component.yml）
        # esp_eth 始终声明：组件依赖在 Kconfig 展开前解析，条件 REQUIRES 不可靠；WiFi 板型不引用其符号
        esp_eth
        dw_printer
        button
        esp_wifi
        esp_netif
        esp_http_server
        esp_http_client
)

# ---- SPIFFS 镜像打包（Task 0.1 Step 4b，设计 B-5）----
# 分区名必须与 partitions/16m.csv 的 assets 分区一致。
# 漏掉这一步的后果：/spiffs/ 无镜像 → Web 页面 404、prizes.json/logo.bin 无处存。
set(SPIFFS_CONTENTS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/assets/spiffs_contents")
if(EXISTS "${SPIFFS_CONTENTS_DIR}")
    spiffs_create_partition_image(assets "${SPIFFS_CONTENTS_DIR}" FLASH_IN_PROJECT)
endif()

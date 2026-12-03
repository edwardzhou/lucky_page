# lucky-page 单测宿主 —— 被测模块编译清单
#
# ⚠️ 每新增一个可单测模块，必须同步加进这里（否则测试链接失败——M-7 教训）。
# ⚠️ 插入位置：所有 set(...) 之后、idf_component_register(...) 之前（list(APPEND) 在 set 前会被覆盖，N-4 教训）。
#
# 模块到达时间表（按 Phase）：
#   Phase 0: motion / dmx512 / settings / page_mapping / page_adjust / nvs_saver ←（本文件已含）
#   Phase 1: lottery/printer 的 gbk_encoder.cc、gbk_table.cc、receipt_layout.cc、printer_logo.cc
#   Phase 2: lottery/prize_pool.cc、slot_machine_effect.cc、draw_record.cc、time_source.cc

set(MOTION_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../main/motion")
set(DMX_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../main/dmx512")
set(LOTTERY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../main/lottery")
set(PRINTER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../main/printer")
set(WIFI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../main/wifi")
set(MAIN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../main")

file(GLOB MOTION_SOURCES "${MOTION_DIR}/*.cc")
file(GLOB DMX_SOURCES "${DMX_DIR}/*.cc")
file(GLOB LOTTERY_SOURCES "${LOTTERY_DIR}/*.cc")    # Phase 2 起有内容
file(GLOB PRINTER_SOURCES "${PRINTER_DIR}/*.cc")    # Phase 1 起有内容
file(GLOB TEST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/*.cc")

# WiFi 只取纯逻辑层 wifi_config.cc / wifi_connect_error.cc（驱动层 wifi_manager.cc 依赖
# esp_wifi/esp_netif 事件，不上测试宿主——设计 §8.1b 的"可测部分下沉为纯函数"）。
# wifi_connect_error.cc：连接失败分类（密码错提示），2026-11-28 移植自 esp32-dmx-relay。
set(WIFI_SOURCES
    "${WIFI_DIR}/wifi_config.cc"
    "${WIFI_DIR}/wifi_connect_error.cc")

# dw_printer 组件源（QR/打印机核心；Task 1.1 起接入）
set(DWPRINTER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../components/dw_printer")
set(DWPRINTER_SOURCES
    "${DWPRINTER_DIR}/raw_printer.c"
    "${DWPRINTER_DIR}/raw_printer_qr.c"
)

# 喇叭纯逻辑层（wav_data.cc 解析 EMBED 的 WAV；speaker_service 是 I2S 驱动层不上宿主）
set(SPEAKER_SOURCES
    "${MAIN_DIR}/speaker/wav_data.cc"
    "${MAIN_DIR}/speaker/win_sound.cc")

set(MAIN_SOURCES
    "${MAIN_DIR}/button_gate.cc"
    "${MAIN_DIR}/printer/page_content.cc"
    "${MAIN_DIR}/printer/asset_store.cc"
    "${MAIN_DIR}/speaker/sound_decode.cc"
    "${MAIN_DIR}/speaker/sound_store.cc"
    "${MAIN_DIR}/storage/sd_paths.cc"
    "${MAIN_DIR}/storage/sd_name_codec.cc"
    "${MAIN_DIR}/printer/gbk_encoder.cc"
    "${MAIN_DIR}/printer/gbk_table.cc"
    "${MAIN_DIR}/storage/sd_card.cc"
    "${MAIN_DIR}/reset_gesture.cc"
    "${MAIN_DIR}/ir_pass_counter.cc"    # 红外避障物体经过计数纯逻辑（驱动层 ir/ir_sensor 不上宿主）
    "${MAIN_DIR}/ir_chatter_filter.cc"  # 红外抖动轮询跟踪纯逻辑（IrChatterFilter；上片上单测 + 主机 host_test.ps1）
    "${MAIN_DIR}/ir_level_stats.cc"     # 红外引脚高速采样统计纯逻辑（串口 ir mon；上片上单测 + 主机 host_test.ps1）
    "${MAIN_DIR}/tof_fall_filter.cc"    # VL53L0X 落体检测纯逻辑（驱动层 tof/tof_sensor + ST API 不上宿主）
    "${MAIN_DIR}/tof_stall_watch.cc"    # VL53L0X 静默停滞判据纯逻辑（看门狗门限，上片上单测）
    "${MAIN_DIR}/tof_fail_reason.cc"    # VL53L0X 启动失败归因纯函数（测量中复位/测量不完成/总线，上片上单测）
    "${MAIN_DIR}/tof_link.cc"           # TOF 消息 → 消费者视图（HTTP 解耦，纯逻辑，上片上单测）
    "${MAIN_DIR}/network/ethernet.cc"    # 单测宿主=默认板型 → 编译为桩（无以太网），接口形状可测
    "${MAIN_DIR}/settings.cc"
    "${MAIN_DIR}/page_mapping.cc"
    "${MAIN_DIR}/page_adjust.cc"
    "${MAIN_DIR}/nvs_saver.cc"
)

idf_component_register(
    SRCS ${MOTION_SOURCES} ${DMX_SOURCES}
         ${LOTTERY_SOURCES}
        ${WIFI_SOURCES} ${PRINTER_SOURCES}
         ${TEST_SOURCES} ${MAIN_SOURCES} ${SPEAKER_SOURCES} ${DWPRINTER_SOURCES}
    # 点阵字库（图形模式）：测试宿主也要嵌入，否则链接时找不到 _binary_font24_bin_start
    EMBED_FILES
        "../../main/assets/font24.bin"

    INCLUDE_DIRS "." "${CMAKE_CURRENT_SOURCE_DIR}/../../main" "${DWPRINTER_DIR}/include"
    # ESP-IDF v6：json 组件移除（cJSON 由组件管理器的 espressif/cjson 提供，见 idf_component.yml）
    PRIV_REQUIRES unity esp_driver_uart esp_driver_gpio esp_timer nvs_flash spiffs esp_netif lwip
                  sdmmc fatfs esp_driver_spi
    WHOLE_ARCHIVE
)

set(WEBUI_DIR ${CMAKE_CURRENT_LIST_DIR}/../../webui)
set(BOARDS_DIR ${CMAKE_CURRENT_LIST_DIR}/../../boards)

idf_component_register(
    SRCS
        "main.c"
        "core/config.c" "core/device.c" "core/mcp.c" "core/parts.c"
        "platform/hal_esp.c" "platform/drivers.c" "platform/storage.c"
        "platform/net.c" "platform/improv.c" "platform/web.c" "platform/auth.c"
    INCLUDE_DIRS "." "core" "platform"
    REQUIRES json esp_http_server esp_wifi esp_netif esp_eth nvs_flash esp_timer esp_adc
             driver esp_driver_gpio esp_driver_ledc esp_driver_i2c esp_driver_uart
             esp_driver_usb_serial_jtag app_update esp_app_format mbedtls lwip esp_hw_support
)

# Web UI and board presets are compressed at build time and embedded in flash.
set(UI_GZ ${CMAKE_CURRENT_BINARY_DIR}/index.html.gz)
set(PRESETS_GZ ${CMAKE_CURRENT_BINARY_DIR}/presets.json.gz)
file(GLOB PRESET_FILES CONFIGURE_DEPENDS ${BOARDS_DIR}/*.json)
add_custom_command(
    OUTPUT ${UI_GZ}
    COMMAND python ${CMAKE_CURRENT_LIST_DIR}/../tools/pack.py gzip ${WEBUI_DIR}/index.html ${UI_GZ}
    DEPENDS ${WEBUI_DIR}/index.html ${CMAKE_CURRENT_LIST_DIR}/../tools/pack.py
    VERBATIM)
add_custom_command(
    OUTPUT ${PRESETS_GZ}
    COMMAND python ${CMAKE_CURRENT_LIST_DIR}/../tools/pack.py presets ${BOARDS_DIR} ${PRESETS_GZ}
    DEPENDS ${PRESET_FILES} ${CMAKE_CURRENT_LIST_DIR}/../tools/pack.py
    VERBATIM)
add_custom_target(esp32-mcp_assets DEPENDS ${UI_GZ} ${PRESETS_GZ})
add_dependencies(${COMPONENT_LIB} esp32-mcp_assets)
target_add_binary_data(${COMPONENT_LIB} ${UI_GZ} BINARY)
target_add_binary_data(${COMPONENT_LIB} ${PRESETS_GZ} BINARY)

if(DEFINED ENV{ESP32MCP_VERSION})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ESP32MCP_VERSION="$ENV{ESP32MCP_VERSION}")
endif()

cmake_minimum_required(VERSION 3.13)

# Seengreat RP2350-MINI(ETH): RP2350A, 4 MB Flash -> Board-Definition "pico2" passt
set(PICO_BOARD pico2 CACHE STRING "Board")
set(PICO_PLATFORM rp2350-arm-s CACHE STRING "Plattform")

include(pico_sdk_import.cmake)

project(mqtt_monitor_rp2350 C CXX ASM)
set(CMAKE_C_STANDARD 11)

set(FW_VERSION "1.0.0")

pico_sdk_init()

# ---- Weboberflaeche einbetten -------------------------------------------
set(WEB_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src/web/index.html)
set(WEB_GEN ${CMAKE_CURRENT_BINARY_DIR}/generated/web_index.c)
add_custom_command(
    OUTPUT ${WEB_GEN}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/generated
    COMMAND ${CMAKE_COMMAND} -DIN=${WEB_SRC} -DOUT=${WEB_GEN} -DVAR=web_index_html
            -DVERSION=${FW_VERSION} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake
    DEPENDS ${WEB_SRC} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake
    COMMENT "Bette Weboberflaeche ein"
)

# ---- WIZnet ioLibrary (W5500) --------------------------------------------
set(IOLIB ${CMAKE_CURRENT_SOURCE_DIR}/lib/ioLibrary)
add_library(iolibrary STATIC
    ${IOLIB}/Ethernet/socket.c
    ${IOLIB}/Ethernet/wizchip_conf.c
    ${IOLIB}/Ethernet/W5500/w5500.c
    ${IOLIB}/Internet/DHCP/dhcp.c
)
target_include_directories(iolibrary PUBLIC
    ${IOLIB}/Ethernet
    ${IOLIB}/Ethernet/W5500
    ${IOLIB}/Internet/DHCP
)
target_compile_definitions(iolibrary PUBLIC _WIZCHIP_=5500)
target_compile_options(iolibrary PRIVATE -w)

# ---- Firmware -----------------------------------------------------------
add_executable(mqtt_monitor
    src/main.c
    src/net_io_w5500.c
    src/out.c
    src/settings.c
    src/settings_flash.c
    src/monitor.c
    src/mqtt_broker.c
    src/http_server.c
    src/status_led.c
    ${WEB_GEN}
)
target_include_directories(mqtt_monitor PRIVATE src)
target_compile_definitions(mqtt_monitor PRIVATE
    FW_VERSION="${FW_VERSION}"
    PICO_BUILD=1
    PICO_STDIO_USB_CONNECT_WAIT_TIMEOUT_MS=0
)
target_compile_options(mqtt_monitor PRIVATE -Wall -Wextra -Wno-unused-parameter)
pico_generate_pio_header(mqtt_monitor ${CMAKE_CURRENT_SOURCE_DIR}/src/ws2812.pio)

target_link_libraries(mqtt_monitor
    pico_stdlib
    pico_unique_id
    pico_rand
    pico_flash
    hardware_spi
    hardware_pio
    hardware_flash
    hardware_watchdog
    hardware_clocks
    iolibrary
)

pico_enable_stdio_usb(mqtt_monitor 1)
pico_enable_stdio_uart(mqtt_monitor 0)
pico_set_program_name(mqtt_monitor "MQTT-Monitor-Dashboard-RP2350")
pico_set_program_version(mqtt_monitor ${FW_VERSION})
pico_add_extra_outputs(mqtt_monitor)

cmake_minimum_required(VERSION 3.13)

include($ENV{PICO_SDK_PATH}/external/pico_sdk_import.cmake)

project(pico C CXX ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

add_executable(pico
    server.c
)

target_link_libraries(pico
    pico_stdlib
    hardware_uart
    hardware_spi
    hardware_dma
)

pico_enable_stdio_usb(pico 1)
pico_enable_stdio_uart(pico 0)

pico_add_extra_outputs(pico)

# cmake version
cmake_minimum_required(VERSION 3.13)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# == DO NOT EDIT THE FOLLOWING LINES for the Raspberry Pi Pico VS Code Extension to work ==
if(WIN32)
    set(USERHOME $ENV{USERPROFILE})
else()
    set(USERHOME $ENV{HOME})
endif()
set(sdkVersion 2.3.0)
set(toolchainVersion 15_2_Rel1)
set(picotoolVersion 2.3.0)
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)
if (EXISTS ${picoVscode})
    include(${picoVscode})
endif()
# ====================================================================================

# Target board: Pico 2 (plain, RP2350 -- no wireless chip)
set(PICO_BOARD pico2 CACHE STRING "Board type")

# Pull in the Raspberry Pi Pico SDK (must be before project)
include(pico_sdk_import.cmake)

project(pico2_bootloader C CXX ASM)

# Initialise the SDK
pico_sdk_init()

add_compile_options(-Wall
        -Wno-format
        -Wno-unused-function
        -Wno-maybe-uninitialized
        -Os)

add_executable(pico2_bootloader)

target_sources(pico2_bootloader PRIVATE bootloader.c)

# Standard bootloader lives at the very start of flash (0x10000000), so it
# uses the default linker script -- no custom flash origin needed here.

target_link_libraries(pico2_bootloader
        pico_stdlib
        hardware_dma
        hardware_uart
        hardware_flash
        hardware_watchdog)

# create map/bin/hex/uf2 file etc.
pico_add_extra_outputs(pico2_bootloader)

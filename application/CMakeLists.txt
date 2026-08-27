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

project(pico2_application C CXX ASM)

# Initialise the SDK
pico_sdk_init()

add_executable(pico2_application)

target_sources(pico2_application PRIVATE application.c)

# Offset this image above the bootloader's reserved region.  We override just
# the generated pico_flash_region.ld (which supplies the FLASH MEMORY block)
# instead of replacing the whole modular RP2350 linker script.  The override
# path is searched first, so our shifted ORIGIN wins.  Keep this in sync with
# PROGRAM_OFFSET in ../bootloader/bootloader.c.
pico_add_linker_script_override_path(pico2_application
        ${CMAKE_CURRENT_LIST_DIR} FILES pico_flash_region.ld)

target_link_libraries(pico2_application
        pico_stdlib
        hardware_watchdog
        hardware_uart)

# Outputs: hex (consumed by Python_loader.py), bin, and a map.
#
# NOTE: we deliberately do NOT call pico_add_extra_outputs(), because its UF2
# step invokes picotool, and picotool's UF2/abs-block packaging rejects images
# whose flash ORIGIN is not 0x10000000 (a picotool tooling limitation for
# offset images -- it does not affect the flash image itself).  The .hex/.bin
# are produced by plain objcopy and contain a valid vector table, which is all
# the bootloader's manual jump needs.  This application is loaded over
# serial, not flashed directly by picotool, so no UF2 is required.
pico_add_hex_output(pico2_application)
pico_add_bin_output(pico2_application)
pico_add_map_output(pico2_application)

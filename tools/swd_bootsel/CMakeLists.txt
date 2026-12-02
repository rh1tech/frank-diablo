# frank-diablo — RAM-only "go to BOOTSEL" image (tools/swd_bootsel.sh)
# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.13)
set(PICO_BOARD_HEADER_DIRS ${CMAKE_CURRENT_LIST_DIR}/../../frank-sdk/boards/gen)   # frank-sdk's boards
set(PICO_BOARD frank_m2)
set(PICO_PLATFORM rp2350)
include(${CMAKE_CURRENT_LIST_DIR}/../../frank-sdk/pico_sdk_import.cmake)
project(swd_bootsel C CXX ASM)
pico_sdk_init()
add_executable(swd_bootsel main.c)
target_link_libraries(swd_bootsel pico_stdlib)
pico_set_binary_type(swd_bootsel no_flash)

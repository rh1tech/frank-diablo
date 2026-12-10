#
# frank-diablo — Diablo (devilutionX) for RP2350 (FRANK M2, FRANK Next rev A
# and B, Olimex RP2350pc, UKTailwind Pico Computer 3, FRANK Nano)
#
# Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
#
# Licensed under the GNU General Public License v3.0 or later.
# The engine (devilutionX/) is DevilutionX 1.5.5, under its own
# Sustainable Use License (devilutionX/LICENSE.md).
#
# The board code is frank-sdk's (the frank-sdk submodule): clocks, PSRAM,
# the console, recovery, HDMI (psx_video), I2S, the microSD and USB input.
#

cmake_minimum_required(VERSION 3.19)

# The boards (frank-sdk board files): HDMI over HSTX, 16 MB of flash, 8 MB of
# PSRAM, 504 MHz, the microSD on SPI.
#   M2  FRANK M2: TDA1387 I2S DAC, USB host on the native port
#   NA  FRANK Next rev A, NB rev B (the master): TLV320 codec, USB hub on the
#       native port; the microSD over SPI on its SDIO pins (FRANK_SD_SPI_ONLY)
#   OL  Olimex RP2350pc: ES8311 codec, USB hub on the native port
#   TW  UKTailwind Pico Computer 3: PCM5102A I2S DAC, USB hub on the native port
#   FN  FRANK Nano: no DAC (sound on HDMI), USB host on PIO-USB
set(DX_BOARDS M2 NA NB OL TW FN)
set(FRANK_BOARD "M2" CACHE STRING "Board: ${DX_BOARDS}")
string(TOUPPER "${FRANK_BOARD}" FRANK_BOARD)
if(NOT FRANK_BOARD IN_LIST DX_BOARDS)
    message(FATAL_ERROR "frank-diablo: FRANK_BOARD must be one of ${DX_BOARDS}")
endif()
string(TOLOWER "${FRANK_BOARD}" DX_BOARD_LC)
# the welcome screen's footer
set(DX_BOARD_LABEL_M2 "FRANK M2")
set(DX_BOARD_LABEL_NA "FRANK Next")
set(DX_BOARD_LABEL_NB "FRANK Next B")
set(DX_BOARD_LABEL_OL "Olimex RP2350pc")
set(DX_BOARD_LABEL_TW "Tailwind PC3")
set(DX_BOARD_LABEL_FN "FRANK Nano")
set(DX_BOARD_LABEL "${DX_BOARD_LABEL_${FRANK_BOARD}}")
# where the keyboard and mouse are: the native port, or PIO-USB (FN: its
# native port is the device one)
if(FRANK_BOARD STREQUAL "FN")
    set(DX_HID_HOST pio)
else()
    set(DX_HID_HOST native)
endif()

# USB_HID=ON: USB is the keyboard/mouse host (release builds, no console: the
# M2's UART0 pins are its PS/2 mouse's). USB_HID=OFF (default, dev/debug):
# native USB is the CDC console, the only console (the bench has no UART).
option(USB_HID "USB as the keyboard/mouse host (OFF: USB CDC console)" OFF)
if(USB_HID)
    set(FRANK_CONSOLE none CACHE STRING "Console: usb, uart or none" FORCE)
    set(FRANK_USB_HOST ${DX_HID_HOST} CACHE STRING "USB host: native, pio or none" FORCE)
    set(DX_CONSOLE_USB 0)
else()
    set(FRANK_CONSOLE usb CACHE STRING "Console: usb, uart or none" FORCE)
    # PIO-USB boards (FN) keep their keyboard/mouse host beside the console
    if(DX_HID_HOST STREQUAL "pio")
        set(FRANK_USB_HOST pio CACHE STRING "USB host: native, pio or none" FORCE)
    else()
        set(FRANK_USB_HOST none CACHE STRING "USB host: native, pio or none" FORCE)
    endif()
    set(DX_CONSOLE_USB 1)
endif()

# FRANK Next: SPI on the SDIO pins, as frank-test runs it (no SDIO driver: its
# SRAM is the game's)
if(FRANK_BOARD MATCHES "^(NA|NB)$")
    set(FRANK_SD_SPI_ONLY ON CACHE BOOL "An SDIO board's microSD over SPI only" FORCE)
endif()

# frank-sdk: the submodule, or a checkout next to it while both change
set(FRANK_SDK_PATH "${CMAKE_CURRENT_LIST_DIR}/frank-sdk" CACHE PATH "frank-sdk checkout")
include(${FRANK_SDK_PATH}/cmake/board.cmake)

# The clocks are the board file's (frank-sdk boards/gen/frank_<board>.h: 504
# MHz at 1.65 V; the M2's PSRAM 168 MHz and flash 126 MHz with their read
# delays, the others' tuned speeds); CPU_SPEED takes another (the PSRAM and
# flash then run at their safe speeds).
set(CPU_SPEED "504" CACHE STRING "CPU clock in MHz: 252, 378, 504")
# the UKTailwind (TW) does not run 504: 378 at most there
if(FRANK_BOARD STREQUAL "TW" AND CPU_SPEED GREATER 378)
    message(STATUS "frank-diablo: TW runs at 378 MHz at most")
    set(CPU_SPEED 378)
endif()
if(CPU_SPEED GREATER_EQUAL 504)
    set(CPU_VOLTAGE "VREG_VOLTAGE_1_65")
elseif(CPU_SPEED GREATER_EQUAL 378)
    set(CPU_VOLTAGE "VREG_VOLTAGE_1_60")
else()
    set(CPU_VOLTAGE "VREG_VOLTAGE_1_50")
endif()

# The flash asset cache (converted sprites and tiles): from DX_FCACHE_OFFSET
# (the firmware must end below it: memmap_diablo.ld checks) up to
# DX_FCACHE_END, below frank-kickstart's ZERO_BLOCK (0xFBF000) and the
# launcher (0xFC0000-0xFFFFFF).
set(DX_FCACHE_OFFSET "0x600000" CACHE STRING "Flash offset of the asset cache (64 KB aligned)")
set(DX_FCACHE_END "0xFBF000" CACHE STRING "Flash offset where the asset cache ends (4 KB aligned)")
math(EXPR DX_FCACHE_OFFSET_N "${DX_FCACHE_OFFSET}")
math(EXPR DX_FCACHE_END_N "${DX_FCACHE_END}")
if(NOT DX_FCACHE_END_N GREATER DX_FCACHE_OFFSET_N OR DX_FCACHE_END_N GREATER 16777216)
    message(FATAL_ERROR "DX_FCACHE_END (${DX_FCACHE_END}) must be above DX_FCACHE_OFFSET (${DX_FCACHE_OFFSET}) and at most 16 MB")
endif()

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

include(${FRANK_SDK_DIR}/pico_sdk_import.cmake)

project(frank-diablo C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)

# version.txt holds "MAJOR MINOR": a change to it configures the build again
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/version.txt)
file(READ "${CMAKE_CURRENT_LIST_DIR}/version.txt" DX_VERSION_RAW)
string(STRIP "${DX_VERSION_RAW}" DX_VERSION_RAW)
string(REGEX REPLACE "[ \t]+" ";" DX_VERSION_PARTS "${DX_VERSION_RAW}")
list(GET DX_VERSION_PARTS 0 DX_VERSION_MAJOR)
list(GET DX_VERSION_PARTS 1 DX_VERSION_MINOR)
if(DX_VERSION_MINOR LESS 10)
    set(DX_VERSION "${DX_VERSION_MAJOR}.0${DX_VERSION_MINOR}")
else()
    set(DX_VERSION "${DX_VERSION_MAJOR}.${DX_VERSION_MINOR}")
endif()

pico_sdk_init()

add_subdirectory(${FRANK_SDK_PATH} frank-sdk)
if(NOT FRANK_VIDEO_OUT STREQUAL "hdmi" OR NOT FRANK_HDMI_BACKEND STREQUAL "hstx")
    message(FATAL_ERROR "frank-diablo: HDMI over HSTX only (640x480 lines from psx_video)")
endif()

set(DX_DEFINES
    DX_BOARD="${FRANK_BOARD}"
    DX_BOARD_LABEL="${DX_BOARD_LABEL}"
    FRANK_CPU_MHZ=${CPU_SPEED}
    FRANK_VREG=${CPU_VOLTAGE}
    DX_VERSION="${DX_VERSION}"
    DX_FCACHE_OFFSET=${DX_FCACHE_OFFSET}
    DX_FCACHE_END=${DX_FCACHE_END}
    DX_CONSOLE_USB=${DX_CONSOLE_USB}
    $<$<BOOL:${USB_HID}>:FRANK_USB_HID=1>
    FRANK_OWN_HEAP=1        # the heap is src/platform/dx_malloc.c (its sprite arena, the flash cache's frees)
    # core 1 draws part of the view: 5656 bytes used at most (the bench,
    # "stack"); 7168, or 6656 on PIO-USB (FN), whose SRAM is 428 bytes short
    # of 7168 with frank-sdk 934e6f8
    FRANK_CORE1_STACK=$<IF:$<STREQUAL:${FRANK_USB_HOST},pio>,6656,7168>
    SDCARD_CLK_FAST_MHZ=42  # the microSD SPI: 31.5 MHz, the even divider of clk_peri (126 MHz) under 42
    # SRAM: the 640x480 frame takes 300 KB of it. The console's lines ("~C
    # put PATH~" the longest) and command table, psx_video's widest line
    FRANK_CONSOLE_LINE=128
    FRANK_CONSOLE_MAX_CMDS=16
    PSXV_MAX_W=640
    # the I2S DMA buffers (2 KB, aligned to 1 KB each) in SCRATCH_Y, with the
    # HDMI sound ring: no room for the alignment's padding in the main SRAM
    "FRANK_I2S_BUFFER_SECTION=\".scratch_y.i2s_dma\""
)

# Board bring-up, the C heap and the screen, on frank-sdk. frank-sdk's
# libraries are INTERFACE ones with sources, linked into the firmware only:
# here their headers and definitions (their sources would be built twice).
set(DX_FRANK_LIBS frank_platform frank_video frank_audio frank_storage frank_input)
add_library(dx_platform STATIC
    src/platform/font6x8.c
    src/platform/platform.c
    src/platform/dx_malloc.c
    src/port/dx_video.c
)
# IRQ code must stay in SRAM: no copy loops turned into newlib calls
set_source_files_properties(src/port/dx_video.c PROPERTIES COMPILE_OPTIONS "-fno-tree-loop-distribute-patterns")
target_include_directories(dx_platform PUBLIC src/platform src/port)
target_compile_definitions(dx_platform PUBLIC ${DX_DEFINES})
foreach(_l ${DX_FRANK_LIBS})
    target_include_directories(dx_platform PUBLIC $<TARGET_PROPERTY:${_l},INTERFACE_INCLUDE_DIRECTORIES>)
    target_compile_definitions(dx_platform PUBLIC $<TARGET_PROPERTY:${_l},INTERFACE_COMPILE_DEFINITIONS>)
endforeach()
target_link_libraries(dx_platform PUBLIC pico_stdlib pico_multicore hardware_clocks hardware_dma hardware_flash)
if(NOT USB_HID)
    target_sources(dx_platform PRIVATE src/platform/cdc_xfer.c)
    target_include_directories(dx_platform PRIVATE $<TARGET_PROPERTY:pico_stdio_usb,INTERFACE_INCLUDE_DIRECTORIES>)
    # the USB console is the SDK's stdio_usb (frank-sdk: a console with no USB
    # host): a closed CDC port is skipped, an open one stalls printf 100 ms at
    # most; the host is waited for by frank_init() (3 s)
    target_compile_definitions(dx_platform PUBLIC PICO_STDIO_USB_STDOUT_TIMEOUT_US=100000
        PICO_STDIO_USB_CONNECT_WAIT_TIMEOUT_MS=0)
endif()

# FN: PIO-USB's host code and buffers (17 KB) take SRAM the others leave to
# the game: the view renderer (scrollrt) runs from flash there instead, and
# crt0's 2 KB heap goes (the heap is dx_malloc.c's)
set(DX_MEMMAP ${CMAKE_CURRENT_SOURCE_DIR}/memmap_diablo.ld)
if(FRANK_USB_HOST STREQUAL "pio")
    file(READ ${DX_MEMMAP} _ld)
    string(REPLACE " *scrollrt.cpp.o" "" _ld "${_ld}")
    set(DX_MEMMAP ${CMAKE_CURRENT_BINARY_DIR}/memmap_diablo_pio_usb.ld)
    file(WRITE ${DX_MEMMAP} "${_ld}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/memmap_diablo.ld)
    set(DX_NO_CRT0_HEAP ON)
endif()

# Common link setup of every firmware image
function(dx_firmware_setup target)
    target_link_libraries(${target} ${DX_FRANK_LIBS})
    frank_firmware(${target} NAME ${target})
    # the memory map: frank-sdk's symbols, the engine's data in PSRAM, the
    # renderers in SRAM, the firmware below the flash cache (memmap_diablo.ld)
    pico_set_linker_script(${target} ${DX_MEMMAP})
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS ${DX_MEMMAP})
    target_compile_definitions(${target} PRIVATE PICO_MALLOC_PANIC=0)
    if(DX_NO_CRT0_HEAP)
        target_compile_definitions(${target} PRIVATE PICO_HEAP_SIZE=0)
    endif()
    target_link_options(${target} PRIVATE
        -Wl,--no-enum-size-warning
        -Wl,--defsym=__dx_fcache_offset=${DX_FCACHE_OFFSET}
        -Wl,--print-memory-usage
    )
endfunction()

# ---------------------------------------------------------------------
# The game
# ---------------------------------------------------------------------
if(EXISTS ${CMAKE_CURRENT_LIST_DIR}/cmake/engine.cmake)
    include(cmake/engine.cmake)
endif()

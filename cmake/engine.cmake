#
# frank-diablo — the game firmware (included by CMakeLists.txt)
#
# Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
# SPDX-License-Identifier: GPL-3.0-or-later
#

set(FD_ROOT ${CMAKE_CURRENT_SOURCE_DIR})
option(DVL_SOUND "Build the engine's sound code" ON)
include(${FD_ROOT}/cmake/engine_sources.cmake)

# the board's libc: POSIX bits (truncate, access) are in src/port/dx_fs.c
set(DVL_BOARD_FLAGS -fsigned-char -D_POSIX_C_SOURCE=200809L)
target_compile_options(dvl_engine PRIVATE ${DVL_BOARD_FLAGS} -O2)
target_compile_options(dvl_thirdparty PRIVATE ${DVL_BOARD_FLAGS} -O2 -w)
target_include_directories(dvl_engine PRIVATE ${FD_ROOT}/src/port/compat)
# the renderers: the hot loops
set_source_files_properties(
    ${DVL_SRC}/engine/render/clx_render.cpp
    ${DVL_SRC}/engine/render/dun_render.cpp
    ${DVL_SRC}/engine/render/scrollrt.cpp
    TARGET_DIRECTORY dvl_engine PROPERTIES COMPILE_OPTIONS "-O3")
# the engine needs the SDK headers only for its config (none of them yet)

# devilutionX's own assets, built into the firmware
set(DX_ROMFS_BIN ${CMAKE_CURRENT_BINARY_DIR}/romfs.bin)
add_custom_command(OUTPUT ${DX_ROMFS_BIN}
    COMMAND python3 ${FD_ROOT}/tools/mkromfs.py ${DVL_DIR}/Packaging/resources/assets ${DX_ROMFS_BIN}
    DEPENDS ${FD_ROOT}/tools/mkromfs.py
    COMMENT "Packing the asset image")
set_source_files_properties(${FD_ROOT}/src/port/dx_romfs_blob.S PROPERTIES
    OBJECT_DEPENDS ${DX_ROMFS_BIN}
    COMPILE_DEFINITIONS "DX_ROMFS_BIN=\"${DX_ROMFS_BIN}\"")

add_executable(frank-diablo
    src/port/dx_board_main.c
    src/port/dx_welcome.c
    src/port/dx_settings.c
    src/port/plat_frank.c
    src/port/dx_fs.c
    src/port/dx_romfs.c
    src/port/dx_fcache.c
    src/port/dx_prof.c
    src/port/dx_audio.c
    src/port/dx_romfs_blob.S
    src/port/dx_paths.c
    src/port/dx_harness.c
    src/port/dx_main.cpp
    src/port/dx_game.cpp
    src/sdl/fsdl.c
    $<TARGET_OBJECTS:dvl_engine>
    $<TARGET_OBJECTS:dvl_thirdparty>
)
target_include_directories(frank-diablo PRIVATE ${DVL_ENGINE_INCLUDES} src/sdl src/port src/port/compat)
target_compile_definitions(frank-diablo PRIVATE ${DVL_ENGINE_DEFINES})
# the flash cache's writer runs with the flash off: no loops into newlib calls
set_source_files_properties(src/port/dx_fcache.c src/port/dx_audio.c PROPERTIES COMPILE_OPTIONS "-fno-tree-loop-distribute-patterns")
target_compile_options(frank-diablo PRIVATE -fsigned-char $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti>)
target_link_libraries(frank-diablo dx_platform hardware_dma hardware_flash hardware_xip_cache pico_multicore pico_sync)
dx_firmware_setup(frank-diablo)

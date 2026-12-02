#
# frank-diablo — host test build (macOS / Linux): the board's engine, SDL
# subset and harness, headless (host/plat_host.c). For debugging the port
# off the board: ./host/build.sh, then host/run.sh SCRIPT.
#
# Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
# SPDX-License-Identifier: GPL-3.0-or-later
#

cmake_minimum_required(VERSION 3.16)
project(frank-diablo-host C CXX)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

get_filename_component(FD_ROOT ${CMAKE_CURRENT_LIST_DIR}/.. ABSOLUTE)
option(DVL_SOUND "Build the engine's sound code" ON)
option(ASAN "AddressSanitizer" OFF)
option(TSAN "ThreadSanitizer (the view drawn by two threads)" OFF)
include(${FD_ROOT}/cmake/engine_sources.cmake)

if(TSAN)
  add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
  add_link_options(-fsanitize=thread)
endif()
if(ASAN)
  add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address)
endif()

add_executable(frank-diablo-host
  ${CMAKE_CURRENT_LIST_DIR}/host_main.c
  ${CMAKE_CURRENT_LIST_DIR}/plat_host.c
  ${CMAKE_CURRENT_LIST_DIR}/dx_fcache_host.cpp
  ${FD_ROOT}/src/sdl/fsdl.c
  ${FD_ROOT}/src/port/dx_harness.c
  ${FD_ROOT}/src/port/dx_paths.c
  ${FD_ROOT}/src/port/dx_main.cpp
  ${FD_ROOT}/src/port/dx_game.cpp
  $<TARGET_OBJECTS:dvl_engine>
  $<TARGET_OBJECTS:dvl_thirdparty>
)
target_include_directories(frank-diablo-host PRIVATE ${DVL_ENGINE_INCLUDES} ${FD_ROOT}/src/sdl ${FD_ROOT}/src/port)
target_compile_definitions(frank-diablo-host PRIVATE ${DVL_ENGINE_DEFINES})
target_compile_options(frank-diablo-host PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti>)

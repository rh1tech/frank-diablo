#
# frank-diablo — the devilutionX engine and its libraries, for the board
# (CMakeLists.txt) and the host test build (host/CMakeLists.txt).
#
# Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
# SPDX-License-Identifier: GPL-3.0-or-later
#
# The engine's own CMake (devilutionX/CMakeLists.txt) is not used: it
# expects a desktop SDL. The source list follows devilutionX/Source/
# CMakeLists.txt for USE_SDL1, NONET, without ZeroTier/TCP.
#
# In:  FD_ROOT (the repository), DVL_SOUND (ON: the engine's sound code)
# Out: the targets dvl_engine (OBJECT), dvl_thirdparty (OBJECT) and the
#      list DVL_ENGINE_DEFINES, DVL_ENGINE_INCLUDES

set(DVL_DIR ${FD_ROOT}/devilutionX)
set(DVL_SRC ${DVL_DIR}/Source)
set(DVL_DIST ${DVL_DIR}/dist)

set(DVL_ENGINE_SOURCES
  appfat.cpp automap.cpp capture.cpp codec.cpp control.cpp cursor.cpp dead.cpp
  debug.cpp diablo.cpp doom.cpp engine.cpp error.cpp gamemenu.cpp gmenu.cpp
  help.cpp hwcursor.cpp init.cpp interfac.cpp inv.cpp itemdat.cpp items.cpp
  lighting.cpp loadsave.cpp menu.cpp minitext.cpp misdat.cpp missiles.cpp
  monstdat.cpp monster.cpp movie.cpp msg.cpp multi.cpp nthread.cpp objdat.cpp
  objects.cpp options.cpp pack.cpp pfile.cpp player.cpp playerdat.cpp
  plrmsg.cpp portal.cpp quests.cpp restrict.cpp sha.cpp spelldat.cpp
  spells.cpp stores.cpp sync.cpp textdat.cpp tmsg.cpp towners.cpp track.cpp

  controls/axis_direction.cpp controls/controller.cpp
  controls/controller_buttons.cpp controls/controller_motion.cpp
  controls/devices/joystick.cpp controls/devices/kbcontroller.cpp
  controls/game_controls.cpp controls/menu_controls.cpp
  controls/modifier_hints.cpp controls/plrctrls.cpp

  DiabloUI/button.cpp DiabloUI/credits.cpp DiabloUI/credits_lines.cpp
  DiabloUI/diabloui.cpp DiabloUI/dialogs.cpp DiabloUI/hero/selhero.cpp
  DiabloUI/mainmenu.cpp DiabloUI/multi/selconn.cpp DiabloUI/multi/selgame.cpp
  DiabloUI/progress.cpp DiabloUI/scrollbar.cpp DiabloUI/selok.cpp
  DiabloUI/selstart.cpp DiabloUI/selyesno.cpp DiabloUI/settingsmenu.cpp
  DiabloUI/support_lines.cpp DiabloUI/text_input.cpp DiabloUI/title.cpp

  dvlnet/abstract_net.cpp dvlnet/base.cpp dvlnet/cdwrap.cpp
  dvlnet/frame_queue.cpp dvlnet/loopback.cpp dvlnet/packet.cpp

  engine/actor_position.cpp engine/animationinfo.cpp engine/assets.cpp
  engine/backbuffer_state.cpp engine/direction.cpp engine/dx.cpp
  engine/events.cpp engine/load_cel.cpp engine/load_cl2.cpp
  engine/load_clx.cpp engine/load_pcx.cpp engine/palette.cpp engine/path.cpp
  engine/random.cpp engine/sound_position.cpp engine/surface.cpp
  engine/trn.cpp engine/demomode.cpp

  engine/render/automap_render.cpp engine/render/clx_render.cpp
  engine/render/dun_render.cpp engine/render/primitive_render.cpp
  engine/render/scrollrt.cpp engine/render/text_render.cpp

  items/validation.cpp

  levels/crypt.cpp levels/drlg_l1.cpp levels/drlg_l2.cpp levels/drlg_l3.cpp
  levels/drlg_l4.cpp levels/gendung.cpp levels/setmaps.cpp levels/themes.cpp
  levels/town.cpp levels/trigs.cpp

  panels/charpanel.cpp panels/info_box.cpp panels/mainpanel.cpp
  panels/spell_book.cpp panels/spell_icons.cpp panels/spell_list.cpp

  platform/locale.cpp

  qol/autopickup.cpp qol/chatlog.cpp qol/floatingnumbers.cpp
  qol/itemlabels.cpp qol/monhealthbar.cpp qol/stash.cpp qol/xpbar.cpp

  storm/storm_net.cpp storm/storm_svid.cpp

  utils/cel_to_clx.cpp utils/cl2_to_clx.cpp utils/console.cpp
  utils/display.cpp utils/file_util.cpp utils/format_int.cpp
  utils/language.cpp utils/logged_fstream.cpp utils/parse_int.cpp
  utils/paths.cpp utils/pcx_to_clx.cpp utils/sdl_bilinear_scale.cpp
  utils/sdl_thread.cpp utils/str_cat.cpp utils/str_case.cpp
  utils/surface_to_clx.cpp utils/utf8.cpp utils/sdl2_to_1_2_backports.cpp

  mpq/mpq_reader.cpp mpq/mpq_sdl_rwops.cpp mpq/mpq_writer.cpp
  encrypt.cpp
)
if(DVL_SOUND)
  list(APPEND DVL_ENGINE_SOURCES effects.cpp engine/sound.cpp
    utils/push_aulib_decoder.cpp utils/soundsample.cpp)
  set(DVL_AULIB_SOURCES ${FD_ROOT}/src/aulib/aulib.cpp)
else()
  list(APPEND DVL_ENGINE_SOURCES effects_stubs.cpp engine/sound_stubs.cpp)
endif()
list(TRANSFORM DVL_ENGINE_SOURCES PREPEND ${DVL_SRC}/)
list(APPEND DVL_ENGINE_SOURCES ${DVL_AULIB_SOURCES})

set(DVL_THIRDPARTY_SOURCES
  ${DVL_DIST}/libfmt-src/src/format.cc
  ${DVL_DIST}/libsmackerdec-src/src/BitReader.cpp
  ${DVL_DIST}/libsmackerdec-src/src/FileStream.cpp
  ${DVL_DIST}/libsmackerdec-src/src/LogError.cpp
  ${DVL_DIST}/libsmackerdec-src/src/SmackerDecoder.cpp
  ${DVL_DIR}/3rdParty/PKWare/explode.cpp
  ${DVL_DIR}/3rdParty/PKWare/implode.cpp
  ${DVL_DIST}/libmpq-src/libmpq/common.c
  ${DVL_DIST}/libmpq-src/libmpq/explode.c
  ${DVL_DIST}/libmpq-src/libmpq/extract.c
  ${DVL_DIST}/libmpq-src/libmpq/huffman.c
  ${DVL_DIST}/libmpq-src/libmpq/mpq.c
  ${DVL_DIST}/libmpq-src/libmpq/wave.c
  ${DVL_DIST}/bzip2-src/blocksort.c
  ${DVL_DIST}/bzip2-src/bzlib.c
  ${DVL_DIST}/bzip2-src/compress.c
  ${DVL_DIST}/bzip2-src/crctable.c
  ${DVL_DIST}/bzip2-src/decompress.c
  ${DVL_DIST}/bzip2-src/huffman.c
  ${DVL_DIST}/bzip2-src/randtable.c
  ${DVL_DIR}/3rdParty/bzip2/bz_internal_error.c
)
foreach(z adler32 compress crc32 deflate infback inffast inflate inftrees trees uncompr zutil)
  list(APPEND DVL_THIRDPARTY_SOURCES ${FD_ROOT}/third_party/zlib/${z}.c)
endforeach()

set(DVL_SDL_INCLUDE ${FD_ROOT}/src/sdl/include)

set(DVL_ENGINE_INCLUDES
  ${DVL_SRC}
  ${FD_ROOT}/src/port/dvl_config          # config.h (PROJECT_NAME, PROJECT_VERSION)
  ${FD_ROOT}/src/port                     # dx_fcache_dvl.hpp
  ${DVL_SDL_INCLUDE}
  ${FD_ROOT}/src/aulib/include            # the SDL_audiolib API subset
  ${DVL_DIST}/libfmt-src/include
  ${DVL_DIST}/libsmackerdec-src/include
  ${DVL_DIST}/simpleini-src
  ${DVL_DIST}/libmpq-src
  ${DVL_DIR}/3rdParty/PKWare
  ${DVL_DIR}/3rdParty/tl
  ${DVL_DIR}/3rdParty/hoehrmann_utf8
  ${DVL_DIST}/bzip2-src
  ${FD_ROOT}/third_party/zlib
)

# the tile cache (engine/render/scrollrt.cpp): 24 KB of SRAM, 16 KB with PIO
# HDMI (its line symbols take more), 8 KB with two USB hosts too (Z0)
if(DX_VIDEO_PIO AND FRANK_USB_HOST STREQUAL "both")
  set(DX_TILE_CACHE_BYTES 8192)
elseif(DX_VIDEO_PIO)
  set(DX_TILE_CACHE_BYTES 16384)
else()
  set(DX_TILE_CACHE_BYTES 24576)
endif()
set(DVL_ENGINE_DEFINES
  FRANK_DIABLO=1
  DX_TILE_CACHE_BYTES=${DX_TILE_CACHE_BYTES}
  USE_SDL1
  NONET
  DISABLE_TCP
  DISABLE_ZERO_TIER
  DVL_NO_FILESYSTEM
  SDL1_VIDEO_MODE_BPP=8
  "SDL1_VIDEO_MODE_FLAGS=SDL_HWPALETTE|SDL_DOUBLEBUF"
  SDL1_FORCE_DIRECT_RENDER
  DEFAULT_WIDTH=640
  DEFAULT_HEIGHT=480
  PREFILL_PLAYER_NAME
  DEVILUTIONX_RESAMPLER_SPEEX
  DEVILUTIONX_DEFAULT_RESAMPLER=Speex
)
if(NOT DVL_SOUND)
  list(APPEND DVL_ENGINE_DEFINES NOSOUND)
endif()

add_library(dvl_thirdparty OBJECT ${DVL_THIRDPARTY_SOURCES})
# libmpq's config.h first (not the engine's)
target_include_directories(dvl_thirdparty PRIVATE ${DVL_DIR}/3rdParty/libmpq ${DVL_ENGINE_INCLUDES})
target_compile_definitions(dvl_thirdparty PRIVATE ${DVL_ENGINE_DEFINES} BZ_NO_STDIO)

add_library(dvl_engine OBJECT ${DVL_ENGINE_SOURCES})
target_include_directories(dvl_engine PRIVATE ${DVL_ENGINE_INCLUDES})
target_compile_definitions(dvl_engine PRIVATE ${DVL_ENGINE_DEFINES})
target_compile_options(dvl_engine PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti>
  -Wno-unused-parameter -Wno-sign-compare)
set_property(TARGET dvl_engine PROPERTY CXX_STANDARD 20)
set_property(TARGET dvl_thirdparty PROPERTY CXX_STANDARD 17)

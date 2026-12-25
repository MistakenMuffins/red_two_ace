cmake_minimum_required(VERSION 3.25)
project(red_two LANGUAGES C CXX)
if(WIN32)
    enable_language(RC)
endif()
# macOS: Apple Silicon only (memory.cpp's fault handler reads AArch64's exception state)
if(APPLE AND NOT IOS)
    if(CMAKE_OSX_ARCHITECTURES)
        set(_r2_mac_arch "${CMAKE_OSX_ARCHITECTURES}")
    else()
        set(_r2_mac_arch "${CMAKE_SYSTEM_PROCESSOR}")
    endif()
    if(NOT _r2_mac_arch STREQUAL "arm64")
        message(FATAL_ERROR "macOS builds are for Apple Silicon (arm64) only, not ${_r2_mac_arch}")
    endif()
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(R2_DEFS _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
# CMake's RelWithDebInfo for MSVC-style compilers inlines only functions marked inline (/Ob1):
# the bridge's small helpers (vertexSize, isPalette, cmdLength, ...) and Aurora's stayed calls
# on paths taken for every draw. Full inlining, as in Release.
string(REPLACE "/Ob1" "/Ob2" CMAKE_C_FLAGS_RELWITHDEBINFO "${CMAKE_C_FLAGS_RELWITHDEBINFO}")
string(REPLACE "/Ob1" "/Ob2" CMAKE_CXX_FLAGS_RELWITHDEBINFO "${CMAKE_CXX_FLAGS_RELWITHDEBINFO}")

# --- Aurora (renderer, window, input): extern/aurora, MIT ---------------------------------
# The game's own SDK code runs recompiled, so only Aurora's renderer and platform layer are
# used: no DVD (we read the disc), no THP, no memory card (EXI is ours).
set(AURORA_ENABLE_DVD OFF CACHE BOOL "" FORCE)
set(AURORA_ENABLE_THP OFF CACHE BOOL "" FORCE)
set(AURORA_ENABLE_CARD OFF CACHE BOOL "" FORCE)
set(AURORA_ENABLE_RMLUI OFF CACHE BOOL "" FORCE)
set(AURORA_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(AURORA_ENABLE_EXAMPLES OFF CACHE BOOL "" FORCE)
# macOS: libusb for SDL's GameCube adapter driver (cmake/libusb_macos.cmake)
if(APPLE AND NOT IOS)
    include(cmake/libusb_macos.cmake)
endif()
add_subdirectory(extern/aurora EXCLUDE_FROM_ALL)

# The game's own main.dol, or the user's disc image (ISO/GCM/RVZ/WIA) it is read from; never
# committed. Defaults to the first that exists of the usual places.
set(_r2_dol_default "${CMAKE_SOURCE_DIR}/orig/GSWE64/sys/main.dol")
foreach(_c orig/GSWE64/sys/main.dol orig/GSWE64.iso orig/GSWE64.rvz)
    if(EXISTS "${CMAKE_SOURCE_DIR}/${_c}")
        set(_r2_dol_default "${CMAKE_SOURCE_DIR}/${_c}")
        break()
    endif()
endforeach()
set(R2_DOL "${_r2_dol_default}" CACHE FILEPATH "main.dol or disc image of Star Wars: Rogue Leader (GSWE64)")
# The other releases (Europe GSWP64, France GSWF64, Germany GSWD64, Italy GSWI64, Spain GSWS64, Japan
# GSWJ13): each one whose main.dol or disc image is found is recompiled into the program too, and
# the disc the player starts decides which one runs
# (config/<ID>/addrmap.txt translates the USA addresses the port uses; tools/region_match.py).
# Empty: not built in (that disc is then refused with a message).
set(R2_REGIONS_OTHER GSWP64 GSWF64 GSWD64 GSWI64 GSWS64 GSWJ13)
option(R2_USA_ONLY "build in only the USA release (quicker, for work on the runtime)" OFF)
if(R2_USA_ONLY)
    set(R2_REGIONS_OTHER "")
endif()
foreach(_id ${R2_REGIONS_OTHER})
    set(_r2_def "")
    foreach(_c orig/${_id}/sys/main.dol orig/${_id}.iso orig/${_id}.rvz)
        if(EXISTS "${CMAKE_SOURCE_DIR}/${_c}")
            set(_r2_def "${CMAKE_SOURCE_DIR}/${_c}")
            break()
        endif()
    endforeach()
    set(R2_DOL_${_id} "${_r2_def}" CACHE FILEPATH "main.dol or disc image of Rogue Leader (${_id}); empty: not built in")
    if(NOT R2_DOL_${_id} AND _r2_def)  # found since the cache was made
        set(R2_DOL_${_id} "${_r2_def}" CACHE FILEPATH "main.dol or disc image of Rogue Leader (${_id}); empty: not built in" FORCE)
    endif()
endforeach()
set(R2_GEN_FILES 96 CACHE STRING "number of generated code files")
# Generated files are large: cap how many compile at once (memory).
set(R2_GEN_JOBS 12 CACHE STRING "parallel compiles of generated code")
set_property(GLOBAL APPEND PROPERTY JOB_POOLS r2gen=${R2_GEN_JOBS})

# Android: the program is a shared library (libmain.so) SDL's Java activity loads; everything
# in it position-independent. The recompiler has to run on the build machine: R2_HOST_RECOMP
# names one built there (tools/build_android.ps1 passes build/windows/r2recomp.exe).
if(ANDROID)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()
set(R2_HOST_RECOMP "" CACHE FILEPATH "a recompiler built for the build machine (cross builds: Android)")

# --- recompiler -------------------------------------------------------------------------
add_executable(r2recomp
    src/recompiler/main.cpp
    src/recompiler/analysis.cpp
    src/recompiler/flow.cpp
    src/recompiler/emit.cpp
    src/recompiler/ppc.cpp
    src/common/disc_image.cpp)
target_compile_definitions(r2recomp PRIVATE ${R2_DEFS})
target_link_libraries(r2recomp PRIVATE zstd::libzstd)

# disc_compare <a> <b>: check the disc image reader (not built by default)
add_executable(disc_compare EXCLUDE_FROM_ALL src/common/disc_compare.cpp src/common/disc_image.cpp)
target_link_libraries(disc_compare PRIVATE zstd::libzstd)

# --- generated code ---------------------------------------------------------------------
# gen/<ID>/: one release's code (namespace rt::<ID>); gen/regions.cpp lists the releases built in.
set(GEN_DIR "${CMAKE_BINARY_DIR}/gen")
if(R2_HOST_RECOMP)
    set(_r2_recomp "${R2_HOST_RECOMP}")
    set(_r2_recomp_dep "${R2_HOST_RECOMP}")
elseif(CMAKE_CROSSCOMPILING)
    message(FATAL_ERROR "cross build: set R2_HOST_RECOMP to an r2recomp built for this machine")
else()
    set(_r2_recomp r2recomp)
    set(_r2_recomp_dep r2recomp)
endif()
file(GLOB R2_CONFIG "${CMAKE_SOURCE_DIR}/config/GSWE64/*.txt")
set(GEN_SOURCES "")
set(R2_REGIONS GSWE64)
foreach(_id ${R2_REGIONS_OTHER})
    if(R2_DOL_${_id})
        list(APPEND R2_REGIONS ${_id})
    endif()
endforeach()
math(EXPR _last "${R2_GEN_FILES} - 1")
foreach(_id ${R2_REGIONS})
    set(_dir "${GEN_DIR}/${_id}")
    set(_src "${_dir}/table.cpp")
    foreach(i RANGE ${_last})
        string(LENGTH "${i}" _len)
        if(_len EQUAL 1)
            set(_n "00${i}")
        elseif(_len EQUAL 2)
            set(_n "0${i}")
        else()
            set(_n "${i}")
        endif()
        list(APPEND _src "${_dir}/code_${_n}.cpp")
    endforeach()
    if(_id STREQUAL "GSWE64")
        set(_dol "${R2_DOL}")
        set(_args "")
        set(_deps ${R2_CONFIG})
    else()
        set(_dol "${R2_DOL_${_id}}")
        set(_args --region ${_id} --map "${CMAKE_SOURCE_DIR}/config/${_id}/addrmap.txt" --extra "${CMAKE_SOURCE_DIR}/config/${_id}")
        file(GLOB _deps "${CMAKE_SOURCE_DIR}/config/${_id}/*.txt")
        list(APPEND _deps ${R2_CONFIG})
    endif()
    add_custom_command(
        OUTPUT ${_src} "${_dir}/funcs.h"
        COMMAND ${_r2_recomp} "${_dol}" "${CMAKE_SOURCE_DIR}/config/GSWE64" "${_dir}" --files ${R2_GEN_FILES} ${_args}
        DEPENDS ${_r2_recomp_dep} "${_dol}" ${_deps}
        COMMENT "Recompiling main.dol (${_id})"
        VERBATIM)
    list(APPEND GEN_SOURCES ${_src})
endforeach()
message(STATUS "Releases built in: ${R2_REGIONS}")
set(_r2_regions_cpp "// Generated by CMake: the releases of the game built into this program.\n#include \"table.h\"\n\nnamespace rt {\n")
foreach(_id ${R2_REGIONS})
    string(APPEND _r2_regions_cpp "extern const RegionCode g_region_${_id};\n")
endforeach()
string(APPEND _r2_regions_cpp "const RegionCode* const g_regions[] = {")
foreach(_id ${R2_REGIONS})
    string(APPEND _r2_regions_cpp "&g_region_${_id}, ")
endforeach()
string(APPEND _r2_regions_cpp "nullptr};\n}  // namespace rt\n")
file(CONFIGURE OUTPUT "${GEN_DIR}/regions.cpp" CONTENT "${_r2_regions_cpp}")
list(APPEND GEN_SOURCES "${GEN_DIR}/regions.cpp")

add_library(r2game STATIC ${GEN_SOURCES})
set_target_properties(r2game PROPERTIES JOB_POOL_COMPILE r2gen)
target_compile_definitions(r2game PRIVATE ${R2_DEFS})
target_include_directories(r2game PUBLIC src/runtime)
# -fcf-protection is x86 CET only; not a valid clang option on AArch64 or other non-x86 targets.
# (Set before its first use below: CMake expands ${_r2_cet} when each command runs.)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    set(_r2_cet -fcf-protection=none)
endif()
if(MSVC)
    # clang-cl: generated code is huge and full of labels. Its debug information holds function names
    # and line numbers only (all the stall and crash reports read), lines of inlined helpers counted
    # to the generated line that uses them: with everything the PDB in the download grew by ~150 MB
    # a release of the game, now by ~10.
    target_compile_options(r2game PRIVATE /O2 -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable
        -fno-strict-aliasing /GS- /clang:-gline-tables-only /clang:-gno-inline-line-tables)
elseif(ANDROID OR APPLE)
    # Android and macOS (AArch64, position-independent): no stack protector either (as below)
    target_compile_options(r2game PRIVATE -O2 -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable
        -fno-strict-aliasing -fno-stack-protector)
else()
    # Linux (clang): as for Windows - no stack protector (save states keep host stacks, whose
    # canaries differ per process), no CET on x86 (rt_longjmp jumps without the shadow stack), not
    # position-independent (the exe sits at a fixed address)
    target_compile_options(r2game PRIVATE -O2 -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable
        -fno-strict-aliasing -fno-stack-protector ${_r2_cet} -fno-pie)
endif()
# R2_ARCH: the x86-64 level the game and runtime code are compiled for. x86-64-v3 (Haswell /
# Zen and later: AVX2, FMA, MOVBE, BMI2, LZCNT) makes the PowerPC's fused multiply-adds one
# instruction instead of a call into the C library and big-endian loads/stores one MOVBE.
# Floating-point contraction stays off: the game's separate multiplies and adds round as on
# the GameCube. Empty: the compiler's baseline (any x86-64; ARM builds: always the baseline).
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    set(R2_ARCH "x86-64-v3" CACHE STRING "x86-64 level for the game and runtime code (empty: baseline)")
else()
    set(R2_ARCH "" CACHE STRING "x86-64 level for the game and runtime code (empty: baseline)")
endif()
if(R2_ARCH)
    if(MSVC)
        set(_r2_arch "/clang:-march=${R2_ARCH}")
    else()
        set(_r2_arch "-march=${R2_ARCH}")
    endif()
endif()
# (clang-cl takes clang's own options behind /clang:; without it the option was ignored)
if(MSVC)
    set(_r2_fp "/clang:-ffp-contract=off")
else()
    set(_r2_fp "-ffp-contract=off")
endif()
target_compile_options(r2game PRIVATE ${_r2_arch} ${_r2_fp})
# (square roots inline, not through the C library for errno's sake)
if(MSVC)
    target_compile_options(r2game PRIVATE /clang:-fno-math-errno)
else()
    target_compile_options(r2game PRIVATE -fno-math-errno)
endif()
# Guest memory mapped directly on Linux x86-64 (src/runtime/ctx.h R2_FASTMEM, vm.cpp); OFF: the
# software TLB of the other platforms there too (R2_RWATCH needs it).
option(R2_FASTMEM "Linux x86-64: map the game's virtual memory directly" ON)
# R2_WATCH / R2_WATCH_VALUE in the recompiled code: a check at every store, so only in builds for it
option(R2_DEBUG_STORES "recompiled code reports its stores to R2_WATCH" OFF)
set(_r2_mem_defs "")
if(NOT R2_FASTMEM)
    list(APPEND _r2_mem_defs R2_NO_FASTMEM=1)
endif()
if(R2_DEBUG_STORES)
    list(APPEND _r2_mem_defs R2_STORE_WATCH=1)
endif()
target_compile_definitions(r2game PUBLIC ${_r2_mem_defs})

# --- rcheevos (RetroAchievements client): extern/rcheevos, MIT ------------------------------
file(GLOB R2_RCHEEVOS_SOURCES
    extern/rcheevos/src/rapi/*.c
    extern/rcheevos/src/rcheevos/*.c
    extern/rcheevos/src/rhash/*.c)
add_library(rcheevos STATIC ${R2_RCHEEVOS_SOURCES}
    extern/rcheevos/src/rc_client.c
    extern/rcheevos/src/rc_compat.c
    extern/rcheevos/src/rc_util.c
    extern/rcheevos/src/rc_version.c)
target_include_directories(rcheevos PUBLIC extern/rcheevos/include)
target_compile_definitions(rcheevos PUBLIC RC_CLIENT_SUPPORTS_HASH PRIVATE _CRT_SECURE_NO_WARNINGS)

# --- QR Code generator (Project Nayuki): extern/qrcodegen, MIT ---------------------------------
# the code ACHIEVEMENTS shows to log in from a phone (src/runtime/ra_phone.cpp)
add_library(qrcodegen STATIC extern/qrcodegen/qrcodegen.c)
target_include_directories(qrcodegen PUBLIC extern/qrcodegen)

# --- Lua 5.4 (mods' scripts): extern/lua, MIT; sol2 (its C++ binding): extern/sol2, MIT -------
# Lua is built as C++ (its .c files compiled as C++), without its stand-alone programs (lua.c). Mods run
# sandboxed: no files, programs or memory, only the API the runtime gives them (src/runtime/lua_core.cpp, lua_menu.cpp).
# Why C++ (2026-12-11, thread "Find the silent game closing"): built as C, a Lua error raised inside a C++ binding
# (sol2's "bad argument" check, any luaL_error) longjmp'd through C++ frames; clang-cl's unwind tables ran a
# destructor that had already run, the heap broke (0xC0000374) and Windows ended the game with no report. As C++,
# lua_error is a C++ throw and those frames unwind correctly. SOL_USING_CXX_LUA tells sol2 (no extern "C" headers,
# no catch-all of Lua's own throws).
file(GLOB R2_LUA_SOURCES extern/lua/*.c)
set_source_files_properties(${R2_LUA_SOURCES} PROPERTIES LANGUAGE CXX)
add_library(lua54 STATIC ${R2_LUA_SOURCES})
target_include_directories(lua54 PUBLIC extern/lua)
target_compile_definitions(lua54 PUBLIC SOL_USING_CXX_LUA=1)
target_compile_definitions(lua54 PRIVATE _CRT_SECURE_NO_WARNINGS)
add_library(sol2 INTERFACE)
target_include_directories(sol2 SYSTEM INTERFACE extern/sol2/include)
# every value from Lua checked (a wrong type is a Lua error, not a crash); errors to debug\lua.log
target_compile_definitions(sol2 INTERFACE SOL_ALL_SAFETIES_ON=1 SOL_PRINT_ERRORS=0)
target_link_libraries(sol2 INTERFACE lua54)

# --- meshoptimizer (mesh simplifying: rl_import.cpp's low-poly models): extern/meshoptimizer, MIT ----------------
# Its src\ files as released (v1.3, github.com/zeux/meshoptimizer), unchanged.
file(GLOB R2_MESHOPT_SOURCES extern/meshoptimizer/src/*.cpp)
add_library(meshoptimizer STATIC ${R2_MESHOPT_SOURCES})
target_include_directories(meshoptimizer PUBLIC extern/meshoptimizer/src)

# --- stb_image (mission select previews: preview.movie's JPEG frames, mission_previews.cpp): extern/stb, public domain --
# stb_image.h as released (v2.34, github.com/nothings/stb), unchanged; its code goes in one file (STB_IMAGE_STATIC).
add_library(stb INTERFACE)
target_include_directories(stb SYSTEM INTERFACE extern/stb)

# --- runtime ----------------------------------------------------------------------------
set(R2_RUNTIME_SOURCES
    src/runtime/main.cpp
    src/runtime/crash_report.cpp
    src/runtime/disc_reader.cpp
    src/runtime/memory.cpp
    src/runtime/cpu.cpp
    src/runtime/events.cpp
    src/runtime/pacing.cpp
    src/runtime/threads.cpp
    src/runtime/sjlj.cpp
    src/runtime/vm.cpp
    src/runtime/interp.cpp
    src/runtime/profiler.cpp
    src/runtime/object_track.cpp
    src/runtime/ext.cpp
    src/runtime/audio.cpp
    src/runtime/hle_musyx.cpp
    src/common/disc_image.cpp
    src/runtime/hw/musyx_dsp.cpp
    src/runtime/hle_os.cpp
    src/runtime/hw/hw.cpp
    src/runtime/hw/gx_fifo.cpp
    src/runtime/gfx/gx_bridge.cpp
    src/runtime/gfx/wireframe.cpp
    src/runtime/gfx/scorch_draw.cpp
    src/runtime/gfx/terrain_draw.cpp
    src/runtime/gfx/stars_draw.cpp
    src/runtime/gfx/planet_draw.cpp
    src/runtime/gfx/lighting_draw.cpp
    src/runtime/gfx/fog_volume.cpp
    src/runtime/gfx/tex_dump.cpp
    src/runtime/gfx/glow.cpp
    src/runtime/gfx/bloom.cpp
    src/runtime/gfx/warp.cpp
    src/runtime/gfx/hyperspace.cpp
    src/runtime/gfx/button_icons.cpp
    src/runtime/input.cpp
    src/runtime/gyro.cpp
    src/runtime/mouse_flight.cpp
    src/runtime/tunables.cpp
    src/runtime/camera_api.cpp
    src/runtime/free_cam.cpp
    src/runtime/camera_rig.cpp
    src/runtime/play_mode.cpp
    src/runtime/cam_keys.cpp
    src/runtime/settings.cpp
    src/runtime/hle_game.cpp
    src/runtime/craft_swap.cpp
    src/runtime/craft_variant.cpp
    src/runtime/bomb_bay.cpp
    src/runtime/charged_shot.cpp
    src/runtime/sound_memory.cpp
    src/runtime/lua_core.cpp
    src/runtime/mod_list.cpp
    src/runtime/mod_config.cpp
    src/runtime/mod_package.cpp
    src/runtime/lua_menu.cpp
    src/runtime/cheats.cpp
    src/runtime/lua_cheats.cpp
    src/runtime/player_team.cpp
    src/runtime/player_ion.cpp
    src/runtime/player_land.cpp
    src/runtime/collide_events.cpp
    src/runtime/trees.cpp
    src/runtime/lua_profile.cpp
    src/runtime/lua_play.cpp
    src/runtime/gfx/mod_tray.cpp
    src/runtime/lua_update.cpp
    src/runtime/lua_config.cpp
    src/runtime/lua_player.cpp
    src/runtime/wingman_cmd.cpp
    src/runtime/wingman_tune.cpp
    src/runtime/objects.cpp
    src/runtime/wingmen_ext.cpp
    src/runtime/level_assets.cpp
    src/runtime/model_bounds.cpp
    src/runtime/menu_ship.cpp
    src/runtime/model_look.cpp
    src/runtime/scorch.cpp
    src/runtime/hi_detail.cpp
    src/runtime/world_spawn.cpp
    src/runtime/pickup.cpp
    src/runtime/bolt_end.cpp
    src/runtime/game_sky.cpp
    src/runtime/lua_atat.cpp
    src/runtime/model_nodes.cpp
    src/runtime/bolt_glow.cpp
    src/runtime/bolt_pool.cpp
    src/runtime/distant_fire.cpp
    src/runtime/big_bolt.cpp
    src/runtime/space_debris.cpp
    src/runtime/weapon_models.cpp
    src/runtime/native_model.cpp
    src/runtime/pause_emblem.cpp
    src/runtime/liquid.cpp
    src/runtime/route.cpp
    src/runtime/placed_models.cpp
    src/runtime/model_collision.cpp
    src/runtime/shield_fx.cpp
    src/runtime/model_damage.cpp
    src/runtime/model_settings.cpp
    src/runtime/rs1_import.cpp
    src/runtime/rs_import.cpp
    src/runtime/rl_import.cpp
    src/runtime/game_paths.cpp
    src/runtime/effects.cpp
    src/runtime/custom_sound.cpp
    src/runtime/bolt_tex.cpp
    src/runtime/hardpoints.cpp
    src/runtime/sonic_mine.cpp
    src/runtime/target_comp.cpp
    src/runtime/locking_rocket.cpp
    src/runtime/spline_path.cpp
    src/runtime/trigger_zones.cpp
    src/runtime/flight_ceiling.cpp
    src/runtime/group_ctrl.cpp
    src/runtime/cutscene.cpp
    src/runtime/sound_limit.cpp
    src/runtime/ship_lights.cpp
    src/runtime/ship_nodes.cpp
    src/runtime/shoot_down.cpp
    src/runtime/hangar_bay.cpp
    src/runtime/scene_graph.cpp
    src/runtime/control.cpp
    src/runtime/walker.cpp
    src/runtime/ai_brain.cpp
    src/runtime/shuttle.cpp
    src/runtime/attach.cpp
    src/runtime/guns.cpp
    src/runtime/turret.cpp
    src/runtime/entity_skins.cpp
    src/runtime/ship_parts.cpp
    src/runtime/lua_hud.cpp
    src/runtime/hud_text.cpp
    src/runtime/lua_voice.cpp
    src/runtime/scene_voice_hold.cpp
    src/runtime/lua_pause.cpp
    src/runtime/lua_camera.cpp
    src/runtime/custom_level.cpp
    src/runtime/custom_mission.cpp
    src/runtime/environment.cpp
    src/runtime/weather.cpp
    src/runtime/lighting.cpp
    src/runtime/terrain.cpp
    src/runtime/level_thumb.cpp
    src/runtime/screenshot.cpp
    src/runtime/mission_select.cpp
    src/runtime/mission_grid.cpp
    src/runtime/mission_previews.cpp
    src/runtime/custom_missions_room.cpp
    src/runtime/award_screen.cpp
    src/runtime/nav.cpp
    src/runtime/lang.cpp
    src/runtime/gfx_settings.cpp
    src/runtime/sky.cpp
    src/runtime/sky_objects.cpp
    src/runtime/skybox_files.cpp
    src/runtime/lua_constants.cpp
    src/runtime/mods.cpp
    src/runtime/codes.cpp
    src/runtime/card_image.cpp
    src/runtime/dolphin_import.cpp
    src/runtime/gfx/menu.cpp
    src/runtime/gfx/touch.cpp
    src/runtime/gfx/sound_browser.cpp
    src/runtime/sfx_event.cpp
    src/runtime/savestate.cpp
    src/runtime/hotkeys.cpp
    src/runtime/achievements.cpp
    src/runtime/ra_phone.cpp
    src/runtime/ra_web_login.cpp
    src/runtime/http.cpp
    src/runtime/update.cpp
    src/runtime/cpu_speed.cpp
    src/runtime/discord.cpp
    src/runtime/save_sync.cpp
    src/runtime/recomp_saves_client.cpp
    src/runtime/coop.cpp
    src/runtime/coop_menu.cpp
    src/runtime/coop_net.cpp
    src/runtime/lua_coop.cpp
    src/runtime/netrelay.cpp)
if(ANDROID)
    add_library(red_two SHARED ${R2_RUNTIME_SOURCES})
    set_target_properties(red_two PROPERTIES OUTPUT_NAME main)  # libmain.so, what SDLActivity loads
else()
    add_executable(red_two ${R2_RUNTIME_SOURCES})
endif()
# Warnings that find bugs, on the runtime only (not the recompiled game). clang-cl's -Wall is -Weverything: 93k lines,
# mostly style (2026-12-13), so a list instead.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(red_two PRIVATE -Wunused-function -Wunused-variable -Wunused-const-variable -Wsign-compare
                           -Wimplicit-fallthrough -Wrange-loop-bind-reference -Wdeprecated-copy -Wbitwise-op-parentheses)
endif()
# The game's screens in Lua (menus\*.lua, src/runtime/lua_core.h) and their texts (menus\text): copied next to red_two.exe
# after each build, only the files not there yet, so edits made to the copies there are kept.
if(NOT ANDROID)
    add_custom_command(TARGET red_two POST_BUILD
        COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR}/menus -DDST=$<TARGET_FILE_DIR:red_two>/menus
                -DRECURSE=ON -P ${CMAKE_SOURCE_DIR}/tools/copy_missing.cmake
        VERBATIM)
    # The built-in tools and their scripts (leveleditor\<name>\, lua_core.h "Built-in tools"): every file, subfolders
    # too, whatever folders there are, copied next to red_two.exe only when missing (the copies there are the ones the
    # game runs; the Mission Creator's missions are in mods\my_missions, made from leveleditor\_templates\my_missions)
    add_custom_command(TARGET red_two POST_BUILD
        COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR}/leveleditor -DDST=$<TARGET_FILE_DIR:red_two>/leveleditor
                -DPATTERN=* -DRECURSE=ON -P ${CMAKE_SOURCE_DIR}/tools/copy_missing.cmake
        VERBATIM)
endif()
target_include_directories(red_two PRIVATE src/runtime extern/aurora/lib)
# The version (VERSION: bumped for each release)
file(STRINGS "${CMAKE_SOURCE_DIR}/VERSION" R2_VERSION LIMIT_COUNT 1)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/VERSION")
option(R2_RELEASE "a release build (tools/build_macos.sh strips its debug map)" OFF)
set_source_files_properties(src/runtime/update.cpp PROPERTIES COMPILE_DEFINITIONS "R2_VERSION=\"${R2_VERSION}\"")
# Discord (discord.cpp): Red Two's application on Discord's developer portal, for Rich Presence
# (empty: none)
set(R2_DISCORD_APP_ID "1574605819603984604" CACHE STRING "Discord application ID for Rich Presence (empty: no Rich Presence)")
set_source_files_properties(src/runtime/discord.cpp PROPERTIES COMPILE_DEFINITIONS
                            "R2_DISCORD_APP_ID=\"${R2_DISCORD_APP_ID}\"")
# Program icon: your own res/icon.ico (not in the repository) when it exists, else Red Two's
# own res/red_two.ico (no game artwork; what public builds use: -DR2_ICON=res/red_two.ico).
if(EXISTS "${CMAKE_SOURCE_DIR}/res/icon.ico")
    set(_r2_icon_default "${CMAKE_SOURCE_DIR}/res/icon.ico")
else()
    set(_r2_icon_default "${CMAKE_SOURCE_DIR}/res/red_two.ico")
endif()
set(R2_ICON "${_r2_icon_default}" CACHE FILEPATH "program icon (.ico, Windows)")
if(WIN32 AND R2_ICON)
    get_filename_component(_r2_icon "${R2_ICON}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
    if(EXISTS "${_r2_icon}")
        configure_file(res/red_two.rc.in "${CMAKE_BINARY_DIR}/red_two.rc" @ONLY)
        target_sources(red_two PRIVATE "${CMAKE_BINARY_DIR}/red_two.rc")
        set_source_files_properties("${CMAKE_BINARY_DIR}/red_two.rc" PROPERTIES OBJECT_DEPENDS "${_r2_icon}")
        target_compile_definitions(red_two PRIVATE R2_HAS_ICON=1)
    endif()
endif()
target_compile_definitions(red_two PRIVATE ${R2_DEFS})
target_compile_options(red_two PRIVATE ${_r2_arch} ${_r2_fp})
target_link_libraries(red_two PRIVATE r2game aurora::core aurora::gx aurora::vi aurora::pad xxHash::xxhash zstd::libzstd
    rcheevos qrcodegen PNG::PNG nlohmann_json::nlohmann_json sol2 meshoptimizer stb)
# gfx/terrain_draw.cpp, gfx/stars_draw.cpp, gfx/hyperspace.cpp, gfx/planet_draw.cpp, gfx/lighting_draw.cpp and gfx/fog_volume.cpp read Aurora's GX state (extern/aurora/lib/gx/gx.hpp), which includes absl's flat_hash_map
target_link_libraries(red_two PRIVATE absl::flat_hash_map)
# .r2mod packages (mod_package.cpp) unpack with zlib
if(TARGET ZLIB::ZLIB)
    target_link_libraries(red_two PRIVATE ZLIB::ZLIB)
endif()
# sol2's templates make large object files (MSVC's section limit)
if(MSVC)
    set_source_files_properties(src/runtime/lua_core.cpp src/runtime/lua_menu.cpp src/runtime/lua_play.cpp src/runtime/lua_pause.cpp src/runtime/lua_camera.cpp src/runtime/custom_level.cpp PROPERTIES COMPILE_OPTIONS /bigobj)
endif()
# Online co-op's transport (netrelay.cpp): libdatachannel over Mbed TLS, built once by
# tools/build_netdeps.ps1 (Windows) / tools/build_netdeps.sh. Not there: the build has no online co-op.
if(WIN32)
    set(_r2_netdeps_default "${CMAKE_SOURCE_DIR}/build/netdeps-win")
elseif(ANDROID)
    set(_r2_netdeps_default "${CMAKE_SOURCE_DIR}/build/netdeps-android")
elseif(APPLE)
    set(_r2_netdeps_default "${CMAKE_SOURCE_DIR}/build/netdeps-macos")
else()
    set(_r2_netdeps_default "${CMAKE_SOURCE_DIR}/build/netdeps-linux")
endif()
set(R2_NETDEPS "${_r2_netdeps_default}" CACHE PATH "online co-op's libraries (tools/build_netdeps.*)")
if(EXISTS "${R2_NETDEPS}/include/rtc/rtc.hpp")
    set_source_files_properties(src/runtime/netrelay.cpp PROPERTIES
        COMPILE_DEFINITIONS "NET_WEBRTC;RTC_STATIC" INCLUDE_DIRECTORIES "${R2_NETDEPS}/include")
    set(_r2_net_libs "")
    foreach(_l datachannel juice usrsctp mbedtls mbedx509 mbedcrypto)
        if(WIN32)
            list(APPEND _r2_net_libs "${R2_NETDEPS}/lib/${_l}.lib")
        else()
            list(APPEND _r2_net_libs "${R2_NETDEPS}/lib/lib${_l}.a")
        endif()
    endforeach()
    target_link_libraries(red_two PRIVATE ${_r2_net_libs})
    if(WIN32)
        target_link_libraries(red_two PRIVATE bcrypt crypt32)
    endif()
    message(STATUS "Online co-op: ${R2_NETDEPS}")
else()
    message(STATUS "Online co-op: left out (no ${R2_NETDEPS}: tools/build_netdeps.ps1 / .sh)")
endif()
if(WIN32)
    target_link_libraries(red_two PRIVATE winmm dbghelp winhttp ws2_32 iphlpapi ZLIB::ZLIB)
elseif(ANDROID)
    # Android: position-independent (save states then load only within a session: the system
    # puts the library anywhere), no stack protector (as the generated code), segments aligned
    # for devices with 16 KiB pages. The C++ runtime is linked in (ANDROID_STL=c++_static).
    target_compile_options(red_two PRIVATE -fno-strict-aliasing -fno-stack-protector)
    target_link_options(red_two PRIVATE -Wl,-z,max-page-size=16384 -Wl,--no-undefined)
    target_link_libraries(red_two PRIVATE android log dl)
elseif(APPLE)
    # macOS: position-independent (the arm64 loader requires it; save states then load only
    # within a session, as on Android), no stack protector (as the generated code), a 16 MiB
    # main-thread stack as on Windows. Built as Red Two.app (tools/build_macos.sh).
    target_compile_options(red_two PRIVATE -fno-strict-aliasing -fno-stack-protector)
    target_link_options(red_two PRIVATE -Wl,-stack_size,0x1000000)
    set_target_properties(red_two PROPERTIES
        MACOSX_BUNDLE TRUE
        OUTPUT_NAME "Red Two"
        MACOSX_BUNDLE_BUNDLE_NAME "Red Two"
        MACOSX_BUNDLE_GUI_IDENTIFIER "io.github.gminustwo.redtwo"
        MACOSX_BUNDLE_BUNDLE_VERSION "${R2_VERSION}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${R2_VERSION}"
        MACOSX_BUNDLE_ICON_FILE "red_two.icns"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_SOURCE_DIR}/res/Info.plist.in")
    if(EXISTS "${CMAKE_SOURCE_DIR}/res/red_two.icns")
        target_sources(red_two PRIVATE res/red_two.icns)
        set_source_files_properties(res/red_two.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    endif()
else()
    # Not a position-independent executable (save states hold return addresses into it, as
    # /DYNAMICBASE:NO on Windows); names in the dynamic symbol table for crash call stacks; the
    # C++ runtime linked in (the Steam Deck's own libstdc++ may be older than the build's);
    # libraries found next to it (an AppImage's usr/lib, or the build tree's).
    target_compile_options(red_two PRIVATE -fno-strict-aliasing -fno-stack-protector ${_r2_cet} -fno-pie)
    target_link_options(red_two PRIVATE -no-pie -rdynamic -static-libstdc++ -static-libgcc)
    set_target_properties(red_two PROPERTIES INSTALL_RPATH "$ORIGIN/../lib" BUILD_RPATH_USE_ORIGIN ON)
    target_link_libraries(red_two PRIVATE dl pthread)
endif()
if(MSVC)
    # /GS-: save states keep the guest threads' host stacks, also into a later session, whose
    # stack cookies differ (the generated code is built without them too)
    target_compile_options(red_two PRIVATE -fno-strict-aliasing /GS-)
    # GUI subsystem (no console window), still entering through main(). No ASLR: those stacks
    # hold return addresses into the exe (savestate.h).
    target_link_options(red_two PRIVATE /STACK:16777216 /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup /DYNAMICBASE:NO)
    # UTF-8 as the process code page (Windows 10 1903+): fopen and the A functions take the
    # UTF-8 paths SDL gives (the program's folder, which may be anywhere: portable user folder)
    target_sources(red_two PRIVATE res/red_two.manifest)
    # A CPU without R2_ARCH's instructions gets a message box instead of a silent crash: the check
    # is compiled for the baseline and runs before anything else (cpu_check.cpp)
    if(R2_ARCH AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
        target_sources(red_two PRIVATE src/runtime/cpu_check.cpp)
        set_source_files_properties(src/runtime/cpu_check.cpp PROPERTIES
            COMPILE_OPTIONS "/clang:-march=x86-64" COMPILE_DEFINITIONS R2_CPU_CHECK=1)
        target_link_options(red_two PRIVATE /INCLUDE:r2CpuCheck)
    endif()
endif()

# Dawn and SDL3 are DLLs on Windows: copy them next to the executable.
if(WIN32)
    include(extern/aurora/cmake/AuroraCopyRuntimeDLLs.cmake)
    aurora_copy_runtime_dlls(red_two)
endif()

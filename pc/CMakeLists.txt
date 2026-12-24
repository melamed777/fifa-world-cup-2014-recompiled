# Cross-platform build of the recompiled game (ReXGlue project): Windows and
# Linux / SteamOS (Steam Deck).
#
# This folder is also where code generation runs: generated/ (local only, never
# committed) holds the C++ translated from the game. SDK boilerplate lives in
# generated/rexglue.cmake.

cmake_minimum_required(VERSION 3.25)
# LLVM's resource compiler, when it's there, as in the launcher: given Windows'
# rc.exe, CMake's clang preprocessing step for the .rc hangs.
if(WIN32 AND NOT CMAKE_RC_COMPILER)
  find_program(LLVM_RC llvm-rc HINTS "$ENV{ProgramFiles}/LLVM/bin")
  if(LLVM_RC)
    set(CMAKE_RC_COMPILER "${LLVM_RC}")
  endif()
endif()
project(fifawc14 LANGUAGES CXX)
# Only Windows has resources (the version stamp and the embedded button
# pictures); Linux reads the pictures file copied next to the executable.
if(WIN32)
  enable_language(RC)
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Target the SSE4.2 baseline (Intel Nehalem / AMD Bulldozer and newer, the same as
# the SDK) rather than AVX2 (-march=x86-64-v3): AVX2 kept processors from before
# 2013 (and some newer low-end ones) from starting the game at all.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|x86_64|amd64")
    add_compile_options(-march=x86-64-v2)
endif()

# Release builds keep line tables (function names and line numbers, no
# variables) in a PDB beside each binary, for reading players' crash reports.
# The code is the same; the PDBs go in the private symbols zip, not the release
# (installer/package.ps1). /OPT:REF,ICF as without /DEBUG, so the size stays.
if(WIN32)
    add_compile_options($<$<CONFIG:Release>:-gline-tables-only> $<$<CONFIG:Release>:-gcodeview>)
    add_link_options($<$<CONFIG:Release>:LINKER:/DEBUG> $<$<CONFIG:Release>:LINKER:/OPT:REF>
                     $<$<CONFIG:Release>:LINKER:/OPT:ICF>)
endif()

include(generated/rexglue.cmake)

# Sources: the app (src/) and the game fixes (fixes/).
set(FIXES ${CMAKE_CURRENT_SOURCE_DIR}/fixes)
set(FIFAWC14_SOURCES
    src/main.cpp
    src/data_folder.cpp
    src/fps_counter.cpp
    src/quit_shortcut.cpp
    src/frame_rate.cpp
    src/launcher_redirect.cpp
    src/thread_stats.cpp
    src/system_report.cpp
    src/game_window.cpp
    src/game_files.cpp
    src/game_text.cpp
    ${FIXES}/kernel_stubs.cpp
    ${FIXES}/gpu_memcpy.cpp
    ${FIXES}/boot_race_fixes.cpp
    ${FIXES}/present_interval.cpp
    ${FIXES}/lua_errors.cpp
    ${FIXES}/memory_pools.cpp
    ${FIXES}/catalogue_unlocks.cpp
    ${FIXES}/ring_wait_sleep.cpp
)

if(WIN32)
    add_executable(fifawc14 WIN32 ${FIFAWC14_SOURCES})
else()
    add_executable(fifawc14 ${FIFAWC14_SOURCES})
endif()

rexglue_setup_target(fifawc14 GPU_PLUGINS xenos)
# Properties, Details in Explorer: name, version, publisher.
if(WIN32)
    include(${CMAKE_CURRENT_SOURCE_DIR}/../installer/version_resource.cmake)
    add_version_resource(fifawc14 "2014 FIFA World Cup Brazil: Recompiled - Game" "fifawc14.exe")
endif()
# The version in the log's session report (src/system_report.cpp).
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/../VERSION GAME_VERSION)
string(STRIP "${GAME_VERSION}" GAME_VERSION)
set_property(SOURCE src/system_report.cpp APPEND PROPERTY COMPILE_DEFINITIONS "GAME_VERSION=\"${GAME_VERSION}\"")
# The PS3 button pictures (src/game_files.cpp): embedded in the Windows exe as
# resource 300, or copied next to the Linux executable (the SDK's Linux target
# has no RC language).
if(WIN32)
    target_sources(fifawc14 PRIVATE src/game_files.rc)
    set_property(SOURCE src/game_files.rc APPEND PROPERTY OBJECT_DEPENDS
                 ${CMAKE_CURRENT_SOURCE_DIR}/data/playstation_buttons.bin)
else()
    add_custom_command(TARGET fifawc14 POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_CURRENT_SOURCE_DIR}/data/playstation_buttons.bin
            $<TARGET_FILE_DIR:fifawc14>/playstation_buttons.bin
        VERBATIM)
endif()
# The game window's 16:9 resizing hooks the window with SetWindowSubclass.
if(WIN32)
    target_link_libraries(fifawc14 PRIVATE comctl32)
endif()
# The SDK's Linux target sets $ORIGIN RPATH but doesn't copy librexruntime.so
# (or the shared Tracy client used by non-Release builds), so do it here as the
# Windows helper does for its DLLs.
if(UNIX AND NOT APPLE)
    add_custom_command(TARGET fifawc14 POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:rex::runtime>
            $<TARGET_FILE_DIR:fifawc14>
        VERBATIM)
    if(TARGET rex::TracyClient)
        add_custom_command(TARGET fifawc14 POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:rex::TracyClient>
                $<TARGET_FILE_DIR:fifawc14>
            VERBATIM)
    endif()
endif()

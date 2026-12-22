cmake_minimum_required(VERSION 3.20)
project(MP7Recomp LANGUAGES C CXX)
if(APPLE)
  # tools/gp7video builds Dolphin's Metal backend.
  enable_language(OBJC)
  enable_language(OBJCXX)
endif()

# Version reported to Recomp Achievements; the release workflow passes the tag.
set(MP7_RECOMP_VERSION "dev" CACHE STRING "")

# Keep all binaries (MP7Recomp, MP7RecompRunner, MP7RecompPrepare,
# moderngekko-port, dolrecomp) and Sys/ together in the top of the build dir.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(MODERNGEKKO_ENABLE_DOLPHIN_RUNTIME ON CACHE BOOL "" FORCE)
set(MODERNGEKKO_FRONTEND_NAME "Mario Party 7 Recompiled" CACHE STRING "")
set(MODERNGEKKO_LAUNCHER_OUTPUT_NAME "MP7Recomp" CACHE STRING "")
set(MODERNGEKKO_RUNNER_OUTPUT_NAME "MP7RecompRunner" CACHE STRING "")
set(MODERNGEKKO_USER_DIRECTORY_NAME "MP7Recomp" CACHE STRING "")
set(MODERNGEKKO_DEFAULT_WINDOW_TITLE "Mario Party 7" CACHE STRING "")
set(MODERNGEKKO_REQUIRED_DISC_ID "GP7E01" CACHE STRING "")
set(MODERNGEKKO_PORTABLE_DEFAULT_GAME ON CACHE BOOL "")
set(MODERNGEKKO_GAMECUBE_CONTROLLERS ON CACHE BOOL "")
if(NOT MODERNGEKKO_GAME_SETTINGS_OVERRIDE)
  set(MODERNGEKKO_GAME_SETTINGS_OVERRIDE
      "${CMAKE_CURRENT_SOURCE_DIR}/config/GameSettings/GP7E01.ini"
      CACHE FILEPATH "")
endif()

add_subdirectory(lib/ModernGekko)

# Recomp Achievements SDK (no-op outside RecompLauncher; zero external accounts).
set(RL_ACH_TESTS OFF CACHE BOOL "" FORCE)
set(RL_ACH_SAMPLES OFF CACHE BOOL "" FORCE)
set(RL_ACH_RETROACHIEVEMENTS OFF CACHE BOOL "" FORCE)
add_subdirectory(lib/RecompAchievements/sdk)

# Phase 3 parts of the native host, each with its own CMakeLists.txt (one owner per folder).
foreach(_mp7_part gp7runtime gp7video gp7audio)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/${_mp7_part}/CMakeLists.txt")
    add_subdirectory(tools/${_mp7_part})
  endif()
endforeach()

# Move upstream moderngekko-run out of the root build dir so our MP7-specific
# runner (with 4-port local multiplayer + GameCube Netplay + Mic + Achievements)
# owns MP7RecompRunner.
set_target_properties(moderngekko-run PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/upstream")

if(TARGET SDL3::SDL3)
  set(_mp7_sdl_target SDL3::SDL3)
elseif(TARGET SDL3::SDL3-static)
  set(_mp7_sdl_target SDL3::SDL3-static)
else()
  set(_mp7_sdl_target "")
endif()

# Mario Party 7 native runner (4-port local multiplayer + GameCube Netplay).
add_executable(mp7-runner
  tools/mp7_run.cpp
  tools/mp7_region.cpp
  tools/mp7_replay.cpp
  tools/mp7_start_at.cpp
  tools/mp7_start_at_core.cpp
  tools/mp7_hle.cpp
  tools/mp7_hle_card.cpp
  tools/mp7_hle_disc.cpp
  tools/mp7_hle_mic.cpp
  tools/mp7_hle_pad.cpp
  tools/mp7_hle_restart.cpp
  tools/mp7_hle_time.cpp
  tools/mp7_netplay.cpp
  lib/ModernGekko/tools/netplay_compatibility.cpp
  lib/ModernGekko/tools/frontend_config.cpp
  lib/ModernGekko/tools/dol_patch.cpp
  lib/ModernGekko/vendor/dolphin/Externals/imgui/imgui/backends/imgui_impl_sdl3.cpp
  lib/ModernGekko/vendor/dolphin/Externals/imgui/imgui/backends/imgui_impl_sdlrenderer3.cpp)
set_target_properties(mp7-runner PROPERTIES
  OUTPUT_NAME "${MODERNGEKKO_RUNNER_OUTPUT_NAME}"
  CXX_STANDARD 23
  CXX_STANDARD_REQUIRED ON
  CXX_EXTENSIONS OFF)
target_include_directories(mp7-runner PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/lib/ModernGekko/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/lib/ModernGekko/tools"
  "${CMAKE_CURRENT_SOURCE_DIR}/lib/ModernGekko/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/lib/ModernGekko/vendor/dolphin/Source/Core"
  "${CMAKE_CURRENT_SOURCE_DIR}/lib/ModernGekko/vendor/dolphin/GXRuntime/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/lib/ModernGekko/vendor/dolphin/Externals/imgui/imgui/backends")
target_compile_definitions(mp7-runner PRIVATE
  MP7_RECOMP_VERSION="${MP7_RECOMP_VERSION}"
  MODERNGEKKO_RUNNER_NAME="${MODERNGEKKO_RUNNER_OUTPUT_NAME}"
  MODERNGEKKO_USER_DIRECTORY_NAME="${MODERNGEKKO_USER_DIRECTORY_NAME}"
  MODERNGEKKO_DEFAULT_WINDOW_TITLE="${MODERNGEKKO_DEFAULT_WINDOW_TITLE}"
  MODERNGEKKO_REQUIRED_DISC_ID="${MODERNGEKKO_REQUIRED_DISC_ID}"
  MODERNGEKKO_PORTABLE_DEFAULT_GAME=1
  MODERNGEKKO_GAMECUBE_CONTROLLERS=1)
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  target_compile_definitions(mp7-runner PRIVATE _ARCH_64=1)
else()
  target_compile_definitions(mp7-runner PRIVATE _ARCH_32=1)
endif()
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x64|x86_64|amd64|AMD64")
  target_compile_definitions(mp7-runner PRIVATE _M_X86_64=1)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
  target_compile_definitions(mp7-runner PRIVATE _M_ARM_64=1)
else()
  target_compile_definitions(mp7-runner PRIVATE _M_GENERIC=1)
endif()
target_link_libraries(mp7-runner PRIVATE
  ModernGekko::Runtime core uicommon imgui rl_achievements ${_mp7_sdl_target})
if(WIN32)
  target_compile_definitions(mp7-runner PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
  if(MSVC)
    target_compile_options(mp7-runner PRIVATE /Zc:preprocessor)
  endif()
endif()
if(UNIX AND NOT APPLE)
  set_target_properties(mp7-runner PROPERTIES INSTALL_RPATH "$ORIGIN/lib")
endif()
add_custom_command(TARGET mp7-runner POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory
          "${CMAKE_CURRENT_SOURCE_DIR}/lib/ModernGekko/vendor/dolphin/Data/Sys"
          "$<TARGET_FILE_DIR:mp7-runner>/Sys"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
          "${MODERNGEKKO_GAME_SETTINGS_OVERRIDE}"
          "$<TARGET_FILE_DIR:mp7-runner>/Sys/GameSettings/GP7E01.ini")

# Headless setup/extraction helper for RecompLauncher (supports ISO/RVZ/GCZ/WIA
# and extracted folders, writes strictly under {data}, emits progress lines).
add_executable(mp7-prepare tools/mp7_prepare.cpp tools/mp7_overlays.cpp tools/mp7_region.cpp)
set_target_properties(mp7-prepare PROPERTIES
  OUTPUT_NAME "MP7RecompPrepare"
  CXX_STANDARD 23
  CXX_STANDARD_REQUIRED ON
  CXX_EXTENSIONS OFF)
target_include_directories(mp7-prepare PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/lib/ModernGekko/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/lib/ModernGekko/vendor/dolphin/Source/Core"
  "${CMAKE_CURRENT_SOURCE_DIR}/lib/ModernGekko/vendor/dolphin/Source/Core/Core/PowerPC/StaticRecomp"
  "${CMAKE_CURRENT_SOURCE_DIR}/lib/ModernGekko/vendor/dolphin/GXRuntime/include")
# Players rebuild their libraries after an update only if one of these files changed.
set(_mp7_dolphin "${CMAKE_CURRENT_SOURCE_DIR}/lib/ModernGekko/vendor/dolphin")
set(_mp7_hash_dir "${CMAKE_CURRENT_BINARY_DIR}/mp7_generated")
add_custom_target(mp7-generator-hash
  COMMAND ${CMAKE_COMMAND} "-DDOLPHIN_DIR=${_mp7_dolphin}"
          "-DOUTPUT=${_mp7_hash_dir}/mp7_generator_hash.h"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/tools/generator_hash.cmake"
  BYPRODUCTS "${_mp7_hash_dir}/mp7_generator_hash.h"
  VERBATIM)
add_dependencies(mp7-prepare mp7-generator-hash)
target_include_directories(mp7-prepare PRIVATE "${_mp7_hash_dir}")
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.24)
  target_link_libraries(mp7-prepare PRIVATE
    "$<LINK_LIBRARY:WHOLE_ARCHIVE,moderngekko>"
    discio core uicommon MbedTLS::mbedtls ${_mp7_sdl_target})
elseif((UNIX AND NOT APPLE) OR MINGW)
  target_link_libraries(mp7-prepare PRIVATE
    "-Wl,--whole-archive" moderngekko "-Wl,--no-whole-archive"
    discio core uicommon MbedTLS::mbedtls ${_mp7_sdl_target})
else()
  target_link_libraries(mp7-prepare PRIVATE
    ModernGekko::Runtime discio core uicommon ${_mp7_sdl_target})
endif()
if(WIN32)
  target_compile_definitions(mp7-prepare PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
  if(MSVC)
    target_compile_options(mp7-prepare PRIVATE /Zc:preprocessor)
  endif()
endif()
if(UNIX AND NOT APPLE)
  set_target_properties(mp7-prepare PROPERTIES INSTALL_RPATH "$ORIGIN/lib")
endif()

# Point-and-click portable setup for the Windows release zip: picks the disc
# image and install folder, runs MP7RecompPrepare, writes Play.bat. Installs
# nothing outside the chosen folder.
if(WIN32)
  add_executable(mp7-setup-gui WIN32 tools/mp7_setup_gui.cpp)
  set_target_properties(mp7-setup-gui PROPERTIES
    OUTPUT_NAME "MP7RecompPortable"
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF)
  target_compile_definitions(mp7-setup-gui PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
  target_link_libraries(mp7-setup-gui PRIVATE comctl32 ole32 shell32 uuid)
  if(MINGW)
    target_link_options(mp7-setup-gui PRIVATE -municode)
  endif()
endif()

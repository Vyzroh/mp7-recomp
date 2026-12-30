# gp7runtime: the native host. Runs the recompiled module and overlay library on
# its own machine model (CPU hooks, one guest clock, PI/VI, stand-ins for the
# other devices) with the same replacement handlers as the runner, and without
# the emulator core.
#
# Targets:
#   gp7-native   MP7NativeHost, headless for now (docs/phase3/host-and-timing.md)
#
# Interfaces for the other parts:
#   include/gp7runtime/machine.hpp     what a device gets: RAM, clock, events, interrupts, registers
#   include/gp7runtime/video_port.hpp  where the pipe, CP/PE and scan-out go (null stand-in here)
# Audio plugs in through mp7::host::RegisterPart (tools/mp7_host.hpp) and
# gp7audio::AudioHost; video through gp7video::VideoHost behind a VideoPort.

if(NOT TARGET common)
  message(STATUS "gp7runtime: Dolphin target common missing; skipping gp7runtime")
  return()
endif()

set(GP7RUNTIME_ROOT "${CMAKE_SOURCE_DIR}")
set(GP7RUNTIME_DOLPHIN "${GP7RUNTIME_ROOT}/lib/ModernGekko/vendor/dolphin")

set_property(GLOBAL APPEND PROPERTY JOB_POOLS gp7runtime_jobs=8)

add_executable(gp7-native
  src/main.cpp
  src/core.cpp
  src/devices.cpp
  src/video_null.cpp
  src/boot.cpp
  src/native_host.cpp
  src/pack_manager.cpp
  src/pack_status.cpp
  src/netplay.cpp
  src/netplay_protocol.cpp
  src/lobby_script.cpp
  src/card_sync.cpp
  src/host_log.cpp
  src/crash_report.cpp
  src/session_log.cpp
  src/sampler.cpp
  src/thread_placement.cpp
  src/diag.cpp
  src/mic_cubeb.cpp
  src/precise_sleep.cpp
  src/achievements.cpp
  src/save_paths.cpp
  src/savestate_format.cpp
  src/savestate.cpp
  src/video_options.cpp
  src/settings_config.cpp
  src/randomizer.cpp
  # Player Gecko / Action Replay codes; Dolphin's AR decrypter (Common only).
  src/cheats.cpp
  ${GP7RUNTIME_DOLPHIN}/Source/Core/Core/Cheats/ARDecrypt.cpp
  # config.ini reader shared with the runner (uses only the standard library).
  ${GP7RUNTIME_ROOT}/lib/ModernGekko/tools/frontend_config.cpp
  src/audio_gp7.cpp
  # The audio part's library-level handlers and output (tools/gp7audio).
  ${GP7RUNTIME_ROOT}/tools/gp7audio/audio_hle.cpp
  ${GP7RUNTIME_ROOT}/tools/gp7audio/audio_out.cpp
  # The replacement handlers that need nothing from the emulator core.
  ${GP7RUNTIME_ROOT}/tools/mp7_region.cpp
  ${GP7RUNTIME_ROOT}/tools/mp7_start_at_core.cpp
  ${GP7RUNTIME_ROOT}/tools/mp7_hle_card.cpp
  ${GP7RUNTIME_ROOT}/tools/mp7_hle_disc.cpp
  ${GP7RUNTIME_ROOT}/tools/mp7_hle_mic.cpp
  ${GP7RUNTIME_ROOT}/tools/mp7_hle_pad.cpp
  ${GP7RUNTIME_ROOT}/tools/mp7_hle_restart.cpp
  ${GP7RUNTIME_ROOT}/tools/mp7_hle_time.cpp
  # The overlay library's loader (uses only Common's file and library helpers).
  ${GP7RUNTIME_DOLPHIN}/Source/Core/Core/PowerPC/StaticRecomp/StaticRecompOverlays.cpp
  # The card file classes the card part uses (files only, no emulator state).
  ${GP7RUNTIME_DOLPHIN}/Source/Core/Core/HW/GCMemcard/GCMemcard.cpp
  ${GP7RUNTIME_DOLPHIN}/Source/Core/Core/HW/GCMemcard/GCMemcardIO.cpp
  ${GP7RUNTIME_DOLPHIN}/Source/Core/Core/HW/GCMemcard/GCMemcardHacks.cpp
  ${GP7RUNTIME_DOLPHIN}/Source/Core/Core/HW/GCMemcard/GCIFile.cpp
  ${GP7RUNTIME_DOLPHIN}/Source/Core/Core/HW/GCMemcard/GCMemcardUtils.cpp)
set_target_properties(gp7-native PROPERTIES
  OUTPUT_NAME MP7NativeHost
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
  CXX_STANDARD 23
  CXX_STANDARD_REQUIRED ON
  CXX_EXTENSIONS OFF
  JOB_POOL_COMPILE gp7runtime_jobs
  JOB_POOL_LINK gp7runtime_jobs)
target_include_directories(gp7-native PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${GP7RUNTIME_ROOT}/tools"
  "${GP7RUNTIME_ROOT}/lib/ModernGekko/tools"
  "${GP7RUNTIME_DOLPHIN}/Source/Core"
  "${GP7RUNTIME_DOLPHIN}/GXRuntime/include")
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  target_compile_definitions(gp7-native PRIVATE _ARCH_64=1)
endif()
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x64|x86_64|amd64|AMD64")
  target_compile_definitions(gp7-native PRIVATE _M_X86_64=1)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
  target_compile_definitions(gp7-native PRIVATE _M_ARM_64=1)
endif()
target_compile_definitions(gp7-native PRIVATE MODERNGEKKO_GAMECUBE_CONTROLLERS=1
  MP7_RECOMP_VERSION="${MP7_RECOMP_VERSION}")
if(WIN32)
  target_compile_definitions(gp7-native PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
  if(MSVC)
    target_compile_options(gp7-native PRIVATE /Zc:preprocessor)
    # Symbols for profilers (GP7_SAMPLE, src/sampler.cpp); the code is the same.
    target_compile_options(gp7-native PRIVATE /Z7)
    target_link_options(gp7-native PRIVATE /DEBUG /OPT:REF /OPT:ICF)
  endif()
endif()
target_link_libraries(gp7-native PRIVATE common gp7audio_core cubeb::cubeb rl_achievements)  # cubeb: sound output
if(WIN32)
  target_link_libraries(gp7-native PRIVATE ws2_32 iphlpapi powrprof shell32 ole32)  # netplay.cpp; diag.cpp; save_paths.cpp; local_addresses.cpp
endif()
target_include_directories(gp7-native PRIVATE "${GP7RUNTIME_ROOT}/tools/gp7audio")
if(TARGET SDL3::SDL3)
  target_link_libraries(gp7-native PRIVATE SDL3::SDL3)
elseif(TARGET SDL3::SDL3-static)
  target_link_libraries(gp7-native PRIVATE SDL3::SDL3-static)
elseif(TARGET SDL3::SDL3-shared)
  target_link_libraries(gp7-native PRIVATE SDL3::SDL3-shared)
endif()

# The settings window's logo as a C++ array (logo_png.hpp), so the host needs no picture file.
set(GP7RUNTIME_LOGO "${CMAKE_CURRENT_SOURCE_DIR}/assets/settings_logo.png")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${GP7RUNTIME_LOGO}")
file(READ "${GP7RUNTIME_LOGO}" logo_hex HEX)
string(REGEX REPLACE "(..)" "0x\\1," logo_bytes "${logo_hex}")
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/logo_png.hpp" CONTENT
  "#pragma once\ninline constexpr unsigned char kLogoPng[] = {@logo_bytes@};\n" @ONLY)

# The renderer of tools/gp7video instead of the null stand-in (--video <backend>).
# Off by default: it builds all of VideoCommon.
option(GP7RUNTIME_WITH_GP7VIDEO "Native host draws through tools/gp7video" OFF)
if(GP7RUNTIME_WITH_GP7VIDEO)
  target_sources(gp7-native PRIVATE
    src/video_gp7.cpp
    src/shader_cache.cpp
    src/window_sdl.cpp
    src/lobby_sdl.cpp
    src/lobby_ui.cpp
    src/controls_config.cpp
    src/local_addresses.cpp
    src/settings_ui.cpp
    src/compile_ui.cpp
    third_party/imgui_backends/imgui_impl_sdl3.cpp
    third_party/imgui_backends/imgui_impl_sdlrenderer3.cpp)
  target_include_directories(gp7-native PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui_backends"
    "${CMAKE_CURRENT_BINARY_DIR}/generated")
  target_compile_definitions(gp7-native PRIVATE GP7RUNTIME_WITH_GP7VIDEO=1)
  target_link_libraries(gp7-native PRIVATE gp7video imgui)
endif()

# Test of the cheat code parser and engine on a fake RAM (tests/test_cheat_codes.py runs it).
add_executable(gp7-cheats-test
  tests/cheats_test.cpp
  src/cheats.cpp
  ${GP7RUNTIME_DOLPHIN}/Source/Core/Core/Cheats/ARDecrypt.cpp)
set_target_properties(gp7-cheats-test PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
  CXX_STANDARD 23
  CXX_STANDARD_REQUIRED ON
  CXX_EXTENSIONS OFF)
target_include_directories(gp7-cheats-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${GP7RUNTIME_DOLPHIN}/Source/Core")
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  target_compile_definitions(gp7-cheats-test PRIVATE _ARCH_64=1)
endif()
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x64|x86_64|amd64|AMD64")
  target_compile_definitions(gp7-cheats-test PRIVATE _M_X86_64=1)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
  target_compile_definitions(gp7-cheats-test PRIVATE _M_ARM_64=1)
endif()
if(WIN32)
  target_compile_definitions(gp7-cheats-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
  if(MSVC)
    target_compile_options(gp7-cheats-test PRIVATE /Zc:preprocessor)
  endif()
endif()
target_link_libraries(gp7-cheats-test PRIVATE common)

# Test of the netplay save sync framing and folder copy (tests/test_card_sync.py runs it).
add_executable(gp7-card-sync-test tests/card_sync_test.cpp src/card_sync.cpp)
set_target_properties(gp7-card-sync-test PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
  CXX_STANDARD 23
  CXX_STANDARD_REQUIRED ON
  CXX_EXTENSIONS OFF)
target_include_directories(gp7-card-sync-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

# Netplay without a game: messages, lobby, refusals and a lockstep game on a made-up RAM
# (tests/test_netplay.py runs its parts).
add_executable(gp7-netplay-test
  tests/netplay_test.cpp
  src/netplay.cpp
  src/netplay_protocol.cpp
  src/card_sync.cpp)
set_target_properties(gp7-netplay-test PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
  CXX_STANDARD 23
  CXX_STANDARD_REQUIRED ON
  CXX_EXTENSIONS OFF)
target_include_directories(gp7-netplay-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${GP7RUNTIME_DOLPHIN}/Source/Core")
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  target_compile_definitions(gp7-netplay-test PRIVATE _ARCH_64=1)
endif()
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x64|x86_64|amd64|AMD64")
  target_compile_definitions(gp7-netplay-test PRIVATE _M_X86_64=1)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
  target_compile_definitions(gp7-netplay-test PRIVATE _M_ARM_64=1)
endif()
if(WIN32)
  target_compile_definitions(gp7-netplay-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
  if(MSVC)
    target_compile_options(gp7-netplay-test PRIVATE /Zc:preprocessor)
  endif()
  target_link_libraries(gp7-netplay-test PRIVATE ws2_32)
else()
  find_package(Threads REQUIRED)
  target_link_libraries(gp7-netplay-test PRIVATE Threads::Threads)
endif()

# Startup settings screen: config.ini helper unit test and standalone UI demo.
add_executable(gp7-settings-config-test
  tests/settings_config_test.cpp
  src/settings_config.cpp
  src/pack_status.cpp
  src/local_addresses.cpp)
set_target_properties(gp7-settings-config-test PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
  CXX_STANDARD 23
  CXX_STANDARD_REQUIRED ON
  CXX_EXTENSIONS OFF)
target_include_directories(gp7-settings-config-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
if(WIN32)
  target_compile_definitions(gp7-settings-config-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
  target_link_libraries(gp7-settings-config-test PRIVATE ws2_32 iphlpapi)
endif()

if(TARGET imgui AND (TARGET SDL3::SDL3 OR TARGET SDL3::SDL3-static OR TARGET SDL3::SDL3-shared))
  add_executable(gp7-settings-ui-demo
    tests/settings_ui_demo.cpp
    src/settings_config.cpp
    src/controls_config.cpp
    src/local_addresses.cpp
    src/pack_manager.cpp
    src/pack_status.cpp
    src/thread_placement.cpp
    src/diag.cpp
    src/settings_ui.cpp
    src/compile_ui.cpp
    third_party/imgui_backends/imgui_impl_sdl3.cpp
    third_party/imgui_backends/imgui_impl_sdlrenderer3.cpp)
  set_target_properties(gp7-settings-ui-demo PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    JOB_POOL_COMPILE gp7runtime_jobs
    JOB_POOL_LINK gp7runtime_jobs)
  target_include_directories(gp7-settings-ui-demo PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui_backends"
    "${GP7RUNTIME_DOLPHIN}/Source/Core")
  target_compile_definitions(gp7-settings-ui-demo PRIVATE
    MP7_RECOMP_VERSION="${MP7_RECOMP_VERSION}")
  if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    target_compile_definitions(gp7-settings-ui-demo PRIVATE _ARCH_64=1)
  endif()
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "x64|x86_64|amd64|AMD64")
    target_compile_definitions(gp7-settings-ui-demo PRIVATE _M_X86_64=1)
  elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
    target_compile_definitions(gp7-settings-ui-demo PRIVATE _M_ARM_64=1)
  endif()
  if(WIN32)
    target_compile_definitions(gp7-settings-ui-demo PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
    if(MSVC)
      target_compile_options(gp7-settings-ui-demo PRIVATE /Zc:preprocessor)
    endif()
  endif()
  target_link_libraries(gp7-settings-ui-demo PRIVATE imgui common)
  if(WIN32)
    target_link_libraries(gp7-settings-ui-demo PRIVATE ws2_32 iphlpapi powrprof)  # local_addresses.cpp; diag.cpp
  endif()
  if(TARGET SDL3::SDL3)
    target_link_libraries(gp7-settings-ui-demo PRIVATE SDL3::SDL3)
  elseif(TARGET SDL3::SDL3-static)
    target_link_libraries(gp7-settings-ui-demo PRIVATE SDL3::SDL3-static)
  elseif(TARGET SDL3::SDL3-shared)
    target_link_libraries(gp7-settings-ui-demo PRIVATE SDL3::SDL3-shared)
  endif()
endif()

# Control bindings: names, [Controls] parse/serialise, defaults, and the key / gamepad lookup
# (tests/controls_config_test.cpp). Needs SDL3 for scancode names only (no window is made).
if(TARGET SDL3::SDL3 OR TARGET SDL3::SDL3-static OR TARGET SDL3::SDL3-shared)
  add_executable(gp7-controls-test
    tests/controls_config_test.cpp
    src/controls_config.cpp
    src/settings_config.cpp)
  set_target_properties(gp7-controls-test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF)
  target_include_directories(gp7-controls-test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${GP7RUNTIME_DOLPHIN}/Source/Core")
  if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    target_compile_definitions(gp7-controls-test PRIVATE _ARCH_64=1)
  endif()
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "x64|x86_64|amd64|AMD64")
    target_compile_definitions(gp7-controls-test PRIVATE _M_X86_64=1)
  elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
    target_compile_definitions(gp7-controls-test PRIVATE _M_ARM_64=1)
  endif()
  if(WIN32)
    target_compile_definitions(gp7-controls-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
    if(MSVC)
      target_compile_options(gp7-controls-test PRIVATE /Zc:preprocessor)
    endif()
  endif()
  target_link_libraries(gp7-controls-test PRIVATE common)
  if(TARGET SDL3::SDL3)
    target_link_libraries(gp7-controls-test PRIVATE SDL3::SDL3)
  elseif(TARGET SDL3::SDL3-static)
    target_link_libraries(gp7-controls-test PRIVATE SDL3::SDL3-static)
  else()
    target_link_libraries(gp7-controls-test PRIVATE SDL3::SDL3-shared)
  endif()
endif()

# The game window's pads with SDL's virtual controllers: ports, hot-plug, rumble, F10/F11/F12
# (tests/window_pads_test.cpp). Opens a small window for a moment, so it isn't in the unit tests.
if(TARGET gp7-controls-test)
  add_executable(gp7-window-pads-test EXCLUDE_FROM_ALL
    tests/window_pads_test.cpp
    src/window_sdl.cpp
    src/controls_config.cpp
    src/settings_config.cpp)
  foreach(_property INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS LINK_LIBRARIES
                    CXX_STANDARD CXX_STANDARD_REQUIRED CXX_EXTENSIONS RUNTIME_OUTPUT_DIRECTORY)
    get_target_property(_value gp7-controls-test ${_property})
    if(_value)
      set_property(TARGET gp7-window-pads-test PROPERTY ${_property} "${_value}")
    endif()
  endforeach()
endif()

# Header-only 8-controller multiplexer unit test (no SDL dependency).
add_executable(gp7-party-input-test tests/party_input_test.cpp)
set_target_properties(gp7-party-input-test PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
  CXX_STANDARD 23
  CXX_STANDARD_REQUIRED ON
  CXX_EXTENSIONS OFF)
target_include_directories(gp7-party-input-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

# Runtime randomizer unit test (no SDL dependency).
add_executable(gp7-randomizer-test
  tests/randomizer_test.cpp
  src/randomizer.cpp
  ${GP7RUNTIME_ROOT}/tools/mp7_region.cpp)
set_target_properties(gp7-randomizer-test PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
  CXX_STANDARD 23
  CXX_STANDARD_REQUIRED ON
  CXX_EXTENSIONS OFF)
target_include_directories(gp7-randomizer-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${GP7RUNTIME_ROOT}/tools")

# Test of save path resolution, copy-only migration, SRAM write-back and backups (tests/test_save_paths.py).
add_executable(gp7-save-paths-test tests/save_paths_test.cpp src/save_paths.cpp)
set_target_properties(gp7-save-paths-test PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
  CXX_STANDARD 23
  CXX_STANDARD_REQUIRED ON
  CXX_EXTENSIONS OFF)
target_include_directories(gp7-save-paths-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
if(WIN32)
  target_compile_definitions(gp7-save-paths-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
  target_link_libraries(gp7-save-paths-test PRIVATE shell32 ole32)
endif()

# Test of save-state container format, header checks, truncation, corruption and stamps (tests/test_savestate_format.py).
add_executable(gp7-savestate-test tests/savestate_format_test.cpp src/savestate_format.cpp)
set_target_properties(gp7-savestate-test PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
  CXX_STANDARD 23
  CXX_STANDARD_REQUIRED ON
  CXX_EXTENSIONS OFF)
target_include_directories(gp7-savestate-test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/src")
if(WIN32)
  target_compile_definitions(gp7-savestate-test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
endif()

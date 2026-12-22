# gp7audio: native AI DMA, ARAM DMA and the DSP's AX mixer (docs/phase3/audio.md).
#
# Targets:
#   gp7audio_core    static library, no emulator headers: the lifted AX mixer, the
#                    boot ROM's loader and the DSP mailbox
#   gp7audio_runner  objects for the runner on the emulator core: the
#                    library-level handlers (audio_hle.cpp), the emulator adapter
#                    and Cubeb output. Linked into mp7-runner, where they register
#                    the --native-io parts "audio" and "audio-shadow" (an object
#                    library, so the registration is not dropped by the linker).
#                    Nothing is active unless one of the two is named.
#   gp7audio_tests   unit tests of gp7audio_core (no game files, no devices)

# At most 8 parallel compile and link jobs for these targets (Ninja job pool).
set_property(GLOBAL APPEND PROPERTY JOB_POOLS gp7audio_jobs=8)

add_library(gp7audio_core STATIC
  ax_accelerator.cpp
  ax_mixer.cpp)
target_include_directories(gp7audio_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(gp7audio_core PROPERTIES
  CXX_STANDARD 23
  CXX_STANDARD_REQUIRED ON
  CXX_EXTENSIONS OFF
  JOB_POOL_COMPILE gp7audio_jobs
  JOB_POOL_LINK gp7audio_jobs)

add_executable(gp7audio_tests tests/gp7audio_tests.cpp)
target_link_libraries(gp7audio_tests PRIVATE gp7audio_core)
set_target_properties(gp7audio_tests PROPERTIES
  CXX_STANDARD 23
  CXX_STANDARD_REQUIRED ON
  CXX_EXTENSIONS OFF
  JOB_POOL_COMPILE gp7audio_jobs
  JOB_POOL_LINK gp7audio_jobs)

# ModernGekko turns Cubeb off on Linux, where its runner plays through PulseAudio. The native
# host and gp7audio_runner always use Cubeb (PulseAudio or ALSA, loaded at run time).
if(NOT TARGET cubeb::cubeb AND TARGET common)
  add_subdirectory("${CMAKE_SOURCE_DIR}/lib/ModernGekko/vendor/dolphin/Externals/cubeb"
                   "${CMAKE_BINARY_DIR}/gp7-cubeb" EXCLUDE_FROM_ALL)
  set_property(GLOBAL PROPERTY GP7_OWN_CUBEB ON)
endif()

if(NOT TARGET core)
  message(STATUS "gp7audio: emulator target core missing; building gp7audio_core only")
  return()
endif()

set(_gp7audio_root "${CMAKE_SOURCE_DIR}")
add_library(gp7audio_runner OBJECT
  audio_hle.cpp
  audio_dolphin.cpp
  audio_out.cpp)
target_include_directories(gp7audio_runner PRIVATE
  "${_gp7audio_root}/tools"
  "${_gp7audio_root}/lib/ModernGekko/include"
  "${_gp7audio_root}/lib/ModernGekko/vendor/dolphin/Source/Core"
  "${_gp7audio_root}/lib/ModernGekko/vendor/dolphin/GXRuntime/include")
target_link_libraries(gp7audio_runner PUBLIC gp7audio_core PRIVATE core)
# Sound output (audio_out.cpp) goes through Cubeb: Dolphin's vendored SDL has no audio.
target_link_libraries(gp7audio_runner PRIVATE cubeb::cubeb)
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  target_compile_definitions(gp7audio_runner PRIVATE _ARCH_64=1)
else()
  target_compile_definitions(gp7audio_runner PRIVATE _ARCH_32=1)
endif()
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x64|x86_64|amd64|AMD64")
  target_compile_definitions(gp7audio_runner PRIVATE _M_X86_64=1)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
  target_compile_definitions(gp7audio_runner PRIVATE _M_ARM_64=1)
else()
  target_compile_definitions(gp7audio_runner PRIVATE _M_GENERIC=1)
endif()
if(WIN32)
  target_compile_definitions(gp7audio_runner PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
  if(MSVC)
    target_compile_options(gp7audio_runner PRIVATE /Zc:preprocessor)
  endif()
endif()
set_target_properties(gp7audio_runner PROPERTIES
  CXX_STANDARD 23
  CXX_STANDARD_REQUIRED ON
  CXX_EXTENSIONS OFF
  JOB_POOL_COMPILE gp7audio_jobs
  JOB_POOL_LINK gp7audio_jobs)

# The runner is defined after this folder; link once the top level is done.
function(gp7audio_link_runner)
  if(TARGET mp7-runner)
    target_link_libraries(mp7-runner PRIVATE gp7audio_runner)
    if(TARGET cubeb::cubeb)  # its microphone (mp7_hle.cpp) includes cubeb.h; Linux: see above
      target_link_libraries(mp7-runner PRIVATE cubeb::cubeb)
    endif()
    get_property(_own_cubeb GLOBAL PROPERTY GP7_OWN_CUBEB)
    if(_own_cubeb)  # Dolphin's audiocommon leaves these out without Cubeb
      target_sources(mp7-runner PRIVATE
        "${CMAKE_SOURCE_DIR}/lib/ModernGekko/vendor/dolphin/Source/Core/AudioCommon/CubebUtils.cpp")
    endif()
  endif()
endfunction()
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL gp7audio_link_runner)

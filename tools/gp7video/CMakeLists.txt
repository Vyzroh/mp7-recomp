# gp7video: Dolphin's VideoCommon and its backends, built a second time without Dolphin's Core.
#
# The sources are the unchanged files from lib/ModernGekko/vendor/dolphin/Source/Core. The folder
# shim/ comes first on the include path and replaces the Core headers VideoCommon includes
# (Core/System.h, Core/CoreTiming.h, Core/HW/Memmap.h, ...). src/ implements those stand-ins on
# top of gp7video::VideoHost (include/gp7video/video_host.hpp), which the native host provides.
#
# Targets:
#   gp7video        static library: VideoCommon + Null, Vulkan, D3D12, D3D11 and Metal backends
#   gp7video_tests  byte-stream tests with the Null backend; its link map is checked after linking
#
# The current runner keeps using Dolphin's own videocommon target with the real Core.

set(GP7VIDEO_DOLPHIN_CORE "${CMAKE_SOURCE_DIR}/lib/ModernGekko/vendor/dolphin/Source/Core")

foreach(_gp7video_needed videocommon videonull)
  if(NOT TARGET ${_gp7video_needed})
    message(STATUS "gp7video: Dolphin target ${_gp7video_needed} missing; skipping gp7video")
    return()
  endif()
endforeach()

# At most 8 parallel compile and link jobs for these targets (Ninja job pool).
set_property(GLOBAL APPEND PROPERTY JOB_POOLS gp7video_jobs=8)

# Source files (.cpp/.c/.mm) of a Dolphin target, as absolute paths.
function(gp7video_sources_of out_var target)
  get_target_property(_sources ${target} SOURCES)
  get_target_property(_dir ${target} SOURCE_DIR)
  set(_result)
  foreach(_source IN LISTS _sources)
    if(_source MATCHES "\\$<")
      continue()
    endif()
    if(NOT IS_ABSOLUTE "${_source}")
      set(_source "${_dir}/${_source}")
    endif()
    if(_source MATCHES "\\.(cpp|c|mm)$")
      list(APPEND _result "${_source}")
    endif()
  endforeach()
  set(${out_var} ${_result} PARENT_SCOPE)
endfunction()

gp7video_sources_of(_gp7video_videocommon videocommon)
# Netplay golf mode needs Core's netplay client; src/bridge.cpp supplies its empty stand-in.
list(FILTER _gp7video_videocommon EXCLUDE REGEX "/NetPlayGolfUI\\.cpp$")

set(_gp7video_backend_targets videonull)
set(_gp7video_backend_defines)
if(TARGET videovulkan)
  list(APPEND _gp7video_backend_targets videovulkan)
endif()
if(MSVC AND TARGET videod3d12 AND TARGET videod3d AND TARGET videod3dcommon)
  list(APPEND _gp7video_backend_targets videod3dcommon videod3d videod3d12)
endif()
if(APPLE)
  # VideoBackendBase.cpp always lists Metal there.
  list(APPEND _gp7video_backend_targets videometal)
endif()

set(_gp7video_backends)
foreach(_target IN LISTS _gp7video_backend_targets)
  gp7video_sources_of(_list ${_target})
  list(APPEND _gp7video_backends ${_list})
endforeach()

# Core files that need nothing from the emulator: config tables and the MMIO helper.
set(_gp7video_core_reuse
  "${GP7VIDEO_DOLPHIN_CORE}/Core/Config/GraphicsSettings.cpp"
  "${GP7VIDEO_DOLPHIN_CORE}/Core/Config/FreeLookSettings.cpp"
  "${GP7VIDEO_DOLPHIN_CORE}/Core/Config/NetplaySettings.cpp"
  "${GP7VIDEO_DOLPHIN_CORE}/Core/HW/MMIO.cpp"
)

add_library(gp7video STATIC
  src/bridge.cpp
  src/gpfifo.cpp
  src/system.cpp
  src/video_core.cpp
  src/shader_cache_info.cpp
  ${_gp7video_core_reuse}
  ${_gp7video_videocommon}
  ${_gp7video_backends}
)

# Same compiler settings as Dolphin's videocommon target, minus the precompiled header and
# warnings-as-errors, and without OpenGL (the native build ships Vulkan and Direct3D).
# Directory-level settings (Dolphin's add_definitions/add_compile_options) plus the target's own.
get_target_property(_gp7video_vc_dir videocommon SOURCE_DIR)
get_directory_property(_gp7video_dir_defs DIRECTORY "${_gp7video_vc_dir}" COMPILE_DEFINITIONS)
get_directory_property(_gp7video_dir_opts DIRECTORY "${_gp7video_vc_dir}" COMPILE_OPTIONS)
get_target_property(_gp7video_tgt_defs videocommon COMPILE_DEFINITIONS)
get_target_property(_gp7video_tgt_opts videocommon COMPILE_OPTIONS)
set(_gp7video_defs ${_gp7video_dir_defs})
if(_gp7video_tgt_defs)
  list(APPEND _gp7video_defs ${_gp7video_tgt_defs})
endif()
set(_gp7video_opts ${_gp7video_dir_opts})
if(_gp7video_tgt_opts)
  list(APPEND _gp7video_opts ${_gp7video_tgt_opts})
endif()
list(REMOVE_DUPLICATES _gp7video_defs)
get_target_property(_gp7video_std videocommon CXX_STANDARD)
set(_gp7video_includes)
foreach(_target videocommon ${_gp7video_backend_targets})
  get_target_property(_list ${_target} INCLUDE_DIRECTORIES)
  if(_list)
    list(APPEND _gp7video_includes ${_list})
  endif()
endforeach()
list(REMOVE_DUPLICATES _gp7video_includes)
if(_gp7video_defs)
  list(REMOVE_ITEM _gp7video_defs HAS_OPENGL)
  target_compile_definitions(gp7video PRIVATE ${_gp7video_defs})
endif()
if(_gp7video_opts)
  list(REMOVE_ITEM _gp7video_opts /WX -Werror)
  target_compile_options(gp7video PRIVATE ${_gp7video_opts})
endif()
if(_gp7video_std)
  set_target_properties(gp7video PROPERTIES CXX_STANDARD ${_gp7video_std})
endif()
target_compile_definitions(gp7video PRIVATE GP7VIDEO_NATIVE=1)

target_include_directories(gp7video BEFORE
  PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/shim"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_include_directories(gp7video PRIVATE ${_gp7video_includes})

target_link_libraries(gp7video
  PUBLIC
    common
    glslang::glslang
  PRIVATE
    fmt::fmt
    spng::spng
    xxhash::xxhash
    imgui
    implot
    glslang::SPIRV
    tinygltf
)
if(TARGET spirv_cross)
  target_link_libraries(gp7video PRIVATE spirv_cross)
endif()
if(WIN32)
  # In Dolphin these come in through inputcommon and the UI; the D3D backends and
  # Common/HRWrap need them here.
  target_link_libraries(gp7video PUBLIC dxguid.lib runtimeobject.lib)
endif()
if(APPLE)
  target_compile_options(gp7video PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fno-objc-arc>)
  target_link_libraries(gp7video PUBLIC
    "-framework AppKit" "-framework Foundation" "-framework Metal" "-framework QuartzCore")
endif()

set_target_properties(gp7video PROPERTIES
  JOB_POOL_COMPILE gp7video_jobs
  JOB_POOL_LINK gp7video_jobs
)

# ---------------------------------------------------------------------------------------------
# Tests

add_executable(gp7video_tests tests/gp7video_tests.cpp)
target_link_libraries(gp7video_tests PRIVATE gp7video common fmt::fmt)
target_include_directories(gp7video_tests PRIVATE "${GP7VIDEO_DOLPHIN_CORE}" ${_gp7video_includes})
if(_gp7video_defs)
  target_compile_definitions(gp7video_tests PRIVATE ${_gp7video_defs})
endif()
if(_gp7video_std)
  set_target_properties(gp7video_tests PROPERTIES CXX_STANDARD ${_gp7video_std})
endif()
set_target_properties(gp7video_tests PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
  JOB_POOL_COMPILE gp7video_jobs
  JOB_POOL_LINK gp7video_jobs
)

set(_gp7video_map "${CMAKE_CURRENT_BINARY_DIR}/gp7video_tests.map")
if(MSVC)
  target_link_options(gp7video_tests PRIVATE "/MAP:${_gp7video_map}")
else()
  target_link_options(gp7video_tests PRIVATE "-Wl,-Map,${_gp7video_map}")
endif()

find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  add_custom_command(TARGET gp7video_tests POST_BUILD
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/check_link_map.py" "${_gp7video_map}"
    COMMENT "gp7video: checking the link map for Dolphin Core"
    VERBATIM)
  add_custom_target(gp7video_check
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/check_link_map.py" "${_gp7video_map}"
    COMMAND gp7video_tests "${CMAKE_CURRENT_BINARY_DIR}"
    DEPENDS gp7video_tests
    COMMENT "gp7video: link map check and byte-stream tests"
    VERBATIM)
endif()

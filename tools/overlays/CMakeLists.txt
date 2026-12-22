# Library of recompiled overlays (REL files). Configured by build_overlays.py.
cmake_minimum_required(VERSION 3.16)
project(mp7_overlays C)

set(CMAKE_C_STANDARD 11)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(GAME_ID "" CACHE STRING "Six-character disc ID")
set(GENERATED_DIR "" CACHE PATH "Folder with overlays.c and one folder per REL")
set(DOLPHIN_DIR "" CACHE PATH "Dolphin checkout with GXRuntime and StaticRecomp")
foreach(REQUIRED GAME_ID GENERATED_DIR DOLPHIN_DIR)
  if(NOT ${REQUIRED})
    message(FATAL_ERROR "Set -D${REQUIRED}=...")
  endif()
endforeach()

set(LIBRARY_NAME "g${GAME_ID}_overlays")
set(GXRUNTIME_DIR "${DOLPHIN_DIR}/GXRuntime")
file(GLOB OVERLAY_SOURCES CONFIGURE_DEPENDS
  "${GENERATED_DIR}/*/table.c"
  "${GENERATED_DIR}/*/generated/chunks/*.c")
if(NOT OVERLAY_SOURCES)
  message(FATAL_ERROR "No recompiled overlays in ${GENERATED_DIR}")
endif()

add_library(${LIBRARY_NAME} SHARED
  "${GENERATED_DIR}/overlays.c"
  ${OVERLAY_SOURCES}
  "${GXRUNTIME_DIR}/src/core/cpu.c"
  "${GXRUNTIME_DIR}/src/core/cpu_exception.c"
  "${GXRUNTIME_DIR}/src/core/cpu_interpreter.c"
  "${GXRUNTIME_DIR}/src/core/cpu_interpreter_table.c"
  "${GXRUNTIME_DIR}/src/core/cpu_interpreter_float.c"
  "${GXRUNTIME_DIR}/src/core/cpu_interpreter_integer.c")
set_target_properties(${LIBRARY_NAME} PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden)
target_compile_definitions(${LIBRARY_NAME} PRIVATE DOLRECOMP_CPU_HEADER="core/cpu.h")
target_include_directories(${LIBRARY_NAME} PRIVATE
  "${GXRUNTIME_DIR}/include"
  "${DOLPHIN_DIR}/Source/Core/Core/PowerPC/StaticRecomp")
if(NOT WIN32)
  target_link_libraries(${LIBRARY_NAME} PRIVATE m)
endif()

# Same floating-point rules as the main module.
if(MSVC)
  target_compile_options(${LIBRARY_NAME} PRIVATE /O2 /fp:strict)
else()
  target_compile_options(${LIBRARY_NAME} PRIVATE -O2 -ffp-contract=off -fno-fast-math)
  # This PC's instruction set, like the main module. Guest results do not depend on it:
  # -ffp-contract=off stops FMA contraction. Use -DGP7_OVERLAY_MARCH= for the baseline.
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|x86_64|x64")
    set(GP7_OVERLAY_MARCH "native" CACHE STRING "-march= value for the overlay library")
  else()
    set(GP7_OVERLAY_MARCH "" CACHE STRING "-march= value for the overlay library")
  endif()
  if(GP7_OVERLAY_MARCH)
    target_compile_options(${LIBRARY_NAME} PRIVATE -march=${GP7_OVERLAY_MARCH})
  endif()
endif()
if(CMAKE_C_COMPILER_ID MATCHES "Clang")
  include(CheckIPOSupported)
  check_ipo_supported(RESULT IPO_SUPPORTED LANGUAGES C)
  if(IPO_SUPPORTED)
    set_property(TARGET ${LIBRARY_NAME} PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
  endif()
endif()

# Index library plus per-REL pack libraries. Configured by build_overlays.py.
cmake_minimum_required(VERSION 3.16)
project(mp7_overlays C)

set(CMAKE_C_STANDARD 11)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(GAME_ID "" CACHE STRING "Six-character disc ID")
set(GENERATED_DIR "" CACHE PATH "Folder with overlays.c, index_tables.c, pack_*.c and per-REL folders")
set(DOLPHIN_DIR "" CACHE PATH "Dolphin checkout with GXRuntime and StaticRecomp")
foreach(REQUIRED GAME_ID GENERATED_DIR DOLPHIN_DIR)
  if(NOT ${REQUIRED})
    message(FATAL_ERROR "Set -D${REQUIRED}=...")
  endif()
endforeach()

set(GXRUNTIME_DIR "${DOLPHIN_DIR}/GXRuntime")
set(RUNTIME_SOURCES
  "${GXRUNTIME_DIR}/src/core/cpu.c"
  "${GXRUNTIME_DIR}/src/core/cpu_exception.c"
  "${GXRUNTIME_DIR}/src/core/cpu_interpreter.c"
  "${GXRUNTIME_DIR}/src/core/cpu_interpreter_table.c"
  "${GXRUNTIME_DIR}/src/core/cpu_interpreter_float.c"
  "${GXRUNTIME_DIR}/src/core/cpu_interpreter_integer.c")

if(NOT MSVC)
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|x86_64|x64")
    set(GP7_OVERLAY_MARCH "native" CACHE STRING "-march= value for the overlay libraries")
  else()
    set(GP7_OVERLAY_MARCH "" CACHE STRING "-march= value for the overlay libraries")
  endif()
endif()

set(IPO_SUPPORTED FALSE)
if(CMAKE_C_COMPILER_ID MATCHES "Clang")
  include(CheckIPOSupported)
  check_ipo_supported(RESULT IPO_SUPPORTED LANGUAGES C)
endif()

# Shared runtime object library compiled once and linked into index + every pack.
add_library(overlay_runtime OBJECT ${RUNTIME_SOURCES})
set_target_properties(overlay_runtime PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
target_compile_definitions(overlay_runtime PRIVATE DOLRECOMP_CPU_HEADER="core/cpu.h")
target_include_directories(overlay_runtime PRIVATE
  "${GXRUNTIME_DIR}/include"
  "${DOLPHIN_DIR}/Source/Core/Core/PowerPC/StaticRecomp")
if(MSVC)
  target_compile_options(overlay_runtime PRIVATE /O2 /fp:strict)
else()
  target_compile_options(overlay_runtime PRIVATE -O2 -ffp-contract=off -fno-fast-math)
  if(GP7_OVERLAY_MARCH)
    target_compile_options(overlay_runtime PRIVATE -march=${GP7_OVERLAY_MARCH})
  endif()
endif()

function(configure_overlay_target target_name)
  set_target_properties(${target_name} PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden)
  target_compile_definitions(${target_name} PRIVATE DOLRECOMP_CPU_HEADER="core/cpu.h")
  target_include_directories(${target_name} PRIVATE
    "${GXRUNTIME_DIR}/include"
    "${DOLPHIN_DIR}/Source/Core/Core/PowerPC/StaticRecomp")
  if(NOT WIN32)
    target_link_libraries(${target_name} PRIVATE m)
  endif()
  if(MSVC)
    target_compile_options(${target_name} PRIVATE /O2 /fp:strict)
  else()
    target_compile_options(${target_name} PRIVATE -O2 -ffp-contract=off -fno-fast-math)
    if(GP7_OVERLAY_MARCH)
      target_compile_options(${target_name} PRIVATE -march=${GP7_OVERLAY_MARCH})
    endif()
  endif()
  if(IPO_SUPPORTED)
    set_property(TARGET ${target_name} PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
  endif()
endfunction()

# 1. Index library: metadata for all RELs + inline real-mode, main_code, and insert hooks.
file(GLOB INLINE_TABLES CONFIGURE_DEPENDS "${GENERATED_DIR}/*/table.c")
set(INDEX_SOURCES
  "${GENERATED_DIR}/overlays.c"
  "${GENERATED_DIR}/index_tables.c"
  ${INLINE_TABLES})
foreach(table_file IN LISTS INLINE_TABLES)
  get_filename_component(inline_dir "${table_file}" DIRECTORY)
  file(GLOB inline_chunks CONFIGURE_DEPENDS "${inline_dir}/generated/chunks/*.c")
  list(APPEND INDEX_SOURCES ${inline_chunks})
endforeach()

set(INDEX_NAME "g${GAME_ID}_overlays_index")
add_library(${INDEX_NAME} SHARED ${INDEX_SOURCES} $<TARGET_OBJECTS:overlay_runtime>)
configure_overlay_target(${INDEX_NAME})

# 2. One pack library per REL in g<GAME_ID>_packs/<stem_lower>.<ext>.
set(PACKS_OUT_DIR "${CMAKE_BINARY_DIR}/g${GAME_ID}_packs")
file(GLOB GENERATED_SUBDIRS CONFIGURE_DEPENDS LIST_DIRECTORIES true "${GENERATED_DIR}/*")
file(GLOB PACK_FILES CONFIGURE_DEPENDS "${GENERATED_DIR}/pack_*.c")
foreach(pack_c IN LISTS PACK_FILES)
  get_filename_component(pack_fname "${pack_c}" NAME_WE)
  string(REGEX REPLACE "^pack_" "" stem_lower "${pack_fname}")
  set(pack_chunks "")
  foreach(subdir IN LISTS GENERATED_SUBDIRS)
    if(IS_DIRECTORY "${subdir}")
      get_filename_component(dir_name "${subdir}" NAME)
      string(TOLOWER "${dir_name}" dir_lower)
      if(dir_lower STREQUAL "${stem_lower}" OR dir_lower STREQUAL "patched_${stem_lower}")
        file(GLOB rel_chunks CONFIGURE_DEPENDS "${subdir}/generated/chunks/*.c")
        list(APPEND pack_chunks ${rel_chunks})
      endif()
    endif()
  endforeach()
  if(pack_chunks)
    set(pack_target "pack_${stem_lower}")
    add_library(${pack_target} SHARED "${pack_c}" ${pack_chunks} $<TARGET_OBJECTS:overlay_runtime>)
    set_target_properties(${pack_target} PROPERTIES
      OUTPUT_NAME "${stem_lower}"
      RUNTIME_OUTPUT_DIRECTORY "${PACKS_OUT_DIR}"
      LIBRARY_OUTPUT_DIRECTORY "${PACKS_OUT_DIR}"
      ARCHIVE_OUTPUT_DIRECTORY "${PACKS_OUT_DIR}")
    configure_overlay_target(${pack_target})
  endif()
endforeach()

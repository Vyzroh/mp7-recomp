# Writes MP7_GENERATOR_HASH: one SHA-1 over everything that decides what players' setup
# compiles. Runs at every build of mp7-prepare, so it sees a change of a file's content
# even when its modification time stays the same.
# Line endings don't count: Windows checkouts have CRLF, and netplay between a Windows and a
# Linux or macOS release needs the same hash on both.
# cmake -DDOLPHIN_DIR=... -DOUTPUT=... -P generator_hash.cmake
file(GLOB_RECURSE FILES RELATIVE "${DOLPHIN_DIR}"
  "${DOLPHIN_DIR}/DolRecomp/src/*.[ch]"
  "${DOLPHIN_DIR}/GXRuntime/include/*.h"
  "${DOLPHIN_DIR}/GXRuntime/src/core/*.[ch]"
  "${DOLPHIN_DIR}/module-template/*.c"
  "${DOLPHIN_DIR}/Source/Core/Core/PowerPC/StaticRecomp/*ABI.h")
if(NOT FILES)
  message(FATAL_ERROR "No recompiler sources in ${DOLPHIN_DIR}")
endif()
list(SORT FILES)
set(LIST "")
foreach(FILE IN LISTS FILES)
  file(READ "${DOLPHIN_DIR}/${FILE}" SOURCE)
  string(REPLACE "\r" "" SOURCE "${SOURCE}")
  string(SHA1 HASH "${SOURCE}")
  string(APPEND LIST "${HASH} ${FILE}\n")
endforeach()
string(SHA1 HASH "${LIST}")
set(TEXT "#define MP7_GENERATOR_HASH \"${HASH}\"\n")
set(OLD "")
if(EXISTS "${OUTPUT}")
  file(READ "${OUTPUT}" OLD)
endif()
if(NOT OLD STREQUAL TEXT)
  file(WRITE "${OUTPUT}" "${TEXT}")
endif()

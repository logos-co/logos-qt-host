cmake_minimum_required(VERSION 3.21)
# The version lives in VERSION, read here and by flake.nix.
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" LCN_QT_HOST_VERSION LIMIT_COUNT 1)
project(logos-qt-host VERSION ${LCN_QT_HOST_VERSION} LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

# BLAKE3's official C implementation, as logos-sdk-common vendors it (THIRD-PARTY.md). The flake
# passes common's folder; only the portable files are built, so every platform runs the same code.
set(BLAKE3_DIR "" CACHE PATH "logos-sdk-common's logos_sdk_common/crypto/blake3 folder")
if(NOT EXISTS "${BLAKE3_DIR}/blake3.h")
  message(FATAL_ERROR "BLAKE3_DIR must name logos-sdk-common's vendored BLAKE3 folder")
endif()

option(LCN_BUILD_TESTS "Build the tests" ON)

if(MINGW)
  # C99 printf formats (%zu) on MinGW's C runtime.
  add_compile_definitions(__USE_MINGW_ANSI_STDIO=1)
endif()

if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
  set(LCN_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion -Werror)
endif()

add_library(lcn_blake3 STATIC
  "${BLAKE3_DIR}/blake3.c"
  "${BLAKE3_DIR}/blake3_dispatch.c"
  "${BLAKE3_DIR}/blake3_portable.c")
target_include_directories(lcn_blake3 PUBLIC "${BLAKE3_DIR}")
target_compile_definitions(lcn_blake3 PRIVATE
  BLAKE3_NO_SSE2 BLAKE3_NO_SSE41 BLAKE3_NO_AVX2 BLAKE3_NO_AVX512 BLAKE3_USE_NEON=0)
set_target_properties(lcn_blake3 PROPERTIES C_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON)

add_library(lcn_viewstub STATIC
  stub/src/buf.c
  stub/src/names.c
  stub/src/sha256.c
  stub/src/macho.c
  stub/src/elf.c
  stub/src/pe.c
  stub/src/viewstub.c)
target_include_directories(lcn_viewstub PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/stub/include>
  $<INSTALL_INTERFACE:include>)
target_link_libraries(lcn_viewstub PRIVATE lcn_blake3)
target_compile_options(lcn_viewstub PRIVATE ${LCN_WARNINGS})
set_target_properties(lcn_viewstub PROPERTIES C_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON)

add_executable(lcn-viewstub stub/cli/lcn-viewstub.c)
target_link_libraries(lcn-viewstub PRIVATE lcn_viewstub lcn_blake3)
target_compile_options(lcn-viewstub PRIVATE ${LCN_WARNINGS})
if(MINGW)
  # wmain: the command reads its arguments, and so its output path, as UTF-16.
  target_link_options(lcn-viewstub PRIVATE -municode)
endif()

# The before-load check and the trusted-native list [G1152-G1154]. The shipped library reads the list
# only from beside the program; the test build adds a path loader and the parser (LCN_STUBCHECK_TESTING).
set(LCN_STUBCHECK_SOURCES_ABS
  "${CMAKE_CURRENT_SOURCE_DIR}/check/src/list.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/check/src/beside.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/check/src/check.c")
add_library(lcn_stubcheck STATIC ${LCN_STUBCHECK_SOURCES_ABS})
target_include_directories(lcn_stubcheck PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/check/include>
  $<INSTALL_INTERFACE:include>)
target_link_libraries(lcn_stubcheck PUBLIC lcn_viewstub)
target_compile_options(lcn_stubcheck PRIVATE ${LCN_WARNINGS})
set_target_properties(lcn_stubcheck PROPERTIES C_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON)

include(GNUInstallDirs)
install(TARGETS lcn_viewstub lcn_blake3 lcn_stubcheck lcn-viewstub
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES stub/include/lcn/viewstub.h check/include/lcn/stubcheck.h include/lcn/qml_adapter.h
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/lcn)
# The licences, and BLAKE3's, which the libraries and the command contain (THIRD-PARTY.md).
install(FILES LICENSE-APACHE-v2 LICENSE-MIT THIRD-PARTY.md DESTINATION ${CMAKE_INSTALL_DOCDIR})
install(FILES "${BLAKE3_DIR}/LICENSE_A2" RENAME BLAKE3-LICENSE_A2 DESTINATION ${CMAKE_INSTALL_DOCDIR})
install(FILES "${BLAKE3_DIR}/LICENSE_CC0" RENAME BLAKE3-LICENSE_CC0 DESTINATION ${CMAKE_INSTALL_DOCDIR})

if(LCN_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

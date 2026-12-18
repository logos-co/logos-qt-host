cmake_minimum_required(VERSION 3.21)
# LcnQt::embed (Linux Form A embedder library: socketless Wayland compositor, Form A channel host,
# and §8 file pick/save service) [PRESENTATION-PROFILE.md §4, §7.1, §7.6, §8; G1185-G1188; Q3-C4].
#
# CRITICAL SINGLE-IMAGE INVARIANT [Q3-C4]:
#   LcnQt::embed links ONLY header-only `LcnQt::guard_headers` — NEVER static `LcnQt::guard` or
#   `LcnQt::guard_widgets`! Trusted-native modules loaded into `lcn-qt-host` (which already links
#   the process's ONE static image of `LcnQt::guard_widgets`) pass `lcn_trusted_qt_host_v1()` into
#   `FormACompositor` / `FormAFileService` to route `refuse_view_drops`, `trust_dialog`, and
#   `register_trusted_dialog_observer` through that single image.
if(NOT (UNIX AND NOT APPLE))
  message(FATAL_ERROR "LcnQt::embed (Form A) is Linux-only")
endif()

file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION" LCN_QT_HOST_VERSION LIMIT_COUNT 1)
project(lcn-qt-embed VERSION ${LCN_QT_HOST_VERSION} LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)

set(QT_QML_NO_QML_PREVIEW ON CACHE BOOL "" FORCE)
add_compile_definitions(QT_NO_QML_DEBUGGER)

set(LCN_QT_VERSION "" CACHE STRING "The one Qt version this library builds against (hostPkgs')")
set(LCN_GUARD_DIR "" CACHE PATH "Prefix holding LcnQtGuard CMake config")
set(LCN_VIEW_KIT_QML_DIR "" CACHE PATH "Prefix holding LcnQtViewKitQml CMake config (for tests)")
set(LCN_VIEW_HOST_EXE "" CACHE FILEPATH "Optional path to bin/lcn-qt-view-host for two-process E2E tests")
set(LCN_QT_HOST_BUILD_DIR "" CACHE PATH "Optional host build/install prefix for E2E tests")
option(LCN_BUILD_TESTS "Build LcnQt::embed tests" ON)

if(LCN_QT_VERSION STREQUAL "")
  message(FATAL_ERROR "LCN_QT_VERSION must name hostPkgs' Qt version")
endif()

list(PREPEND CMAKE_PREFIX_PATH "${LCN_GUARD_DIR}")
find_package(LcnQtGuard CONFIG REQUIRED)
find_package(Qt6 ${LCN_QT_VERSION} EXACT REQUIRED COMPONENTS Core Gui Widgets Qml Quick WaylandCompositor)
find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND_SERVER REQUIRED IMPORTED_TARGET wayland-server)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  set(LCN_CXX_WARNINGS -Wall -Wextra -Werror)
endif()

# Shared pure-C++17 deterministic CBOR & Form A wire codec (zero Qt).
add_library(lcn_qt_embed_wire STATIC
  ../host/src/CborMin.cpp
  ../host/src/ChannelWire.cpp)
target_include_directories(lcn_qt_embed_wire PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../host/src>)
target_compile_options(lcn_qt_embed_wire PRIVATE ${LCN_CXX_WARNINGS})
set_target_properties(lcn_qt_embed_wire PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(lcn_qt_embed STATIC
  include/lcn/qt/embed/FormACompositor.hpp
  include/lcn/qt/embed/FormAChannelHost.hpp
  include/lcn/qt/embed/FormAFileService.hpp
  src/FormACompositor.cpp
  src/FormAChannelHost.cpp
  src/FormAFileService.cpp)
add_library(LcnQt::embed ALIAS lcn_qt_embed)

target_include_directories(lcn_qt_embed
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../host/src>
    $<INSTALL_INTERFACE:include>
    $<INSTALL_INTERFACE:include/lcn/qt/embed/wire>)

# NOTE [Q3-C4]: Link LcnQt::guard_headers ONLY — NEVER LcnQt::guard or LcnQt::guard_widgets!
target_link_libraries(lcn_qt_embed
  PUBLIC
    LcnQt::guard_headers
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::WaylandCompositor
  PRIVATE
    lcn_qt_embed_wire
    PkgConfig::WAYLAND_SERVER)
target_compile_options(lcn_qt_embed PRIVATE ${LCN_CXX_WARNINGS})
set_target_properties(lcn_qt_embed PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  EXPORT_NAME embed)

if(LCN_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

install(TARGETS lcn_qt_embed lcn_qt_embed_wire EXPORT LcnQtEmbedTargets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/lcn DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(FILES
  "${CMAKE_CURRENT_SOURCE_DIR}/../include/lcn/trusted_qt_host.h"
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/lcn)
install(FILES
  "${CMAKE_CURRENT_SOURCE_DIR}/../host/src/ChannelWire.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../host/src/CborMin.hpp"
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/lcn/qt/embed/wire)
install(EXPORT LcnQtEmbedTargets NAMESPACE LcnQt::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/LcnQtEmbed)

file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/LcnQtEmbedConfig.cmake.in" [=[
@PACKAGE_INIT@
include(CMakeFindDependencyMacro)
find_dependency(LcnQtGuard)
find_dependency(Qt6 @LCN_QT_VERSION@ EXACT COMPONENTS Core Gui Widgets Qml Quick WaylandCompositor)
find_dependency(PkgConfig)
pkg_check_modules(WAYLAND_SERVER REQUIRED IMPORTED_TARGET wayland-server)
include("${CMAKE_CURRENT_LIST_DIR}/LcnQtEmbedTargets.cmake")
]=])
configure_package_config_file("${CMAKE_CURRENT_BINARY_DIR}/LcnQtEmbedConfig.cmake.in"
  "${CMAKE_CURRENT_BINARY_DIR}/LcnQtEmbedConfig.cmake"
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/LcnQtEmbed)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/LcnQtEmbedConfigVersion.cmake"
  COMPATIBILITY ExactVersion)
install(FILES
  "${CMAKE_CURRENT_BINARY_DIR}/LcnQtEmbedConfig.cmake"
  "${CMAKE_CURRENT_BINARY_DIR}/LcnQtEmbedConfigVersion.cmake"
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/LcnQtEmbed)

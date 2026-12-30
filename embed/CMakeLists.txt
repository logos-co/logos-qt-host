cmake_minimum_required(VERSION 3.21)
# LcnQt::embed (Cross-platform Form B embedder library + Linux Form A socketless Wayland compositor,
# channel host, and §8 file pick/save service) [PRESENTATION-PROFILE.md §4-§8; G1185-G1188, G1226; Q3-C4].
#
# CRITICAL SINGLE-IMAGE INVARIANT [Q3-C4, G1226]:
#   LcnQt::embed links ONLY header-only `LcnQt::guard_headers` — NEVER static `LcnQt::guard` or
#   `LcnQt::guard_widgets`! Trusted-native modules loaded into `lcn-qt-host` (which already links
#   the process's ONE static image of `LcnQt::guard_widgets`) pass `lcn_form_b_host_v1()` and
#   `lcn_trusted_qt_host_v1()` to route all host/guard operations through that single image.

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
option(LCN_EMBED_FORM_A_WAYLAND "Include Linux Form A Wayland compositor & channel host" ON)

if(LCN_QT_VERSION STREQUAL "")
  message(FATAL_ERROR "LCN_QT_VERSION must name hostPkgs' Qt version")
endif()

list(PREPEND CMAKE_PREFIX_PATH "${LCN_GUARD_DIR}")
find_package(LcnQtGuard CONFIG REQUIRED)
if(UNIX AND NOT APPLE AND LCN_EMBED_FORM_A_WAYLAND)
  find_package(Qt6 ${LCN_QT_VERSION} EXACT REQUIRED COMPONENTS Core Gui Widgets Qml Quick WaylandCompositor GuiPrivate)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(WAYLAND_SERVER REQUIRED IMPORTED_TARGET wayland-server)
  pkg_check_modules(XKBCOMMON REQUIRED IMPORTED_TARGET xkbcommon)
else()
  find_package(Qt6 ${LCN_QT_VERSION} EXACT REQUIRED COMPONENTS Core Gui Widgets Qml Quick)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  set(LCN_CXX_WARNINGS -Wall -Wextra -Werror)
endif()

# Shared pure-C++17 deterministic CBOR & channel wire codec (zero Qt).
add_library(lcn_qt_embed_wire STATIC
  ../host/src/CborMin.cpp
  ../host/src/ChannelWire.cpp)
target_include_directories(lcn_qt_embed_wire PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../host/src>)
target_compile_options(lcn_qt_embed_wire PRIVATE ${LCN_CXX_WARNINGS})
set_target_properties(lcn_qt_embed_wire PROPERTIES POSITION_INDEPENDENT_CODE ON)

set(LCN_EMBED_SOURCES
  include/lcn/qt/embed/FormAFileService.hpp
  include/lcn/qt/embed/FormBEmbedder.hpp
  src/FormAFileService.cpp
  src/FormBEmbedder.cpp)
if(UNIX AND NOT APPLE AND LCN_EMBED_FORM_A_WAYLAND)
  include("${CMAKE_CURRENT_SOURCE_DIR}/../schema/ViewKeyboard.cmake")
  lcn_view_keyboard(LCN_VIEW_KEYBOARD server)
  list(APPEND LCN_EMBED_SOURCES
    ${LCN_VIEW_KEYBOARD}
    include/lcn/qt/embed/FormACompositor.hpp
    include/lcn/qt/embed/FormAChannelHost.hpp
    src/FormACompositor.cpp
    src/FormAChannelHost.cpp)
endif()

add_library(lcn_qt_embed STATIC ${LCN_EMBED_SOURCES})
add_library(LcnQt::embed ALIAS lcn_qt_embed)

target_include_directories(lcn_qt_embed
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../host/src>
    $<INSTALL_INTERFACE:include>
    $<INSTALL_INTERFACE:include/lcn/qt/embed/wire>)

# NOTE [Q3-C4, G1226]: Link LcnQt::guard_headers ONLY — NEVER LcnQt::guard or LcnQt::guard_widgets!
target_link_libraries(lcn_qt_embed
  PUBLIC
    LcnQt::guard_headers
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
  PRIVATE
    lcn_qt_embed_wire)
if(UNIX AND NOT APPLE AND LCN_EMBED_FORM_A_WAYLAND)
  target_include_directories(lcn_qt_embed PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  target_link_libraries(lcn_qt_embed
    PUBLIC Qt6::WaylandCompositor
    PRIVATE PkgConfig::WAYLAND_SERVER PkgConfig::XKBCOMMON $<BUILD_INTERFACE:Qt6::GuiPrivate>)
endif()
if(NOT WIN32)
  target_link_libraries(lcn_qt_embed PRIVATE ${CMAKE_DL_LIBS})
else()
  target_link_libraries(lcn_qt_embed PRIVATE bcrypt advapi32)
endif()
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
install(FILES
  include/lcn/qt/embed/FormAFileService.hpp
  include/lcn/qt/embed/FormBEmbedder.hpp
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/lcn/qt/embed)
if(UNIX AND NOT APPLE AND LCN_EMBED_FORM_A_WAYLAND)
  install(FILES
    include/lcn/qt/embed/FormACompositor.hpp
    include/lcn/qt/embed/FormAChannelHost.hpp
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/lcn/qt/embed)
endif()
install(FILES
  "${CMAKE_CURRENT_SOURCE_DIR}/../include/lcn/trusted_qt_host.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/../include/lcn/form_b_host.h"
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/lcn)
install(FILES
  "${CMAKE_CURRENT_SOURCE_DIR}/../host/src/ChannelWire.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../host/src/CborMin.hpp"
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/lcn/qt/embed/wire)
install(EXPORT LcnQtEmbedTargets NAMESPACE LcnQt::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/LcnQtEmbed)

if(UNIX AND NOT APPLE AND LCN_EMBED_FORM_A_WAYLAND)
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/LcnQtEmbedConfig.cmake.in" [=[
@PACKAGE_INIT@
include(CMakeFindDependencyMacro)
find_dependency(LcnQtGuard)
find_dependency(Qt6 @LCN_QT_VERSION@ EXACT COMPONENTS Core Gui Widgets Qml Quick WaylandCompositor)
find_dependency(PkgConfig)
pkg_check_modules(WAYLAND_SERVER REQUIRED IMPORTED_TARGET wayland-server)
pkg_check_modules(XKBCOMMON REQUIRED IMPORTED_TARGET xkbcommon)
include("${CMAKE_CURRENT_LIST_DIR}/LcnQtEmbedTargets.cmake")
]=])
else()
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/LcnQtEmbedConfig.cmake.in" [=[
@PACKAGE_INIT@
include(CMakeFindDependencyMacro)
find_dependency(LcnQtGuard)
find_dependency(Qt6 @LCN_QT_VERSION@ EXACT COMPONENTS Core Gui Widgets Qml Quick)
include("${CMAKE_CURRENT_LIST_DIR}/LcnQtEmbedTargets.cmake")
]=])
endif()
configure_package_config_file("${CMAKE_CURRENT_BINARY_DIR}/LcnQtEmbedConfig.cmake.in"
  "${CMAKE_CURRENT_BINARY_DIR}/LcnQtEmbedConfig.cmake"
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/LcnQtEmbed)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/LcnQtEmbedConfigVersion.cmake"
  COMPATIBILITY ExactVersion)
install(FILES
  "${CMAKE_CURRENT_BINARY_DIR}/LcnQtEmbedConfig.cmake"
  "${CMAKE_CURRENT_BINARY_DIR}/LcnQtEmbedConfigVersion.cmake"
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/LcnQtEmbed)

cmake_minimum_required(VERSION 3.21)
# Logos.ViewKit QML library [G1214, Q5-C5]: embeds `qrc:/qt/qml/Logos/ViewKit/` providing in-view
# Popup.Item text-control context menus and drop-in wrappers.
# Links Qt6::Core, Qt6::Qml, Qt6::Quick, Qt6::QuickControls2 ONLY — ZERO Qt Widgets!
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION" LCN_QT_HOST_VERSION LIMIT_COUNT 1)
project(lcn-view-kit-qml VERSION ${LCN_QT_HOST_VERSION} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTORCC ON)

set(QT_QML_NO_QML_PREVIEW ON CACHE BOOL "" FORCE)
add_compile_definitions(QT_NO_QML_DEBUGGER)

set(LCN_QT_VERSION "" CACHE STRING "The one Qt version this library builds against (hostPkgs')")
set(LCN_GUARD_DIR "" CACHE PATH "Prefix holding LcnQtGuard CMake config (only required when LCN_BUILD_TESTS=ON)")
option(LCN_BUILD_TESTS "Build view-kit-qml tests" ON)

if(LCN_QT_VERSION STREQUAL "")
  message(FATAL_ERROR "LCN_QT_VERSION must name hostPkgs' Qt version")
endif()

find_package(Qt6 ${LCN_QT_VERSION} EXACT REQUIRED COMPONENTS Core Qml Quick QuickControls2)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  set(LCN_CXX_WARNINGS -Wall -Wextra -Werror)
endif()

add_library(lcn_qt_view_kit_qml STATIC
  src/ViewKitQml.cpp
  lcn_view_kit_qml.qrc)
add_library(LcnQt::view_kit_qml ALIAS lcn_qt_view_kit_qml)
target_include_directories(lcn_qt_view_kit_qml PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_link_libraries(lcn_qt_view_kit_qml PUBLIC Qt6::Core Qt6::Qml Qt6::Quick Qt6::QuickControls2)
target_compile_options(lcn_qt_view_kit_qml PRIVATE ${LCN_CXX_WARNINGS})
set_target_properties(lcn_qt_view_kit_qml PROPERTIES POSITION_INDEPENDENT_CODE ON EXPORT_NAME view_kit_qml)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
install(TARGETS lcn_qt_view_kit_qml EXPORT LcnQtViewKitQmlTargets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/lcn DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT LcnQtViewKitQmlTargets NAMESPACE LcnQt:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/LcnQtViewKitQml)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/LcnQtViewKitQmlConfig.cmake.in" [=[
@PACKAGE_INIT@
include(CMakeFindDependencyMacro)
find_dependency(Qt6 @LCN_QT_VERSION@ EXACT COMPONENTS Core Qml Quick QuickControls2)
include("${CMAKE_CURRENT_LIST_DIR}/LcnQtViewKitQmlTargets.cmake")
]=])
configure_package_config_file("${CMAKE_CURRENT_BINARY_DIR}/LcnQtViewKitQmlConfig.cmake.in"
  "${CMAKE_CURRENT_BINARY_DIR}/LcnQtViewKitQmlConfig.cmake"
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/LcnQtViewKitQml)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/LcnQtViewKitQmlConfigVersion.cmake"
  COMPATIBILITY ExactVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/LcnQtViewKitQmlConfig.cmake"
  "${CMAKE_CURRENT_BINARY_DIR}/LcnQtViewKitQmlConfigVersion.cmake"
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/LcnQtViewKitQml)

if(LCN_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

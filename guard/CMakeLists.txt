cmake_minimum_required(VERSION 3.21)
# The guard library [G1159]: the QML sandbox, the window guard, the trusted-dialog helper and the QML
# resource checks, for every Qt host and embedder that shows Logos views. Its own project, apart from
# the C pieces (the stub emitter and the before-load check), which build without Qt.
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION" LCN_QT_HOST_VERSION LIMIT_COUNT 1)
project(lcn-qt-guard VERSION ${LCN_QT_HOST_VERSION} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)

# The library uses Qt's private API (the V4 frames, the qmldir parser, the shortcut map), which holds
# for one Qt version only: hostPkgs' (nix/host-pkgs.nix), passed in by the flake, never typed here.
set(LCN_QT_VERSION "" CACHE STRING "The one Qt version this library builds against (hostPkgs')")
# Canonical list of QML modules a view may load (<lcn/qt/qml_imports.hpp> + compat
# <logos/qt/view/qml_imports.hpp>), owned by logos-qt-host [G1210, retiring G1160].
set(LCN_QML_IMPORTS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../include" CACHE PATH "Folder holding lcn/qt/qml_imports.hpp")
option(LCN_BUILD_TESTS "Build the guard's tests" ON)

if(LCN_QT_VERSION STREQUAL "")
  message(FATAL_ERROR "LCN_QT_VERSION must name hostPkgs' Qt version")
endif()
if(NOT EXISTS "${LCN_QML_IMPORTS_DIR}/lcn/qt/qml_imports.hpp")
  message(FATAL_ERROR "LCN_QML_IMPORTS_DIR must contain lcn/qt/qml_imports.hpp")
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Network Qml Quick GuiPrivate QmlPrivate QuickPrivate QuickTemplates2Private QuickWidgets)
if(NOT Qt6_VERSION VERSION_EQUAL LCN_QT_VERSION)
  message(FATAL_ERROR "lcn_qt_guard uses Qt's private API and builds only against Qt ${LCN_QT_VERSION}, "
                      "not ${Qt6_VERSION}")
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  set(LCN_CXX_WARNINGS -Wall -Wextra -Werror)
endif()

add_library(lcn_qt_guard STATIC
  # The headers with a Q_OBJECT class, for AUTOMOC (it looks for a source's header only beside it).
  include/lcn/qt/SandboxImages.h
  src/DenyAllNAMFactory.cpp
  src/DenyAllNetworkAccessManager.cpp
  src/DenyAllReply.cpp
  src/Embedder.cpp
  src/QmlOpenUrlRefusal.cpp
  src/QmlSandbox.cpp
  src/RestrictedUrlInterceptor.cpp
  src/SandboxImages.cpp
  src/SandboxLogging.cpp
  src/ViewConsoleFrames.cpp
  src/ViewLog.cpp
  src/ViewResources.cpp
  src/ViewWindows.cpp)
add_library(LcnQt::guard ALIAS lcn_qt_guard)
target_include_directories(lcn_qt_guard PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<BUILD_INTERFACE:${LCN_QML_IMPORTS_DIR}>
  $<INSTALL_INTERFACE:include>)
target_link_libraries(lcn_qt_guard
  PUBLIC Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::GuiPrivate Qt6::QmlPrivate)
if(NOT WIN32)
  target_link_libraries(lcn_qt_guard PRIVATE ${CMAKE_DL_LIBS})
endif()
# Qt Quick Templates' popup window, to word the line of a window that looks like Qt's text menu [G1167].
target_link_libraries(lcn_qt_guard PRIVATE Qt6::QuickPrivate Qt6::QuickTemplates2Private)
target_compile_options(lcn_qt_guard PRIVATE ${LCN_CXX_WARNINGS})
# Exported as LcnQt::guard, the name the build tree's alias gives it.
set_target_properties(lcn_qt_guard PROPERTIES POSITION_INDEPENDENT_CODE ON EXPORT_NAME guard)

# The trusted-dialog helper and the activation guard [G1166], the library's only Qt Widgets code: a
# target of its own, so a process that links only LcnQt::guard (a view host) loads no Qt Widgets, and
# none of its resources is a qrc: address a view can load. QQuickWidget: a view's first receiver of a
# key in an embedder's window.
add_library(lcn_qt_guard_widgets STATIC src/TrustedDialog.cpp)
add_library(LcnQt::guard_widgets ALIAS lcn_qt_guard_widgets)
target_link_libraries(lcn_qt_guard_widgets PUBLIC lcn_qt_guard Qt6::Widgets PRIVATE Qt6::QuickWidgets)
target_compile_options(lcn_qt_guard_widgets PRIVATE ${LCN_CXX_WARNINGS})
set_target_properties(lcn_qt_guard_widgets PROPERTIES POSITION_INDEPENDENT_CODE ON EXPORT_NAME guard_widgets)

# Header-only [G1162]: RefusedModulesInterceptor.h (with AllowedQtModules.h and the one list) for code
# that refuses the six modules on its own engines without linking the library, as a plugin loaded into
# a program that links it (one image per process, README). No code, no Qt private API.
add_library(lcn_qt_guard_headers INTERFACE)
add_library(LcnQt::guard_headers ALIAS lcn_qt_guard_headers)
target_include_directories(lcn_qt_guard_headers INTERFACE
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<BUILD_INTERFACE:${LCN_QML_IMPORTS_DIR}>
  $<INSTALL_INTERFACE:include>)
target_link_libraries(lcn_qt_guard_headers INTERFACE Qt6::Core Qt6::Qml)
set_target_properties(lcn_qt_guard_headers PROPERTIES EXPORT_NAME guard_headers)

if(LCN_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
install(TARGETS lcn_qt_guard lcn_qt_guard_widgets lcn_qt_guard_headers EXPORT LcnQtGuardTargets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/lcn DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
# The canonical QML import list (and compatibility header) travel with the guard headers so a
# consumer needs no second include path [G1210].
install(FILES "${LCN_QML_IMPORTS_DIR}/lcn/qt/qml_imports.hpp"
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/lcn/qt)
install(FILES "${LCN_QML_IMPORTS_DIR}/logos/qt/view/qml_imports.hpp"
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/logos/qt/view)
install(EXPORT LcnQtGuardTargets NAMESPACE LcnQt:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/LcnQtGuard)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/LcnQtGuardConfig.cmake.in" [=[
@PACKAGE_INIT@
include(CMakeFindDependencyMacro)
# The static library's private links too: a consumer links them ($<LINK_ONLY:...> in the targets file).
find_dependency(Qt6 @LCN_QT_VERSION@ EXACT COMPONENTS Core Gui Widgets Network Qml Quick GuiPrivate QmlPrivate
  QuickPrivate QuickTemplates2Private QuickWidgets)
include("${CMAKE_CURRENT_LIST_DIR}/LcnQtGuardTargets.cmake")
]=])
configure_package_config_file("${CMAKE_CURRENT_BINARY_DIR}/LcnQtGuardConfig.cmake.in"
  "${CMAKE_CURRENT_BINARY_DIR}/LcnQtGuardConfig.cmake"
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/LcnQtGuard)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/LcnQtGuardConfigVersion.cmake"
  COMPATIBILITY ExactVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/LcnQtGuardConfig.cmake"
  "${CMAKE_CURRENT_BINARY_DIR}/LcnQtGuardConfigVersion.cmake"
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/LcnQtGuard)

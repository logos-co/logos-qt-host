cmake_minimum_required(VERSION 3.24)
# The Qt host programs and real QML adapter [G1180-G1188]:
#   - `libexec/lcn-qt-host/liblcn_qml_adapter.{so,dylib}`: zero-Qt, zero-LcnQt::guard pure-C
#     forwarding shim [Q2-C1].
#   - `bin/lcn-qt-view-host`: Form A view host linking LcnQt::guard ONLY (QGuiApplication, zero
#     Qt Widgets).
#   - `bin/lcn-qt-host`: Form B shared host linking LcnQt::guard_widgets (QApplication, trustDialog).
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION" LCN_QT_HOST_VERSION LIMIT_COUNT 1)
project(lcn-qt-host-programs VERSION ${LCN_QT_HOST_VERSION} LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
set(CMAKE_AUTOMOC ON)

# Never enable QML debugging or QML preview in any host target (guard/README.md).
set(QT_QML_NO_QML_PREVIEW ON CACHE BOOL "" FORCE)
add_compile_definitions(QT_NO_QML_DEBUGGER)

set(LCN_QT_VERSION "" CACHE STRING "The one Qt version this host builds against (hostPkgs')")
set(LCN_TYPES_DIR "" CACHE PATH "Folder holding logos_types.h (from logos-sdk-common)")
set(LCN_SDK_CPP_DIR "" CACHE PATH "Include directory holding logos/sdk/consumer.hpp (from logos-sdk-cpp)")
set(LCN_MEMBER_DIR "" CACHE PATH "Prefix holding include/lcn/member.h and lib/liblcn_member.* (from logos-core-nim)")
set(LCN_STUBCHECK_DIR "" CACHE PATH "Prefix holding liblcn_stubcheck.a, liblcn_viewstub.a, liblcn_blake3.a and include/lcn/")
set(LCN_GUARD_DIR "" CACHE PATH "Prefix holding LcnQtGuard CMake config")
set(LCN_VIEW_KIT_QML_DIR "" CACHE PATH "Prefix holding LcnQtViewKitQml CMake config")
set(LCN_DESIGN_SYSTEM_DIR "" CACHE PATH "Prefix holding LogosDesignSystem CMake config [B2-C2]")
set(LCN_QT_QML_DIR "" CACHE PATH "Build-time Qt QML import dir for --sandbox extra.read_only")
set(LCN_QT_PLUGINS_DIR "" CACHE PATH "Build-time Qt plugins dir for --sandbox extra.read_only")
option(LCN_BUILD_TESTS "Build Q2 Qt host tests" ON)
option(LCN_BUILD_HOST_PROGRAMS "Build host executables linking liblcn_member" ON)

if(LCN_QT_VERSION STREQUAL "")
  message(FATAL_ERROR "LCN_QT_VERSION must name hostPkgs' Qt version")
endif()
if(NOT EXISTS "${LCN_TYPES_DIR}/logos_types.h")
  message(FATAL_ERROR "LCN_TYPES_DIR must contain logos_types.h")
endif()
if(NOT EXISTS "${LCN_SDK_CPP_DIR}/logos/sdk/consumer.hpp")
  message(FATAL_ERROR "LCN_SDK_CPP_DIR must contain logos/sdk/consumer.hpp")
endif()
if(LCN_BUILD_HOST_PROGRAMS AND NOT EXISTS "${LCN_MEMBER_DIR}/include/lcn/member.h")
  message(FATAL_ERROR "LCN_MEMBER_DIR must contain include/lcn/member.h")
endif()
if(NOT EXISTS "${LCN_STUBCHECK_DIR}/include/lcn/stubcheck.h")
  message(FATAL_ERROR "LCN_STUBCHECK_DIR must contain include/lcn/stubcheck.h")
endif()

list(PREPEND CMAKE_PREFIX_PATH "${LCN_GUARD_DIR}" "${LCN_VIEW_KIT_QML_DIR}" "${LCN_DESIGN_SYSTEM_DIR}")
find_package(LcnQtGuard CONFIG REQUIRED)
find_package(LcnQtViewKitQml CONFIG REQUIRED)
find_package(LogosDesignSystem CONFIG REQUIRED)
find_package(Qt6 ${LCN_QT_VERSION} EXACT REQUIRED COMPONENTS Core CorePrivate Gui Network Qml Quick QuickControls2 Widgets QuickWidgets)

if(LCN_BUILD_HOST_PROGRAMS)
  find_library(LCN_MEMBER_LIB NAMES lcn_member PATHS "${LCN_MEMBER_DIR}/lib" NO_DEFAULT_PATH REQUIRED)
endif()
find_library(LCN_STUBCHECK_LIB NAMES lcn_stubcheck PATHS "${LCN_STUBCHECK_DIR}/lib" NO_DEFAULT_PATH REQUIRED)
find_library(LCN_VIEWSTUB_LIB NAMES lcn_viewstub PATHS "${LCN_STUBCHECK_DIR}/lib" NO_DEFAULT_PATH REQUIRED)
find_library(LCN_BLAKE3_LIB NAMES lcn_blake3 PATHS "${LCN_STUBCHECK_DIR}/lib" NO_DEFAULT_PATH REQUIRED)

if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
  set(LCN_C_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion -Werror)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  set(LCN_CXX_WARNINGS -Wall -Wextra -Werror)
endif()

# Place binaries in <build>/bin and the private adapter shim in <build>/libexec/lcn-qt-host
# so relative path resolution (`<exeDir>/../libexec/lcn-qt-host/liblcn_qml_adapter.{so,dylib}`)
# works identically in the build tree and after install!
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
# Preserve linked library RPATHs (liblcn_member, Qt6) on install without adding libexec/lcn-qt-host.
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH ON)

# 1. Pure-C, zero-Qt, zero-LcnQt::guard forwarding dylib [Q2-C1].
add_library(lcn_qml_adapter SHARED adapter_shim/lcn_qml_adapter.c)
target_include_directories(lcn_qml_adapter PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../include"
  "${CMAKE_CURRENT_SOURCE_DIR}/adapter_shim"
  "${LCN_TYPES_DIR}")
target_compile_options(lcn_qml_adapter PRIVATE ${LCN_C_WARNINGS})
set_target_properties(lcn_qml_adapter PROPERTIES
  C_VISIBILITY_PRESET hidden
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/libexec/lcn-qt-host")
if(WIN32)
  # PE32+ format-1 stubs import bare `lcn_qml_adapter.dll` (no `lib` prefix), placed strictly
  # in `libexec/lcn-qt-host/` (never `bin/`).
  set_target_properties(lcn_qml_adapter PROPERTIES
    PREFIX ""
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/libexec/lcn-qt-host")
endif()
if(APPLE)
  set_target_properties(lcn_qml_adapter PROPERTIES
    INSTALL_NAME_DIR "@rpath"
    BUILD_WITH_INSTALL_NAME_DIR ON)
endif()

# 2. Pure C++17 non-Qt core (deterministic CBOR decoder, O_NOFOLLOW view file validator, Form A wire codec, bundle paths).
add_library(lcn_qt_host_cbor STATIC
  src/CborMin.cpp
  src/ChannelWire.cpp
  src/HostPaths.cpp
  src/MemberIdentity.cpp
  src/ViewFiles.cpp)
target_include_directories(lcn_qt_host_cbor PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_options(lcn_qt_host_cbor PRIVATE ${LCN_CXX_WARNINGS})
set_target_properties(lcn_qt_host_cbor PROPERTIES POSITION_INDEPENDENT_CODE ON)

# 2a. The route keeper (header-only, no Qt), which Basecamp's shell uses too. Its package installs it, not this one.
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../route-keeper" "${CMAKE_CURRENT_BINARY_DIR}/route-keeper" EXCLUDE_FROM_ALL)

# 2b. `Logos.View 1.0` runtime (Backend + Host over S1 RouteSet; zero Qt Widgets!) [B2-C1].
add_library(lcn_logos_view STATIC
  src/view/Codec.cpp
  src/view/QtMainExecutor.cpp
  src/view/RouteSession.cpp
  src/view/ViewBackend.cpp
  src/view/ViewCall.cpp
  src/view/ViewContext.cpp
  src/view/ViewHost.cpp
  src/view/ViewListModel.cpp)
target_include_directories(lcn_logos_view PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${LCN_SDK_CPP_DIR}"
  "${LCN_TYPES_DIR}")
target_link_libraries(lcn_logos_view PUBLIC
  lcn_qt_host_cbor
  Lcn::route_keeper
  LcnQt::guard_headers
  Qt6::Core
  Qt6::CorePrivate
  Qt6::Qml)
if(WIN32)
  # The SDK's route lease draws its request key with BCryptGenRandom. The SDK's own CMake target would bring the
  # library; we take the headers alone. PUBLIC, since the lease is all inline.
  target_link_libraries(lcn_logos_view PUBLIC bcrypt)
endif()
target_compile_options(lcn_logos_view PRIVATE ${LCN_CXX_WARNINGS})
set_target_properties(lcn_logos_view PROPERTIES POSITION_INDEPENDENT_CODE ON)

# On Linux, generate xdg-shell client protocol bindings for Form A `lcn-qt-view-host` [G1185].
set(LCN_FORMA_VIEW_SOURCES "")
set(LCN_FORMA_VIEW_LIBS "")
set(LCN_FORMA_VIEW_INCLUDES "")
if(UNIX AND NOT APPLE)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
  find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
  if(DEFINED LCN_WAYLAND_PROTOCOLS_DIR AND NOT LCN_WAYLAND_PROTOCOLS_DIR STREQUAL "")
    set(XDG_SHELL_XML "${LCN_WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml")
  else()
    pkg_get_variable(WL_PROTO_DIR wayland-protocols pkgdatadir)
    set(XDG_SHELL_XML "${WL_PROTO_DIR}/stable/xdg-shell/xdg-shell.xml")
  endif()
  if(NOT EXISTS "${XDG_SHELL_XML}")
    message(FATAL_ERROR "xdg-shell.xml not found at ${XDG_SHELL_XML}")
  endif()
  set(XDG_SHELL_H "${CMAKE_CURRENT_BINARY_DIR}/xdg-shell-client-protocol.h")
  set(XDG_SHELL_C "${CMAKE_CURRENT_BINARY_DIR}/xdg-shell-protocol.c")
  add_custom_command(
    OUTPUT "${XDG_SHELL_H}"
    COMMAND "${WAYLAND_SCANNER}" client-header "${XDG_SHELL_XML}" "${XDG_SHELL_H}"
    DEPENDS "${XDG_SHELL_XML}"
    VERBATIM)
  add_custom_command(
    OUTPUT "${XDG_SHELL_C}"
    COMMAND "${WAYLAND_SCANNER}" private-code "${XDG_SHELL_XML}" "${XDG_SHELL_C}"
    DEPENDS "${XDG_SHELL_XML}" "${XDG_SHELL_H}"
    VERBATIM)
  add_library(lcn_xdg_shell_client STATIC "${XDG_SHELL_C}" "${XDG_SHELL_H}")
  target_link_libraries(lcn_xdg_shell_client PUBLIC PkgConfig::WAYLAND_CLIENT)
  set_target_properties(lcn_xdg_shell_client PROPERTIES POSITION_INDEPENDENT_CODE ON)
  include("${CMAKE_CURRENT_SOURCE_DIR}/../schema/ViewKeyboard.cmake")
  lcn_view_keyboard(LCN_VIEW_KEYBOARD client)
  target_sources(lcn_xdg_shell_client PRIVATE ${LCN_VIEW_KEYBOARD})
  set(LCN_FORMA_VIEW_SOURCES
    src/WaylandViewSurface.cpp
    src/FormAViewHost.cpp
    src/view/FormAHostServices.cpp)
  set(LCN_FORMA_VIEW_LIBS
    lcn_xdg_shell_client
    PkgConfig::WAYLAND_CLIENT
    Qt6::GuiPrivate)
  set(LCN_FORMA_VIEW_INCLUDES "${CMAKE_CURRENT_BINARY_DIR}")
endif()

# Helper function to configure a single-image host executable.
function(lcn_add_qt_host_exe target with_widgets guard_target)
  add_executable(${target}
    src/main.cpp
    src/QtHostApp.cpp
    src/QmlAdapter.cpp)
  target_compile_definitions(${target} PRIVATE
    LCN_QT_HOST_WITH_WIDGETS=${with_widgets}
    LCN_QT_HOST_EXPORTS=1
    QT_NO_QML_DEBUGGER)
  if(NOT LCN_QT_QML_DIR STREQUAL "")
    target_compile_definitions(${target} PRIVATE "LCN_QT_QML_DIR=\"${LCN_QT_QML_DIR}\"")
  endif()
  if(NOT LCN_QT_PLUGINS_DIR STREQUAL "")
    target_compile_definitions(${target} PRIVATE "LCN_QT_PLUGINS_DIR=\"${LCN_QT_PLUGINS_DIR}\"")
  endif()
  target_include_directories(${target} PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../include"
    "${CMAKE_CURRENT_SOURCE_DIR}/adapter_shim"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${LCN_SDK_CPP_DIR}"
    "${LCN_TYPES_DIR}"
    "${LCN_MEMBER_DIR}/include"
    "${LCN_STUBCHECK_DIR}/include")
  target_link_libraries(${target} PRIVATE
    lcn_qt_host_cbor
    lcn_logos_view
    ${guard_target}
    LcnQt::view_kit_qml
    Logos::DesignSystem
    Qt6::QuickControls2
    "${LCN_MEMBER_LIB}"
    "${LCN_STUBCHECK_LIB}"
    "${LCN_VIEWSTUB_LIB}"
    "${LCN_BLAKE3_LIB}")
  if(NOT WIN32)
    target_link_libraries(${target} PRIVATE ${CMAKE_DL_LIBS})
  else()
    target_link_libraries(${target} PRIVATE ws2_32 bcrypt)
  endif()
  target_compile_options(${target} PRIVATE ${LCN_CXX_WARNINGS})
  # [P6-C3] Export `lcn_trusted_qt_host_v1` (and `lcn_form_b_host_v1` on `lcn-qt-host`) so
  # dynamically loaded trusted-native modules resolve the single image via GetProcAddress/dlsym.
  set_target_properties(${target} PROPERTIES ENABLE_EXPORTS ON)
  if(WIN32 AND with_widgets)
    set_target_properties(${target} PROPERTIES WIN32_EXECUTABLE ON)
  endif()
  if(APPLE)
    # `liblcn_member.dylib` carries install_name `@rpath/liblcn_member.dylib`; ensure both the
    # build-tree check binaries (even under nixpkgs' -DCMAKE_SKIP_BUILD_RPATH=ON) and installed
    # binaries carry LC_RPATH for `${LCN_MEMBER_DIR}/lib` (never adding `libexec/lcn-qt-host`).
    set_target_properties(${target} PROPERTIES
      SKIP_BUILD_RPATH OFF
      BUILD_RPATH "${LCN_MEMBER_DIR}/lib"
      INSTALL_RPATH "${LCN_MEMBER_DIR}/lib")
  endif()
endfunction()

if(LCN_BUILD_HOST_PROGRAMS)
  # 3. Form A view host: LcnQt::guard ONLY — ZERO Qt Widgets! (Linux / macOS; Windows uses Form B only.)
  if(NOT WIN32)
    lcn_add_qt_host_exe(lcn-qt-view-host 0 LcnQt::guard)
    if(UNIX AND NOT APPLE)
      target_sources(lcn-qt-view-host PRIVATE ${LCN_FORMA_VIEW_SOURCES})
      target_include_directories(lcn-qt-view-host PRIVATE ${LCN_FORMA_VIEW_INCLUDES})
      target_link_libraries(lcn-qt-view-host PRIVATE ${LCN_FORMA_VIEW_LIBS})
    endif()
  endif()

  # 4. Form B shared host: LcnQt::guard_widgets (QApplication + QQuickWidget + FormBSurfaceRegistry + trustDialog).
  lcn_add_qt_host_exe(lcn-qt-host 1 LcnQt::guard_widgets)
  target_sources(lcn-qt-host PRIVATE
    src/EmbedderPolicy.cpp
    src/FormBViewBridge.cpp
    src/FormBSurfaceRegistry.cpp
    src/view/FormBHostServices.cpp)
  target_link_libraries(lcn-qt-host PRIVATE Qt6::Widgets Qt6::QuickWidgets)
endif()

include(GNUInstallDirs)
if(LCN_BUILD_HOST_PROGRAMS)
  if(NOT WIN32)
    install(TARGETS lcn-qt-view-host lcn-qt-host RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  else()
    install(TARGETS lcn-qt-host RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  endif()
endif()
install(TARGETS lcn_qml_adapter
  LIBRARY DESTINATION libexec/lcn-qt-host
  RUNTIME DESTINATION libexec/lcn-qt-host)
install(FILES
  "${CMAKE_CURRENT_SOURCE_DIR}/../include/lcn/trusted_qt_host.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/../include/lcn/form_b_host.h"
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/lcn)

if(LCN_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

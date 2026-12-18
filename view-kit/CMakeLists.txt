cmake_minimum_required(VERSION 3.21)
# Qt-free View Kit [G1210-G1213]: build-time QML/resource/view.cbor checker (`logos-qml-check`),
# view packager & stub staging CLI (`lcn-view-kit`), and shared Qt-free core library
# (`lcn_view_kit_core`). Pure C++17 + C11, ZERO Qt6 dependency [Q2-C7].
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION" LCN_QT_HOST_VERSION LIMIT_COUNT 1)
project(lcn-view-kit VERSION ${LCN_QT_HOST_VERSION} LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(LCN_STUBCHECK_DIR "" CACHE PATH "Prefix holding liblcn_viewstub.a, liblcn_blake3.a and include/lcn/viewstub.h")
option(LCN_BUILD_TESTS "Build view-kit tests" ON)

if(NOT EXISTS "${LCN_STUBCHECK_DIR}/include/lcn/viewstub.h")
  message(FATAL_ERROR "LCN_STUBCHECK_DIR must contain include/lcn/viewstub.h")
endif()

find_library(LCN_VIEWSTUB_LIB NAMES lcn_viewstub PATHS "${LCN_STUBCHECK_DIR}/lib" NO_DEFAULT_PATH REQUIRED)
find_library(LCN_BLAKE3_LIB NAMES lcn_blake3 PATHS "${LCN_STUBCHECK_DIR}/lib" NO_DEFAULT_PATH REQUIRED)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  set(LCN_CXX_WARNINGS -Wall -Wextra -Werror)
endif()

# Shared Qt-free core compiling the exact ViewResources, CborMin, and ViewFiles sources from
# guard/ and host/ (single source of truth, zero duplication).
add_library(lcn_view_kit_core STATIC
  "${CMAKE_CURRENT_SOURCE_DIR}/../guard/src/ViewResources.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../host/src/CborMin.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/../host/src/ViewFiles.cpp"
  src/CborWriter.cpp
  src/QmlChecker.cpp
  src/ViewPackager.cpp)
target_include_directories(lcn_view_kit_core PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../include>
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../guard/include>
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../host/src>
  $<BUILD_INTERFACE:${LCN_STUBCHECK_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_link_libraries(lcn_view_kit_core PUBLIC "${LCN_VIEWSTUB_LIB}" "${LCN_BLAKE3_LIB}")
target_compile_options(lcn_view_kit_core PRIVATE ${LCN_CXX_WARNINGS})
set_target_properties(lcn_view_kit_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_executable(logos-qml-check cli/logos_qml_check_main.cpp)
target_link_libraries(logos-qml-check PRIVATE lcn_view_kit_core)
target_compile_options(logos-qml-check PRIVATE ${LCN_CXX_WARNINGS})

add_executable(lcn-view-kit cli/lcn_view_kit_main.cpp)
target_link_libraries(lcn-view-kit PRIVATE lcn_view_kit_core)
target_compile_options(lcn-view-kit PRIVATE ${LCN_CXX_WARNINGS})

include(GNUInstallDirs)
install(TARGETS lcn_view_kit_core logos-qml-check lcn-view-kit
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/lcn DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(FILES
  "${CMAKE_CURRENT_SOURCE_DIR}/../include/lcn/qt/qml_imports.hpp"
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/lcn/qt)
install(FILES
  "${CMAKE_CURRENT_SOURCE_DIR}/../include/logos/qt/view/qml_imports.hpp"
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/logos/qt/view)
install(FILES
  "${CMAKE_CURRENT_SOURCE_DIR}/../schema/qt_view_config.cddl"
  DESTINATION share/lcn-view-kit)

if(LCN_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

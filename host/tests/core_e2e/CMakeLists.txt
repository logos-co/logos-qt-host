cmake_minimum_required(VERSION 3.24)
# Live multi-member Form B shared Qt host E2E test against real `logos-core-nim` C3 `liblogos_runtime`,
# real `bin/lcn-qt-host --group`, real format-1 view stubs, and a real trusted-native embedder module
# linked against installed `LcnQt::embed` (`LcnQt::guard_headers` ONLY) [G1220-G1227, NC-Q4-1].
project(lcn-qt-host-shared-core-e2e LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

set(LCN_QT_VERSION "" CACHE STRING "hostPkgs Qt version")
set(LCN_TYPES_DIR "" CACHE PATH "Directory holding logos_types.h")
set(LCN_BLAKE3_DIR "" CACHE PATH "Directory holding blake3.h")
set(LCN_RUNTIME_HDR_DIR "" CACHE PATH "Directory holding generated logos_runtime.h")
set(LCN_RUNTIME_LIB "" CACHE FILEPATH "Path to liblogos_runtime.{so,dylib}")
set(LCN_EMBED_DIR "" CACHE PATH "Installed LcnQtEmbed prefix")
set(LCN_GUARD_DIR "" CACHE PATH "Installed LcnQtGuard prefix")
set(LCN_STUBCHECK_DIR "" CACHE PATH "Installed lcn-qt-host prefix (lcn_viewstub, lcn_blake3)")

list(PREPEND CMAKE_PREFIX_PATH "${LCN_EMBED_DIR}" "${LCN_GUARD_DIR}")
find_package(LcnQtEmbed CONFIG REQUIRED)
find_package(Qt6 ${LCN_QT_VERSION} EXACT REQUIRED COMPONENTS Core Gui Widgets)

find_library(LCN_VIEWSTUB_LIB NAMES lcn_viewstub PATHS "${LCN_STUBCHECK_DIR}/lib" NO_DEFAULT_PATH REQUIRED)
find_library(LCN_BLAKE3_LIB NAMES lcn_blake3 PATHS "${LCN_STUBCHECK_DIR}/lib" NO_DEFAULT_PATH REQUIRED)

# 1. Real trusted-native Form B embedder module linking ONLY installed `LcnQt::embed`
#    (ZERO static LcnQt::guard / LcnQt::guard_widgets!).
add_library(mock_embedder MODULE mock_embedder.cpp)
target_include_directories(mock_embedder PRIVATE "${LCN_TYPES_DIR}")
target_link_libraries(mock_embedder PRIVATE LcnQt::embed Qt6::Core Qt6::Gui Qt6::Widgets)
target_compile_options(mock_embedder PRIVATE -Wall -Wextra -Werror)
set_target_properties(mock_embedder PROPERTIES PREFIX "lib" SUFFIX "${CMAKE_SHARED_LIBRARY_SUFFIX}")

# 2. Unlisted native module with load-time constructor for NC-Q4-1 before_load isolation check.
add_library(evil_unlisted MODULE evil_unlisted.c)
target_include_directories(evil_unlisted PRIVATE "${LCN_TYPES_DIR}")
target_compile_options(evil_unlisted PRIVATE -Wall -Wextra -Werror)
set_target_properties(evil_unlisted PROPERTIES PREFIX "lib" SUFFIX "${CMAKE_SHARED_LIBRARY_SUFFIX}")

# 3. Real `liblogos_runtime` C++ E2E driver.
# Copy blake3.h into a clean build-tree header dir so the upstream `version`
# text file in LCN_BLAKE3_DIR cannot shadow C++20 libc++'s `<version>` header.
set(LCN_BLAKE3_HDR_DIR "${CMAKE_CURRENT_BINARY_DIR}/blake3_hdr")
file(MAKE_DIRECTORY "${LCN_BLAKE3_HDR_DIR}")
configure_file("${LCN_BLAKE3_DIR}/blake3.h" "${LCN_BLAKE3_HDR_DIR}/blake3.h" COPYONLY)

add_executable(tst_qt_host_shared_core_e2e
  tst_qt_host_shared_core_e2e.cpp)
target_include_directories(tst_qt_host_shared_core_e2e PRIVATE
  "${LCN_TYPES_DIR}"
  "${LCN_BLAKE3_HDR_DIR}"
  "${LCN_RUNTIME_HDR_DIR}"
  "${LCN_STUBCHECK_DIR}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../src")
target_link_libraries(tst_qt_host_shared_core_e2e PRIVATE
  "${LCN_RUNTIME_LIB}"
  "${LCN_VIEWSTUB_LIB}"
  "${LCN_BLAKE3_LIB}")
get_filename_component(LCN_RUNTIME_LIB_DIR "${LCN_RUNTIME_LIB}" DIRECTORY)
set_target_properties(tst_qt_host_shared_core_e2e PROPERTIES
  BUILD_RPATH "${LCN_RUNTIME_LIB_DIR}"
  INSTALL_RPATH "${LCN_RUNTIME_LIB_DIR}")
if(NOT WIN32)
  find_package(Threads REQUIRED)
  target_link_libraries(tst_qt_host_shared_core_e2e PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
endif()
target_compile_options(tst_qt_host_shared_core_e2e PRIVATE -Wall -Wextra -Werror)

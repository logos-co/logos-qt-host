cmake_minimum_required(VERSION 3.24)
# The route keeper: header-only and without Qt, a target of its own beside the guard's, for a view's session (../host)
# and for Basecamp's shell. It takes the C++ SDK's headers from whoever links it.
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION" LCN_QT_HOST_VERSION LIMIT_COUNT 1)
project(lcn-route-keeper VERSION ${LCN_QT_HOST_VERSION} LANGUAGES CXX)

add_library(lcn_route_keeper INTERFACE)
add_library(Lcn::route_keeper ALIAS lcn_route_keeper)
target_include_directories(lcn_route_keeper INTERFACE
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_compile_features(lcn_route_keeper INTERFACE cxx_std_20)
set_target_properties(lcn_route_keeper PROPERTIES EXPORT_NAME route_keeper)

if(PROJECT_IS_TOP_LEVEL)
  option(LCN_BUILD_TESTS "Build the route keeper's tests" ON)
  if(LCN_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
  endif()
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
install(TARGETS lcn_route_keeper EXPORT LcnRouteKeeperTargets)
install(DIRECTORY include/lcn DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT LcnRouteKeeperTargets NAMESPACE Lcn:: FILE LcnRouteKeeperConfig.cmake
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/LcnRouteKeeper)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/LcnRouteKeeperConfigVersion.cmake"
  COMPATIBILITY ExactVersion ARCH_INDEPENDENT)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/LcnRouteKeeperConfigVersion.cmake"
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/LcnRouteKeeper)

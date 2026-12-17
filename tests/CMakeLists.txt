# The tests' programs. The suites that need two programs, emitted stubs or another tool (the
# loader runs, the name test against common, the vectors, the hashes against coreutils and b3sum)
# are driven by the flake's checks (nix/checks.nix) and, on Windows, by tests/windows/run-w1.ps1.

set(LCN_TYPES_DIR "" CACHE PATH "the folder holding logos_types.h (logos-sdk-common's)")
if(NOT EXISTS "${LCN_TYPES_DIR}/logos_types.h")
  message(FATAL_ERROR "LCN_TYPES_DIR must name the folder holding logos-sdk-common's logos_types.h")
endif()

# Units: determinism, sizes, refusals, the platform table.
add_executable(vs-units units.c)
target_include_directories(vs-units PRIVATE "${PROJECT_SOURCE_DIR}/stub/src")
target_link_libraries(vs-units PRIVATE lcn_viewstub lcn_blake3)
target_compile_options(vs-units PRIVATE ${LCN_WARNINGS})
add_test(NAME units COMMAND vs-units)

# The emitter's own SHA-256 and BLAKE3 over a file, for the comparison with independent tools.
add_executable(vs-hash hashtool.c)
target_include_directories(vs-hash PRIVATE "${PROJECT_SOURCE_DIR}/stub/src")
target_link_libraries(vs-hash PRIVATE lcn_viewstub lcn_blake3)
target_compile_options(vs-hash PRIVATE ${LCN_WARNINGS})

# The name rules and the projection, for the comparison with logos-sdk-common's.
add_executable(vs-names names/names_dump.c)
target_link_libraries(vs-names PRIVATE lcn_viewstub)
target_compile_options(vs-names PRIVATE ${LCN_WARNINGS})

# The loader tests: a test adapter with format 1's two entry points, a host that loads stubs on the
# platform's own loader, and an ordinary library for comparison (W1).
add_library(lcn_qml_adapter SHARED loader/adapter.c)
target_include_directories(lcn_qml_adapter PRIVATE "${PROJECT_SOURCE_DIR}/include" "${LCN_TYPES_DIR}")
target_compile_options(lcn_qml_adapter PRIVATE ${LCN_WARNINGS})
set_target_properties(lcn_qml_adapter PROPERTIES C_VISIBILITY_PRESET hidden)
if(APPLE)
  # The stub imports @rpath/liblcn_qml_adapter.dylib; dyld matches it to the loaded adapter by this name.
  set_target_properties(lcn_qml_adapter PROPERTIES INSTALL_NAME_DIR "@rpath" BUILD_WITH_INSTALL_NAME_DIR ON)
endif()
if(WIN32)
  # lcn_qml_adapter.dll, as the stub imports it (CMake's MinGW default adds a lib prefix).
  set_target_properties(lcn_qml_adapter PROPERTIES PREFIX "")
endif()

add_library(plain SHARED loader/plain.c)
target_compile_options(plain PRIVATE ${LCN_WARNINGS})
if(WIN32)
  set_target_properties(plain PROPERTIES PREFIX "")
endif()

add_executable(stubhost loader/stubhost.c)
target_include_directories(stubhost PRIVATE "${PROJECT_SOURCE_DIR}/include" "${LCN_TYPES_DIR}")
target_link_libraries(stubhost PRIVATE lcn_viewstub ${CMAKE_DL_LIBS})
target_compile_options(stubhost PRIVATE ${LCN_WARNINGS})
# No run path of any kind: a stub must not find the adapter through the host (plan §3.2).
set_target_properties(stubhost PROPERTIES SKIP_BUILD_RPATH ON INSTALL_RPATH "")

if(WIN32)
  # The windowed host of W1's taskbar case.
  add_executable(stubwin WIN32 windows/stubwin.c)
  target_link_libraries(stubwin PRIVATE shell32 ole32)
  target_compile_options(stubwin PRIVATE ${LCN_WARNINGS})
endif()

# The check's test build: the same sources with the path loader and the parser exported.
add_library(lcn_stubcheck_testing STATIC ${LCN_STUBCHECK_SOURCES_ABS})
target_include_directories(lcn_stubcheck_testing PUBLIC "${PROJECT_SOURCE_DIR}/check/include")
target_compile_definitions(lcn_stubcheck_testing PUBLIC LCN_STUBCHECK_TESTING)
target_link_libraries(lcn_stubcheck_testing PUBLIC lcn_viewstub)
target_compile_options(lcn_stubcheck_testing PRIVATE ${LCN_WARNINGS})

add_executable(sc-units "${PROJECT_SOURCE_DIR}/check/tests/check_units.c")
target_link_libraries(sc-units PRIVATE lcn_stubcheck_testing)
if(NOT WIN32)
  find_package(Threads REQUIRED)
  target_link_libraries(sc-units PRIVATE Threads::Threads)
endif()
target_compile_options(sc-units PRIVATE ${LCN_WARNINGS})
add_test(NAME check-units COMMAND sc-units)

add_executable(sc-tool "${PROJECT_SOURCE_DIR}/check/tests/sc_tool.c")
target_link_libraries(sc-tool PRIVATE lcn_stubcheck_testing lcn_blake3)
target_compile_options(sc-tool PRIVATE ${LCN_WARNINGS})

# The shipped library, as a host program links it.
add_executable(sc-beside "${PROJECT_SOURCE_DIR}/check/tests/sc_beside.c")
target_link_libraries(sc-beside PRIVATE lcn_stubcheck)
target_compile_options(sc-beside PRIVATE ${LCN_WARNINGS})

include(GNUInstallDirs)
install(TARGETS vs-units vs-hash vs-names stubhost sc-units sc-tool sc-beside RUNTIME DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/lcn-tests)
install(TARGETS lcn_qml_adapter plain
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/lcn-tests/adapter
  RUNTIME DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/lcn-tests/adapter
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/lcn-tests/adapter)
if(WIN32)
  install(TARGETS stubwin RUNTIME DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/lcn-tests)
endif()

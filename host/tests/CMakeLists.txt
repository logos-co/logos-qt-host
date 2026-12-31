find_package(Qt6 ${LCN_QT_VERSION} EXACT REQUIRED COMPONENTS Test)

# 1. Pure C++17 deterministic CBOR decoder unit tests (zero Qt).
add_executable(tst_cbor_min tst_cbor_min.cpp)
target_link_libraries(tst_cbor_min PRIVATE lcn_qt_host_cbor)
target_compile_options(tst_cbor_min PRIVATE ${LCN_CXX_WARNINGS})
add_test(NAME cbor_min COMMAND tst_cbor_min)

# 2. Pure C++17 + POSIX ViewFiles openat(O_NOFOLLOW) & PNG IHDR unit tests (zero Qt).
add_executable(tst_view_files tst_view_files.cpp)
target_link_libraries(tst_view_files PRIVATE lcn_qt_host_cbor)
target_compile_options(tst_view_files PRIVATE ${LCN_CXX_WARNINGS})
add_test(NAME view_files COMMAND tst_view_files)

# 2b. Pure C++17 Form A control channel wire codec & SCM_RIGHTS framing tests (POSIX only).
if(NOT WIN32)
  add_executable(tst_channel_wire tst_channel_wire.cpp)
  target_link_libraries(tst_channel_wire PRIVATE lcn_qt_host_cbor)
  target_compile_options(tst_channel_wire PRIVATE ${LCN_CXX_WARNINGS})
  add_test(NAME channel_wire COMMAND tst_channel_wire)
endif()

# 2c. Pure C++17 pre-sandbox bundle path resolution, sandbox RO allowlist, and beside-program
#     embedder-name.txt / macOS Info.plist unit tests (zero Qt) [B1-C4, B1 §0.3].
add_executable(tst_host_paths tst_host_paths.cpp)
target_link_libraries(tst_host_paths PRIVATE lcn_qt_host_cbor)
target_compile_options(tst_host_paths PRIVATE ${LCN_CXX_WARNINGS})
add_test(NAME host_paths COMMAND tst_host_paths)

# 2d. A contract's names in QML, with the letters of Turkish [G1484] (zero Qt). The language's data is made here, of glibc's own source for it.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_executable(tst_contract_names tst_contract_names.cpp)
  target_include_directories(tst_contract_names PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../src"
    "${LCN_SDK_CPP_DIR}"
    "${LCN_TYPES_DIR}")
  target_compile_options(tst_contract_names PRIVATE ${LCN_CXX_WARNINGS})
  file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/locales")
  add_test(NAME turkish_letters COMMAND localedef -i tr_TR -f UTF-8 "${CMAKE_CURRENT_BINARY_DIR}/locales/tr_TR.UTF-8")
  set_tests_properties(turkish_letters PROPERTIES FIXTURES_SETUP turkish_letters)
  add_test(NAME contract_names COMMAND tst_contract_names)
  set_tests_properties(contract_names PROPERTIES
    FIXTURES_REQUIRED turkish_letters
    ENVIRONMENT "LOCPATH=${CMAKE_CURRENT_BINARY_DIR}/locales")
endif()

# 3. Single-image QML adapter + pure-C shim + real emitted view stub + ViewLog NC4 + sandbox NC3.
add_executable(tst_qml_adapter
  tst_qml_adapter.cpp
  ../src/QmlAdapter.cpp)
target_include_directories(tst_qml_adapter PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../include"
  "${CMAKE_CURRENT_SOURCE_DIR}/../adapter_shim"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src"
  "${LCN_SDK_CPP_DIR}"
  "${LCN_TYPES_DIR}"
  "${LCN_STUBCHECK_DIR}/include")
target_link_libraries(tst_qml_adapter PRIVATE
  lcn_qt_host_cbor
  lcn_logos_view
  LcnQt::guard
  Logos::DesignSystem
  Qt6::QuickControls2
  Qt6::Test
  "${LCN_VIEWSTUB_LIB}"
  "${LCN_BLAKE3_LIB}")
if(NOT WIN32)
  target_link_libraries(tst_qml_adapter PRIVATE ${CMAKE_DL_LIBS})
endif()
target_compile_options(tst_qml_adapter PRIVATE ${LCN_CXX_WARNINGS})
target_compile_definitions(tst_qml_adapter PRIVATE
  QT_NO_QML_DEBUGGER
  "LCN_TEST_ADAPTER_PATH=\"$<TARGET_FILE:lcn_qml_adapter>\"")
add_dependencies(tst_qml_adapter lcn_qml_adapter)
add_test(NAME qml_adapter COMMAND tst_qml_adapter)

# 4. Trusted dialog + requestActivate() regression test (Form B, LcnQt::guard_widgets, NC5).
add_executable(tst_qt_host_trusted_dialog
  tst_qt_host_trusted_dialog.cpp
  ../src/QmlAdapter.cpp)
target_include_directories(tst_qt_host_trusted_dialog PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../include"
  "${CMAKE_CURRENT_SOURCE_DIR}/../adapter_shim"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src"
  "${LCN_SDK_CPP_DIR}"
  "${LCN_TYPES_DIR}"
  "${LCN_STUBCHECK_DIR}/include")
target_link_libraries(tst_qt_host_trusted_dialog PRIVATE
  lcn_qt_host_cbor
  lcn_logos_view
  LcnQt::guard_widgets
  Qt6::QuickControls2
  Qt6::Test
  "${LCN_VIEWSTUB_LIB}"
  "${LCN_BLAKE3_LIB}")
if(NOT WIN32)
  target_link_libraries(tst_qt_host_trusted_dialog PRIVATE ${CMAKE_DL_LIBS})
endif()
target_compile_options(tst_qt_host_trusted_dialog PRIVATE ${LCN_CXX_WARNINGS})
target_compile_definitions(tst_qt_host_trusted_dialog PRIVATE QT_NO_QML_DEBUGGER)
add_test(NAME qt_host_trusted_dialog COMMAND tst_qt_host_trusted_dialog)

# 5. Live process E2E tests for lcn-qt-view-host and lcn-qt-host (POSIX: CLI injection,
#    qml-no-debug, early carrier-close race, malformed trusted-native.list beside program).
if(NOT WIN32 AND LCN_BUILD_HOST_PROGRAMS)
  add_executable(tst_qt_host_e2e tst_qt_host_e2e.cpp)
  target_include_directories(tst_qt_host_e2e PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../src"
    "${LCN_STUBCHECK_DIR}/include")
  target_link_libraries(tst_qt_host_e2e PRIVATE
    lcn_qt_host_cbor
    "${LCN_STUBCHECK_LIB}"
    "${LCN_VIEWSTUB_LIB}"
    "${LCN_BLAKE3_LIB}")
  target_compile_options(tst_qt_host_e2e PRIVATE ${LCN_CXX_WARNINGS})
  target_compile_definitions(tst_qt_host_e2e PRIVATE
    "LCN_VIEW_HOST_BIN=\"$<TARGET_FILE:lcn-qt-view-host>\""
    "LCN_QT_HOST_BIN=\"$<TARGET_FILE:lcn-qt-host>\""
    "LCN_ADAPTER_SHIM_BIN=\"$<TARGET_FILE:lcn_qml_adapter>\"")
  add_dependencies(tst_qt_host_e2e lcn-qt-view-host lcn-qt-host lcn_qml_adapter)
  add_test(NAME qt_host_e2e COMMAND tst_qt_host_e2e)
endif()

# 6. `Logos.View 1.0` (`Backend` + `Host`) over S1 `RouteSet` + Form A `SCM_RIGHTS` E2E +
#    sensitive CBOR wipe (`G1035`) + control/bidi refusal (`CONSENT-PROMPT.md §2.2`) +
#    `G1109` route cut before withdraw + `O4` prompt removal [B2-C1].
set(TST_LOGOS_VIEW_SOURCES
  tst_logos_view.cpp
  ../src/QmlAdapter.cpp)
if(UNIX AND NOT APPLE)
  list(APPEND TST_LOGOS_VIEW_SOURCES
    ../src/WaylandViewSurface.cpp
    ../src/FormAViewHost.cpp
    ../src/view/FormAHostServices.cpp)
endif()
add_executable(tst_logos_view ${TST_LOGOS_VIEW_SOURCES})
target_include_directories(tst_logos_view PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../include"
  "${CMAKE_CURRENT_SOURCE_DIR}/../adapter_shim"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src"
  "${LCN_SDK_CPP_DIR}"
  "${LCN_TYPES_DIR}"
  "${LCN_STUBCHECK_DIR}/include"
  ${LCN_FORMA_VIEW_INCLUDES})
target_link_libraries(tst_logos_view PRIVATE
  lcn_qt_host_cbor
  lcn_logos_view
  LcnQt::guard
  Logos::DesignSystem
  Qt6::QuickControls2
  Qt6::Test
  "${LCN_VIEWSTUB_LIB}"
  "${LCN_BLAKE3_LIB}"
  ${LCN_FORMA_VIEW_LIBS})
if(NOT WIN32)
  target_link_libraries(tst_logos_view PRIVATE ${CMAKE_DL_LIBS})
endif()
target_compile_options(tst_logos_view PRIVATE ${LCN_CXX_WARNINGS})
target_compile_definitions(tst_logos_view PRIVATE QT_NO_QML_DEBUGGER)
add_test(NAME logos_view COMMAND tst_logos_view)

# 6b. The same view over hours and restarts of its backend: the session's route keeper, with the keeper's own played
#     Runtime (../../route-keeper/tests) and a clock that the test moves.
add_executable(tst_view_route
  tst_view_route.cpp
  ../src/QmlAdapter.cpp)
target_include_directories(tst_view_route PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../route-keeper/tests"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../include"
  "${CMAKE_CURRENT_SOURCE_DIR}/../adapter_shim"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src"
  "${LCN_SDK_CPP_DIR}"
  "${LCN_TYPES_DIR}"
  "${LCN_STUBCHECK_DIR}/include")
target_link_libraries(tst_view_route PRIVATE
  lcn_qt_host_cbor
  lcn_logos_view
  LcnQt::guard
  Logos::DesignSystem
  Qt6::QuickControls2
  "${LCN_VIEWSTUB_LIB}"
  "${LCN_BLAKE3_LIB}")
if(NOT WIN32)
  target_link_libraries(tst_view_route PRIVATE ${CMAKE_DL_LIBS})
endif()
target_compile_options(tst_view_route PRIVATE ${LCN_CXX_WARNINGS})
target_compile_definitions(tst_view_route PRIVATE QT_NO_QML_DEBUGGER)
add_test(NAME view_route COMMAND tst_view_route)

# 7. Protected Form B embedder-role selection policy unit tests (zero Qt) [G1222, Q4-C4, NC-Q4-2].
add_library(lcn_stubcheck_host_test STATIC
  "${CMAKE_CURRENT_SOURCE_DIR}/../../check/src/list.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../check/src/beside.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../check/src/check.c")
target_include_directories(lcn_stubcheck_host_test PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/../../check/include"
  "${LCN_STUBCHECK_DIR}/include")
target_compile_definitions(lcn_stubcheck_host_test PUBLIC LCN_STUBCHECK_TESTING)
target_link_libraries(lcn_stubcheck_host_test PUBLIC "${LCN_VIEWSTUB_LIB}" "${LCN_BLAKE3_LIB}")
target_compile_options(lcn_stubcheck_host_test PRIVATE ${LCN_C_WARNINGS})

add_executable(tst_embedder_policy
  tst_embedder_policy.cpp
  ../src/EmbedderPolicy.cpp)
target_include_directories(tst_embedder_policy PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src")
target_link_libraries(tst_embedder_policy PRIVATE lcn_stubcheck_host_test)
target_compile_options(tst_embedder_policy PRIVATE ${LCN_CXX_WARNINGS})
add_test(NAME embedder_policy COMMAND tst_embedder_policy)

# 8. Multi-member Form B surface registry, revised G1109, keep_hold, processEvents() frame detection,
#    embedder exec() teardown, on_quit_requested, and carrier-loss cleanup [G1221-G1225, NC-Q4-2..NC-Q4-5].
add_executable(tst_form_b_registry
  tst_form_b_registry.cpp
  ../src/QmlAdapter.cpp
  ../src/EmbedderPolicy.cpp
  ../src/FormBViewBridge.cpp
  ../src/FormBSurfaceRegistry.cpp
  ../src/view/FormBHostServices.cpp)
target_include_directories(tst_form_b_registry PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../include"
  "${CMAKE_CURRENT_SOURCE_DIR}/../adapter_shim"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src"
  "${LCN_SDK_CPP_DIR}"
  "${LCN_TYPES_DIR}"
  "${LCN_STUBCHECK_DIR}/include")
target_link_libraries(tst_form_b_registry PRIVATE
  lcn_qt_host_cbor
  lcn_logos_view
  LcnQt::guard_widgets
  LcnQt::view_kit_qml
  Logos::DesignSystem
  Qt6::QuickControls2
  Qt6::Widgets
  Qt6::QuickWidgets
  Qt6::Test
  "${LCN_STUBCHECK_LIB}"
  "${LCN_VIEWSTUB_LIB}"
  "${LCN_BLAKE3_LIB}")
if(NOT WIN32)
  target_link_libraries(tst_form_b_registry PRIVATE ${CMAKE_DL_LIBS})
endif()
target_compile_options(tst_form_b_registry PRIVATE ${LCN_CXX_WARNINGS})
target_compile_definitions(tst_form_b_registry PRIVATE QT_NO_QML_DEBUGGER LCN_QT_HOST_EXPORTS=1)
set_target_properties(tst_form_b_registry PROPERTIES ENABLE_EXPORTS ON)
add_test(NAME form_b_registry COMMAND tst_form_b_registry)

# 9. Full PRESENTATION-PROFILE.md §7.6 rule 6 matrix across 2 Form B QQuickWidget views +
#    Logos.ViewKit ViewTextField + window-modal trustDialog [G1223, G1225, Q4-C6, NC-Q4-6].
add_executable(tst_form_b_trusted_dialog
  tst_form_b_trusted_dialog.cpp
  ../src/QmlAdapter.cpp
  ../src/EmbedderPolicy.cpp
  ../src/FormBViewBridge.cpp
  ../src/FormBSurfaceRegistry.cpp
  ../src/view/FormBHostServices.cpp)
target_include_directories(tst_form_b_trusted_dialog PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../include"
  "${CMAKE_CURRENT_SOURCE_DIR}/../adapter_shim"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src"
  "${LCN_SDK_CPP_DIR}"
  "${LCN_TYPES_DIR}"
  "${LCN_STUBCHECK_DIR}/include")
target_link_libraries(tst_form_b_trusted_dialog PRIVATE
  lcn_qt_host_cbor
  lcn_logos_view
  LcnQt::guard_widgets
  LcnQt::view_kit_qml
  Logos::DesignSystem
  Qt6::QuickControls2
  Qt6::Widgets
  Qt6::QuickWidgets
  Qt6::Test
  "${LCN_STUBCHECK_LIB}"
  "${LCN_VIEWSTUB_LIB}"
  "${LCN_BLAKE3_LIB}")
if(NOT WIN32)
  target_link_libraries(tst_form_b_trusted_dialog PRIVATE ${CMAKE_DL_LIBS})
endif()
target_compile_options(tst_form_b_trusted_dialog PRIVATE ${LCN_CXX_WARNINGS})
target_compile_definitions(tst_form_b_trusted_dialog PRIVATE QT_NO_QML_DEBUGGER LCN_QT_HOST_EXPORTS=1)
set_target_properties(tst_form_b_trusted_dialog PROPERTIES ENABLE_EXPORTS ON)
add_test(NAME form_b_trusted_dialog COMMAND tst_form_b_trusted_dialog)

# 10. Live process E2E for `lcn-qt-host --group` and `lcn-qt-view-host --group` refusal (POSIX).
if(NOT WIN32 AND LCN_BUILD_HOST_PROGRAMS)
  add_executable(tst_qt_host_shared_e2e tst_qt_host_shared_e2e.cpp)
  target_compile_options(tst_qt_host_shared_e2e PRIVATE ${LCN_CXX_WARNINGS})
  target_compile_definitions(tst_qt_host_shared_e2e PRIVATE
    "LCN_VIEW_HOST_BIN=\"$<TARGET_FILE:lcn-qt-view-host>\""
    "LCN_QT_HOST_BIN=\"$<TARGET_FILE:lcn-qt-host>\""
    "LCN_ADAPTER_SHIM_BIN=\"$<TARGET_FILE:lcn_qml_adapter>\"")
  add_dependencies(tst_qt_host_shared_e2e lcn-qt-view-host lcn-qt-host lcn_qml_adapter)
  add_test(NAME qt_host_shared_e2e COMMAND tst_qt_host_shared_e2e)
endif()

# Install host test binaries so platform sessions (macOS apple-checks, Windows CI) can run them.
set(LCN_INSTALLED_HOST_TESTS
  tst_cbor_min
  tst_view_files
  tst_qt_host_trusted_dialog
  tst_qml_adapter
  tst_logos_view
  tst_host_paths
  tst_embedder_policy
  tst_form_b_registry
  tst_form_b_trusted_dialog)
if(NOT WIN32 AND LCN_BUILD_HOST_PROGRAMS)
  list(APPEND LCN_INSTALLED_HOST_TESTS tst_qt_host_e2e tst_qt_host_shared_e2e)
endif()
install(TARGETS ${LCN_INSTALLED_HOST_TESTS}
  RUNTIME DESTINATION libexec/lcn-qt-host-tests)

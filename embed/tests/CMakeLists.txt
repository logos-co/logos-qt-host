find_package(Qt6 ${LCN_QT_VERSION} EXACT REQUIRED COMPONENTS Test Quick QuickControls2)

# 1. Cross-platform §8 file pick & atomic pipe-backed save service unit tests (Linux + macOS) [Q3-C5, Q4-C5].
add_executable(tst_form_a_files tst_form_a_files.cpp)
target_link_libraries(tst_form_a_files PRIVATE
  LcnQt::embed
  lcn_qt_embed_wire
  Qt6::Test)
target_compile_options(tst_form_a_files PRIVATE ${LCN_CXX_WARNINGS})
add_test(NAME form_a_files COMMAND tst_form_a_files)

# 2. Cross-platform Form B embedder (`FormBEmbedder`, RAII `FormBSurfaceHandle`, §8 pick/save
#    with fd ownership transfer and atomic commit) [G1226, Q4-C5].
add_executable(tst_form_b_embedder tst_form_b_embedder.cpp)
target_link_libraries(tst_form_b_embedder PRIVATE
  LcnQt::embed
  lcn_qt_embed_wire
  Qt6::Test)
target_compile_options(tst_form_b_embedder PRIVATE ${LCN_CXX_WARNINGS})
set_target_properties(tst_form_b_embedder PROPERTIES ENABLE_EXPORTS ON)
add_test(NAME form_b_embedder COMMAND tst_form_b_embedder)

# 3. The dialogs the file service shows, pressed as a person presses them, with the host's own `trustDialog`: this
#    program is the process, so it links the one image of the guard, which the library itself never does [G1166, G1188].
add_executable(tst_file_dialogs tst_file_dialogs.cpp)
target_link_libraries(tst_file_dialogs PRIVATE
  LcnQt::embed
  LcnQt::guard_widgets
  lcn_qt_embed_wire
  Qt6::Test)
target_compile_options(tst_file_dialogs PRIVATE ${LCN_CXX_WARNINGS})
add_test(NAME file_dialogs COMMAND tst_file_dialogs)

install(TARGETS tst_form_a_files tst_form_b_embedder tst_file_dialogs
  RUNTIME DESTINATION libexec/lcn-qt-embed-tests)

if(UNIX AND NOT APPLE AND LCN_EMBED_FORM_A_WAYLAND)
  list(PREPEND CMAKE_PREFIX_PATH "${LCN_VIEW_KIT_QML_DIR}")
  find_package(LcnQtViewKitQml CONFIG REQUIRED)
  find_package(Qt6 ${LCN_QT_VERSION} EXACT REQUIRED COMPONENTS GuiPrivate)
  pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
  pkg_check_modules(XKBCOMMON REQUIRED IMPORTED_TARGET xkbcommon)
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

  set(EMBED_XDG_H "${CMAKE_CURRENT_BINARY_DIR}/xdg-shell-client-protocol.h")
  set(EMBED_XDG_C "${CMAKE_CURRENT_BINARY_DIR}/xdg-shell-protocol.c")
  add_custom_command(
    OUTPUT "${EMBED_XDG_H}"
    COMMAND "${WAYLAND_SCANNER}" client-header "${XDG_SHELL_XML}" "${EMBED_XDG_H}"
    DEPENDS "${XDG_SHELL_XML}"
    VERBATIM)
  add_custom_command(
    OUTPUT "${EMBED_XDG_C}"
    COMMAND "${WAYLAND_SCANNER}" private-code "${XDG_SHELL_XML}" "${EMBED_XDG_C}"
    DEPENDS "${XDG_SHELL_XML}" "${EMBED_XDG_H}"
    VERBATIM)
  add_library(lcn_embed_test_xdg STATIC "${EMBED_XDG_C}" "${EMBED_XDG_H}")
  target_link_libraries(lcn_embed_test_xdg PUBLIC PkgConfig::WAYLAND_CLIENT)

  # 4. Socketless compositor, 6-global filter, first-toplevel-only, hostile wl_shm ftruncate SIGBUS
  #    immunity, and trusted-dialog keyboard focus revocation (Q3-C1, Q3-C4, NC2/NC3/NC4/NC7).
  add_executable(tst_form_a_compositor tst_form_a_compositor.cpp)
  target_include_directories(tst_form_a_compositor PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  target_link_libraries(tst_form_a_compositor PRIVATE
    LcnQt::embed
    lcn_qt_embed_wire
    lcn_embed_test_xdg
    PkgConfig::WAYLAND_CLIENT
    PkgConfig::WAYLAND_SERVER
    Qt6::Test)
  target_compile_options(tst_form_a_compositor PRIVATE ${LCN_CXX_WARNINGS})
  add_test(NAME form_a_compositor COMMAND tst_form_a_compositor)

  # 5. Real separate-process Form A view helper (runs WaylandViewSurface + FormAViewHost + QML,
  #    zero Qt Widgets) spawned by tst_form_a_e2e across a real AF_UNIX socketpair.
  add_executable(tst_form_a_view_helper
    tst_form_a_view_helper.cpp
    ../../host/src/WaylandViewSurface.cpp
    ../../host/src/FormAViewHost.cpp)
  target_include_directories(tst_form_a_view_helper PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../host/src")
  target_link_libraries(tst_form_a_view_helper PRIVATE
    lcn_qt_embed_wire
    lcn_embed_test_xdg
    LcnQt::guard
    LcnQt::view_kit_qml
    PkgConfig::WAYLAND_CLIENT
    PkgConfig::XKBCOMMON
    Qt6::GuiPrivate
    Qt6::Quick
    Qt6::QuickControls2)
  target_compile_options(tst_form_a_view_helper PRIVATE ${LCN_CXX_WARNINGS})

  # 6. Two-process Form A E2E: handshake, pre-hello refusal (NC5), wl_shm render, pointer click,
  #    TextInput typing over xkb (Q3-C6), active/density, pick/save over SCM_RIGHTS, heartbeat hang
  #    detection, withdraw, and embedder disconnect survival.
  add_executable(tst_form_a_e2e tst_form_a_e2e.cpp)
  target_link_libraries(tst_form_a_e2e PRIVATE
    LcnQt::embed
    lcn_qt_embed_wire
    Qt6::Quick
    Qt6::Test)
  target_compile_options(tst_form_a_e2e PRIVATE ${LCN_CXX_WARNINGS})
  target_compile_definitions(tst_form_a_e2e PRIVATE
    "LCN_FORM_A_VIEW_HELPER=\"$<TARGET_FILE:tst_form_a_view_helper>\"")
  add_dependencies(tst_form_a_e2e tst_form_a_view_helper)
  add_test(NAME form_a_e2e COMMAND tst_form_a_e2e)
endif()

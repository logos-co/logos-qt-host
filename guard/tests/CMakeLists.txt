find_package(Qt6 REQUIRED COMPONENTS Test QuickWidgets)

# The header-only target needs none of the library's code [G1162]: a module that links only it and Qt,
# with an undefined symbol an error (ld64's default for a bundle; --no-undefined elsewhere).
add_library(guard_headers_only MODULE guard_headers_only.cpp)
target_link_libraries(guard_headers_only PRIVATE LcnQt::guard_headers)
target_compile_options(guard_headers_only PRIVATE ${LCN_CXX_WARNINGS})
if(NOT APPLE)
  target_link_options(guard_headers_only PRIVATE -Wl,--no-undefined)
endif()

function(lcn_guard_test name)
  add_executable(${name} ${name}.cpp ${ARGN})
  target_link_libraries(${name} PRIVATE LcnQt::guard Qt6::Test)
  target_compile_options(${name} PRIVATE ${LCN_CXX_WARNINGS})
endfunction()

# The QML resource checks [G1163]: logosd's rows, and the folder walk.
lcn_guard_test(tst_view_resources)
add_test(NAME view_resources COMMAND tst_view_resources)

# The sandbox regression test, from the port.
add_subdirectory(sandbox)

# The trusted-dialog helper and the activation guard [G1166].
lcn_guard_test(tst_trusted_dialog)
target_link_libraries(tst_trusted_dialog PRIVATE LcnQt::guard_widgets Qt6::QuickWidgets)
add_test(NAME trusted_dialog COMMAND tst_trusted_dialog)
lcn_guard_test(tst_first_moment)
target_link_libraries(tst_first_moment PRIVATE LcnQt::guard_widgets)
add_test(NAME first_moment COMMAND tst_first_moment)

# The window guard and the trusted dialog's claim, from the port's view_windows_test (plan §9.8).
find_package(Qt6 REQUIRED COMPONENTS QuickPrivate QuickTemplates2Private)
lcn_guard_test(tst_view_windows)
target_link_libraries(tst_view_windows PRIVATE LcnQt::guard_widgets Qt6::QuickWidgets Qt6::QuickPrivate
  Qt6::QuickTemplates2Private)
add_test(NAME view_windows COMMAND tst_view_windows)

# The V4 code: a view's console calls and its lines in the log, from the port's view_console_test and
# view_log_test (plan §9.8).
lcn_guard_test(tst_view_console)
target_link_libraries(tst_view_console PRIVATE Qt6::QuickWidgets)
add_test(NAME view_console COMMAND tst_view_console)
lcn_guard_test(tst_view_log)
target_link_libraries(tst_view_log PRIVATE Qt6::QuickWidgets)
add_test(NAME view_log COMMAND tst_view_log)

# The input-method hand check [G1166]: not a test. Someone types into it, on the platform's own windows.
add_executable(ime_probe manual/ime_probe.cpp)
target_link_libraries(ime_probe PRIVATE LcnQt::guard_widgets Qt6::Widgets)
target_compile_options(ime_probe PRIVATE ${LCN_CXX_WARNINGS})
if(APPLE)
  find_library(LCN_CARBON Carbon REQUIRED)  # the input sources (Text Input Sources)
  target_link_libraries(ime_probe PRIVATE ${LCN_CARBON})
endif()

# The guard's rows, installed with the tests package, so they run once more on the platform's own
# windows (cocoa, a logged-in session) outside the build's sandbox (q1 item 5 plan, §3); the probe with them.
install(TARGETS tst_view_windows tst_trusted_dialog tst_first_moment ime_probe RUNTIME DESTINATION libexec/lcn-qt-guard-tests)

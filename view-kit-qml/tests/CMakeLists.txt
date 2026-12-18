set(CMAKE_AUTOMOC ON)
list(PREPEND CMAKE_PREFIX_PATH "${LCN_GUARD_DIR}")
find_package(LcnQtGuard CONFIG REQUIRED)
find_package(Qt6 ${LCN_QT_VERSION} EXACT REQUIRED COMPONENTS Test Widgets QuickWidgets)

add_executable(tst_view_kit_qml tst_view_kit_qml.cpp)
target_link_libraries(tst_view_kit_qml PRIVATE
  LcnQt::view_kit_qml
  LcnQt::guard_widgets
  Qt6::Test
  Qt6::Widgets
  Qt6::QuickWidgets
  Qt6::QuickControls2)
target_compile_options(tst_view_kit_qml PRIVATE ${LCN_CXX_WARNINGS})
add_test(NAME tst_view_kit_qml COMMAND tst_view_kit_qml)

install(TARGETS tst_view_kit_qml RUNTIME DESTINATION libexec/lcn-view-kit-qml-tests)

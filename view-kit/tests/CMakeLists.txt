add_executable(tst_cbor_writer tst_cbor_writer.cpp)
target_link_libraries(tst_cbor_writer PRIVATE lcn_view_kit_core)
target_compile_options(tst_cbor_writer PRIVATE ${LCN_CXX_WARNINGS})
add_test(NAME tst_cbor_writer COMMAND tst_cbor_writer)

add_executable(tst_qml_checker tst_qml_checker.cpp)
target_link_libraries(tst_qml_checker PRIVATE lcn_view_kit_core)
target_compile_options(tst_qml_checker PRIVATE ${LCN_CXX_WARNINGS})
add_test(NAME tst_qml_checker COMMAND tst_qml_checker)

add_executable(tst_view_packager tst_view_packager.cpp)
target_link_libraries(tst_view_packager PRIVATE lcn_view_kit_core)
target_compile_definitions(tst_view_packager PRIVATE
  "LCN_SCHEMA_CDDL_PATH=\"${CMAKE_CURRENT_SOURCE_DIR}/../../schema/qt_view_config.cddl\"")
target_compile_options(tst_view_packager PRIVATE ${LCN_CXX_WARNINGS})
add_test(NAME tst_view_packager COMMAND tst_view_packager)

find_package(Qt6 REQUIRED COMPONENTS Test)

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

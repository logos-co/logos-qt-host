# lcn_view_keyboard(<variable> client|server): the code that wayland-scanner makes of lcn-view-keyboard-v1.xml, with the
# header for one side, for the sources of a target. The header lies in CMAKE_CURRENT_BINARY_DIR [G1484].
function(lcn_view_keyboard out side)
  find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
  set(xml "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/lcn-view-keyboard-v1.xml")
  set(header "${CMAKE_CURRENT_BINARY_DIR}/lcn-view-keyboard-v1-${side}-protocol.h")
  set(code "${CMAKE_CURRENT_BINARY_DIR}/lcn-view-keyboard-v1-protocol.c")
  add_custom_command(
    OUTPUT "${header}"
    COMMAND "${WAYLAND_SCANNER}" ${side}-header "${xml}" "${header}"
    DEPENDS "${xml}"
    VERBATIM)
  add_custom_command(
    OUTPUT "${code}"
    COMMAND "${WAYLAND_SCANNER}" private-code "${xml}" "${code}"
    DEPENDS "${xml}"
    VERBATIM)
  set(${out} "${header}" "${code}" PARENT_SCOPE)
endfunction()

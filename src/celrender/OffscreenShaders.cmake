find_program(NAGA_EXECUTABLE naga REQUIRED)
find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
set(generator "${CMAKE_CURRENT_LIST_DIR}/offscreen_shaders.py")
set(output_dir "${CMAKE_CURRENT_BINARY_DIR}/shaders")
file(GLOB inputs CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/../../shaders/*.wgsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  ${inputs} "${generator}" "${CMAKE_CURRENT_LIST_DIR}/offscreenflags.inc"
  "${CMAKE_CURRENT_LIST_DIR}/offscreen_surface.wgsl")

# Generate only layout variants. Material settings are ordinary GPU data.
get_filename_component(backend "${CMAKE_CURRENT_SOURCE_DIR}" NAME)
execute_process(COMMAND "${Python3_EXECUTABLE}" "${generator}" "${output_dir}" "${backend}"
  RESULT_VARIABLE result OUTPUT_VARIABLE modules OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "Could not generate native shader sources")
endif()
foreach(name IN LISTS modules)
  add_custom_command(OUTPUT "${output_dir}/${name}.spv"
    COMMAND "${NAGA_EXECUTABLE}" ${naga_options} "${name}.wgsl" "${name}.spv"
    WORKING_DIRECTORY "${output_dir}" DEPENDS "${output_dir}/${name}.wgsl" VERBATIM)
  add_shader_module(${name})
endforeach()

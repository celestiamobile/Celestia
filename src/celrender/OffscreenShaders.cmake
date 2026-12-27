find_program(NAGA_EXECUTABLE naga REQUIRED)

# Compile the same single-sample shaders as WebGPU. No Dawn runtime is involved.
get_filename_component(shader_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../../shaders" ABSOLUTE)
set(output_dir "${CMAKE_CURRENT_BINARY_DIR}/shaders")
file(MAKE_DIRECTORY "${output_dir}")
function(compile_wgsl name)
  set(source "")
  foreach(part IN LISTS ARGN)
    if(part STREQUAL "no_depth")
      string(APPEND source "fn checkDepth(position: vec4f) {}\n")
    else()
      set(path "${shader_dir}/${part}.wgsl")
      set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
      file(READ "${path}" code)
      string(APPEND source "${code}\n")
    endif()
  endforeach()
  # Both backends use "fs" for the fragment entry point, including bloom.
  string(REPLACE "fn main(" "fn fs(" source "${source}")
  file(GENERATE OUTPUT "${output_dir}/${name}.wgsl" CONTENT "${source}")
  add_custom_command(OUTPUT "${output_dir}/${name}.spv"
    COMMAND "${NAGA_EXECUTABLE}" ${naga_options} "${name}.wgsl" "${name}.spv"
    WORKING_DIRECTORY "${output_dir}" DEPENDS "${output_dir}/${name}.wgsl" VERBATIM)
  add_shader_module(${name})
endfunction()

foreach(name star psfstar_vert psfstar_frag text crosshair selpointer galaxy quad_vert srgb_frag
             bloomprefilter_frag bloomdownsample_frag bloomdownsample_coarse_frag
             bloomupsample_frag bloomupsample_coarse_frag)
  compile_wgsl(${name} ${name})
endforeach()
foreach(name skyline_native skyline_wide orbit_native orbit_wide)
  compile_wgsl(${name} skyline no_depth ${name})
  compile_wgsl(${name}_depth skyline marker_depth ${name})
endforeach()

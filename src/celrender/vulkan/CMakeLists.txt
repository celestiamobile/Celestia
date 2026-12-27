set_property(DIRECTORY PROPERTY LINK_LIBRARIES "")
find_package(Vulkan 1.3 REQUIRED)
find_path(VULKAN_HPP_INCLUDE_DIR vulkan/vulkan.hpp REQUIRED)
find_program(NAGA_EXECUTABLE naga REQUIRED)

add_library(celvulkan STATIC device.cpp device.h resources.h encoder.cpp shaders.cpp texture.cpp)
# Vulkan-Hpp's unique handles use exceptions for failed allocations.
target_compile_options(celvulkan PRIVATE $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-fexceptions>)
target_include_directories(celvulkan SYSTEM PRIVATE "${VULKAN_HPP_INCLUDE_DIR}")
target_link_libraries(celvulkan PUBLIC Vulkan::Vulkan Eigen3::Eigen Boost::boost)

# Compile the same single-sample shaders as WebGPU. No Dawn runtime is involved.
set(shader_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../../shaders")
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
  # Vulkan pipelines use "fs" for the fragment entry point, including bloom.
  string(REPLACE "fn main(" "fn fs(" source "${source}")
  file(GENERATE OUTPUT "${output_dir}/${name}.wgsl" CONTENT "${source}")
  add_custom_command(OUTPUT "${output_dir}/${name}.spv"
    COMMAND "${NAGA_EXECUTABLE}" "${name}.wgsl" "${name}.spv"
    WORKING_DIRECTORY "${output_dir}" DEPENDS "${output_dir}/${name}.wgsl" VERBATIM)
  target_sources(celvulkan PRIVATE "${output_dir}/${name}.spv")
  install(FILES "${output_dir}/${name}.spv" DESTINATION "${DATADIR}/shaders" COMPONENT core)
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

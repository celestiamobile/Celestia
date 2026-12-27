if(NOT WIN32)
  message(FATAL_ERROR "D3D12 requires Windows")
endif()
set_property(DIRECTORY PROPERTY LINK_LIBRARIES "")
find_program(SPIRV_CROSS_EXECUTABLE spirv-cross REQUIRED)
find_program(DXC_EXECUTABLE dxc REQUIRED)

add_library(celd3d12 STATIC device.cpp device.h resources.h encoder.cpp shaders.cpp texture.cpp)
target_link_libraries(celd3d12 PUBLIC Eigen3::Eigen Boost::boost PRIVATE d3d12 dxgi dxguid)
target_compile_definitions(celd3d12 PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)

set(naga_options --keep-coordinate-space)
function(add_d3d12_stage name stage entry profile)
  set(symbol "${name}_${entry}")
  # Reassociation can move a projected point across the pixel-snapping threshold.
  if(symbol STREQUAL "star_vs")
    set(dxc_options -Gis)
  endif()
  add_custom_command(OUTPUT "${output_dir}/${symbol}.dxil"
    BYPRODUCTS "${output_dir}/${symbol}.hlsl"
    COMMAND "${SPIRV_CROSS_EXECUTABLE}" "${name}.spv" --hlsl --shader-model 60
            --entry ${entry} --stage ${stage} --output "${symbol}.hlsl"
    COMMAND "${DXC_EXECUTABLE}" -T ${profile}_6_0 ${dxc_options} -Fo "${symbol}.dxil" "${symbol}.hlsl"
    WORKING_DIRECTORY "${output_dir}" DEPENDS "${output_dir}/${name}.spv" VERBATIM)
  set_property(DIRECTORY APPEND PROPERTY DXIL_MODULES "${output_dir}/${symbol}.dxil")
endfunction()

function(add_shader_module name)
  if(NOT name MATCHES "_frag$")
    add_d3d12_stage(${name} vert vs vs)
  endif()
  if(NOT name MATCHES "_vert$")
    add_d3d12_stage(${name} frag fs ps)
  endif()
endfunction()
include(../OffscreenShaders.cmake)
compile_wgsl(mipmap mipmap)
get_property(modules DIRECTORY PROPERTY DXIL_MODULES)
add_custom_target(celd3d12_shaders DEPENDS ${modules})
add_dependencies(celd3d12 celd3d12_shaders)
install(FILES ${modules} DESTINATION "${DATADIR}/shaders" COMPONENT core)

set_property(DIRECTORY PROPERTY LINK_LIBRARIES "")
find_program(SPIRV_CROSS_EXECUTABLE spirv-cross REQUIRED)
find_program(XCRUN_EXECUTABLE xcrun REQUIRED)

add_library(celmetal STATIC device.mm device.h resources.h encoder.mm shaders.mm texture.mm)
set_target_properties(celmetal PROPERTIES OBJCXX_STANDARD ${CMAKE_CXX_STANDARD} OBJCXX_STANDARD_REQUIRED ON)
target_compile_options(celmetal PRIVATE -fobjc-arc)
target_link_libraries(celmetal PUBLIC "-framework Metal" "-framework Foundation" Eigen3::Eigen Boost::boost)

# Metal and WGSL have the same clip-space Y convention.
set(naga_options --keep-coordinate-space)
if(CMAKE_OSX_SYSROOT)
  set(sdk_args -sdk "${CMAKE_OSX_SYSROOT}")
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "iOS" AND CMAKE_OSX_DEPLOYMENT_TARGET)
  if(CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
    set(metal_target "-mios-simulator-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET}")
  else()
    set(metal_target "-mios-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET}")
  endif()
endif()
function(add_metal_stage name stage entry)
  set(symbol "${name}_${entry}")
  add_custom_command(OUTPUT "${output_dir}/${symbol}.air"
    BYPRODUCTS "${output_dir}/${symbol}.metal"
    COMMAND "${SPIRV_CROSS_EXECUTABLE}" "${name}.spv" --msl --msl-version 20300
            --msl-decoration-binding --rename-entry-point ${entry} ${symbol} ${stage}
            --entry ${symbol} --stage ${stage} --output "${symbol}.metal"
    COMMAND "${Python3_EXECUTABLE}" "${generator}" --metal "${symbol}.metal"
    COMMAND "${XCRUN_EXECUTABLE}" ${sdk_args} metal
            ${metal_target} -ffast-math -c "${symbol}.metal" -o "${symbol}.air"
    WORKING_DIRECTORY "${output_dir}" DEPENDS "${output_dir}/${name}.spv" "${generator}" VERBATIM)
  set_property(DIRECTORY APPEND PROPERTY METAL_OBJECTS "${output_dir}/${symbol}.air")
endfunction()

function(add_shader_module name)
  if(NOT name MATCHES "_frag$")
    add_metal_stage(${name} vert vs)
  endif()
  if(NOT name MATCHES "_vert$")
    add_metal_stage(${name} frag fs)
  endif()
endfunction()
include(../OffscreenShaders.cmake)

get_property(objects DIRECTORY PROPERTY METAL_OBJECTS)
set(library "${output_dir}/celestia.metallib")
add_custom_command(OUTPUT "${library}"
  COMMAND "${XCRUN_EXECUTABLE}" ${sdk_args} metallib ${objects} -o "${library}"
  DEPENDS ${objects} VERBATIM)
add_custom_target(celmetal_shaders DEPENDS "${library}")
add_dependencies(celmetal celmetal_shaders)
install(FILES "${library}" DESTINATION "${DATADIR}/shaders" COMPONENT core)

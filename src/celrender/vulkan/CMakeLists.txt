set_property(DIRECTORY PROPERTY LINK_LIBRARIES "")
find_package(Vulkan 1.3 REQUIRED)
find_path(VULKAN_HPP_INCLUDE_DIR vulkan/vulkan.hpp REQUIRED)

add_library(celvulkan STATIC device.cpp device.h resources.h encoder.cpp shaders.cpp texture.cpp)
# Vulkan-Hpp's unique handles use exceptions for failed allocations.
target_compile_options(celvulkan PRIVATE $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-fexceptions>)
target_include_directories(celvulkan SYSTEM PRIVATE "${VULKAN_HPP_INCLUDE_DIR}")
target_link_libraries(celvulkan PUBLIC Vulkan::Vulkan Eigen3::Eigen Boost::boost)

function(add_shader_module name)
  target_sources(celvulkan PRIVATE "${output_dir}/${name}.spv")
  install(FILES "${output_dir}/${name}.spv" DESTINATION "${DATADIR}/shaders" COMPONENT core)
endfunction()
include(../OffscreenShaders.cmake)

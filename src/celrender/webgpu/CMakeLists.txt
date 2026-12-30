# Consumers link the core for VertexObject and Image. Don't inherit its global GL libraries here.
set_property(DIRECTORY PROPERTY LINK_LIBRARIES "")
find_package(Threads REQUIRED)
find_package(Dawn CONFIG REQUIRED)

add_library(celwebgpu STATIC blit.cpp blit.h compute.cpp context.cpp context.h device.cpp device.h encoder.cpp resources.h shaders.cpp texture2d.cpp)
target_link_libraries(celwebgpu PUBLIC dawn::webgpu_dawn Eigen3::Eigen Boost::boost)

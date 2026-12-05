cmake_minimum_required(VERSION 3.22)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(celestia_webgpu LANGUAGES CXX)
  option(ENABLE_WEBGPU_GPU_TESTS "Run WebGPU tests requiring a real GPU" OFF)
  include(CTest)
endif()

find_package(Threads REQUIRED)
find_package(Dawn CONFIG REQUIRED)

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS starfield.wgsl)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/starfield.wgsl" STARFIELD_WGSL)
configure_file(starfieldshader.h.in starfieldshader.h @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS mesh.wgsl)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/mesh.wgsl" MESH_WGSL)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS scattering.wgsl)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/scattering.wgsl" SCATTERING_WGSL)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS virtualtexture.wgsl)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/virtualtexture.wgsl" VIRTUALTEXTURE_WGSL)
configure_file(meshshader.h.in meshshader.h @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS atmosphere.wgsl)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/atmosphere.wgsl" ATMOSPHERE_WGSL)
configure_file(atmosphereshader.h.in atmosphereshader.h @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS lines.wgsl)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/lines.wgsl" LINES_WGSL)
configure_file(linesshader.h.in linesshader.h @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS sprites.wgsl)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/sprites.wgsl" SPRITES_WGSL)
configure_file(spritesshader.h.in spritesshader.h @ONLY)

add_library(celrender_webgpu STATIC
  atmosphere.cpp
  atmosphere.h
  blit.cpp
  blit.h
  buffer.cpp
  buffer.h
  context.cpp
  context.h
  lines.cpp
  lines.h
  mesh.cpp
  mesh.h
  scattering.cpp
  scattering.h
  shadows.h
  rendertarget.cpp
  rendertarget.h
  starfield.cpp
  starfield.h
  sprites.cpp
  sprites.h
  surface.cpp
  surface.h
  texture.cpp
  texture.h
)
target_compile_features(celrender_webgpu PUBLIC cxx_std_20)
target_include_directories(celrender_webgpu PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../..")
target_include_directories(celrender_webgpu PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(celrender_webgpu PUBLIC dawn::webgpu_dawn)
set_target_properties(celrender_webgpu PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(ENABLE_WEBGPU_GPU_TESTS)
  enable_testing()
  add_executable(webgpu_test
    ../../../test/integration/webgpu_test.cpp
    ../../../test/integration/webgpu_virtualtexture_test.cpp
  )
  target_include_directories(webgpu_test PRIVATE ../../../test/doctest "${CMAKE_CURRENT_BINARY_DIR}")
  target_compile_definitions(webgpu_test PRIVATE
    DOCTEST_CONFIG_USE_STD_HEADERS
  )
  target_link_libraries(webgpu_test PRIVATE celrender_webgpu)
  if(APPLE)
    enable_language(OBJCXX)
    target_sources(webgpu_test PRIVATE ../../../test/integration/webgpu_surface_test.mm)
    target_compile_features(webgpu_test PRIVATE cxx_std_20)
    set_target_properties(webgpu_test PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED ON)
  endif()
  if(NOT MSVC)
    target_compile_options(webgpu_test PRIVATE -fexceptions -Wall -Wextra -Wpedantic)
  endif()
  include(../../../test/doctest/doctest.cmake)
  doctest_discover_tests(webgpu_test PROPERTIES LABELS WebGPU TIMEOUT 60)
endif()

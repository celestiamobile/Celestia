set(CELESTIA_LIBS
  cel3ds
  celastro
  celengine
  celephem
  celestia
  celimage
  celmath
  celmodel
  celrender
  celttf
  celutil
)

foreach(lib ${CELESTIA_LIBS})
  add_subdirectory(${lib})
endforeach()

add_subdirectory(celscript)

if(ENABLE_WEBGPU)
  add_library(celrender_webgpu_catalog STATIC
    celrender/webgpu/catalogstars.cpp
    celrender/webgpu/legacystars.cpp
    celrender/webgpu/legacystars.h
    celrender/webgpu/bodypoints.cpp
    celrender/webgpu/bodypoints.h
    celrender/webgpu/annotations.cpp
    celrender/webgpu/annotations.h
    celrender/webgpu/referencemarks.cpp
    celrender/webgpu/referencemarks.h
    celrender/webgpu/comet.cpp
    celrender/webgpu/comet.h
    celrender/webgpu/deepsky.cpp
    celrender/webgpu/deepsky.h
    celrender/webgpu/ellipsoid.cpp
    celrender/webgpu/engineuploads.cpp
    celrender/webgpu/imagedecode.cpp
    celrender/webgpu/scene.cpp
    celrender/webgpu/skylines.cpp
    celrender/webgpu/texturecache.cpp
    celrender/webgpu/virtualtexture.cpp
    celrender/webgpu/virtualtexture.h
    celrender/webgpu/text.cpp
    celrender/webgpu/text.h
    celrender/webgpu/model.cpp
    celrender/webgpu/markers.cpp
    celrender/webgpu/markers.h
    celrender/webgpu/orbits.cpp
    celrender/webgpu/orbits.h
    celrender/webgpu/overlay.cpp
    celrender/webgpu/overlay.h
    celrender/webgpu/script.cpp
    celrender/webgpu/script.h
    celrender/webgpu/bodyparameters.cpp
    celrender/webgpu/rings.cpp
  )
  target_link_libraries(celrender_webgpu_catalog PUBLIC celestia celrender_webgpu)
  if(NOT EXISTS "${PROJECT_SOURCE_DIR}/thirdparty/bcdec/bcdec.h")
    message(FATAL_ERROR "WebGPU requires bcdec: run git submodule update --init thirdparty/bcdec")
  endif()
  target_include_directories(celrender_webgpu_catalog SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/thirdparty/bcdec")
  add_library(celestia_webgpu STATIC celestia/webgpu/renderer.cpp celestia/webgpu/renderer.h)
  target_link_libraries(celestia_webgpu PUBLIC celrender_webgpu_catalog)
  if(ENABLE_WEBGPU_GPU_TESTS)
    add_executable(webgpu_catalog_test
      ../test/doctest_main.cpp
      ../test/integration/webgpu_catalog_test.cpp
    )
    target_include_directories(webgpu_catalog_test PRIVATE ../test/doctest)
    target_compile_definitions(webgpu_catalog_test PRIVATE DOCTEST_CONFIG_USE_STD_HEADERS)
    target_link_libraries(webgpu_catalog_test PRIVATE celestia_webgpu)
    if(NOT MSVC)
      target_compile_options(webgpu_catalog_test PRIVATE -fexceptions)
    endif()
    include(../test/doctest/doctest.cmake)
    doctest_discover_tests(webgpu_catalog_test PROPERTIES LABELS WebGPU TIMEOUT 60)
    if(APPLE AND NOT ENABLE_GLES)
      find_package(OpenGL REQUIRED)
      add_executable(webgpu_rendercheck ../test/integration/webgpu_rendercheck.cpp)
      target_link_libraries(webgpu_rendercheck PRIVATE celestia_webgpu OpenGL::GL)
    endif()
  endif()
  add_subdirectory(celestia/webgpu)
endif()

if (ENABLE_TOOLS)
  add_subdirectory(tools)
endif()

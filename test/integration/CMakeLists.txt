set(INTEGRATION_TEST_SOURCES
  3ds_load_test.cpp
  gltf_test.cpp
  cmod_bin_ascii_roundtrip_test.cpp)

if(HAVE_MESHOPTIMIZER AND meshoptimizer_VERSION VERSION_GREATER_EQUAL 0.22)
  list(APPEND INTEGRATION_TEST_SOURCES meshlod_test.cpp)
endif()

if(ENABLE_CELX)
  list(APPEND INTEGRATION_TEST_SOURCES celx_concurrency_test.cpp)
  configure_file("${CMAKE_SOURCE_DIR}/test/data/hud.stc" hud.stc COPYONLY)
  configure_file("${CMAKE_SOURCE_DIR}/test/data/hud.ssc" hud.ssc COPYONLY)
  configure_file("${CMAKE_SOURCE_DIR}/test/data/hud.dsc" hud.dsc COPYONLY)
  configure_file("${CMAKE_SOURCE_DIR}/test/data/model-parent.ssc" model-parent.ssc COPYONLY)
  configure_file("${CMAKE_SOURCE_DIR}/test/data/testmodel.cmod" models/parent-probe.cmod COPYONLY)
  if(ENABLE_FFMPEG)
    configure_file("${CMAKE_SOURCE_DIR}/test/data/frame.webm" video-fixture.webm COPYONLY)
  endif()
endif()

test_case(integration "${INTEGRATION_TEST_SOURCES}")
include(gltf.cmake)

file(COPY "${CMAKE_SOURCE_DIR}/test/data/icosphere.3ds"
     DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")
file(COPY "${CMAKE_SOURCE_DIR}/test/data/testmodel.cmod"
     DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")

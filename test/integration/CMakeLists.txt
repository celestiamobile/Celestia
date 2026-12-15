set(INTEGRATION_TEST_SOURCES
  3ds_load_test.cpp
  cmod_bin_ascii_roundtrip_test.cpp)

if(ENABLE_CELX)
  list(APPEND INTEGRATION_TEST_SOURCES celx_concurrency_test.cpp)
  file(COPY "${CMAKE_SOURCE_DIR}/test/data/hud.stc" "${CMAKE_SOURCE_DIR}/test/data/hud.ssc"
       DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")
  if(ENABLE_FFMPEG)
    configure_file("${CMAKE_SOURCE_DIR}/test/data/frame.webm" video-fixture.webm COPYONLY)
  endif()
endif()

test_case(integration "${INTEGRATION_TEST_SOURCES}")

file(COPY "${CMAKE_SOURCE_DIR}/test/data/icosphere.3ds"
     DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")
file(COPY "${CMAKE_SOURCE_DIR}/test/data/testmodel.cmod"
     DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")

if(APPLE AND CELESTIA_TEST_HTTP_TRANSPORT)
  add_executable(httptexture-native httptexture_native.cpp "${CELESTIA_TEST_HTTP_TRANSPORT}")
  set_target_properties(httptexture-native PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED ON)
  target_compile_options(httptexture-native PRIVATE
    -fexceptions $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
  target_link_libraries(httptexture-native PRIVATE celestia "-framework Foundation" "-framework OpenGL")
endif()

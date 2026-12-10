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

if(APPLE AND CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND NOT ENABLE_GLES)
  add_executable(autoexposure_gpu $<TARGET_OBJECTS:doctest_main> autoexposure_test.cpp)
  target_link_libraries(autoexposure_gpu PRIVATE celestia "-framework OpenGL")
  target_include_directories(autoexposure_gpu PRIVATE "${_CELESTIA_TESTS_BASE_DIR}/doctest")
  target_compile_definitions(autoexposure_gpu PRIVATE
    DOCTEST_CONFIG_USE_STD_HEADERS GL_SILENCE_DEPRECATION)
  target_compile_options(autoexposure_gpu PRIVATE -fexceptions)
  doctest_discover_tests(autoexposure_gpu
    TEST_PREFIX "Automatic exposure GPU/"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

  add_executable(eclipse-rendercheck EXCLUDE_FROM_ALL
    $<TARGET_OBJECTS:doctest_main> eclipse_render_test.cpp)
  target_include_directories(eclipse-rendercheck PRIVATE "${_CELESTIA_TESTS_BASE_DIR}/doctest")
  target_compile_options(eclipse-rendercheck PRIVATE -fexceptions)
  target_compile_definitions(eclipse-rendercheck PRIVATE
    DOCTEST_CONFIG_USE_STD_HEADERS GL_SILENCE_DEPRECATION)
  target_link_libraries(eclipse-rendercheck PRIVATE celestia "-framework OpenGL")
endif()

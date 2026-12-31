set(UNIT_TEST_SOURCES
  associativearray_test.cpp
  astro_test.cpp
  atmosphere_test.cpp
  category_test.cpp
  constellation_test.cpp
  customorbit_test.cpp
  customrotation_test.cpp
  date_test.cpp
  depthpartition_test.cpp
  eclipse_test.cpp
  dsooctree_test.cpp
  fontprovider_test.cpp
  galaxylight_test.cpp
  greek_test.cpp
  interactioninertia_test.cpp
  kepler_test.cpp
  legacy_cmdparser_test.cpp
  loader_validation_test.cpp
  logger_test.cpp
  luatouchregion_test.cpp
  observer_time_test.cpp
  psf_test.cpp
  r128_test.cpp
  rendcontext_test.cpp
  ringslice_test.cpp
  resourcesystem_test.cpp
  scriptrunner_test.cpp
  stellarclass_test.cpp
  staroctree_test.cpp
  strnatcmp_test.cpp
  terrain_test.cpp
  tokenizer_test.cpp
  view_test.cpp)

list(APPEND UNIT_TEST_SOURCES unicode_test.cpp)

if(ENABLE_FFMPEG)
  list(APPEND UNIT_TEST_SOURCES videoplayback_test.cpp)
endif()

if(WIN32)
  list(APPEND UNIT_TEST_SOURCES winutil_test.cpp)
endif()

test_case(unit "${UNIT_TEST_SOURCES}")

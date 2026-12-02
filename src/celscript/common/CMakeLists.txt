set(SCRIPT_COMMON_SOURCES
  httpdownload.h
  httprequest.h
  script.cpp
  script.h
  scriptrunner.cpp
  scriptrunner.h
  scriptmaps.cpp
  scriptmaps.h
)

add_library(celcommonscript OBJECT ${SCRIPT_COMMON_SOURCES})

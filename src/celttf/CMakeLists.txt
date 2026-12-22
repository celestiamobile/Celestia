set(CELTTF_SOURCES
  fontcache.cpp
  fontcache.h
  fontprovider.h
  texturefont.cpp
  texturefont.h
)

add_library(celttf OBJECT ${CELTTF_SOURCES})

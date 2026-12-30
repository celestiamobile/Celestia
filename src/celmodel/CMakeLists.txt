set(CELMODEL_SOURCES
  material.h
  mesh.cpp
  mesh.h
  meshlod.cpp
  meshlod.h
  model.cpp
  modelfile.cpp
  modelfile.h
  model.h
  tangents.cpp
)

add_library(celmodel OBJECT ${CELMODEL_SOURCES})
if(HAVE_MESHOPTIMIZER)
  target_link_libraries(celmodel PRIVATE meshoptimizer::meshoptimizer)
endif()

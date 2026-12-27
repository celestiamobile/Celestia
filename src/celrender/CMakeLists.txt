set(CELRENDER_SOURCES
  asterismrenderer.cpp
  asterismrenderer.h
  atmosphererenderer.cpp
  atmosphererenderer.h
  boundariesrenderer.cpp
  boundariesrenderer.h
  buffer.h
  commandencoder.h
  cometrenderer.cpp
  cometrenderer.h
  device.h
  eclipticlinerenderer.cpp
  eclipticlinerenderer.h
  galaxyrenderer.cpp
  galaxyrenderer.h
  galaxyvolumerenderer.cpp
  galaxyvolumerenderer.h
  globularrenderer.cpp
  globularrenderer.h
  linerenderer.cpp
  linerenderer.h
  skylinerenderer.cpp
  skylinerenderer.h
  nebularenderer.cpp
  nebularenderer.h
  openclusterrenderer.cpp
  openclusterrenderer.h
  pipeline.h
  pipelinestate.h
  rasterstate.h
  referencemarkrenderer.cpp
  referencemarkrenderer.h
  rendertarget.h
  ringrenderer.cpp
  ringrenderer.h
  ringslice.h
  sampledtexture.h
  shaderprogram.h
  texturebinding.h
  skygridrenderer.cpp
  skygridrenderer.h
  vertexobject.cpp
  vertexobject.h
  gl/binder.cpp
  gl/binder.h
  gl/buffer.cpp
  gl/buffer.h
  gl/commandencoder.cpp
  gl/device.h
  gl/pipelinestate.inc
  gl/profile.h
  gl/rasterstate.inc
  gl/rendertarget.h
  gl/sampledtexture.h
  gl/sampler.h
  gl/scriptdraw.h
  gl/texturebinding.h
  gl/vertexarray.cpp
  gl/vertexarray.h
)

add_library(celrender OBJECT ${CELRENDER_SOURCES})

if (ENABLE_DAWN)
  add_subdirectory(webgpu)
endif()

if (ENABLE_VULKAN)
  add_subdirectory(vulkan)
endif()

if (ENABLE_METAL)
  add_subdirectory(metal)
endif()

if (ENABLE_D3D12)
  add_subdirectory(d3d12)
endif()

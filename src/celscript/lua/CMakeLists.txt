set(CELX_SOURCES
  celx_category.cpp
  celx_category.h
  celx_celestia.cpp
  celx_celestia.h
  celx.cpp
  celx_frame.cpp
  celx_frame.h
  celx.h
  celx_http.cpp
  celx_http.h
  celx_hud.cpp
  celx_hud.h
  celx_internal.h
  celx_misc.cpp
  celx_misc.h
  celx_model.cpp
  celx_model.h
  celx_object.cpp
  celx_object.h
  celx_observer.cpp
  celx_observer.h
  celx_phase.cpp
  celx_phase.h
  celx_position.cpp
  celx_position.h
  celx_rotation.cpp
  celx_rotation.h
  celx_text.cpp
  celx_vector.cpp
  celx_vector.h
  luascript.cpp
  luascript.h
  glcompat.cpp
  glcompat.h
  celx_gl.cpp
  celx_gl.h
)

if(ENABLE_FFMPEG)
  list(APPEND CELX_SOURCES celx_video.cpp celx_video.h)
endif()

add_library(celluascript OBJECT ${CELX_SOURCES})
if(APPLE AND LUAJIT_FOUND)
  # LuaJIT errors must unwind through native frames to reach protected Lua calls.
  target_compile_options(celluascript PRIVATE -funwind-tables)
elseif(MSVC AND LUAJIT_FOUND)
  # LuaJIT unwinds native frames with Windows SEH from extern "C" API calls.
  target_compile_options(celluascript PRIVATE /EHc-)
endif()

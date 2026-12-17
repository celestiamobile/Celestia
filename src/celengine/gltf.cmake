set(_celestia_gltf_dir "${CMAKE_CURRENT_LIST_DIR}")
function(celestia_add_gltf target)
  set(engine "${_celestia_gltf_dir}")
  target_sources(${target} PRIVATE
    "${engine}/cgltf.cpp"
    "${engine}/gltfaccessor.h"
    "${engine}/gltfanimation.cpp"
    "${engine}/gltfanimation.h"
    "${engine}/gltf.cpp"
    "${engine}/gltf.h"
    "${engine}/gltfdraworder.h"
    "${engine}/gltfmaterial.cpp"
    "${engine}/gltfmaterial.h"
    "${engine}/gltfshader.h"
    "${engine}/gltftexture.cpp"
    "${engine}/gltftexture.h"
  )
  target_include_directories(${target} PRIVATE "${engine}/../../thirdparty/cgltf")
endfunction()

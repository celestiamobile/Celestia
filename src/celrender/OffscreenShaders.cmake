find_program(NAGA_EXECUTABLE naga REQUIRED)

# Compile the same single-sample shaders as WebGPU. No Dawn runtime is involved.
get_filename_component(shader_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../../shaders" ABSOLUTE)
set(output_dir "${CMAKE_CURRENT_BINARY_DIR}/shaders")
file(MAKE_DIRECTORY "${output_dir}")
function(compile_wgsl name)
  set(source "")
  foreach(part IN LISTS ARGN)
    if(part STREQUAL "no_depth")
      string(APPEND source "fn checkDepth(position: vec4f) {}\n")
    elseif(part STREQUAL "variant")
      string(APPEND source "${variant}\n")
    else()
      set(path "${shader_dir}/${part}.wgsl")
      set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
      file(READ "${path}" code)
      string(APPEND source "${code}\n")
    endif()
  endforeach()

  string(REPLACE "fn main(" "fn fs(" source "${source}")
  file(GENERATE OUTPUT "${output_dir}/${name}.wgsl" CONTENT "${source}")
  add_custom_command(OUTPUT "${output_dir}/${name}.spv"
    COMMAND "${NAGA_EXECUTABLE}" ${naga_options} "${name}.wgsl" "${name}.spv"
    WORKING_DIRECTORY "${output_dir}" DEPENDS "${output_dir}/${name}.wgsl" VERBATIM)
  add_shader_module(${name})
endfunction()

# Specialize the same entry points and constants as the Dawn source provider.
function(compile_surface kind lights fisheye)
  set(args "@location(0) pos: vec3f")
  set(uv "vec2f(0)")
  set(tangent "vec3f(0)")
  set(color "vec4f(1)")
  set(normal "vec4f(0)")
  set(bump false)
  set(compressed false)
  if(NOT kind STREQUAL "plain")
    string(APPEND args ", @location(2) uv: vec2f")
    set(uv uv)
  endif()
  if(kind MATCHES "^diffuse")
    set(color "textureSample(tex0, sampler0, v.uv.xy)")
  endif()
  if(kind MATCHES "normal|compressed")
    set(bump true)
    if(kind MATCHES "compressed")
      set(compressed true)
    endif()
    string(APPEND args ", @location(6) tangent: vec3f")
    set(tangent tangent)
    if(kind MATCHES "^diffuse")
      set(normal "textureSample(tex1, sampler1, v.uv.zw)")
    else()
      set(normal "textureSample(tex0, sampler0, v.uv.xy)")
    endif()
  endif()
  set(variant "
    const fisheye = ${fisheye};
    const lightCount = ${lights}u;
    const bump = ${bump};
    const compressed = ${compressed};
    @vertex fn vs(${args}) -> Vertex { return vertex(pos, ${uv}, ${tangent}); }
    @fragment fn fs(v: Vertex) -> @location(0) vec4f { return shade(v, ${color}, ${normal}); }")
  compile_wgsl(surface_${kind}_${lights}_${fisheye} surface variant)
endfunction()

function(compile_volume kind lighting fisheye)
  set(singleDisk false)
  set(sample "textureSampleLevel(galaxyVolume, volumeSampler, uv, level)")
  if(kind MATCHES "disk")
    set(singleDisk true)
    set(sample "vec4f(0)")
  endif()
  set(surfaceBrightness true)
  set(convertToSRGB false)
  if(lighting STREQUAL "calibrated")
    set(surfaceBrightness false)
  elseif(lighting STREQUAL "srgb")
    set(convertToSRGB true)
  endif()
  set(variant "
    const fisheye = ${fisheye};
    const surfaceBrightness = ${surfaceBrightness};
    const convertToSRGB = ${convertToSRGB};
    const singleDisk = ${singleDisk};
    fn sampleVolume(uv: vec3f, level: f32) -> vec4f { return ${sample}; }")
  set(fragment galaxyvolume_frag)
  if(kind STREQUAL "composite")
    set(fragment galaxyvolume_composite)
  endif()
  if(kind MATCHES "cluster")
    set(vertex galaxyvolume_cluster)
  elseif(kind STREQUAL "points")
    string(APPEND variant "
      @vertex fn vs(@location(0) pos: vec2f, @location(1) rect: vec4f,
                    @location(2) center: vec2f, @location(3) flux: vec3f) -> Vertex {
        return Vertex(screenPosition(pos, rect), center, flux, g.pointSigma);
      }")
  else()
    string(APPEND variant "
      @vertex fn vs(@location(0) pos: vec2f) -> Vertex {
        return Vertex(screenPosition(pos, g.screenRect), vec2f(0), vec3f(0), g.pointSigma);
      }")
  endif()
  compile_wgsl(volume_${kind}_${lighting}_${fisheye} galaxyvolume variant ${vertex} ${fragment})
endfunction()

foreach(fisheye false true)
  foreach(lights RANGE 0 4)
    foreach(kind plain diffuse normal compressed diffuse_normal diffuse_compressed)
      compile_surface(${kind} ${lights} ${fisheye})
    endforeach()
  endforeach()
  foreach(lighting calibrated linear srgb)
    foreach(kind general points disk cluster disk_cluster composite)
      compile_volume(${kind} ${lighting} ${fisheye})
    endforeach()
  endforeach()
endforeach()

foreach(name star psfstar_vert psfstar_frag text crosshair selpointer galaxy quad_vert srgb_frag
             bloomprefilter_frag bloomdownsample_frag bloomdownsample_coarse_frag
             bloomupsample_frag bloomupsample_coarse_frag)
  compile_wgsl(${name} ${name})
endforeach()
foreach(name skyline_native skyline_wide orbit_native orbit_wide)
  compile_wgsl(${name} skyline no_depth ${name})
  compile_wgsl(${name}_depth skyline marker_depth ${name})
endforeach()

if(NOT ENABLE_WEBGPU_PREVIEW)
  return()
endif()

if(NOT APPLE)
  message(FATAL_ERROR "The experimental WebGPU preview currently requires macOS")
endif()

enable_language(OBJCXX)
set(CELESTIA_WEBGPU_DATA_DIR "${FULL_DATADIR}" CACHE PATH "Data directory for the WebGPU preview")
add_executable(celestia-webgpu MACOSX_BUNDLE main.mm)
target_link_libraries(celestia-webgpu PRIVATE celestia_webgpu "-framework Cocoa")
target_compile_definitions(celestia-webgpu PRIVATE
  WEBGPU_PREVIEW_DATA_DIR="${CELESTIA_WEBGPU_DATA_DIR}"
)
target_compile_options(celestia-webgpu PRIVATE -fobjc-arc)
set_target_properties(celestia-webgpu PROPERTIES
  OBJCXX_STANDARD 20
  OBJCXX_STANDARD_REQUIRED ON
  MACOSX_BUNDLE_BUNDLE_NAME "Celestia WebGPU Preview"
  MACOSX_BUNDLE_GUI_IDENTIFIER "space.celestiaproject.webgpu-preview"
)

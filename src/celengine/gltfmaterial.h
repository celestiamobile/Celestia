#pragma once

class CelestiaGLProgram;
class LightingState;
namespace cmod { struct Material; }
namespace celestia::gpu { class ShaderProgram; }

namespace celestia::engine
{
class TextureManager;
void initGltfSamplers(gpu::ShaderProgram&);
void bindGltfMaterial(CelestiaGLProgram&, const cmod::Material&, const LightingState*, TextureManager&, float);
}

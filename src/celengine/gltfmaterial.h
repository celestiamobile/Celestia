#pragma once

class CelestiaGLProgram;
class LightingState;
class Texture;
struct ShaderProperties;
namespace cmod { struct Material; }
namespace celestia::gpu { class Device; class ShaderProgram; }

namespace celestia::engine
{
class TextureManager;
struct MeshPass;
void initGltfSamplers(gpu::ShaderProgram&);
bool prepareGltfTexture(MeshPass&, gpu::Device&, Texture&);
bool prepareGltfMaps(ShaderProperties&, MeshPass&, gpu::Device&, const cmod::Material&, bool, TextureManager&);
void bindGltfMaterial(CelestiaGLProgram&, const cmod::Material&, const LightingState*, TextureManager&, float, MeshPass*);
}

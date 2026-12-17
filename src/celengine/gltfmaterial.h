#pragma once

class CelestiaGLProgram;
class LightingState;
namespace cmod { struct Material; }

namespace celestia::engine
{
class TextureManager;
void initGltfSamplers(CelestiaGLProgram&);
void bindGltfMaterial(CelestiaGLProgram&, const cmod::Material&, const LightingState*, TextureManager&, float);
}

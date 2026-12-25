#include "gltfmaterial.h"

#include <celmodel/material.h>
#include "lightenv.h"
#include "shadermanager.h"
#include "texmanager.h"

namespace celestia::engine
{
// Units 0..2 are reserved for ring shadows, the shadow map and atmospheric scattering.
constexpr gpu::TextureBinding MaterialMaps[]{
    { "baseMap", 3 }, { "mrMap", 4 }, { "normalMap", 5 }, { "occlusionMap", 6 }, { "emissionMap", 7 },
};

void initGltfSamplers(gpu::ShaderProgram& program)
{
    for (auto binding : MaterialMaps)
        program.setTextureBinding(binding);
}

void bindGltfMaterial(CelestiaGLProgram& program, const cmod::Material& material,
                      const LightingState* lights, TextureManager& textures, float emissionScale)
{
    const auto& pbr = *material.pbr;
    int maps = 0;
    auto bind = [&](int index, util::TextureHandle handle)
    {
        if (handle == util::TextureHandle::Invalid)
            return;
        if (auto* texture = textures.find(handle))
        {
            texture->bind(MaterialMaps[index].slot);
            maps |= 1 << index;
        }
    };
    bind(0, material.getMap(cmod::TextureSemantic::DiffuseMap));
    if (lights)
    {
        bind(1, pbr.metallicRoughnessMap);
        bind(2, material.getMap(cmod::TextureSemantic::NormalMap));
        bind(3, pbr.occlusionMap);
    }
    const auto emission = material.getMap(cmod::TextureSemantic::EmissiveMap);
    bind(4, emission);
    if (!(maps & (1 << 4)) && emission != util::TextureHandle::Invalid && textures.isLoading(emission))
        emissionScale = 0.0f;
    gpu::TextureSlot::restoreDefault();

    program.intParam("materialMaps") = maps;
    program.intParam("secondaryUV") = pbr.secondaryUV;
    program.intParam("blendAlpha") = pbr.blend ? 1 : 0;
    program.floatParam("alphaCutoff") = pbr.alphaCutoff;
    program.vec4Param("baseFactor") = Eigen::Vector4f(material.diffuse.red(), material.diffuse.green(),
                                                      material.diffuse.blue(), material.opacity);
    program.vec4Param("surfaceFactors") = Eigen::Vector4f(pbr.metallic, pbr.roughness,
                                                         pbr.normalScale, pbr.occlusionStrength);
    program.vec3Param("emissionFactor") = (material.emissive.toVector3() * emissionScale).eval();
    // glTF factors are linear reflectances, not legacy sRGB material colors.
    if (lights)
        program.setLightParameters(*lights, Eigen::Vector3f::Ones(), Eigen::Vector3f::Zero(),
                                   Eigen::Vector3f::Zero(), 1.0f, false, 1.0f);
}
} // namespace celestia::engine

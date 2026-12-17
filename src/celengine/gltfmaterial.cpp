#include "gltfmaterial.h"

#include <celmodel/material.h>
#include "lightenv.h"
#include "shadermanager.h"
#include "texmanager.h"

namespace celestia::engine
{
// Units 0..2 are reserved for ring shadows, the shadow map and atmospheric scattering.
constexpr int FirstMaterialUnit = 3;

void initGltfSamplers(CelestiaGLProgram& program)
{
    program.samplerParam("baseMap") = FirstMaterialUnit;
    program.samplerParam("mrMap") = FirstMaterialUnit + 1;
    program.samplerParam("normalMap") = FirstMaterialUnit + 2;
    program.samplerParam("occlusionMap") = FirstMaterialUnit + 3;
    program.samplerParam("emissionMap") = FirstMaterialUnit + 4;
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
            glActiveTexture(GL_TEXTURE0 + FirstMaterialUnit + index);
            texture->bind();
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
    glActiveTexture(GL_TEXTURE0);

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

#include "gltfmaterial.h"

#include <celmodel/material.h>
#include "lightenv.h"
#include "meshpass.h"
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

static int resolveMaps(const cmod::Material& material, bool lit, TextureManager& textures, auto bind)
{
    const auto& pbr = *material.pbr;
    int maps = 0;
    auto resolve = [&](int index, util::TextureHandle handle)
    {
        if (handle == util::TextureHandle::Invalid)
            return;
        if (auto* texture = textures.find(handle))
        {
            bind(index, *texture);
            maps |= 1 << index;
        }
    };
    resolve(0, material.getMap(cmod::TextureSemantic::DiffuseMap));
    if (lit)
    {
        resolve(1, pbr.metallicRoughnessMap);
        resolve(2, material.getMap(cmod::TextureSemantic::NormalMap));
        resolve(3, pbr.occlusionMap);
    }
    resolve(4, material.getMap(cmod::TextureSemantic::EmissiveMap));
    return maps;
}

bool prepareGltfTexture(MeshPass& pass, gpu::Device& device, Texture& texture)
{
    auto& image = static_cast<ImageTexture&>(texture);
    auto sampler = image.sampler();
    if (sampler.minFilter != gpu::Sampler::Filter::Linear || sampler.magFilter != gpu::Sampler::Filter::Linear ||
        sampler.mipFilter == gpu::Sampler::MipFilter::Nearest)
    {
        sampler.anisotropy = 1;
    }
    else if (sampler.mipFilter == gpu::Sampler::MipFilter::None)
    {
        // glTF non-mipmapped images have only level zero. Linear mip filtering permits anisotropy.
        sampler.mipFilter = gpu::Sampler::MipFilter::Linear;
    }
    auto slot = pass.textureCount++;
    pass.samplers[slot] = pass.resources.sampler(device, sampler);
    pass.textures[slot] = image.getTile(0, 0, 0).texture;
    return pass.samplers[slot] != nullptr && pass.textures[slot] != nullptr;
}

bool prepareGltfMaps(ShaderProperties& props, MeshPass& pass, gpu::Device& device,
                     const cmod::Material& material, bool lit, TextureManager& textures)
{
    pass.emissive = false;
    pass.dirty = true;
    pass.textureCount = 0;
    props.gltfSecondaryUV = material.pbr->secondaryUV != 0;
    bool valid = true;
    props.gltfMaps = resolveMaps(material, lit, textures, [&](int, Texture& texture)
    {
        valid &= prepareGltfTexture(pass, device, texture);
    });
    auto base = material.getMap(cmod::TextureSemantic::DiffuseMap);
    return valid && (base == util::TextureHandle::Invalid || !textures.isLoading(base));
}

void bindGltfMaterial(CelestiaGLProgram& program, const cmod::Material& material,
                      const LightingState* lights, TextureManager& textures, float emissionScale, MeshPass* pass)
{
    const auto& pbr = *material.pbr;
    int maps = 0;
    if (!pass)
    {
        maps = resolveMaps(material, lights != nullptr, textures, [](int index, Texture& texture)
        {
            texture.bind(MaterialMaps[index].slot);
        });
        gpu::TextureSlot::restoreDefault();
    }
    const auto emission = material.getMap(cmod::TextureSemantic::EmissiveMap);
    if (!(maps & (1 << 4)) && emission != util::TextureHandle::Invalid && textures.isLoading(emission))
        emissionScale = 0.0f;
    const Eigen::Vector4f base(material.diffuse.red(), material.diffuse.green(), material.diffuse.blue(), material.opacity);
    const Eigen::Vector4f factors(pbr.metallic, pbr.roughness, pbr.normalScale, pbr.occlusionStrength);
    const Eigen::Vector3f emissive = material.emissive.toVector3() * emissionScale;
    if (pass)
    {
        auto& uv = pass->surface.uv;
        uv[0] = base;
        uv[1] = factors;
        uv[2] << emissive, pbr.alphaCutoff;
        uv[3] << float(pbr.secondaryUV), float(pbr.blend), 0.0f, 0.0f;
    }
    else
    {
        program.intParam("materialMaps") = maps;
        program.intParam("secondaryUV") = pbr.secondaryUV;
        program.intParam("blendAlpha") = pbr.blend ? 1 : 0;
        program.floatParam("alphaCutoff") = pbr.alphaCutoff;
        program.vec4Param("baseFactor") = base;
        program.vec4Param("surfaceFactors") = factors;
        program.vec3Param("emissionFactor") = emissive;
    }
    // glTF factors are linear reflectances, not legacy sRGB material colors.
    if (lights)
        program.setLightParameters(*lights, Eigen::Vector3f::Ones(), Eigen::Vector3f::Zero(),
                                   Eigen::Vector3f::Zero(), 1.0f, false, 1.0f, pass ? &pass->surface : nullptr);
}
} // namespace celestia::engine

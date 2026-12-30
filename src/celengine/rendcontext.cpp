// rendcontext.cpp
//
// Copyright (C) 2004-2009, the Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>

#include <celrender/capabilities.h>
#include <celrender/rasterstate.h>
#include <celrender/vertexobject.h>
#include <celutil/color.h>
#include <celutil/flag.h>
#include <celutil/texhandle.h>
#include "atmosphere.h"
#include "body.h"
#include "gltfmaterial.h"
#include "lightenv.h"
#include "meshpass.h"
#include "radiometry.h"
#include "rendcontext.h"
#include "render.h"
#include "renderinfo.h"
#include "surface.h"
#include "texmanager.h"
#include "texture.h"

namespace engine = celestia::engine;
namespace gpu = celestia::gpu;
namespace util = celestia::util;

namespace
{

constexpr gpu::VertexObject::Primitive PrimitiveModes[static_cast<std::size_t>(cmod::PrimitiveGroupType::PrimitiveTypeMax)] =
{
    gpu::VertexObject::Primitive::Triangles,
    gpu::VertexObject::Primitive::TriangleStrip,
    gpu::VertexObject::Primitive::TriangleFan,
    gpu::VertexObject::Primitive::Lines,
    gpu::VertexObject::Primitive::LineStrip,
    gpu::VertexObject::Primitive::Points,
    gpu::VertexObject::Primitive::Points
};

constexpr gpu::VertexObject::Primitive
convert(cmod::PrimitiveGroupType prim)
{
    return PrimitiveModes[static_cast<std::size_t>(prim)];
}

} // end unnamed namespace

RenderContext::RenderContext(Renderer* _renderer) :
    renderer(_renderer)
{
}

const cmod::Material*
RenderContext::getMaterial() const
{
    return material;
}

bool
RenderContext::canCullMesh() const
{
    // MeshPass submissions also prepare shadows and track surface completeness.
    return meshPass == nullptr;
}

bool
RenderContext::hasAlphaTexture() const
{
    // glTF specifies coverage explicitly. Legacy meshes can also blend via a
    // diffuse texture, including one supplied by an SSC material override.
    const auto handle = material->getMap(cmod::TextureSemantic::DiffuseMap);
    if (material->pbr || handle == util::TextureHandle::Invalid)
        return false;
    const auto* texture = renderer->getTextureManager()->find(handle);
    return texture == nullptr || texture->hasAlpha();
}

void
RenderContext::setMaterial(const cmod::Material* newMaterial, MaterialColorSpace colorSpace)
{
    if (locked)
        return;

    if (newMaterial == nullptr)
    {
        newMaterial = &defaultMaterial;
        colorSpace = MaterialColorSpace::sRGB;
    }

    if (newMaterial != material || colorSpace != materialColorSpace || (!meshProgram && !skipDraw))
    {
        material = newMaterial;
        materialColorSpace = colorSpace;
        makeCurrent(*material);
    }
}

cmod::Color
RenderContext::convertMaterialColor(const cmod::Color& color) const
{
    return color.linearize(gpu::sRGBRendering() && materialColorSpace == MaterialColorSpace::sRGB);
}

void
RenderContext::setPointScale(float _pointScale)
{
    pointScale = _pointScale;
}

float
RenderContext::getPointScale() const
{
    return pointScale;
}

void
RenderContext::setAnimatedMesh(bool enabled)
{
    if (animatedMesh == enabled)
        return;
    if (!enabled)
        setNodeTransform(Eigen::Affine3f::Identity());
    animatedMesh = enabled;
    if (material != &defaultMaterial || locked)
        makeCurrent(*material);
}

void
RenderContext::setMirrored(bool mirrored)
{
    if (renderer->device().requiresExplicitPasses())
        clockwise = mirrored;
    else
        gpu::setFrontFace(mirrored ? gpu::Winding::Clockwise : gpu::Winding::CounterClockwise);
}

void
RenderContext::setNodeTransform(const Eigen::Affine3f& pose, bool mirrored)
{
    if (!skipDraw && meshProgram)
    {
        // The cofactor matrix also transforms surface normals for rank-two poses.
        Eigen::Matrix3d linear = pose.linear().cast<double>();
        Eigen::Matrix3d normal;
        for (int i = 0; i < 3; ++i)
            normal.col(i) = linear.col((i + 1) % 3).cross(linear.col((i + 2) % 3));
        if (mirrored)
            normal = -normal;
        if (double scale = normal.cwiseAbs().maxCoeff(); scale > 0.0)
            normal /= scale;
        if (meshPass && renderer->device().requiresExplicitPasses())
        {
            auto& node = meshPass->node;
            if (!meshPass->dirty && node.transform == pose.matrix() && node.normal.topRows<3>() == normal.cast<float>())
                return;
            node.transform = pose.matrix();
            node.normal.topRows<3>() = normal.cast<float>();
            node.normal.row(3).setZero();
            meshPass->dirty = true;
        }
        else
        {
            meshProgram->nodeTransform = pose.matrix();
            meshProgram->nodeNormalMatrix = normal.cast<float>().eval();
        }
    }
}

void
RenderContext::bindUnlitGltf(const cmod::Material& m, const Eigen::Matrix4f& projection,
                             const Eigen::Matrix4f& modelView, float scale)
{
    ShaderProperties props;
    props.animatedMesh = animatedMesh;
    props.lightModel = LightingModel::GltfModel;
    props.effects = LightingEffects::CalibratedEmission;
    auto* pass = renderer->device().requiresExplicitPasses() ? meshPass : nullptr;
    if (pass)
    {
        pass->surface.init(modelView, projection, renderer->getEffectiveCameraExposure());
        pass->surface.ambient.setZero();
        pass->surface.eye.setZero();
        pass->surface.emissionScale = scale;
        pass->scattering = nullptr;
        pass->ringShadow = nullptr;
        if (!engine::prepareGltfMaps(props, *pass, renderer->device(), m, false, *renderer->getTextureManager()))
        {
            skipDraw = true;
            return;
        }
    }
    auto* prog = renderer->getShaderManager().getShader(props);
    meshProgram = prog;
    if (!prog)
    {
        skipDraw = true;
        return;
    }
    prog->use();
    prog->setMVPMatrices(projection, modelView);
    engine::bindGltfMaterial(*prog, m, nullptr, *renderer->getTextureManager(), 1.0f, pass);
    prog->emissiveScale = scale;
    Renderer::PipelineState ps;
    ps.depthTest = true;
    ps.depthMask = !m.pbr->blend;
    if (m.pbr->blend)
        ps.blend = Renderer::Blend::Alpha;
    if (pass)
        pass->state = ps;
    else
        renderer->setPipelineState(ps);
    blendMode = m.pbr->blend ? cmod::BlendMode::NormalBlend : cmod::BlendMode::InvalidBlend;
}

void
RenderContext::drawGroup(gpu::VertexObject &vao, const cmod::PrimitiveGroup& group)
{
    // The base texture supplies coverage in both the color and shadow passes.
    if (material->pbr)
    {
        auto base = material->getMap(cmod::TextureSemantic::DiffuseMap);
        if (base != util::TextureHandle::Invalid && renderer->getTextureManager()->isLoading(base))
            return;
    }

    if (skipDraw || !vao.created())
    {
        if (meshPass)
            meshPass->incomplete = true;
        return;
    }

    const bool drawPoints = group.prim == cmod::PrimitiveGroupType::SpriteList ||
                            group.prim == cmod::PrimitiveGroupType::PointList;
    const bool explicitPass = meshPass && renderer->device().requiresExplicitPasses();
    if (drawPoints && !explicitPass)
    {
        if (group.prim == cmod::PrimitiveGroupType::PointList)
            renderer->device().setVertexConstant(CelestiaGLProgram::PointSizeAttributeIndex, 1.0f);
        if (!meshPass)
            gpu::setProgramPointSize(true);
        gpu::TextureSlot::restoreDefault();
    }

    const bool twoSided = material && material->pbr && material->pbr->doubleSided;
    const bool disableCulling = twoSided && !explicitPass && gpu::cullingEnabled();
    if (disableCulling)
        gpu::setCulling(false);
    if (meshPass)
    {
        auto& pass = meshPass->encoder;
        const bool billboard = drawPoints && explicitPass;
        const bool cull = explicitPass && !billboard && !twoSided;
        // Closed meshes cast with their back faces, single-sided glTF with their front faces.
        const bool frontCW = clockwise != (meshPass->caster && !meshPass->localCaster && !material->pbr && cull);
        auto layout = vao.layout();
        layout.primitive = billboard ? gpu::VertexObject::Primitive::TriangleStrip : convert(group.prim);
        const auto state = explicitPass ? meshPass->state : renderer->getPipelineState();
        const bool transparent = renderer->getTransparentBackground();
        const float slopeBias = meshPass->caster && !meshPass->localCaster ? 0.001f : 0.0f;
        auto draw = [&](CelestiaGLProgram& shader, bool shadowed)
        {
            const auto& program = shader.shaderProgram();
            auto matches = [&](const auto& pipeline)
            {
                return &pipeline->program == &program && pipeline->state == state
                    && pipeline->transparentBackground == transparent && pipeline->target == pass.targetLayout()
                    && pipeline->cullBackFaces == cull && pipeline->clockwise == frontCW
                    && pipeline->depthOnlySlopeBias == slopeBias && pipeline->accepts(layout);
            };
            auto& [pipelines, rejected] = meshPass->resources.pipelines[&program];
            auto it = std::find_if(pipelines.begin(), pipelines.end(), matches);
            if (it == pipelines.end())
            {
                if (std::any_of(rejected.begin(), rejected.end(), matches))
                    return false;
                gpu::PipelineDescriptor desc{ program, layout, pass.targetLayout(), state, transparent, cull, frontCW };
                desc.depthOnlySlopeBias = slopeBias;
                auto pipeline = renderer->device().createRenderPipeline(desc);
                if (!pipeline)
                {
                    if (explicitPass)
                        rejected.push_back(std::make_unique<gpu::RenderPipeline>(desc));
                    return false;
                }
                it = pipelines.insert(it, std::move(pipeline));
            }
            const bool reuse = explicitPass && !meshPass->dirty && meshPass->boundPipeline == it->get();
            if (!reuse)
            {
                meshPass->boundPipeline = nullptr;
                const auto& profiles = meshPass->resources.eclipseProfiles;
                if (!shader.bindPipeline(pass, **it, profiles ? &*profiles : nullptr) ||
                    (explicitPass && !meshPass->bind(renderer->device(), shader.surfaceLayout(), animatedMesh && !meshPass->caster, shadowed)))
                    return false;
                meshPass->boundPipeline = it->get();
            }
            // Binding the first receiver may have drawn other groups with this same VAO.
            vao.setPrimitive(layout.primitive);
            vao.setCount(billboard ? 4 : group.indicesCount);
            return pass.draw(vao, billboard ? group.indicesCount : 1, billboard ? 0 : group.indicesOffset);
        };
        const bool shadowed = explicitPass && meshProgram->properties().hasShadowMap();
        bool submitted = (!shadowed || meshPass->canReceiveShadow(meshProgram->surfaceLayout(), animatedMesh)) &&
                         draw(*meshProgram, shadowed);
        meshPass->shadowUsed |= submitted && shadowed;
        if (!submitted && shadowed)
        {
            auto props = meshProgram->properties();
            props.texUsage &= ~TexUsage::ShadowMapTexture;
            props.localShadow = false;
            if (auto* fallback = renderer->getShaderManager().getShader(props))
                submitted = draw(*fallback, false);
        }
        meshPass->drawn |= submitted;
        meshPass->incomplete |= !submitted;
    }
    else
    {
        gpu::ImmediatePass(renderer->device()).draw(vao, { convert(group.prim), group.indicesCount, group.indicesOffset });
    }
    if (disableCulling)
        gpu::setCulling(true);

    if (drawPoints && !meshPass)
        gpu::setProgramPointSize(false);
}

void
RenderContext::updateShader(const cmod::VertexDescription& desc, cmod::PrimitiveGroupType primType, bool gltf)
{
    // Normally, the shader that will be used depends only on the material.
    // But the presence of point size and normals can also affect the
    // shader, so force an update of the material if those attributes appear
    // or disappear in the new set of vertex arrays.
    const auto sizeFormat = desc.getAttribute(cmod::VertexAttributeSemantic::PointSize).format;
    bool usePointSizeNow = sizeFormat == cmod::VertexAttributeFormat::Float1;
    bool useNormalsNow = (desc.getAttribute(cmod::VertexAttributeSemantic::Normal).format
                          == cmod::VertexAttributeFormat::Float3);
    bool useColorsNow = !(gltf && isLocked()) && (desc.getAttribute(cmod::VertexAttributeSemantic::Color0).format
                         != cmod::VertexAttributeFormat::InvalidFormat);
    bool useTexCoordsNow = (desc.getAttribute(cmod::VertexAttributeSemantic::Texture0).format
                            != cmod::VertexAttributeFormat::InvalidFormat);
    bool useStaticPointSizeNow = primType == cmod::PrimitiveGroupType::PointList;
    const bool billboard = meshPass && renderer->device().requiresExplicitPasses() &&
                           (useStaticPointSizeNow || primType == cmod::PrimitiveGroupType::SpriteList);

    // A bound array overrides GL's constant 1 even for static point sizes.
    const bool staticSizeAttribute = billboard && useStaticPointSizeNow && !usePointSizeNow &&
                                     sizeFormat != cmod::VertexAttributeFormat::InvalidFormat;
    if ((meshPass && (meshPass->billboard != billboard || meshPass->staticSizeAttribute != staticSizeAttribute)) ||
        usePointSizeNow         != usePointSize       ||
        useStaticPointSizeNow   != useStaticPointSize ||
        useNormalsNow           != useNormals         ||
        useColorsNow            != useColors          ||
        useTexCoordsNow         != useTexCoords)
    {
        if (meshPass)
        {
            meshPass->billboard = billboard;
            meshPass->staticSizeAttribute = staticSizeAttribute;
        }
        usePointSize = usePointSizeNow;
        useStaticPointSize = useStaticPointSizeNow;
        useNormals = useNormalsNow;
        useColors = useColorsNow;
        useTexCoords = useTexCoordsNow;
        if (getMaterial() != nullptr)
            makeCurrent(*getMaterial());
    }
}

/***** GLSL render context ******/

Shadow_RenderContext::Shadow_RenderContext(Renderer* r, CelestiaGLProgram& prog, const Eigen::Matrix4f& light,
                                           MeshPass* pass, bool local) :
    RenderContext(r), program(prog), lightMatrix(light), localShadow(local)
{
    meshProgram = &program;
    meshPass = pass;
    if (pass)
    {
        pass->caster->mvp = light;
        pass->caster->mask.setZero();
        pass->localCaster = local;
        pass->caster->mask.w() = 1.0f / pass->encoder.target()->height();
        return;
    }
    // The preceding color pass may have left the current depth attachment on unit zero.
    gpu::TextureSlot(0).clear2D();
    program.vec3Param("maskParams") = Eigen::Vector3f::Zero();
}

void
Shadow_RenderContext::setNodeTransform(const Eigen::Affine3f& pose, bool)
{
    if (meshPass)
    {
        Eigen::Matrix4f mvp = lightMatrix * pose.matrix();
        if (!meshPass->dirty && meshPass->caster->mvp == mvp)
            return;
        meshPass->caster->mvp = mvp;
        meshPass->dirty = true;
    }
    else
    {
        program.MVPMatrix = lightMatrix * pose.matrix();
    }
}

void
Shadow_RenderContext::makeCurrent(const cmod::Material& m)
{
    Eigen::Vector3f mask = Eigen::Vector3f::Zero();
    Texture* texture = nullptr;
    if (m.pbr && !m.pbr->blend)
    {
        auto handle = m.getMap(cmod::TextureSemantic::DiffuseMap);
        texture = handle == util::TextureHandle::Invalid ? nullptr : renderer->getTextureManager()->find(handle);
        if (m.pbr->alphaCutoff > 0.0f)
        {
            mask.x() = m.pbr->alphaCutoff;
            mask.y() = m.opacity;
            if (texture)
            {
                if (!meshPass)
                    texture->bind(0);
                mask.z() = 1.0f;
            }
        }
    }
    if (meshPass)
    {
        using Options = StaticShaderOptions;
        auto options = meshPass->billboard ? Options::Billboard : Options::None;
        meshPass->dirty |= meshPass->caster->mask.head<3>() != mask;
        meshPass->textureCount = 0;
        meshPass->caster->mask.head<3>() = mask;
        skipDraw = false;
        if (mask.x() > 0.0f)
        {
            options |= Options::AlphaMask;
            if (texture)
            {
                options |= Options::BaseMap;
                if (m.pbr->secondaryUV & 1)
                    options |= Options::SecondaryUV;
                const auto* previousTexture = meshPass->textures[0];
                const auto* previousSampler = meshPass->samplers[0];
                skipDraw = !engine::prepareGltfTexture(*meshPass, renderer->device(), *texture);
                if (meshPass->textures[0] != previousTexture || meshPass->samplers[0] != previousSampler)
                    meshPass->boundPipeline = nullptr;
            }
        }
        meshProgram = options == Options::None ? &program : renderer->getShaderManager().getShader(StaticShader::Depth, options);
        skipDraw |= meshProgram == nullptr;
        return;
    }
    program.vec3Param("maskParams") = mask;
    program.intParam("secondaryUV") = m.pbr ? (m.pbr->secondaryUV & 1) : 0;
}

void
Shadow_RenderContext::drawGroup(gpu::VertexObject& vao, const cmod::PrimitiveGroup& group)
{
    if (meshPass && meshPass->incomplete)
        return;
    const auto& pbr = getMaterial()->pbr;
    if (pbr && pbr->blend)
        return;

    // Single-sided glTF sheets may have no back faces to cast a shadow.
    bool frontCaster = !meshPass && !localShadow && pbr && !pbr->doubleSided;
    if (frontCaster)
        gpu::setCullFace(gpu::CullFace::Back);
    RenderContext::drawGroup(vao, group);
    if (frontCaster)
        gpu::setCullFace(gpu::CullFace::Front);
}

GLSL_RenderContext::GLSL_RenderContext(Renderer* renderer,
                                       const LightingState& ls,
                                       float _objRadius,
                                       const Eigen::Quaternionf& orientation,
                                       const Eigen::Matrix4f* _modelViewMatrix,
                                       const Eigen::Matrix4f* _projectionMatrix) :
    RenderContext(renderer),
    lightingState(ls),
    objRadius(_objRadius),
    objScale(Eigen::Vector3f::Constant(_objRadius)),
    objOrientation(orientation),
    modelViewMatrix(_modelViewMatrix),
    projectionMatrix(_projectionMatrix)
{
    initLightingEnvironment();
}

GLSL_RenderContext::GLSL_RenderContext(Renderer* renderer,
                                       const LightingState& ls,
                                       const Eigen::Vector3f& _objScale,
                                       const Eigen::Quaternionf& orientation,
                                       const Eigen::Matrix4f* _modelViewMatrix,
                                       const Eigen::Matrix4f* _projectionMatrix, MeshPass* pass) :
    RenderContext(renderer),
    lightingState(ls),
    objRadius(_objScale.maxCoeff()),
    objScale(_objScale),
    objOrientation(orientation),
    modelViewMatrix(_modelViewMatrix),
    projectionMatrix(_projectionMatrix)
{
    meshPass = pass;
    initLightingEnvironment();
}

GLSL_RenderContext::~GLSL_RenderContext()
{
    // The visible ring can share the shadow texture. Don't leave a transparent fringe on it.
    if (borderTexture)
    {
        borderTexture->bind(0);
        gpu::TextureSlot(0).clampToEdgeS();
    }
}

void
GLSL_RenderContext::initLightingEnvironment()
{
    // Set the light and shadow environment, which is constant for the entire model.
    // The material properties will be set per mesh.
    modelShaderProps.nLights = std::min(lightingState.nLights, MaxShaderLights);

    // Set the shadow information. Only the first MaxShaderLights lights are
    // passed to the shader, so ignore shadows from any additional lights.
    for (unsigned int li = 0; li < modelShaderProps.nLights; li++)
    {
        if (lightingState.shadows[li] && !lightingState.shadows[li]->empty())
        {
            unsigned int nShadows = static_cast<unsigned int>(std::min(static_cast<std::size_t>(MaxShaderEclipseShadows),
                                                                       lightingState.shadows[li]->size()));
            modelShaderProps.setEclipseShadowCountForLight(li, nShadows);
        }
    }
}

void
GLSL_RenderContext::makeCurrent(const cmod::Material& m)
{
    skipDraw = false;
    auto* block = meshPass ? &meshPass->surface : nullptr;
    if (block)
    {
        meshPass->dirty = true;
        meshPass->ringShadow = nullptr;
        meshPass->scattering = scatteringTexture;
        block->init(*modelViewMatrix, *projectionMatrix, renderer->getEffectiveCameraExposure());
        block->eye << lightingState.eyePos_obj, 0.0f;
        block->shininess = m.specularPower;
        block->emissionScale = emissiveScale;
        block->uv.fill(Eigen::Vector4f(0, 0, 1, 1));
        // Mesh UVs are authored, leaving the last two transform slots for point and material data.
        block->uv[4] << Eigen::Vector2f(renderer->getPointWidth(), renderer->getPointHeight()) /
                        (2 * renderer->getScaleFactor()),
                        usePointSize ? getPointScale() : useStaticPointSize ? renderer->getScreenDpi() / 96.0f : 1.0f,
                        0.0f;
    }
    if (m.pbr && m.pbr->unlit)
    {
        bindUnlitGltf(m, *projectionMatrix, *modelViewMatrix, renderer->usesCalibratedLighting() ? emissiveScale : 1.0f);
        return;
    }

    std::array<Texture*, 5> textures{};
    unsigned int nTextures = 0;

    // Set up the textures used by this object
    Texture* baseTex = nullptr;
    Texture* bumpTex = nullptr;
    Texture* specTex = nullptr;
    Texture* emissiveTex = nullptr;

    ShaderProperties shaderProps = modelShaderProps;
    shaderProps.animatedMesh = animatedMesh;

    if (m.pbr)
    {
        shaderProps.lightModel = LightingModel::GltfModel;
        if (block && !engine::prepareGltfMaps(shaderProps, *meshPass, renderer->device(), m, true, *renderer->getTextureManager()))
        {
            skipDraw = true;
            return;
        }
    }
    else if (useNormals)
    {
        if (lunarLambert == 0.0f)
            shaderProps.lightModel = LightingModel::DiffuseModel;
        else
            shaderProps.lightModel = LightingModel::LunarLambertModel;
    }
    else
    {
        // "particle" lighting is the only type that doesn't
        // depend on having a surface normal.
        // Enable alternate particle model when vertex colors are present;
        // eventually, a render context method will enable the particle
        // model.
        if (useColors)
        {
            shaderProps.lightModel = LightingModel::ParticleModel;
            if (lightingState.atmosphereParent)
            {
                // Vertex-colored particles bypass surface lighting.
                shaderProps.texUsage = TexUsage::None;
                shaderProps.multipleScattering = false;
                shaderProps.dualScaleHeights = false;
                if (meshPass)
                    meshPass->scattering = nullptr;
            }
        }
        else
        {
            shaderProps.lightModel = LightingModel::ParticleDiffuseModel;
        }
    }

    if (util::TextureHandle diffuseMap = m.getMap(cmod::TextureSemantic::DiffuseMap);
        !m.pbr && diffuseMap != util::TextureHandle::Invalid && (useTexCoords || usePointSize))
    {
        baseTex = renderer->getTextureManager()->find(diffuseMap);
        if (baseTex != nullptr)
        {
            shaderProps.texUsage |= TexUsage::DiffuseTexture;
            textures[nTextures++] = baseTex;
        }
    }

    if (util::TextureHandle normalMap = m.getMap(cmod::TextureSemantic::NormalMap);
        !m.pbr && normalMap != util::TextureHandle::Invalid)
    {
        bumpTex = renderer->getTextureManager()->find(normalMap);
        if (bumpTex != nullptr)
        {
            shaderProps.texUsage |= TexUsage::NormalTexture;
            if (bumpTex->getFormatOptions() & Texture::DXT5NormalMap)
            {
                shaderProps.texUsage |= TexUsage::CompressedNormalTexture;
            }
            textures[nTextures++] = bumpTex;
        }
    }

    if (m.specular != cmod::Color(0.0f, 0.0f, 0.0f) && useNormals)
    {
        shaderProps.lightModel = LightingModel::PerPixelSpecularModel;
        util::TextureHandle specularMap = m.getMap(cmod::TextureSemantic::SpecularMap);
        specTex = renderer->getTextureManager()->find(specularMap);
        if (specTex == nullptr)
        {
            if (baseTex != nullptr)
                shaderProps.texUsage |= TexUsage::SpecularInDiffuseAlpha;
        }
        else
        {
            shaderProps.texUsage |= TexUsage::SpecularTexture;
            textures[nTextures++] = specTex;
        }
    }

    if (util::TextureHandle emissiveMap = m.getMap(cmod::TextureSemantic::EmissiveMap);
        !m.pbr && emissiveMap != util::TextureHandle::Invalid)
    {
        emissiveTex = renderer->getTextureManager()->find(emissiveMap);
        if (emissiveTex != nullptr)
        {
            shaderProps.texUsage |= TexUsage::EmissiveTexture;
            textures[nTextures++] = emissiveTex;
        }
    }

    bool calibrated = renderer->usesCalibratedLighting();
    if (!m.pbr && calibrated && (emissiveTex != nullptr || m.emissive != cmod::Color(0.0f, 0.0f, 0.0f)))
        shaderProps.effects = LightingEffects::SurfaceEmission;

    if (lightingState.shadowingRingSystem)
    {
        Texture* ringsTex = renderer->getTextureManager()->findShadow(lightingState.shadowingRingSystem->texture);
        if (ringsTex != nullptr && ringsTex->isSingleTile2D())
        {
            if (block)
            {
                meshPass->ringShadow = ringsTex->getTile(0, 0, 0).texture;
            }
            else
            {
                ringsTex->bind(nTextures);
                if (borderTexture != ringsTex)
                {
                    gpu::TextureSlot(nTextures).clampToTransparentBorderS();
                    borderTexture = ringsTex;
                }
                textures[nTextures++] = ringsTex;
                gpu::TextureSlot::restoreDefault();
            }

            shaderProps.texUsage |= TexUsage::RingShadowTexture;
            for (unsigned int lightIndex = 0; lightIndex < shaderProps.nLights; lightIndex++)
            {
                if (lightingState.lights[lightIndex].castsShadows &&
                    lightingState.shadowingRingSystem == lightingState.ringShadows[lightIndex].ringSystem)
                {
                    shaderProps.setRingShadowForLight(lightIndex, true);
                }
                else
                {
                    shaderProps.setRingShadowForLight(lightIndex, false);
                }
            }
        }
    }

    if (usePointSize)
        shaderProps.texUsage |= TexUsage::PointSprite;
    else if (useStaticPointSize)
        shaderProps.texUsage |= TexUsage::StaticPointSize;

    if (useColors)
        shaderProps.texUsage |= TexUsage::VertexColors;
    if (block && meshPass->billboard)
        shaderProps.texUsage |= TexUsage::Billboard;
    if (block && meshPass->staticSizeAttribute)
        shaderProps.texUsage |= TexUsage::StaticSizeAttribute;
    if (block && !useTexCoords && (bumpTex || specTex || emissiveTex))
        shaderProps.defaultMeshUV = true;

    bool hasShadowMap = shadowMap != nullptr && shadowMap->width() != 0 && lightMatrix != nullptr;
    if (localShadow)
    {
        hasShadowMap = shaderProps.nLights > 0 && shaderProps.lightModel != LightingModel::ParticleModel;
    }
    else if (block)
    {
        hasShadowMap = (meshPass->prepareShadow || meshPass->shadowMap) &&
                       (m.pbr || (useNormals && !bumpTex && (lightingState.atmosphereParent ||
                                                            shaderProps.hasSpecular() || shaderProps.hasEclipseShadows() ||
                                                            shaderProps.hasRingShadows() || shaderProps.hasCloudShadows())));
    }
    if (hasShadowMap)
        shaderProps.texUsage |= TexUsage::ShadowMapTexture;
    shaderProps.localShadow = hasShadowMap && localShadow;

    // Get a shader for the current rendering configuration
    assert(renderer != nullptr);
    CelestiaGLProgram* prog = renderer->getShaderManager().getShader(shaderProps);
    if (!prog && (block || localShadow) && hasShadowMap)
    {
        shaderProps.texUsage &= ~TexUsage::ShadowMapTexture;
        shaderProps.localShadow = false;
        prog = renderer->getShaderManager().getShader(shaderProps);
    }
    meshProgram = prog;
    if (prog == nullptr)
    {
        skipDraw = true;
        return;
    }

    prog->use();
    prog->setMVPMatrices(*projectionMatrix, *modelViewMatrix);

    if (block)
    {
        if (!m.pbr)
        {
            meshPass->textureCount = nTextures;
            for (unsigned int i = 0; i < nTextures; ++i)
                meshPass->textures[i] = textures[i]->getTile(0, 0, 0).texture;
        }
        if (meshPass->ringShadow)
            meshPass->ringSampler = meshPass->resources.sampler(renderer->device(), {
                .wrapS = Texture::EdgeClamp, .wrapT = Texture::EdgeClamp, .anisotropy = engine::GetTextureAnisotropy() });
        if (nTextures)
            meshPass->samplers.fill(meshPass->resources.sampler(renderer->device(), { .anisotropy = engine::GetTextureAnisotropy() }));
    }
    else
    {
        for (unsigned int i = 0; i < nTextures; i++)
            textures[i]->bind(i);
    }

    if (!block && shaderProps.hasLocalShadowMap())
    {
        prog->bindLocalShadow(*shadowMap, *localShadow);
    }
    else if (!block && shaderProps.hasShadowMap())
    {
        shadowMap->bindShadowMap(nTextures);
        Eigen::Matrix4f shadowBias(Eigen::Matrix4f::Zero());
        shadowBias.diagonal() = Eigen::Vector4f(0.5f, 0.5f, 0.5f, 1.0f);
        shadowBias.col(3) = Eigen::Vector4f(0.5f, 0.5f, 0.5f, 1.0f);
        prog->ShadowMatrix0 = shadowBias * (*lightMatrix);
        prog->floatParam("shadowMapSize") = static_cast<float>(shadowMap->width());
    }

    prog->materialEmissiveScale = emissiveScale;

    if (m.pbr)
    {
        engine::bindGltfMaterial(*prog, m, &lightingState, *renderer->getTextureManager(), calibrated ? emissiveScale : 1.0f, meshPass);
    }
    else
    {
        const auto diffuse = convertMaterialColor(m.diffuse);
        const auto specular = convertMaterialColor(m.specular);
        auto emissive = convertMaterialColor(m.emissive).toVector3();
        if (calibrated)
            emissive *= emissiveScale;

        if (gpu::sRGBRendering())
        {
            prog->setLightParameters(lightingState,
                                     diffuse.toVector3(),
                                     specular.toVector3(),
                                     emissive,
                                     m.opacity,
                                     true,
                                     baseTex != nullptr ? textureCalibrationScale : 1.0f, block);
        }
        else
        {
            // Preserve the legacy 8-bit material path when sRGB rendering is disabled.
            const Color color(diffuse.red(), diffuse.green(), diffuse.blue(), m.opacity);
            prog->setLightParameters(lightingState, color.toVector3(), Color(specular.toVector3()).toVector3(),
                                     Color(emissive).toVector3(), color.alpha(), true, 1.0f, block);
        }
    }

    if (shaderProps.hasEclipseShadows() != 0)
    {
        // All material variants of this mesh use the same ordered eclipse rows.
        engine::EclipseTexture* profiles = nullptr;
        if (meshPass)
        {
            auto& cache = meshPass->resources.eclipseProfiles;
            if (!cache)
                cache.emplace(renderer->device());
            profiles = &*cache;
        }
        prog->setEclipseShadowParameters(lightingState, objScale, objOrientation, block, profiles);
    }

    prog->shininess = m.specularPower;
    if (shaderProps.lightModel == LightingModel::LunarLambertModel)
    {
        prog->lunarLambert = lunarLambert;
        if (block)
            block->eye.w() = lunarLambert;
    }

    // Generally, we want to disable depth writes for blend because it
    // makes translucent objects look a bit better (though there are
    // still problems when rendering them without sorting.) However,
    // when scattering atmospheres are enabled, we need to render with
    // depth writes on, otherwise the atmosphere will be drawn over
    // a planet mesh. See SourceForge bug #1855894 for more details.
    bool disableDepthWriteOnBlend = true;

    if (atmosphere != nullptr && shaderProps.hasScattering())
    {
        float extinctionThreshold = renderer->getAtmosphereExtinctionThreshold();
        float atmosphereRadius = atmospherePlanetRadius +
                                 renderer->getAtmosphereShellHeight(*atmosphere);
        prog->setAtmosphereParameters(*atmosphere, atmospherePlanetRadius, atmospherePlanetRadius, atmosphereRadius,
                                      renderer->getAtmosphereSegmentCount(),
                                      extinctionThreshold, scatteringTexture, atmosphereInfo->terrainInnerRadius, block);
        if (shaderProps.usesDisplacedAtmosphere())
        {
            prog->eyePosition = atmosphereInfo->eyePos_obj;
            prog->atmosphereOrigin = atmosphereInfo->atmosphereOrigin;
            const Eigen::Vector3f units = lightingState.atmosphereParent
                ? Eigen::Vector3f(atmospherePlanetRadius * objScale.cwiseInverse())
                : Eigen::Vector3f::Constant(atmospherePlanetRadius / objRadius);
            prog->modelUnitsPerRadius = units;
            prog->atmosphereScale = atmosphereInfo->atmosphereScale;
            prog->hasAtmosphereShell = atmosphereInfo->hasAtmosphereShell;
            if (block)
            {
                block->eye.head<3>() = atmosphereInfo->eyePos_obj;
                block->atmosphereOrigin = atmosphereInfo->atmosphereOrigin;
                block->modelUnitsPerRadius = units;
                block->atmosphereScale.topRows<3>() = atmosphereInfo->atmosphereScale;
                block->uv[4].w() = atmosphereInfo->hasAtmosphereShell ? 1.0f : 0.0f;
            }
        }
        disableDepthWriteOnBlend = m.pbr && m.pbr->blend;
    }

    if (usePointSize)
    {
        prog->pointScale = getPointScale();
    }
    else if (useStaticPointSize)
    {
        prog->pointScale = renderer->getScreenDpi() / 96.0f;
    }

    // Ring shadow parameters
    if (util::is_set(shaderProps.texUsage, TexUsage::RingShadowTexture))
        prog->setRingShadowParameters(
            lightingState,
            objScale, block);

    cmod::BlendMode newBlendMode = cmod::BlendMode::InvalidBlend;
    if (m.pbr ? m.pbr->blend :
        (m.opacity != 1.0f || m.blend == cmod::BlendMode::AdditiveBlend ||
         (baseTex != nullptr && baseTex->hasAlpha())))
    {
        newBlendMode = m.blend;
    }

    if (newBlendMode != blendMode)
    {
        blendMode = newBlendMode;
        Renderer::PipelineState ps;
        ps.depthTest = true;
        switch (blendMode)
        {
        case cmod::BlendMode::NormalBlend:
            ps.blend = Renderer::Blend::Alpha;
            ps.depthMask = !disableDepthWriteOnBlend;
            break;
        case cmod::BlendMode::AdditiveBlend:
            ps.blend = Renderer::Blend::AdditiveAlpha;
            ps.depthMask = !disableDepthWriteOnBlend;
            break;
        case cmod::BlendMode::PremultipliedAlphaBlend:
            ps.blend = Renderer::Blend::PremultipliedAlpha;
            ps.depthMask = !disableDepthWriteOnBlend;
            break;
        default:
            ps.depthMask = true;
            break;
        }
        if (block)
            meshPass->state = ps;
        else
            renderer->setPipelineState(ps);
    }
}

void
GLSL_RenderContext::setAtmosphere(const Atmosphere* _atmosphere, const RenderInfo& ri)
{
    atmosphere = _atmosphere;
    modelShaderProps.texUsage = TexUsage::None;
    modelShaderProps.dualScaleHeights = false;
    modelShaderProps.multipleScattering = false;
    if (atmosphere != nullptr && atmosphere->mieScaleHeight > 0.0f &&
        (!atmosphere->multipleScattering || modelShaderProps.nLights > 0))
    {
        atmosphereInfo = &ri;
        const bool displaced = atmosphere->multipleScattering || lightingState.atmosphereParent;
        atmospherePlanetRadius = displaced ? ri.planetRadius : objRadius;
        scatteringTexture = renderer->setupScattering(modelShaderProps, *atmosphere, atmospherePlanetRadius,
                                                       ri.terrainScattering);
        // Light reflected by the ground does not enter through the top of its atmosphere.
        if (lightingState.atmosphereParent && lightingState.secondaryIlluminator == lightingState.atmosphereParent)
            modelShaderProps.texUsage &= ~TexUsage::PlanetshineScattering;
        // Inherited meshes also integrate short grazing paths in single scattering.
        if (ri.terrainScattering && !atmosphere->multipleScattering)
            modelShaderProps.texUsage |= TexUsage::TerrainScattering;
        if (displaced && modelShaderProps.hasScattering())
            modelShaderProps.texUsage |= TexUsage::MeshScattering;
    }
}

// Extended material properties -- currently just lunarLambert term
void
GLSL_RenderContext::setLunarLambert(float l)
{
    lunarLambert = l;
}

void
GLSL_RenderContext::setShadowMap(const celestia::gpu::RenderTarget* _shadowMap, const Eigen::Matrix4f *_lightMatrix)
{
    shadowMap = _shadowMap;
    lightMatrix = _lightMatrix;
}

void
GLSL_RenderContext::setLocalShadow(const gpu::RenderTarget* target, const engine::LocalShadowParams* params)
{
    shadowMap = target;
    localShadow = params;
    if (meshPass)
    {
        meshPass->shadowMap = target;
        meshPass->localShadow = params;
    }
}

/***** GLSL-Unlit render context ******/

GLSLUnlit_RenderContext::GLSLUnlit_RenderContext(Renderer* renderer,
                                                 const Eigen::Matrix4f* _modelViewMatrix,
                                                 const Eigen::Matrix4f* _projectionMatrix,
                                                 MeshPass* pass) :
    RenderContext(renderer),
    modelViewMatrix(_modelViewMatrix),
    projectionMatrix(_projectionMatrix)
{
    meshPass = pass;
    if (renderer->usesCalibratedLighting())
    {
        calibrated = true;
        emissiveScale = engine::detail::luminanceToSceneRadiance(
            Surface::DefaultEmissiveLuminance, renderer->getLogicalPixelAngularWidth());
    }
    initLightingEnvironment();
}

GLSLUnlit_RenderContext::~GLSLUnlit_RenderContext() = default;

void
GLSLUnlit_RenderContext::initLightingEnvironment()
{
    // Set the light and shadow environment, which is constant for the entire model.
    // The material properties will be set per mesh.
    shaderProps.nLights = 1;
}

void
GLSLUnlit_RenderContext::makeCurrent(const cmod::Material& m)
{
    skipDraw = false;
    const bool explicitPass = meshPass && renderer->device().requiresExplicitPasses();
    if (m.pbr)
    {
        bindUnlitGltf(m, *projectionMatrix, *modelViewMatrix, calibrated ? emissiveScale : 1.0f);
        return;
    }
    Texture* textures[4] = { nullptr, nullptr, nullptr, nullptr };
    unsigned int nTextures = 0;

    // Set up the textures used by this object
    Texture* baseTex = nullptr;

    shaderProps.lightModel = LightingModel::EmissiveModel;
    shaderProps.animatedMesh = animatedMesh;
    shaderProps.effects = calibrated ? LightingEffects::CalibratedEmission : LightingEffects::None;
    shaderProps.texUsage = TexUsage::None;

    if (util::TextureHandle diffuseMap = m.getMap(cmod::TextureSemantic::DiffuseMap);
        diffuseMap != util::TextureHandle::Invalid && (useTexCoords || usePointSize))
    {
        baseTex = renderer->getTextureManager()->find(diffuseMap);
        if (baseTex == nullptr && renderer->getTextureManager()->isLoading(diffuseMap))
        {
            // Avoid flashing the flat material color while the texture loads.
            skipDraw = true;
            return;
        }
        if (baseTex != nullptr)
        {
            shaderProps.texUsage |= TexUsage::DiffuseTexture;
            textures[nTextures++] = baseTex;
        }
    }

    if (calibrated && (useTexCoords || usePointSize))
    {
        if (auto emissiveMap = m.getMap(cmod::TextureSemantic::EmissiveMap);
            emissiveMap != util::TextureHandle::Invalid)
        {
            if (auto* texture = renderer->getTextureManager()->find(emissiveMap);
                texture != nullptr)
            {
                shaderProps.texUsage |= TexUsage::EmissiveTexture;
                textures[nTextures++] = texture;
            }
        }
    }

    if (usePointSize)
        shaderProps.texUsage |= TexUsage::PointSprite;
    else if (useStaticPointSize)
        shaderProps.texUsage |= TexUsage::StaticPointSize;
    if (meshPass && meshPass->billboard)
        shaderProps.texUsage |= TexUsage::Billboard;
    if (meshPass && meshPass->staticSizeAttribute)
        shaderProps.texUsage |= TexUsage::StaticSizeAttribute;

    if (useColors)
        shaderProps.texUsage |= TexUsage::VertexColors;

    // Get a shader for the current rendering configuration
    assert(renderer != nullptr);
    CelestiaGLProgram* prog = renderer->getShaderManager().getShader(shaderProps);
    meshProgram = prog;
    if (prog == nullptr)
    {
        skipDraw = true;
        return;
    }

    const auto diffuse = convertMaterialColor(m.diffuse).toVector3();
    const auto emission = convertMaterialColor(m.emissive).toVector3();
    const float scale = usePointSize ? getPointScale() : renderer->getScreenDpi() / 96.0f;
    if (explicitPass)
    {
        meshPass->emissive = true;
        meshPass->dirty = true;
        auto& params = meshPass->params;
        params.modelView = *modelViewMatrix;
        params.projection = *projectionMatrix;
        params.mvp = *projectionMatrix * *modelViewMatrix;
        params.diffuse << diffuse, m.opacity;
        params.emission << emission, calibrated ? emissiveScale : 1.0f;
        params.pixel = Eigen::Vector2f(renderer->getPointWidth(), renderer->getPointHeight()) / (2 * renderer->getScaleFactor());
        params.pointScale = usePointSize || useStaticPointSize ? scale : 1.0f;
        params.exposure = renderer->getEffectiveCameraExposure();
        meshPass->textureCount = nTextures;
        for (unsigned int i = 0; i < nTextures; ++i)
            meshPass->textures[i] = textures[i]->getTile(0, 0, 0).texture;
        if (nTextures)
            meshPass->samplers.fill(meshPass->resources.sampler(renderer->device(), { .anisotropy = engine::GetTextureAnisotropy() }));
    }
    else
    {
        prog->use();
        prog->setMVPMatrices(*projectionMatrix, *modelViewMatrix);
        for (unsigned int i = 0; i < nTextures; i++)
            textures[i]->bind(i);
        prog->lights.diffuse[0] = diffuse;
        prog->emissiveScale = emissiveScale;
        prog->materialEmission = emission;
        prog->opacity = m.opacity;
        if (usePointSize || useStaticPointSize)
            prog->pointScale = scale;
    }

    cmod::BlendMode newBlendMode = cmod::BlendMode::InvalidBlend;
    if (m.opacity != 1.0f ||
        m.blend == cmod::BlendMode::AdditiveBlend ||
        (baseTex != nullptr && baseTex->hasAlpha()))
    {
        newBlendMode = m.blend;
    }

    if (newBlendMode != blendMode)
    {
        blendMode = newBlendMode;
        Renderer::PipelineState ps;
        ps.depthTest = true;
        switch (blendMode)
        {
        case cmod::BlendMode::NormalBlend:
            ps.blend = Renderer::Blend::Alpha;
            break;
        case cmod::BlendMode::AdditiveBlend:
            ps.blend = Renderer::Blend::AdditiveAlpha;
            break;
        case cmod::BlendMode::PremultipliedAlphaBlend:
            ps.blend = Renderer::Blend::PremultipliedAlpha;
            break;
        default:
            ps.depthMask = true;
            break;
        }
        if (explicitPass)
            meshPass->state = ps;
        else
            renderer->setPipelineState(ps);
    }
}

// renderglsl.cpp
//
// Functions for rendering objects using dynamically generated GLSL shaders.
//
// Copyright (C) 2006-2020, the Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <optional>

#include <boost/container/static_vector.hpp>

#include <celmath/geomutil.h>
#include <celmath/mathlib.h>
#include <celmodel/material.h>
#include <celrender/capabilities.h>
#include <celrender/rasterstate.h>
#include <celrender/vertexobject.h>
#include <celutil/color.h>
#include <celutil/flag.h>
#include "atmosphere.h"
#include "body.h"
#include "framebuffer.h"
#include "geometry.h"
#include "lodspheremesh.h"
#include "terrainrenderer.h"
#include "rendcontext.h"
#include "render.h"
#include "renderglsl.h"
#include "renderinfo.h"
#include "shadermanager.h"
#include "surfaceparams.h"
#include "meshpass.h"
#include "texture.h"

using namespace celestia;

namespace util = celestia::util;

namespace
{

// Calculate the matrix used to render the model from the
// perspective of the light.
Eigen::Matrix4f directionalLightMatrix(const Eigen::Vector3f& lightDirection)
{
    const Eigen::Vector3f &viewDir = lightDirection;
    Eigen::Vector3f upDir = viewDir.unitOrthogonal();
    Eigen::Vector3f rightDir = upDir.cross(viewDir);
    Eigen::Matrix4f m = Eigen::Matrix4f::Identity();

    m.row(0).head(3) = rightDir;
    m.row(1).head(3) = upDir;
    m.row(2).head(3) = viewDir;

    return m;
}

Texture* setupRingShadowTexture(const LightingState& ls,
                                ShaderProperties& properties,
                                const Renderer* renderer)
{
    if (ls.shadowingRingSystem == nullptr)
        return nullptr;

    Texture* ringsTexture =
        renderer->getTextureManager()->findShadow(ls.shadowingRingSystem->texture);
    if (ringsTexture == nullptr)
        return nullptr;

    properties.texUsage |= TexUsage::RingShadowTexture;
    for (unsigned int lightIndex = 0; lightIndex < properties.nLights; ++lightIndex)
    {
        if (ls.lights[lightIndex].castsShadows &&
            ls.shadowingRingSystem == ls.ringShadows[lightIndex].ringSystem)
        {
            properties.setRingShadowForLight(lightIndex, true);
        }
    }

    return ringsTexture;
}

void setEclipseShadowProperties(const LightingState& ls,
                                ShaderProperties& properties)
{
    for (unsigned int lightIndex = 0; lightIndex < properties.nLights; ++lightIndex)
    {
        if (ls.shadows[lightIndex] == nullptr || ls.shadows[lightIndex]->empty())
            continue;

        auto shadowCount = std::min(
            MaxShaderEclipseShadows,
            static_cast<unsigned int>(ls.shadows[lightIndex]->size()));
        properties.setEclipseShadowCountForLight(lightIndex, shadowCount);
    }
}

} // end unnamed namespace

void renderGeometryWithMaterialOverride(RenderGeometry* geometry,
                                        const RenderInfo& ri,
                                        util::TextureHandle texOverride,
                                        double tsec,
                                        RenderContext& rc)
{
    rc.meshUnitsPerPixel = ri.meshUnitsPerPixel;
    // An SSC texture overrides all materials specified in the geometry file.
    if (texOverride != util::TextureHandle::Invalid)
    {
        cmod::Material material;
        material.diffuse = cmod::Color(ri.color);
        material.specular = cmod::Color(ri.specularColor);
        material.specularPower = ri.specularPower;
        material.setMap(cmod::TextureSemantic::DiffuseMap, texOverride);

        // RenderInfo surface colors are already in the rendering color space.
        rc.setMaterial(&material, RenderContext::MaterialColorSpace::Linear);
        rc.lock();
        geometry->render(rc, tsec);
    }
    else
    {
        geometry->render(rc, tsec);
    }
}

namespace
{
/*! Render a mesh object
 *  Parameters:
 *    tsec : animation clock time in seconds
 */
bool renderGeometryShadow_GLSL(RenderGeometry* geometry,
                               const RenderInfo& ri,
                               util::TextureHandle texOverride,
                               FramebufferObject* shadowFbo,
                               const LightingState& ls,
                               int lightIndex,
                               double tsec,
                               Renderer* renderer,
                               Eigen::Matrix4f *lightMatrix, engine::MeshResources* resources)
{
    auto *prog = renderer->getShaderManager().getShader(StaticShader::Depth);
    if (prog == nullptr)
        return false;

    const float radius = geometry->poseRadius(tsec);
    Eigen::Matrix4f projMat = math::Ortho(-radius, radius, -radius, radius, -radius, radius);
    Eigen::Matrix4f modelViewMat = directionalLightMatrix(ls.lights[lightIndex].direction_obj);
    *lightMatrix = projMat * modelViewMat;
    Renderer::PipelineState ps;
    ps.depthMask = true;
    ps.depthTest = true;
    auto draw = [&](engine::MeshPass* pass)
    {
        Shadow_RenderContext rc(renderer, *prog, *lightMatrix, pass);
        if (!pass)
            prog->setMVPMatrices(projMat, modelViewMat);
        renderGeometryWithMaterialOverride(geometry, ri, texOverride, tsec, rc);
    };
    if (resources)
    {
        auto encoder = renderer->createCommandEncoder();
        if (!encoder)
            return false;
        auto* depth = encoder->beginRenderPass({ .target = *shadowFbo, .load = { .clear = gpu::Attachment::Depth } });
        if (!depth)
            return false;
        engine::ShadowParams params;
        engine::MeshPass pass{ *depth, *resources, ps, {} };
        // Each caster is submitted or discarded before the next one starts.
        resources->casterUniforms.next = 0;
        pass.caster = &params;
        draw(&pass);
        if (!depth->end() || !pass.drawn || pass.incomplete)
            return false;
        return renderer->device().submit(encoder->finish());
    }

    auto previousTarget = renderer->device().targets().current();
    // Disable scissor test while rendering to shadow FBO to prevent
    // multi-view scissor rectangles from clipping the shadow map.
    const bool scissorEnabled = gpu::scissorEnabled();
    if (scissorEnabled)
        gpu::setScissorEnabled(false);

    renderer->setPipelineState(ps);
    const bool reversed = renderer->device().reversedDepth();
    if (reversed)
        gpu::setReverseDepth(false);
    // Depth clears obey the depth write mask.
    if (!shadowFbo->beginPass({ .clear = gpu::Attachment::Depth }))
    {
        if (reversed)
            gpu::setReverseDepth(true);
        if (scissorEnabled)
            gpu::setScissorEnabled(true);
        return false;
    }

    // Write only backfaces to the depth buffer to reduce self-shadowing.
    gpu::setColorMask({});
    gpu::setCullFace(gpu::CullFace::Front);

    prog->use();

    // Enable poligon offset to decrease "shadow acne"
    gpu::setDepthBias(.001f, .001f);

    draw(nullptr);

    gpu::disableDepthBias();
    if (reversed)
        gpu::setReverseDepth(true);
    // Re-enable the color buffer
    gpu::setColorMask({ true, true, true, true });
    gpu::setCullFace(gpu::CullFace::Back);
    if (scissorEnabled)
        gpu::setScissorEnabled(true);
    previousTarget.bind();
    return true;
}

} // end unnamed namespace

bool prepareMeshShadow_GLSL(RenderGeometry* geometry, const RenderInfo& ri, gpu::RenderTarget* target,
                            const LightingState& lights, double time, Renderer* renderer, Eigen::Matrix4f& matrix)
{
    return renderGeometryShadow_GLSL(geometry, ri, util::TextureHandle::Invalid, target, lights, 0,
                                     time, renderer, &matrix, nullptr);
}

// Render a planet sphere with GLSL shaders
SurfaceDraw renderEllipsoid_GLSL(const RenderInfo& ri,
                          const LightingState& ls,
                          const Atmosphere* atmosphere,
                          float cloudTexOffset,
                          const Eigen::Vector3f& semiAxes,
                          RenderFlags renderFlags,
                          const Eigen::Quaternionf& planetOrientation,
                          bool insidePlanet,
                          const math::Frustum& frustum,
                          const Matrices &m,
                          Renderer* renderer,
                          LODSphereMesh* lodSphere,
                          gpu::RenderPassEncoder& pass)
{
    float radius = semiAxes.maxCoeff();

    boost::container::static_vector<Texture*, LODSphereMesh::MAX_SPHERE_MESH_TEXTURES> textures;

    ShaderProperties shadprop;
    shadprop.texUsage = TexUsage::TextureCoordTransform;
    shadprop.nLights = std::min(ls.nLights, MaxShaderLights);
    if (ls.meshWeights != Eigen::Vector2f::Ones() && !renderer->device().requiresExplicitPasses())
        shadprop.effects = LightingEffects::SurfacePsf;

    // Inside the planet, draw the surface as an opaque black shell; low detail avoids patch-culling holes.
    if (insidePlanet)
    {
        shadprop.nLights = 0;
        CelestiaGLProgram* prog = renderer->getShaderManager().getShader(shadprop);
        if (prog == nullptr)
            return SurfaceDraw::Rejected;

        prog->use();
        prog->setMVPMatrices(*m.projection, *m.modelview);
        prog->ambientColor = Eigen::Vector3f::Zero();
        prog->opacity = 1.0f;

        if (renderer->device().requiresExplicitPasses())
        {
            celestia::engine::SurfaceParams params;
            params.init(*m.modelview, *m.projection, 1.0f);
            params.ambient << 0.0f, 0.0f, 0.0f, 1.0f;
            params.eye.setZero();
            LODSphereMesh::Surface surface{ pass, renderer->getTransparentBackground(), &params,
                                            LODSphereMesh::Layer::Interior };
            lodSphere->render(LODSphereMesh::Normals, frustum, 1.0f, {}, prog, &surface);
            return surface.result;
        }

        LODSphereMesh::Surface surface{ pass, renderer->getTransparentBackground(), nullptr,
                                        LODSphereMesh::Layer::Interior };
        gpu::setCulling(false);
        lodSphere->render(LODSphereMesh::Normals, frustum, 1.0f, {}, prog, &surface);
        gpu::setCulling(true);
        return surface.result;
    }

    // Set up the textures used by this object
    if (ri.terrain)
    {
        shadprop.texUsage |= TexUsage::Terrain;
        auto regional = ri.terrain->materialUsage();
        shadprop.streamedTerrain = regional.streamed && renderer->device().requiresExplicitPasses();
        if (regional.surface)
            shadprop.texUsage |= TexUsage::RegionSurface;
        // Without authored normals on either side there is nothing to mask.
        if (shadprop.nLights > 0 && (regional.normal || (ri.bumpTex && regional.regionalHeights)))
        {
            shadprop.texUsage |= TexUsage::RegionNormal;
            shadprop.regionalSlopes = ri.bumpTex && regional.regionalHeights;
        }
        if (regional.albedo && ri.terrain->displaced() && shadprop.nLights > 0 && shadprop.lightModel != LightingModel::UnlitModel)
            shadprop.texUsage |= TexUsage::RegionAlbedo;
        if (ri.terrain->displaced() && util::is_set(renderer->getAdditionalRenderFlags(), AdditionalRenderFlags::ShowTerrainShadows) &&
            shadprop.nLights > 0 && ls.lights[0].castsShadows)
            shadprop.setSelfShadowForLight(0, true);
    }
    if (ri.localShadowMap && shadprop.nLights > 0)
    {
        shadprop.texUsage |= TexUsage::ShadowMapTexture;
        shadprop.localShadow = true;
    }
    if (ri.baseTex != nullptr)
    {
        shadprop.texUsage |= TexUsage::DiffuseTexture;
        textures.push_back(ri.baseTex);
    }

    if (ri.bumpTex != nullptr)
    {
        shadprop.texUsage |= TexUsage::NormalTexture;
        textures.push_back(ri.bumpTex);
        if (ri.bumpTex->getFormatOptions() & Texture::DXT5NormalMap)
            shadprop.texUsage |= TexUsage::CompressedNormalTexture;
    }

    if (ri.specularColor != Color::Black)
    {
        shadprop.lightModel = LightingModel::PerPixelSpecularModel;
        if (ri.glossTex == nullptr)
        {
            shadprop.texUsage |= TexUsage::SpecularInDiffuseAlpha;
        }
        else
        {
            shadprop.texUsage |= TexUsage::SpecularTexture;
            textures.push_back(ri.glossTex);
        }
    }
    if (ri.lunarLambert != 0.0f)
    {
        shadprop.lightModel |= LightingModel::LunarLambertModel;
    }

    if (ri.nightTex != nullptr)
    {
        shadprop.texUsage |= TexUsage::NightTexture;
        if (renderer->usesCalibratedLighting())
            shadprop.effects = LightingEffects::SurfaceEmission;
        textures.push_back(ri.nightTex);
    }

    if (ri.emissiveTex != nullptr)
    {
        shadprop.texUsage |= TexUsage::EmissiveTexture;
        shadprop.effects = LightingEffects::SurfaceEmission;
        textures.push_back(ri.emissiveTex);
    }

    if (ri.overlayTex != nullptr)
    {
        shadprop.texUsage |= TexUsage::OverlayTexture;
        textures.push_back(ri.overlayTex);
    }

    if (!shadprop.derivesTerrainNormals())
        shadprop.texUsage &= ~TexUsage::RegionAlbedo;
    auto groundIndex = std::dynamic_extent;
    Texture* cloudShadow = nullptr;

    const gpu::DataTexture* scatteringTexture = nullptr;
    const float planetRadius = atmosphere != nullptr && atmosphere->multipleScattering ? ri.planetRadius : radius;
    float atmosphereRadius = 0.0f;
    if (atmosphere != nullptr)
    {
        if (util::is_set(renderFlags, RenderFlags::ShowAtmospheres))
        {
            // Only use new atmosphere code in OpenGL 2.0 path when new style parameters are defined.
            // ... but don't show atmospheres when there are no light sources.
            if (atmosphere->mieScaleHeight > 0.0f && shadprop.nLights > 0)
            {
                atmosphereRadius = planetRadius + renderer->getAtmosphereShellHeight(*atmosphere);
                if (planetRadius == radius || atmosphereRadius / radius > planetRadius / radius)
                {
                    scatteringTexture = renderer->setupScattering(shadprop, *atmosphere, planetRadius, ri.terrainScattering);
                }
                if (shadprop.multipleScattering && ri.terrainInnerRadius < 1.0f)
                    shadprop.texUsage |= TexUsage::BelowDatum;
            }
        }

        if (util::is_set(renderFlags, RenderFlags::ShowCloudMaps) &&
            util::is_set(renderFlags, RenderFlags::ShowCloudShadows))
        {
            Texture* cloudTex = nullptr;
            if (atmosphere->cloudTexture != util::TextureHandle::Invalid)
                cloudTex = renderer->getTextureManager()->find(atmosphere->cloudTexture);

            // Surface tiles have independent transforms. Only the cloud map must
            // be continuous because cloud drift can cross tile boundaries.
            if (cloudTex != nullptr && atmosphere->cloudShadowDepth > 0.0f &&
                cloudTex->getLODCount() == 1 &&
                cloudTex->getUTileCount(0) == 1 && cloudTex->getVTileCount(0) == 1)
            {
                shadprop.texUsage |= TexUsage::CloudShadowTexture;
                cloudShadow = cloudTex;

                for (unsigned int lightIndex = 0; lightIndex < shadprop.nLights; lightIndex++)
                {
                    if (ls.lights[lightIndex].castsShadows)
                    {
                        shadprop.setCloudShadowForLight(lightIndex, true);
                    }
                }
            }
        }
    }

    if (ri.terrain && textures.size() + (cloudShadow ? 1 : 0) < textures.capacity() &&
        shadprop.derivesTerrainNormals() && shadprop.lightModel != LightingModel::UnlitModel)
    {
        if (auto* ground = ri.terrain->groundAlbedo(*renderer->getTextureManager()))
        {
            shadprop.texUsage |= TexUsage::GroundAlbedoTexture;
            groundIndex = textures.size();
            textures.push_back(ground);
        }
    }
    if (cloudShadow)
        textures.push_back(cloudShadow);

    setEclipseShadowProperties(ls, shadprop);

    Texture* ringsTex = setupRingShadowTexture(ls, shadprop, renderer);
    if (ringsTex)
    {
        if (!renderer->device().requiresExplicitPasses())
        {
            ringsTex->bind(static_cast<unsigned int>(textures.size()));
            gpu::TextureSlot::restoreDefault();
        }
        // Keep material selection and regional splits identical when GL needs unit 7 for rings.
        if (textures.size() == RegionMapUnits[2])
            shadprop.texUsage &= ~TexUsage::RegionAlbedo;
    }

    // With a local map GL shares unit 13. Only Dawn's streamed terrain
    // amortizes the extra dispatch over the cost of tracing the height atlas.
    if (ri.terrain && shadprop.hasSelfShadows() && (!shadprop.hasShadowMap() || shadprop.streamedTerrain))
        shadprop.storedHorizons = ri.terrain->prepareHorizons(renderer->device(), renderer->getShaderManager(),
                                                              shadprop.streamedTerrain, ls.lights[0].direction_obj);

    // Get a shader for the current rendering configuration
    CelestiaGLProgram* prog = renderer->getShaderManager().getShader(shadprop);
    if (!prog && shadprop.hasLocalShadowMap())
    {
        shadprop.texUsage &= ~TexUsage::ShadowMapTexture;
        shadprop.localShadow = false;
        prog = renderer->getShaderManager().getShader(shadprop);
    }
    if (prog == nullptr)
        return SurfaceDraw::Rejected;

    prog->use();
    prog->setMVPMatrices(*m.projection, *m.modelview);

    celestia::engine::SurfaceParams params;
    auto* block = renderer->device().requiresExplicitPasses() ? &params : nullptr;
    if (block)
    {
        params.init(*m.modelview, *m.projection, renderer->getEffectiveCameraExposure());
        params.ambient << ls.ambientColor.cwiseProduct(ri.color.toVector3()), ri.color.alpha();
        params.uncoveredColor << ri.uncoveredColor.toVector3(), 1.0f;
        params.eye << ri.eyePos_obj, ri.lunarLambert;
        params.meshWeights = ls.meshWeights;
        params.shininess = ri.specularPower;
        params.nightScale = ri.nightEmissiveScale;
        params.emissionScale = ri.materialEmissiveScale;
    }
    prog->setLightParameters(ls, ri.color.toVector3(), ri.specularColor.toVector3(), Eigen::Vector3f::Zero(),
                             ri.color.alpha(), true, ri.baseTex != nullptr ? ri.textureCalibrationScale : 1.0f, block);
    if (shadprop.effects == LightingEffects::SurfacePsf)
        prog->vec2Param("meshWeights") = ls.meshWeights;
    prog->nightEmissiveScale = ri.nightEmissiveScale;
    prog->materialEmissiveScale = ri.materialEmissiveScale;
    prog->uncoveredColor = ri.uncoveredColor.toVector3();

    prog->eyePosition = ri.eyePos_obj;
    prog->shininess = ri.specularPower;
    if (util::is_set(shadprop.lightModel, LightingModel::LunarLambertModel))
        prog->lunarLambert = ri.lunarLambert;

    if (util::is_set(shadprop.texUsage, TexUsage::RingShadowTexture))
        prog->setRingShadowParameters(ls, semiAxes, block);

    if (atmosphere != nullptr)
    {
        if (util::is_set(shadprop.texUsage, TexUsage::CloudShadowTexture))
        {
            prog->shadowTextureOffset = cloudTexOffset;
            if (block)
                block->cloudOffset = cloudTexOffset;
            prog->cloudHeight = 1.0f + atmosphere->cloudHeight / radius;
        }

        if (shadprop.hasScattering())
        {
            float extinctionThreshold = renderer->getAtmosphereExtinctionThreshold();
            prog->setAtmosphereParameters(*atmosphere, planetRadius, radius, atmosphereRadius,
                                          renderer->getAtmosphereSegmentCount(),
                                          extinctionThreshold, scatteringTexture, ri.terrainInnerRadius, block);
            if (ri.terrain && atmosphere->multipleScattering)
            {
                prog->hasAtmosphereShell = ri.hasAtmosphereShell;
                if (block)
                    block->cloudHorizon = ri.hasAtmosphereShell ? 1.0f : 0.0f;
            }
        }
    }

    if (shadprop.hasEclipseShadows())
        prog->setEclipseShadowParameters(ls, semiAxes, planetOrientation, block);

    unsigned int attributes = LODSphereMesh::Normals;
    if (ri.bumpTex != nullptr)
        attributes |= LODSphereMesh::Tangents;

    auto endTextures = std::remove(textures.begin(), textures.end(), nullptr);
    textures.erase(endTextures, textures.end());
    // Version of Boost in Ubuntu 22.04 is too old to have the built-in
    // conversion to std::span. So write it manually.
    auto maps = std::span{textures.data(), textures.size()};
    LODSphereMesh::Surface surface{ pass, renderer->getTransparentBackground(), block };
    surface.scattering = scatteringTexture;
    surface.ringShadow = ringsTex;
    engine::LocalShadowParams shadow;
    if (shadprop.hasLocalShadowMap())
    {
        shadow.init(ri.localShadowMatrix, ri.localShadowNear, ri.localShadowDepthPerKm);
        if (block)
        {
            surface.localShadow = ri.localShadowMap;
            surface.shadowParams = &shadow;
        }
        else
        {
            prog->bindLocalShadow(*ri.localShadowMap, shadow);
        }
    }
    if (ri.terrain)
    {
        if (!block)
            renderer->setPipelineState({ .depthTest = true, .depthMask = true });
        ri.terrain->render(renderer->device(), frustum, maps, *prog, groundIndex, *lodSphere, surface);
        return surface.result;
    }
    lodSphere->render(attributes, frustum, ri.pixWidth, maps, prog, &surface);
    return surface.result;
}


/*! Render a mesh object
 *  Parameters:
 *    tsec : animation clock time in seconds
 */
void renderGeometry_GLSL(RenderGeometry* geometry,
                         const RenderInfo& ri,
                         util::TextureHandle texOverride,
                         const LightingState& ls,
                         const Atmosphere* atmosphere,
                         const Eigen::Vector3f& geometryScale,
                         RenderFlags renderFlags,
                         const Eigen::Quaternionf& planetOrientation,
                         double tsec,
                         const Matrices &m,
                         Renderer* renderer, celestia::engine::MeshPass* pass)
{
    auto* shadowBuffer = ri.meshShadowMap;
    if (shadowBuffer)
    {
        const auto roles = geometry->shadowRoles(tsec);
        if (roles.collapsed || (texOverride == util::TextureHandle::Invalid && (!roles.casts || !roles.receives)))
            shadowBuffer = nullptr;
    }
    Eigen::Matrix4f lightMatrix(Eigen::Matrix4f::Identity());

    auto prepareShadow = [&]() -> const gpu::RenderTarget*
    {
        // Auxiliary passes submit before the scene. Each pending receiver needs its own map.
        auto& resources = pass->resources;
        const auto index = resources.nextShadow;
        if (index != 0)
        {
            auto& maps = resources.shadowMaps;
            if (index > maps.size())
                maps.push_back(renderer->device().createRenderTarget(shadowBuffer->width(), shadowBuffer->height(),
                                                                     gpu::Attachment::Depth));
            shadowBuffer = maps[index - 1].get();
        }
        if (!shadowBuffer || !renderGeometryShadow_GLSL(geometry, ri, texOverride, shadowBuffer, ls, 0,
                                                        tsec, renderer, &lightMatrix, &resources))
            return nullptr;
        pass->shadowMatrix = lightMatrix;
        return shadowBuffer;
    };
    if (pass)
    {
        const auto& pages = pass->resources.casterUniforms.pages;
        if (shadowBuffer && ls.nLights > 0 && (pages.empty() || pages.front()))
            pass->prepareShadow = prepareShadow;
    }
    else if (ri.preparedShadowMatrix != nullptr)
    {
        lightMatrix = *ri.preparedShadowMatrix;
    }
    else if (shadowBuffer != nullptr && shadowBuffer->isValid() && ls.nLights > 0)
    {
        std::array<int, 4> viewport;
        renderer->getViewport(viewport);

        auto& targets = renderer->device().targets();
        const auto savedRange = targets.depthRange();
        targets.setDepthRange(0.0f, 1.0f);

#ifdef DEPTH_STATE_DEBUG
        gpu::logDepthState();
#endif

        renderGeometryShadow_GLSL(geometry, ri, texOverride, shadowBuffer, ls, 0,
                                  tsec, renderer, &lightMatrix, nullptr);
        renderer->setViewport(viewport);
#ifdef DEPTH_BUFFER_DEBUG
        gpu::showDepthBuffer(*shadowBuffer, viewport[2], viewport[3]);
#endif
        targets.setDepthRange(savedRange[0], savedRange[1]);
    }

    GLSL_RenderContext rc(renderer, ls, geometryScale, planetOrientation, m.modelview, m.projection, pass);

    if (util::is_set(renderFlags, RenderFlags::ShowAtmospheres))
    {
        rc.setAtmosphere(atmosphere, ri);
    }

    engine::LocalShadowParams localShadow;
    if (!pass && shadowBuffer != nullptr && shadowBuffer->isValid() && ls.nLights > 0)
    {
        rc.setShadowMap(shadowBuffer, &lightMatrix);
    }
    else if (ri.localShadowMap)
    {
        localShadow.init(ri.localShadowMatrix, ri.localShadowNear, ri.localShadowDepthPerKm);
        rc.setLocalShadow(ri.localShadowMap, &localShadow);
    }

    rc.setPointScale(ri.pointScale);

    // Handle extended material attributes (per model only, not per submesh)
    rc.setLunarLambert(ri.lunarLambert);
    rc.setTextureCalibrationScale(ri.textureCalibrationScale);
    rc.setEmissiveScale(ri.materialEmissiveScale);

    Renderer::PipelineState ps;
    ps.depthMask = true;
    ps.depthTest = true;
    if (!pass)
        renderer->setPipelineState(ps);

    renderGeometryWithMaterialOverride(geometry, ri, texOverride, tsec, rc);
    if (pass)
    {
        if (pass->shadowUsed && !pass->localShadow)
            ++pass->resources.nextShadow;
        pass->shadowUsed = false;
        pass->prepareShadow = nullptr;
        pass->shadowMap = nullptr;
        pass->localShadow = nullptr;
    }
}


/*! Render a mesh object without lighting.
 *  Parameters:
 *    tsec : animation clock time in seconds
 */
void renderGeometry_GLSL_Unlit(RenderGeometry* geometry,
                               const RenderInfo& ri,
                               util::TextureHandle texOverride,
                               double tsec,
                               const Matrices &m,
                               Renderer* renderer, celestia::engine::MeshPass* pass)
{
    GLSLUnlit_RenderContext rc(renderer, m.modelview, m.projection, pass);
    rc.setEmissiveScale(ri.emissiveScale, renderer->usesCalibratedLighting());
    rc.setPointScale(ri.pointScale);

    Renderer::PipelineState ps;
    ps.depthMask = true;
    ps.depthTest = true;
    if (!pass)
        renderer->setPipelineState(ps);

    renderGeometryWithMaterialOverride(geometry, ri, texOverride, tsec, rc);
}


// Render the cloud sphere for a world a cloud layer defined
void renderClouds_GLSL(const RenderInfo& ri,
                       const LightingState& ls,
                       const Atmosphere* atmosphere,
                       Texture* cloudTex,
                       Texture* cloudNormalMap,
                       float texOffset,
                       const Eigen::Vector3f& semiAxes,
                       RenderFlags renderFlags,
                       bool insideCloudLayer,
                       const Eigen::Quaternionf& planetOrientation,
                       const math::Frustum& frustum,
                       const Matrices &m,
                       Renderer* renderer,
                       LODSphereMesh* lodSphere,
                       gpu::RenderPassEncoder* pass,
                       bool depthBias)
{
    const float radius = semiAxes.maxCoeff();
    const float cloudRadius = radius + (atmosphere != nullptr ? atmosphere->cloudHeight : 0.0f);
    const float cloudPlanetRadius = radius / cloudRadius;
    const float atmosphereRadius = atmosphere != nullptr
        ? radius + renderer->getAtmosphereShellHeight(*atmosphere)
        : radius;

    boost::container::static_vector<Texture*, LODSphereMesh::MAX_SPHERE_MESH_TEXTURES> textures;

    ShaderProperties shadprop;
    shadprop.texUsage = TexUsage::TextureCoordTransform;
    shadprop.nLights = std::min(ls.nLights, MaxShaderLights);
    shadprop.effects = LightingEffects::CloudLighting;

    // Set up the textures used by this object
    if (cloudTex != nullptr)
    {
        shadprop.texUsage |= TexUsage::DiffuseTexture;
        textures.push_back(cloudTex);
    }

    if (cloudNormalMap != nullptr)
    {
        shadprop.texUsage |= TexUsage::NormalTexture;
        textures.push_back(cloudNormalMap);
        if (cloudNormalMap->getFormatOptions() & Texture::DXT5NormalMap)
            shadprop.texUsage |= TexUsage::CompressedNormalTexture;
    }

    // Only use new atmosphere code in OpenGL 2.0 path when new style parameters are defined.
    // ... but don't show atmospheres when there are no light sources.
    // High clouds still receive filtered sunlight, but the shell must survive normalization.
    const gpu::DataTexture* scatteringTexture = nullptr;
    if (atmosphere != nullptr &&
        util::is_set(renderFlags, RenderFlags::ShowAtmospheres) &&
        atmosphere->mieScaleHeight > 0.0f &&
        shadprop.nLights > 0 &&
        (atmosphere->multipleScattering
             ? atmosphereRadius / cloudRadius > cloudPlanetRadius
             : cloudRadius < atmosphereRadius || insideCloudLayer))
    {
        const float lookupRadius = ri.terrainScattering ? ri.planetRadius : radius;
        scatteringTexture = renderer->setupScattering(shadprop, *atmosphere, lookupRadius, ri.terrainScattering);
        if (shadprop.multipleScattering && (ri.isMesh || ri.terrainInnerRadius < 1.0f || cloudRadius < radius))
            shadprop.texUsage |= TexUsage::BelowDatum;
    }

    setEclipseShadowProperties(ls, shadprop);

    Texture* ringsTex = setupRingShadowTexture(ls, shadprop, renderer);
    if (ringsTex && !pass)
    {
        textures.push_back(ringsTex);
    }

    // Get a shader for the current rendering configuration
    CelestiaGLProgram* prog = renderer->getShaderManager().getShader(shadprop);
    if (prog == nullptr)
        return;

    prog->use();
    prog->setMVPMatrices(*m.projection, *m.modelview);

    celestia::engine::SurfaceParams params;
    auto* block = pass ? &params : nullptr;
    if (block)
    {
        params.init(*m.modelview, *m.projection, renderer->getEffectiveCameraExposure());
        params.ambient << ri.ambientColor.toVector3(), ri.color.alpha();
        params.cloudOffset = texOffset;
    }
    prog->setLightParameters(ls, ri.color.toVector3(), ri.specularColor.toVector3(), Eigen::Vector3f::Zero(),
                             ri.color.alpha(), false, 1.0f, block);
    const bool useAtmosphericLighting = atmosphere != nullptr && atmosphere->multipleScattering && shadprop.hasScattering();
    const Eigen::Vector3f eye = useAtmosphericLighting ? ls.eyePos_obj * cloudPlanetRadius : ls.eyePos_obj;
    prog->eyePosition = eye;
    if (block)
        params.eye << eye, 0.0f;
    prog->ambientColor = ri.ambientColor.toVector3();
    prog->textureOffset = texOffset;

    if (atmosphere != nullptr)
    {
        const float solidRadius = useAtmosphericLighting ? cloudPlanetRadius * ri.terrainInnerRadius : cloudPlanetRadius;
        const float horizon = solidRadius >= 1.0f
            ? 0.0f
            : std::sqrt(1.0f - solidRadius * solidRadius);
        prog->cloudHorizon = horizon;
        if (block)
            params.cloudHorizon = horizon;

        if (shadprop.hasScattering())
        {
            float extinctionThreshold = renderer->getAtmosphereExtinctionThreshold();
            prog->setAtmosphereParameters(*atmosphere, radius, cloudRadius, atmosphereRadius,
                                          renderer->getCloudSegmentCount(),
                                          extinctionThreshold, scatteringTexture, ri.terrainInnerRadius, block);
        }
    }

    if (util::is_set(shadprop.texUsage, TexUsage::RingShadowTexture))
        prog->setRingShadowParameters(ls, semiAxes * (cloudRadius / radius), block);

    if (shadprop.hasEclipseShadows())
    {
        float cloudScale = 1.0f + atmosphere->cloudHeight / radius;
        prog->setEclipseShadowParameters(
            ls,
            semiAxes * cloudScale,
            planetOrientation, block);
    }

    unsigned int attributes = LODSphereMesh::Normals;
    if (cloudNormalMap != nullptr)
        attributes |= LODSphereMesh::Tangents;

    Renderer::PipelineState ps;
    ps.blend = Renderer::Blend::Alpha;
    ps.depthTest = true;
    if (!pass)
        renderer->setPipelineState(ps);

    auto endTextures = std::remove(textures.begin(), textures.end(), nullptr);
    textures.erase(endTextures, textures.end());
    auto maps = std::span{textures.data(), textures.size()};
    if (pass)
    {
        auto layer = insideCloudLayer ? LODSphereMesh::Layer::CloudsInside : LODSphereMesh::Layer::Clouds;
        LODSphereMesh::Surface surface{ *pass, renderer->getTransparentBackground(), block, layer, depthBias };
        surface.scattering = scatteringTexture;
        surface.ringShadow = ringsTex;
        lodSphere->render(attributes, frustum, ri.pixWidth, maps, prog, &surface);
    }
    else
    {
        lodSphere->render(attributes, frustum, ri.pixWidth, maps, prog);
    }

    prog->textureOffset = 0.0f;
}

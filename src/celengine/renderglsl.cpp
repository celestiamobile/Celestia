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
#include <celrender/gl/buffer.h>
#include <celrender/gl/vertexobject.h>
#include <celutil/color.h>
#include <celutil/flag.h>
#include "atmosphere.h"
#include "body.h"
#include "framebuffer.h"
#include "geometry.h"
#include "glsupport.h"
#include "lodspheremesh.h"
#include "terrainrenderer.h"
#include "rendcontext.h"
#include "render.h"
#include "renderglsl.h"
#include "renderinfo.h"
#include "shadermanager.h"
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
void renderGeometryShadow_GLSL(RenderGeometry* geometry,
                               const RenderInfo& ri,
                               util::TextureHandle texOverride,
                               FramebufferObject* shadowFbo,
                               const LightingState& ls,
                               int lightIndex,
                               double tsec,
                               Renderer* renderer,
                               Eigen::Matrix4f *lightMatrix)
{
    auto *prog = renderer->getShaderManager().getShader(StaticShader::Depth);
    if (prog == nullptr)
        return;

    GLint oldFboId;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &oldFboId);
    shadowFbo->bind();
    // Disable scissor test while rendering to shadow FBO to prevent
    // multi-view scissor rectangles from clipping the shadow map.
    GLboolean scissorEnabled = glIsEnabled(GL_SCISSOR_TEST);
    if (scissorEnabled)
        glDisable(GL_SCISSOR_TEST);
    glViewport(0, 0, shadowFbo->width(), shadowFbo->height());

    // Write only to the depth buffer
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    // Render backfaces only in order to reduce self-shadowing artifacts
    glCullFace(GL_FRONT);

    Renderer::PipelineState ps;
    ps.depthMask = true;
    ps.depthTest = true;
    renderer->setPipelineState(ps);
    // Depth clears obey the depth write mask.
    glClear(GL_DEPTH_BUFFER_BIT);

    prog->use();

    // Enable poligon offset to decrease "shadow acne"
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(.001f, .001f);

    const float radius = geometry->poseRadius(tsec);
    Eigen::Matrix4f projMat = math::Ortho(-radius, radius, -radius, radius, -radius, radius);
    Eigen::Matrix4f modelViewMat = directionalLightMatrix(ls.lights[lightIndex].direction_obj);
    *lightMatrix = projMat * modelViewMat;
    Shadow_RenderContext rc(renderer, *prog, *lightMatrix);
    prog->setMVPMatrices(projMat, modelViewMat);
    renderGeometryWithMaterialOverride(geometry, ri, texOverride, tsec, rc);

    glDisable(GL_POLYGON_OFFSET_FILL);
    // Re-enable the color buffer
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glCullFace(GL_BACK);
    if (scissorEnabled)
        glEnable(GL_SCISSOR_TEST);
    shadowFbo->unbind(oldFboId);
}

} // end unnamed namespace

// Render a planet sphere with GLSL shaders
void renderEllipsoid_GLSL(const RenderInfo& ri,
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
                          LODSphereMesh* lodSphere)
{
    float radius = semiAxes.maxCoeff();

    boost::container::static_vector<Texture*, LODSphereMesh::MAX_SPHERE_MESH_TEXTURES> textures;

    ShaderProperties shadprop;
    shadprop.texUsage = TexUsage::TextureCoordTransform;
    shadprop.nLights = std::min(ls.nLights, MaxShaderLights);
    if (ls.meshWeights != Eigen::Vector2f::Ones())
        shadprop.effects = LightingEffects::SurfacePsf;

    // Inside the planet, draw the surface as an opaque black shell; low detail avoids patch-culling holes.
    if (insidePlanet)
    {
        shadprop.nLights = 0;
        CelestiaGLProgram* prog = renderer->getShaderManager().getShader(shadprop);
        if (prog == nullptr)
            return;

        prog->use();
        prog->setMVPMatrices(*m.projection, *m.modelview);
        prog->ambientColor = Eigen::Vector3f::Zero();
        prog->opacity = 1.0f;

        Renderer::PipelineState ps;
        ps.depthMask = true;
        ps.depthTest = true;
        renderer->setPipelineState(ps);

        glDisable(GL_CULL_FACE);
        lodSphere->render(LODSphereMesh::Normals, frustum, 1.0f, {}, prog);
        glEnable(GL_CULL_FACE);
        return;
    }

    // Set up the textures used by this object
    if (ri.terrain)
    {
        shadprop.texUsage |= TexUsage::Terrain;
        auto regional = ri.terrain->materialUsage();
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
    if (ri.localShadowMap != 0)
        shadprop.texUsage |= TexUsage::ShadowMapTexture | TexUsage::LocalShadowMap | TexUsage::MeshOnlyShadowMap;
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

    GLuint scatteringTexture = 0;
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
                    scatteringTexture = renderer->setupScattering(shadprop, *atmosphere, planetRadius, ri.terrainScattering);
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

    if (Texture* ringsTex = setupRingShadowTexture(ls, shadprop, renderer);
        ringsTex != nullptr)
    {
        glActiveTexture(GL_TEXTURE0 + textures.size());
        ringsTex->bind();
        glActiveTexture(GL_TEXTURE0);
        if (textures.size() == RegionMapUnits[2])
            shadprop.texUsage &= ~TexUsage::RegionAlbedo;
    }


    // Get a shader for the current rendering configuration
    CelestiaGLProgram* prog = renderer->getShaderManager().getShader(shadprop);
    if (prog == nullptr)
        return;

    prog->use();
    prog->setMVPMatrices(*m.projection, *m.modelview);

    if (ri.localShadowMap != 0)
    {
        glActiveTexture(GL_TEXTURE13);
        glBindTexture(GL_TEXTURE_2D, ri.localShadowMap);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
        prog->intParam("shadowMapTex0") = 13;
        Eigen::Matrix4f bias            = Eigen::Matrix4f::Identity();
        bias.diagonal().head<3>().setConstant(0.5f);
        bias.col(3).head<3>().setConstant(0.5f);
        prog->ShadowMatrix0                 = bias * ri.localShadowMatrix;
        prog->floatParam("shadowMapSize")   = static_cast<float>(ri.localShadowSize);
        prog->floatParam("shadowBiasScale") = ri.localShadowDepthPerKm;
        glActiveTexture(GL_TEXTURE0);
    }

    prog->setLightParameters(ls, ri.color, ri.specularColor, Color::Black, true,
                             ri.baseTex != nullptr ? ri.textureCalibrationScale : 1.0f);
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
        prog->setRingShadowParameters(ls, semiAxes);

    if (atmosphere != nullptr)
    {
        if (util::is_set(shadprop.texUsage, TexUsage::CloudShadowTexture))
        {
            prog->shadowTextureOffset = cloudTexOffset;
            prog->cloudHeight = 1.0f + atmosphere->cloudHeight / radius;
        }

        if (shadprop.hasScattering())
        {
            float extinctionThreshold = renderer->getAtmosphereExtinctionThreshold();
            prog->setAtmosphereParameters(*atmosphere, planetRadius, radius, atmosphereRadius,
                                          renderer->getAtmosphereSegmentCount(),
                                          extinctionThreshold, scatteringTexture, ri.terrainInnerRadius);
            if (ri.terrain && atmosphere->multipleScattering)
                prog->hasAtmosphereShell = ri.hasAtmosphereShell;
        }
    }

    if (shadprop.hasEclipseShadows())
        prog->setEclipseShadowParameters(ls, semiAxes, planetOrientation);

    unsigned int attributes = LODSphereMesh::Normals;
    if (ri.bumpTex != nullptr)
        attributes |= LODSphereMesh::Tangents;

    Renderer::PipelineState ps;
    ps.depthMask = true;
    ps.depthTest = true;
    renderer->setPipelineState(ps);

    auto endTextures = std::remove(textures.begin(), textures.end(), nullptr);
    textures.erase(endTextures, textures.end());
    // Version of Boost in Ubuntu 22.04 is too old to have the built-in
    // conversion to std::span. So write it manually.
    auto maps = std::span{textures.data(), textures.size()};
    if (ri.terrain)
        ri.terrain->render(frustum, maps, *prog, groundIndex);
    else
        lodSphere->render(attributes, frustum, ri.pixWidth, maps, prog);
}


#undef DEPTH_BUFFER_DEBUG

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
                         Renderer* renderer)
{
    auto           *shadowBuffer = ri.localShadowMap == 0 ? renderer->getShadowFBO(0) : nullptr;
    Eigen::Matrix4f lightMatrix(Eigen::Matrix4f::Identity());

    if (shadowBuffer != nullptr && shadowBuffer->isValid() && ls.nLights > 0)
    {
        std::array<int, 4> viewport;
        renderer->getViewport(viewport);

        float range[2];
        glGetFloatv(GL_DEPTH_RANGE, range);
        glDepthRange(0.0f, 1.0f);

#ifdef DEPTH_STATE_DEBUG
        float bias, bits, clear, range[2], scale;
        glGetFloatv(GL_DEPTH_BIAS, &bias);
        glGetFloatv(GL_DEPTH_BITS, &bits);
        glGetFloatv(GL_DEPTH_CLEAR_VALUE, &clear);
        glGetFloatv(GL_DEPTH_RANGE, range);
        glGetFloatv(GL_DEPTH_SCALE, &scale);
        fmt::printf("bias: %f bits: %f clear: %f range: %f - %f, scale:%f\n", bias, bits, clear, range[0], range[1], scale);
#endif

        renderGeometryShadow_GLSL(geometry, ri, texOverride, shadowBuffer, ls, 0,
                                  tsec, renderer, &lightMatrix);
        renderer->setViewport(viewport);
#ifdef DEPTH_BUFFER_DEBUG
        glDisable(GL_DEPTH_TEST);
        glMatrixMode(GL_PROJECTION);
        glPushMatrix();
        glLoadMatrixf(Ortho2D(0.0f, (float)viewport[2], 0.0f, (float)viewport[3]).data());
        glMatrixMode(GL_MODELVIEW);
        glPushMatrix();
        glLoadIdentity();
        glUseProgram(0);
        glColor4f(1, 1, 1, 1);

        glActiveTexture(GL_TEXTURE0);
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, shadowBuffer->depthTexture());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);

        glBegin(GL_QUADS);
        float side = 300.0f;
        glTexCoord2f(0.0f, 0.0f);
        glVertex2f(0.0f, 0.0f);
        glTexCoord2f(1.0f, 0.0f);
        glVertex2f(side, 0.0f);
        glTexCoord2f(1.0f, 1.0f);
        glVertex2f(side, side);
        glTexCoord2f(0.0f, 1.0f);
        glVertex2f(0.0f, side);
        glEnd();

        glMatrixMode(GL_MODELVIEW);
        glPopMatrix();
        glMatrixMode(GL_PROJECTION);
        glPopMatrix();
        glBindTexture(GL_TEXTURE_2D, 0);
        glDisable(GL_TEXTURE_2D);
        glEnable(GL_DEPTH_TEST);
#endif
        glDepthRange(range[0], range[1]);
    }

    GLSL_RenderContext rc(renderer, ls, geometryScale, planetOrientation, m.modelview, m.projection);

    if (util::is_set(renderFlags, RenderFlags::ShowAtmospheres))
    {
        rc.setAtmosphere(atmosphere, ri.planetRadius, ri.hasAtmosphereShell);
    }

    if (shadowBuffer != nullptr && shadowBuffer->isValid() && ls.nLights > 0)
    {
        rc.setShadowMap(shadowBuffer->depthTexture(), shadowBuffer->width(), &lightMatrix);
    }
    else if (ri.localShadowMap != 0)
    {
        rc.setShadowMap(
            ri.localShadowMap,
            ri.localShadowSize,
            &ri.localShadowMatrix,
            ri.localShadowDepthPerKm,
            true,
            ri.localShadowNear);
    }

    rc.setCameraOrientation(ri.orientation);
    rc.setPointScale(ri.pointScale);

    // Handle extended material attributes (per model only, not per submesh)
    rc.setLunarLambert(ri.lunarLambert);
    rc.setTextureCalibrationScale(ri.textureCalibrationScale);
    rc.setEmissiveScale(ri.materialEmissiveScale);

    Renderer::PipelineState ps;
    ps.depthMask = true;
    ps.depthTest = true;
    renderer->setPipelineState(ps);

    renderGeometryWithMaterialOverride(geometry, ri, texOverride, tsec, rc);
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
                               Renderer* renderer)
{
    GLSLUnlit_RenderContext rc(renderer, m.modelview, m.projection);
    rc.setEmissiveScale(ri.emissiveScale, renderer->usesCalibratedLighting());
    rc.setPointScale(ri.pointScale);

    Renderer::PipelineState ps;
    ps.depthMask = true;
    ps.depthTest = true;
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
                       LODSphereMesh* lodSphere)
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
    GLuint scatteringTexture = 0;
    if (atmosphere != nullptr &&
        util::is_set(renderFlags, RenderFlags::ShowAtmospheres) &&
        atmosphere->mieScaleHeight > 0.0f &&
        shadprop.nLights > 0 &&
        (atmosphere->multipleScattering
             ? atmosphereRadius / cloudRadius > cloudPlanetRadius
             : cloudRadius < atmosphereRadius || insideCloudLayer))
    {
        scatteringTexture = renderer->setupScattering(shadprop, *atmosphere, radius, ri.terrainScattering);
        if (shadprop.multipleScattering && (ri.isMesh || ri.terrainInnerRadius < 1.0f || cloudRadius < radius))
            shadprop.texUsage |= TexUsage::BelowDatum;
    }

    setEclipseShadowProperties(ls, shadprop);

    if (Texture* ringsTex = setupRingShadowTexture(ls, shadprop, renderer);
        ringsTex != nullptr)
    {
        textures.push_back(ringsTex);
    }

    // Get a shader for the current rendering configuration
    CelestiaGLProgram* prog = renderer->getShaderManager().getShader(shadprop);
    if (prog == nullptr)
        return;

    prog->use();
    prog->setMVPMatrices(*m.projection, *m.modelview);

    prog->setLightParameters(ls, ri.color, ri.specularColor, Color::Black, false, 1.0f);
    const bool useAtmosphericLighting = atmosphere != nullptr && atmosphere->multipleScattering && shadprop.hasScattering();
    if (useAtmosphericLighting)
        prog->eyePosition = ls.eyePos_obj * cloudPlanetRadius;
    else
        prog->eyePosition = ls.eyePos_obj;
    prog->ambientColor = ri.ambientColor.toVector3();
    prog->textureOffset = texOffset;

    if (atmosphere != nullptr)
    {
        const float solidRadius = useAtmosphericLighting ? cloudPlanetRadius * ri.terrainInnerRadius : cloudPlanetRadius;
        prog->cloudHorizon = solidRadius >= 1.0f
            ? 0.0f
            : std::sqrt(1.0f - solidRadius * solidRadius);

        if (shadprop.hasScattering())
        {
            float extinctionThreshold = renderer->getAtmosphereExtinctionThreshold();
            prog->setAtmosphereParameters(*atmosphere, radius, cloudRadius, atmosphereRadius,
                                          renderer->getCloudSegmentCount(),
                                          extinctionThreshold, scatteringTexture, ri.terrainInnerRadius);
        }
    }

    if (util::is_set(shadprop.texUsage, TexUsage::RingShadowTexture))
        prog->setRingShadowParameters(ls, semiAxes * (cloudRadius / radius));

    if (shadprop.hasEclipseShadows())
    {
        float cloudScale = 1.0f + atmosphere->cloudHeight / radius;
        prog->setEclipseShadowParameters(
            ls,
            semiAxes * cloudScale,
            planetOrientation);
    }

    unsigned int attributes = LODSphereMesh::Normals;
    if (cloudNormalMap != nullptr)
        attributes |= LODSphereMesh::Tangents;

    Renderer::PipelineState ps;
    ps.blending = true;
    ps.blendFunc = {GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA};
    ps.depthTest = true;
    renderer->setPipelineState(ps);

    auto endTextures = std::remove(textures.begin(), textures.end(), nullptr);
    textures.erase(endTextures, textures.end());
    lodSphere->render(attributes, frustum, ri.pixWidth,
                      std::span{textures.data(), textures.size()},
                      prog);

    prog->textureOffset = 0.0f;
}

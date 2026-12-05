// atmosphererenderer.cpp
//
// Copyright (C) 2001-present, Celestia Development Team
// Original version Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "atmosphererenderer.h"

#include <algorithm>
#include <cmath>
#include <span>

#include <celengine/atmosphere.h>
#include <celengine/glsupport.h>
#include <celengine/lightenv.h>
#include <celengine/lodspheremesh.h>
#include <celengine/render.h>
#include <celengine/renderinfo.h>
#include <celengine/shadermanager.h>
#include <celengine/texture.h>
#include <celmath/frustum.h>
#include <celmath/mathlib.h>
#include <celmath/vecgl.h>
#include <celutil/indexlist.h>

using celestia::util::IndexListCapacity;
using ushort = unsigned short;

namespace celestia::render
{

namespace
{
constexpr int MaxVertices = LegacyAtmosphereGeometry::MaxVertices;
constexpr int MaxIndices = IndexListCapacity(LegacyAtmosphereGeometry::MaxSkySlices,
                                             LegacyAtmosphereGeometry::MaxSkyRings + 1);
} // end unnamed namespace

AtmosphereRenderer::AtmosphereRenderer(Renderer &renderer) :
    m_renderer(renderer)
{
}

AtmosphereRenderer::~AtmosphereRenderer() = default;

void AtmosphereRenderer::initGL()
{
    if (m_initialized)
        return;

    m_initialized = true;

    m_vo = gl::VertexObject(gl::VertexObject::Primitive::Triangles);
    m_bo = gl::Buffer::create(gl::Buffer::TargetHint::Array,
                              static_cast<GLsizeiptr>(MaxVertices * sizeof(SkyVertex)),
                              gl::Buffer::BufferUsage::StreamDraw);

    m_vo.addVertexBuffer(
        m_bo,
        CelestiaGLProgram::VertexCoordAttributeIndex,
        3,
        gl::VertexObject::DataType::Float,
        false,
        sizeof(SkyVertex),
        offsetof(SkyVertex, position));
    m_vo.addVertexBuffer(
        m_bo,
        CelestiaGLProgram::ColorAttributeIndex,
        4,
        gl::VertexObject::DataType::UnsignedByte,
        true,
        sizeof(SkyVertex),
        offsetof(SkyVertex, color));
    m_ibo = gl::Buffer::create(gl::Buffer::TargetHint::ElementArray,
                               static_cast<GLsizeiptr>(MaxIndices * sizeof(GLushort)),
                               gl::Buffer::BufferUsage::StreamDraw);
    m_vo.setIndexBuffer(m_ibo, 0, gl::VertexObject::IndexType::UnsignedShort);
}

void
AtmosphereRenderer::renderLegacy(
    const Atmosphere         &atmosphere,
    const LightingState      &ls,
    const Eigen::Vector3f    &center,
    const Eigen::Quaternionf &orientation,
    const Eigen::Vector3f    &semiAxes,
    const Eigen::Vector3f    &sunDirection,
    float                     pixSize,
    bool                      lit,
    const Matrices           &m)
{
    m_legacy.compute(atmosphere, ls.nLights > 0, center, orientation, semiAxes, sunDirection,
                     pixSize, lit, gl::sRGBRendering);

    ShaderProperties shadprop;
    shadprop.texUsage = TexUsage::VertexColors;
    shadprop.lightModel = LightingModel::UnlitModel;
    auto *prog = m_renderer.getShaderManager().getShader(shadprop);
    if (prog == nullptr)
        return;

    Renderer::PipelineState ps;
    ps.depthTest = true;
    ps.blending = true;
    ps.blendFunc = {GL_ONE, GL_ONE_MINUS_SRC_ALPHA};
    m_renderer.setPipelineState(ps);

    m_bo->invalidateData().setSubData(0, std::as_bytes(std::span{m_legacy.vertices}));
    m_ibo->invalidateData().setSubData(0, std::as_bytes(std::span{m_legacy.indices}));

    prog->use();
    prog->setMVPMatrices(*m.projection, *m.modelview);
    m_vo.draw(gl::VertexObject::Primitive::TriangleStrip, static_cast<int>(m_legacy.indices.size()));

    m_legacy.indices.clear();
    m_legacy.vertices.clear();
}

void
AtmosphereRenderer::render(
    const RenderInfo         &ri,
    const Atmosphere         &atmosphere,
    const LightingState      &ls,
    const Eigen::Quaternionf &planetOrientation,
    const Eigen::Vector3f    &bodyScale,
    const math::Frustum      &frustum,
    const Matrices           &m)
{
    const float radius = bodyScale.maxCoeff();

    ShaderProperties shadprop;
    shadprop.nLights = static_cast<ushort>(std::min(ls.nLights, MaxShaderLights));

    shadprop.texUsage |= TexUsage::Scattering;
    shadprop.lightModel = LightingModel::AtmosphereModel;
    shadprop.separateRayleighMieScaleHeights = m_renderer.getSeparateRayleighMieScaleHeights(atmosphere);

    ShaderProperties transmissionProps = shadprop;
    transmissionProps.nLights = 0;
    transmissionProps.effects = LightingEffects::AtmosphereTransmission;

    if (shadprop.nLights > 0 && ls.shadows[0] != nullptr && !ls.shadows[0]->empty())
        shadprop.setEclipseShadowCountForLight(0, std::min(MaxShaderEclipseShadows, static_cast<unsigned int>(ls.shadows[0]->size())));

    if (shadprop.nLights > 0 &&
        ls.lights[0].castsShadows &&
        ls.shadowingRingSystem != nullptr &&
        ls.shadowingRingSystem == ls.ringShadows[0].ringSystem &&
        m_renderer.getTextureManager()->findShadow(ls.shadowingRingSystem->texture) != nullptr)
    {
        shadprop.texUsage |= TexUsage::RingShadowTexture;
        shadprop.setRingShadowForLight(0, true);
    }

    bool useDualSource = false;
    GLenum scatteringBlendDestination = GL_ONE;
    useDualSource = ls.nLights > 0 && gl::dualSourceBlending;
    if (useDualSource)
#ifdef GL_ES
        scatteringBlendDestination = GL_SRC1_COLOR_EXT;
#else
        scatteringBlendDestination = GL_SRC1_COLOR;
#endif

    if (useDualSource)
        shadprop.effects = LightingEffects::AtmosphereDualSource;

    CelestiaGLProgram* transmissionProg = useDualSource
        ? nullptr
        : m_renderer.getShaderManager().getShader(transmissionProps);
    CelestiaGLProgram* scatteringProg = ls.nLights == 0
        ? nullptr
        : m_renderer.getShaderManager().getShader(shadprop);
    if ((!useDualSource && transmissionProg == nullptr) ||
        (ls.nLights > 0 && scatteringProg == nullptr))
        return;

    float extinctionThreshold = m_renderer.getAtmosphereExtinctionThreshold();
    float atmosphereRadius = radius +
                             m_renderer.getAtmosphereShellHeight(atmosphere);
    float atmScale = atmosphereRadius / radius;

    auto setupAtmosphereProgram = [&](CelestiaGLProgram* prog)
    {
        prog->use();
        prog->eyePosition = ls.eyePos_obj / atmScale;
        prog->setAtmosphereParameters(atmosphere, radius, atmosphereRadius, atmosphereRadius,
                                      m_renderer.getAtmosphereSegmentCount(),
                                      extinctionThreshold);
        prog->setMVPMatrices(*m.projection, (*m.modelview) * math::scale(atmScale));
    };

    glFrontFace(GL_CW);

    Renderer::PipelineState ps;
    ps.blending = true;
    ps.depthTest = true;

    math::Frustum shellFrustum = frustum;
    shellFrustum.transform(math::scale(1.0f / atmScale));

    if (transmissionProg != nullptr)
    {
        setupAtmosphereProgram(transmissionProg);
        ps.blendFunc = {GL_ZERO, GL_SRC_COLOR};
        m_renderer.setPipelineState(ps);
        m_renderer.m_lodSphere->render(0,
                                       shellFrustum,
                                       ri.pixWidth,
                                       {},
                                       nullptr);
    }

    if (scatteringProg != nullptr)
    {
        Texture* ringShadowTex = nullptr;

        scatteringProg->use();
        scatteringProg->setLightParameters(ls, ri.color, ri.specularColor, Color::Black);
        scatteringProg->ambientColor = Eigen::Vector3f::Zero();
        setupAtmosphereProgram(scatteringProg);
        if (shadprop.hasEclipseShadows())
        {
            scatteringProg->setEclipseShadowParameters(
                ls,
                bodyScale * atmScale,
                planetOrientation);
        }
        if (shadprop.hasRingShadowForLight(0))
        {
            ringShadowTex =
                m_renderer.getTextureManager()->findShadow(ls.shadowingRingSystem->texture);
            scatteringProg->setRingShadowParameters(ls, bodyScale * atmScale);
        }

        ps.blendFunc = {GL_ONE, scatteringBlendDestination};
        m_renderer.setPipelineState(ps);
        m_renderer.m_lodSphere->render(0,
                                       shellFrustum,
                                       ri.pixWidth,
                                       std::span{&ringShadowTex, ringShadowTex ? 1U : 0U},
                                       scatteringProg);
    }

    glFrontFace(GL_CCW);
}

} // namespace celestia::render

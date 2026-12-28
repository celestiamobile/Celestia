// cometrenderer.h
//
// Copyright (C) 2001-present, the Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "cometrenderer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <vector>

#include <Eigen/Geometry>

#include <celastro/astro.h>
#include <celengine/body.h>
#include <celengine/observer.h>
#include <celengine/radiometry.h>
#include <celengine/render.h>
#include <celrender/capabilities.h>
#include <celrender/rasterstate.h>
#include <celengine/shadermanager.h>
#include <celmath/mathlib.h>
#include <celmath/vecgl.h>
#include <celutil/indexlist.h>

using celestia::util::BuildIndexList;
using celestia::util::IndexListCapacity;
using ushort = unsigned short;

namespace celestia::render
{

namespace
{
constexpr int MaxCometTailPoints = 120;
constexpr int MaxCometTailSlices = 48;
constexpr int MaxVertices = MaxCometTailPoints*MaxCometTailSlices;
constexpr int MaxIndices = IndexListCapacity(MaxCometTailSlices, MaxCometTailPoints);
constexpr int BrightnessLocation = 1;

// Distance from the Sun at which comet tails will start to fade out
constexpr float CometTailAttenDistSol = astro::AUtoKilometers(5.0f);
} // end unnamed namespace

CometRenderer::CometRenderer(Renderer &renderer) :
    m_renderer(renderer)
{
    auto* program = renderer.getShaderManager().getShader(StaticShader::Comet);
    if (!program)
        return;
    const bool recorded = renderer.device().requiresExplicitPasses();
    const int brightnessLoc = recorded ? BrightnessLocation : program->attribIndex("in_Brightness");
    if (brightnessLoc < 0)
        return;

    m_streams.push_back(createStream(brightnessLoc));
    if (!m_streams.front().object.created())
        return;

    m_prog = program;
    m_vertices = std::make_unique<CometTailVertex[]>(MaxVertices);
    m_indices = std::make_unique<std::uint16_t[]>(MaxIndices);
}

CometRenderer::Stream
CometRenderer::createStream(int brightnessLoc)
{
    Stream stream;
    auto& device = m_renderer.device();
    constexpr auto usage = gpu::Buffer::Usage::Stream;
    stream.object = device.createVertexObject(gpu::VertexObject::Primitive::TriangleStrip);
    stream.vertices = device.createBuffer(gpu::Buffer::Type::Vertex, sizeof(CometTailVertex) * MaxVertices, usage);
    stream.indices = device.createBuffer(gpu::Buffer::Type::Index, sizeof(std::uint16_t) * MaxIndices, usage);
    if (!stream.object.created() || !stream.vertices || !stream.indices)
        return {};
    if (device.requiresExplicitPasses())
    {
        stream.uniform = device.createBuffer(gpu::Buffer::Type::Uniform, sizeof(CometParams), usage);
        if (!stream.uniform)
            return {};
    }
    stream.object
        .addVertexBuffer(
            stream.vertices,
            CelestiaGLProgram::VertexCoordAttributeIndex,
            3,
            gpu::VertexObject::DataType::Float,
            false,
            sizeof(CometTailVertex),
            offsetof(CometTailVertex, point))
        .addVertexBuffer(
            stream.vertices,
            brightnessLoc,
            1,
            gpu::VertexObject::DataType::Float,
            false,
            sizeof(CometTailVertex),
            offsetof(CometTailVertex, brightness))
        .setIndexBuffer(stream.indices, 0, gpu::VertexObject::IndexType::UnsignedShort);
    return stream;
}

CometRenderer::~CometRenderer() = default;

void
CometRenderer::render(const Body &body,
                      const Observer &observer,
                      const Eigen::Vector3f &pos,
                      float dustTailLength,
                      float discSizeInPixels,
                      const Matrices &m,
                      gpu::RenderPassEncoder* pass)
{
    if (m_prog == nullptr)
        return;

    Renderer::PipelineState ps;
    ps.blend = Renderer::Blend::AdditiveAlpha;
    ps.depthTest = true;
    if (pass)
    {
        const auto target = pass->targetLayout();
        const bool transparent = m_renderer.getTransparentBackground();
        auto it = std::find_if(m_pipelines.begin(), m_pipelines.end(), [&](const Pipeline& p)
        {
            return p.target == target && p.transparent == transparent;
        });
        if (it == m_pipelines.end())
        {
            auto pipeline = m_renderer.device().createRenderPipeline({
                m_prog->shaderProgram(), m_streams.front().object.layout(), target, ps, transparent });
            it = m_pipelines.insert(it, { target, transparent, std::move(pipeline) });
        }
        if (!it->pipeline || !pass->setPipeline(*it->pipeline))
            return;
    }
    double now = observer.getTime();

#if 0
    Eigen::Vector3d pos0 = body.getOrbit(now)->positionAtTime(now);
    Eigen::Vector3d pos1 = body.getOrbit(now)->positionAtTime(now - 0.01);
    Eigen::Vector3d vd = pos1 - pos0;
#endif

    const bool calibrated = m_renderer.usesCalibratedLighting();
    // Cap calibrated tails at 60 x 24 to bound per-triangle flux integration.
    float lod = std::clamp(discSizeInPixels / 1000.0f, 0.2f, calibrated ? 0.5f : 1.0f);
    auto nTailPoints = static_cast<int>(MaxCometTailPoints * lod);
    auto nTailSlices = static_cast<int>(MaxCometTailSlices * lod);

    float irradiance_max = 0.0f;
    std::vector<engine::detail::CometDustLight> lights;
    // Find the sun with the largest irrradiance of light onto the comet
    // as function of the comet's position;
    // irradiance = sun's luminosity / square(distanceFromSun);
    Eigen::Vector3d sunPos(Eigen::Vector3d::Zero());
    for (const auto star : m_renderer.getNearStars())
    {
        if (star->getVisibility())
        {
            Eigen::Vector3d p = star->getPosition(now).offsetFromKm(observer.getPosition());
            Eigen::Vector3d fromSun = pos.cast<double>() - p;
            float distanceFromSun = static_cast<float>(fromSun.norm());
            if (distanceFromSun == 0.0f)
                continue;
            float irradiance = star->getBolometricLuminosity() / math::square(distanceFromSun);
            if (calibrated)
                lights.push_back({fromSun, star->getLuminosity()});

            if (irradiance > irradiance_max)
            {
                irradiance_max = irradiance;
                sunPos = p;
            }
        }
    }

    if (irradiance_max <= 0.0f)
        return;
    float fadeDistance = 1.0f / (CometTailAttenDistSol * std::sqrt(irradiance_max));
    float fadeFactor = 0.5f * (1.0f - std::tanh(fadeDistance - 1.0f / fadeDistance));
    if (fadeFactor == 0.0f)
        return;

    if (m_nextStream == m_streams.size())
        m_streams.push_back(createStream(BrightnessLocation));
    auto& stream = m_streams[m_nextStream];
    if (!stream.object.created())
        return;

    // direction to sun with dominant light irradiance:
    Eigen::Vector3f sunDir = (pos.cast<double>() - sunPos).cast<float>().normalized();

    float dustTailRadius = dustTailLength * 0.1f;

    Eigen::Vector3f origin = -sunDir * (body.getRadius() * 100);

    Eigen::Vector3f cometPoints[MaxCometTailPoints];
    for (int i = 0; i < nTailPoints; i++)
    {
        float alpha = static_cast<float>(i) / static_cast<float>(nTailPoints);
        alpha = alpha * alpha;
        cometPoints[i] = origin + sunDir * (dustTailLength * alpha);
    }

    // We need three axes to define the coordinate system for rendering the
    // comet. The first axis is the sun-to-comet direction, and the other
    // two are chose orthogonal to each other and the primary axis.
    Eigen::Vector3f v = (cometPoints[1] - cometPoints[0]).normalized();
    Eigen::Quaternionf q = body.getEclipticToEquatorial(now).cast<float>();
    Eigen::Vector3f u = v.unitOrthogonal();
    Eigen::Vector3f w = u.cross(v);

    double weightedLight = 0.0;
    double totalWeight = 0.0;
    float peak = 0.0f;
    for (int i = 0; i < nTailPoints; i++)
    {
        float brightness = 1.0f - static_cast<float>(i) / static_cast<float>(nTailPoints - 1);
        Eigen::Vector3f v0, v1;
        float w0, w1;
        // Special case for the first vertex in the comet tail
        if (i == 0)
        {
            v0 = cometPoints[1] - cometPoints[0];
            v0.normalize();
            v1 = v0;
            w0 = 1.0f;
            w1 = 0.0f;
        }
        else
        {
            v0 = cometPoints[i] - cometPoints[i - 1];
            float sectionLength = v0.norm();
            v0.normalize();

            if (i == nTailPoints - 1)
            {
                v1 = v0;
            }
            else
            {
                v1 = (cometPoints[i + 1] - cometPoints[i]).normalized();
                q.setFromTwoVectors(v0, v1);
                Eigen::Matrix3f rot = q.toRotationMatrix();
                u = rot * u;
                v = rot * v;
                w = rot * w;
            }
            float dr = dustTailRadius / static_cast<float>(nTailPoints) / sectionLength;
            w0 = std::atan(dr);
            float d = std::sqrt(1.0f + w0 * w0);
            w1 = 1.0f / d;
            w0 = w0 / d;
        }

        float t = static_cast<float>(i) / static_cast<float>(nTailPoints);
        float radius = t * dustTailRadius;
        double weight = t * t * (1.0 - t);
        for (int j = 0; j < nTailSlices; j++)
        {
            float theta = 2.0f * std::numbers::pi_v<float> * static_cast<float>(j) / static_cast<float>(nTailSlices);
            float s, c;
            math::sincos(theta, s, c);
            CometTailVertex& vtx = m_vertices[i * nTailSlices + j];
            // The tail widens along v, so its outward normal tilts toward the nucleus.
            Eigen::Vector3f normal = (u * (s * w1) + w * (c * w1) - v * w0).normalized();
            s *= radius;
            c *= radius;

            Eigen::Vector3f radial = u * s + w * c;
            vtx.point = cometPoints[i] + radial;
            Eigen::Vector3f direction = (pos + vtx.point).normalized();
            vtx.brightness = std::abs(direction.dot(normal)) * brightness;
            if (calibrated)
            {
                // Each vertex represents a wedge of dust. Its mean radius is
                // 2/3 of the rim radius. Use the same light for shading and flux.
                Eigen::Vector3d dust = (cometPoints[i] + (2.0f / 3.0f) * radial).cast<double>();
                float light = engine::detail::cometDustIrradiance(lights, pos.cast<double>(), dust);
                vtx.brightness *= light;
                peak = std::max(peak, vtx.brightness);
                double distance2 = (pos.cast<double>() + dust).squaredNorm();
                weightedLight += weight * light / std::max(distance2, 1.0);
                totalWeight += weight;
            }
        }
    }

    BuildIndexList(static_cast<ushort>(nTailPoints-1), static_cast<ushort>(nTailSlices), m_indices.get());
    int count = IndexListCapacity(nTailSlices, nTailPoints);

    Eigen::Vector3f tailColor = GetBodyFeaturesManager()->getCometTailColor(&body).linearize(gpu::sRGBRendering()).toVector3();
    if (calibrated)
    {
        if (peak <= 0.0f)
            return;

        // Integrate the shaded mesh in solid angle so its total light can be
        // matched to the filled tail without changing the local shading.
        double meshFlux = 0.0;
        Eigen::Vector3d position = pos.cast<double>();
        for (int i = 2; i < count; ++i)
        {
            const auto& a = m_vertices[m_indices[i - 2]];
            const auto& b = m_vertices[m_indices[i - 1]];
            const auto& c = m_vertices[m_indices[i]];
            meshFlux += engine::detail::cometTriangleFlux(
                position + a.point.cast<double>(), position + b.point.cast<double>(), position + c.point.cast<double>(),
                a.brightness, b.brightness, c.brightness);
        }
        if (meshFlux <= 0.0)
            return;
        // For axial distance L*t^2, radius R*t and brightness 1-t, the side-on
        // integral is pi*R*L times the integral of 2*t^2*(1-t) from 0 to 1.
        double referenceArea = std::numbers::pi * dustTailLength * dustTailRadius / 6.0;
        double referenceFlux = referenceArea * weightedLight / totalWeight;
        float projectionScale = static_cast<float>(referenceFlux / meshFlux);

        // Keep the blend factor in [0, 1] even for strong forward scattering.
        for (auto& vertex : std::span(m_vertices.get(), nTailPoints * nTailSlices))
            vertex.brightness /= peak;

        // Effective per-face scattering, including the low dust column density.
        // With both faces and the default tail color, target ~35 S10(V) at 1 degree
        // along Halley's tail from Earth on 1986-04-11 (Lamy et al. 1987, A&A 187, Fig. 4).
        constexpr float CometDustReflectance = 2.78e-9f;
        float radianceScale = engine::detail::reflectedRadianceScale(m_renderer.getLogicalPixelAngularWidth())
                              * peak * CometDustReflectance * projectionScale;
        tailColor *= radianceScale;
    }

    const Eigen::Matrix4f modelView = *m.modelview * math::translate(pos);
    const auto vertices = std::as_bytes(std::span(m_vertices.get(), nTailPoints * nTailSlices));
    const auto indices = std::as_bytes(std::span(m_indices.get(), count));
    if (pass)
    {
        CometParams params{ modelView, *m.projection, *m.projection * modelView, {} };
        params.colorFade << tailColor * m_renderer.getEffectiveCameraExposure(), fadeFactor;
        stream.uniform->setSubData(0, std::as_bytes(std::span{ &params, 1 }));
        stream.vertices->setSubData(0, vertices);
        stream.indices->setSubData(0, indices);
        stream.object.setCount(count);
        if (pass->setUniformBuffer(CometParams::Slot, *stream.uniform))
            static_cast<void>(pass->draw(stream.object));
        ++m_nextStream;
        return;
    }

    m_renderer.setPipelineState(ps);
    m_prog->use();
    m_prog->setMVPMatrices(*m.projection, modelView);
    m_prog->vec3Param("color") = tailColor;
    m_prog->floatParam("fadeFactor") = fadeFactor;

    stream.vertices->setData(vertices, gpu::Buffer::Usage::Stream);
    stream.indices->setData(indices, gpu::Buffer::Usage::Stream);

    gpu::setCulling(false);
    gpu::ImmediatePass(m_renderer.device()).draw(stream.object, { stream.object.primitive(), count });
    gpu::setCulling(true);
}

} // namespace celestia::render

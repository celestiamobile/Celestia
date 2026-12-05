// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "comet.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include <Eigen/Geometry>

#include <celengine/body.h>
#include <celengine/observer.h>
#include <celengine/star.h>
#include <celmath/mathlib.h>
#include <celmath/geomutil.h>
#include <celrender/comettail.h>

#include "mesh.h"
#include "rendertarget.h"
#include "texture.h"
#include "bodyparameters.h"

namespace celestia::render::webgpu
{

struct CometRenderer::Impl
{
    explicit Impl(Context& context) : context(context), pipeline(context) {}
    Context& context;
    LitMeshPipeline pipeline;
    CometTailGeometry geometry;
    std::unique_ptr<Texture2D> white;
    std::uint32_t samples{ 0 };
    wgpu::TextureFormat format{ wgpu::TextureFormat::Undefined };
};

CometRenderer::CometRenderer(Context& context) : m_impl(std::make_unique<Impl>(context)) {}
CometRenderer::~CometRenderer() = default;

bool
CometRenderer::draw(const Observer& observer, const Body& body, std::span<const Star* const> stars,
                     float tailLength, float discSizeInPixels, const RenderTarget& target,
                     const EllipsoidRenderer::DepthInterval& interval,
                     const wgpu::RenderPassEncoder& pass, std::string& error)
{
    error.clear();
    if (!std::isfinite(tailLength) || tailLength <= 0 ||
        !std::isfinite(discSizeInPixels) || discSizeInPixels <= 0)
    {
        error = "Invalid WebGPU comet tail dimensions.";
        return false;
    }
    Eigen::Vector3d position = body.getPosition(observer.getTime()).offsetFromKm(observer.getPosition());
    Eigen::Vector3d antiSolar = Eigen::Vector3d::Zero();
    float irradiance = 0;
    for (const auto* star : stars)
    {
        if (!star->getVisibility())
            continue;
        Eigen::Vector3d relative = body.getPosition(observer.getTime())
            .offsetFromKm(star->getPosition(observer.getTime()));
        float flux = star->getBolometricLuminosity() / static_cast<float>(relative.squaredNorm());
        if (std::isfinite(flux) && flux > irradiance)
        {
            irradiance = flux;
            antiSolar = relative;
        }
    }
    float fade = cometTailFade(irradiance);
    if (fade == 0)
        return true;
    auto& impl = *m_impl;
    if (impl.white == nullptr)
    {
        const std::array<unsigned char, 4> white{ 255, 255, 255, 255 };
        impl.white = Texture2D::create(impl.context, 1, 1, std::as_bytes(std::span(white)), {}, error);
        if (impl.white == nullptr)
            return false;
    }
    if (impl.samples != target.samples() || impl.format != target.format())
    {
        LitMeshPipeline::Options options;
        options.colorFormat = target.format();
        options.samples = target.samples();
        options.blend = LitMeshPipeline::Options::Blend::Additive;
        options.depthWrite = false;
        options.cullMode = wgpu::CullMode::None;
        if (!impl.pipeline.initialize(options, error))
            return false;
        impl.samples = target.samples();
        impl.format = target.format();
    }
    impl.geometry.compute(antiSolar.normalized().cast<float>(), body.getRadius(), tailLength, discSizeInPixels);
    Eigen::Vector3f viewDirection = position.normalized().cast<float>();
    auto color = GetBodyFeaturesManager()->getCometTailColor(&body);
    std::vector<MeshVertex> vertices;
    vertices.reserve(impl.geometry.vertices.size());
    for (const auto& source : impl.geometry.vertices)
    {
        Eigen::Vector3f point = source.point / tailLength;
        float shade = std::abs(viewDirection.dot(source.normal) * source.brightness * fade);
        vertices.push_back({ { point.x(), point.y(), point.z() }, { 0, 0, 1 }, { 0, 0 },
                            { color.red(), color.green(), color.blue(), shade } });
    }
    std::vector<std::uint32_t> indices;
    const auto& strip = impl.geometry.indices;
    indices.reserve((strip.size() - 2) * 3);
    for (std::size_t i = 2; i < strip.size(); ++i)
    {
        auto a = strip[i - 2], b = strip[i - 1], c = strip[i];
        if (a == b || a == c || b == c)
            continue;
        if (i % 2 != 0)
            std::swap(a, b);
        indices.insert(indices.end(), { a, b, c });
    }
    auto mesh = Mesh::create(impl.context, vertices, indices, error);
    if (mesh == nullptr)
        return false;
    LitMeshPipeline::Parameters parameters;
    if (!objectParameters(observer, position, tailLength, Eigen::Matrix3f::Identity(), Eigen::Vector3f::Ones(),
                           interval, static_cast<float>(target.width()) / target.height(), parameters, error))
        return false;
    parameters.ambientLight = 1;
    parameters.lightColor = { 0, 0, 0 };
    return impl.pipeline.draw(pass, *mesh, *impl.white, parameters, error);
}

} // namespace celestia::render::webgpu

// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "rings.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>
#include <utility>

#include <Eigen/Geometry>

#include <celengine/body.h>
#include <celengine/observer.h>

#include "bodyparameters.h"
#include "context.h"
#include "mesh.h"
#include "rendertarget.h"
#include "texturecache.h"
#include "texture.h"

namespace celestia::render::webgpu
{

struct RingRenderer::Impl
{
    Impl(Context& context, std::shared_ptr<TextureCache> cache) :
        context(context), pipeline(context), textures(std::move(cache)) {}

    bool initialize(const RenderTarget& target, std::string& error)
    {
        if (mesh == nullptr)
        {
            constexpr unsigned int Segments = 2048;
            std::vector<MeshVertex> vertices;
            std::vector<std::uint32_t> indices;
            vertices.reserve((Segments + 1) * 2);
            indices.reserve(Segments * 6);
            for (unsigned int i = 0; i <= Segments; ++i)
            {
                double angle = 2.0 * std::numbers::pi * i / Segments;
                for (auto edge : { 0.0f, 1.0f })
                    vertices.push_back({ { static_cast<float>(std::cos(angle)), 0,
                                          static_cast<float>(std::sin(angle)) },
                                        { 0, 1, 0 }, { edge, 0 } });
                if (i < Segments)
                {
                    auto j = i * 2;
                    indices.insert(indices.end(), { j, j + 1, j + 2, j + 1, j + 3, j + 2 });
                }
            }
            mesh = Mesh::create(context, vertices, indices, error);
            if (mesh == nullptr)
                return false;
        }
        if (samples != target.samples() || format != target.format())
        {
            LitMeshPipeline::Options options;
            options.colorFormat = target.format();
            options.samples = target.samples();
            options.blend = LitMeshPipeline::Options::Blend::Alpha;
            options.depthWrite = false;
            options.cullMode = wgpu::CullMode::None;
            if (!pipeline.initialize(options, error))
                return false;
            samples = target.samples();
            format = target.format();
        }
        return true;
    }

    Context& context;
    LitMeshPipeline pipeline;
    std::shared_ptr<TextureCache> textures;
    std::unique_ptr<Mesh> mesh;
    std::uint32_t samples{ 0 };
    wgpu::TextureFormat format{ wgpu::TextureFormat::Undefined };
};

RingRenderer::RingRenderer(Context& context, std::shared_ptr<TextureCache> textures) :
    m_impl(std::make_unique<Impl>(context, std::move(textures))) {}
RingRenderer::~RingRenderer() = default;

bool
RingRenderer::draw(const Observer& observer, const Body& body, const engine::TexturePaths& paths,
                    const RenderTarget& target, const EllipsoidRenderer::DepthInterval& interval,
                    const wgpu::RenderPassEncoder& pass, Half half, float splitRadiusKm, std::string& error,
                    const ScatteringParameters* scattering, const EclipseShadows* eclipses,
                    bool ringShadows, const BodyLighting* lighting)
{
    error.clear();
    const auto* rings = GetBodyFeaturesManager()->getRings(&body);
    if (rings == nullptr)
        return true;
    double radius = body.getRadius();
    if (!std::isfinite(rings->innerRadius) || !std::isfinite(rings->outerRadius) ||
        rings->innerRadius <= 0 || rings->outerRadius <= rings->innerRadius)
    {
        error = "Invalid WebGPU ring radii.";
        return false;
    }
    auto& impl = *m_impl;
    LitMeshPipeline::Parameters parameters;
    float aspect = static_cast<float>(target.width()) / static_cast<float>(target.height());
    if (!bodyParameters(observer, body, true, interval, aspect, parameters, error, lighting) ||
        !impl.initialize(target, error))
        return false;
    if (scattering != nullptr)
        parameters.atmosphere = *scattering;
    if (eclipses != nullptr)
        parameters.eclipses = *eclipses;
    auto axes = (body.getSemiAxes() / radius).eval();
    for (unsigned int column = 0; column < 3; ++column)
    {
        for (unsigned int row = 0; row < 4; ++row)
        {
            auto index = column * 4 + row;
            parameters.clipFromModel[index] /= axes[column];
            parameters.viewFromModel[index] /= axes[column];
            parameters.normalFromModel[index] *= axes[column];
        }
        parameters.planetAxes[column] = axes[column];
    }
    Eigen::Map<const Eigen::Matrix4f> view(parameters.viewFromModel.data());
    Eigen::Vector3f lightView(parameters.lightDirection.data());
    Eigen::Vector3f lightModel = view.topLeftCorner<3, 3>().transpose() * lightView;
    Eigen::Vector3f eye = -view.topLeftCorner<3, 3>().transpose() * view.topRightCorner<3, 1>();
    std::copy_n(lightModel.data(), 3, parameters.lightModel.begin());
    for (unsigned int i = 0; i < parameters.additionalLightCount; ++i)
    {
        auto& source = parameters.additionalLights[i];
        lightModel = view.topLeftCorner<3, 3>().transpose() * Eigen::Vector3f(source.direction.data());
        std::copy_n(lightModel.data(), 3, source.modelDirection.begin());
    }
    std::copy_n(eye.data(), 3, parameters.eyeModel.begin());
    parameters.lighting = LitMeshPipeline::Parameters::Lighting::Rings;
    parameters.ringRadii = { static_cast<float>(rings->innerRadius / radius),
                             static_cast<float>(rings->outerRadius / radius) };
    parameters.ringHalf = half == Half::All ? 0.0f : half == Half::Near ? 1.0f : -1.0f;
    parameters.ringSplitRadius = half == Half::All ? 1.0f : static_cast<float>(splitRadiusKm / radius);
    const auto color = rings->color.linearize(impl.context.linearRendering());
    parameters.diffuseColor = { color.red(), color.green(), color.blue(), color.alpha() };
    const auto* texture = impl.textures->find(paths, rings->texture, true, error, true);
    if (texture != nullptr && texture->pending())
        return true;
    if (texture != nullptr && texture->virtualMapping() != nullptr)
    {
        if (!impl.textures->prepareRegion(*texture, { 0, 0, 1, 0 }, target.width(), 1, error))
            return false;
    }
    LitMeshPipeline::Maps maps;
    if (ringShadows && !ringShadowParameters(observer, body, paths, *impl.textures, target, interval, parameters, maps, error))
        return false;
    // Keep ring shadows on the intervening air, but not on the ring plane itself.
    parameters.ringShadow.geometry[2] = 0;
    return texture != nullptr &&
        impl.pipeline.draw(pass, *impl.mesh, *texture, parameters, error, std::nullopt, &maps);
}

} // namespace celestia::render::webgpu

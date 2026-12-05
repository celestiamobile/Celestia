// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "ellipsoid.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <vector>

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <celengine/body.h>
#include <celengine/atmosphere.h>
#include <celengine/observer.h>
#include <celengine/spheremesh.h>
#include <celengine/star.h>
#include <celengine/starcolors.h>
#include <celephem/rotation.h>
#include <celengine/surface.h>
#include <celengine/texmanager.h>
#include <celmath/geomutil.h>
#include <celmodel/mesh.h>
#include <celrender/legacyatmosphere.h>
#include <celutil/flag.h>
#include <celutil/filetype.h>

#include "context.h"
#include "bodyparameters.h"
#include "engineuploads.h"
#include "mesh.h"
#include "rendertarget.h"
#include "texture.h"
#include "texturecache.h"

namespace celestia::render::webgpu
{

struct EllipsoidRenderer::Impl
{
    Impl(Context& value, std::shared_ptr<TextureCache> cache) :
        context(value), pipeline(value), clouds(value), insideClouds(value), legacySky(value),
        textures(std::move(cache)) {}

    bool initialize(const RenderTarget& target, std::string& error)
    {
        if (sphere == nullptr)
        {
            SphereMeshParameters parameters{};
            parameters.size = Eigen::Vector3f::Ones();
            parameters.offset = Eigen::Vector3f::Zero();
            SphereMesh source(Eigen::Vector3f::Ones(), 65, 128, parameters);
            sphere = uploadTriangleMesh(context, source.convertToMesh(), error);
            if (sphere == nullptr)
                return false;
        }
        if (samples != target.samples() || format != target.format())
        {
            LitMeshPipeline::Options options;
            options.colorFormat = target.format();
            options.samples = target.samples();
            if (!pipeline.initialize(options, error))
                return false;
            options.blend = LitMeshPipeline::Options::Blend::Alpha;
            options.depthWrite = false;
            if (!clouds.initialize(options, error))
                return false;
            options.cullMode = wgpu::CullMode::Front;
            if (!insideClouds.initialize(options, error))
                return false;
            options.cullMode = wgpu::CullMode::None;
            options.blend = LitMeshPipeline::Options::Blend::Premultiplied;
            if (!legacySky.initialize(options, error))
                return false;
            samples = target.samples();
            format = target.format();
        }
        return true;
    }

    bool prepareTextures(const RenderTarget& target, const LitMeshPipeline::Parameters& parameters,
                         const Texture2D& diffuse, const LitMeshPipeline::Maps& maps, std::string& error)
    {
        for (const auto* texture : { &diffuse, maps.normal, maps.specular, maps.emissive, maps.overlay })
            if (texture != nullptr && !textures->prepare(*texture, parameters.clipFromModel,
                parameters.viewFromModel, parameters.uvTransform, target.width(), target.height(), error))
                return false;
        if (maps.cloudShadow != nullptr)
        {
            auto transform = parameters.uvTransform;
            transform[2] += parameters.cloudShadowOffset;
            if (!textures->prepare(*maps.cloudShadow, parameters.clipFromModel, parameters.viewFromModel,
                                   transform, target.width(), target.height(), error))
                return false;
        }
        return true;
    }

    Context& context;
    LitMeshPipeline pipeline;
    LitMeshPipeline clouds;
    LitMeshPipeline insideClouds;
    LitMeshPipeline legacySky;
    LegacyAtmosphereGeometry legacyGeometry;
    std::unique_ptr<Mesh> sphere;
    std::shared_ptr<TextureCache> textures;
    std::uint32_t samples{ 0 };
    wgpu::TextureFormat format{ wgpu::TextureFormat::Undefined };
};

EllipsoidRenderer::EllipsoidRenderer(Context& context) :
    EllipsoidRenderer(context, std::make_shared<TextureCache>(context)) {}
EllipsoidRenderer::EllipsoidRenderer(Context& context, std::shared_ptr<TextureCache> textures) :
    m_impl(std::make_unique<Impl>(context, std::move(textures))) {}
EllipsoidRenderer::~EllipsoidRenderer() = default;

bool
EllipsoidRenderer::drawStar(const Observer& observer, const Star& star, const engine::TexturePaths& paths,
                            const RenderTarget& target, const DepthInterval& interval,
                            const wgpu::RenderPassEncoder& pass, std::string& error)
{
    error.clear();
    if (star.getGeometry() != engine::GeometryHandle::Invalid)
    {
        error = "The WebGPU stellar ellipsoid pass does not support model geometry.";
        return false;
    }
    LitMeshPipeline::Parameters parameters;
    Eigen::Vector3d relative = star.getPosition(observer.getTime()).offsetFromKm(observer.getPosition());
    Eigen::Matrix3f rotation = star.getRotationModel()->orientationAtTime(observer.getTime())
        .conjugate().cast<float>().toRotationMatrix();
    if (!objectParameters(observer, relative, star.getRadius(), rotation, star.getEllipsoidSemiAxes(),
                           interval, static_cast<float>(target.width()) / target.height(), parameters, error))
        return false;
    auto& impl = *m_impl;
    if (!impl.initialize(target, error))
        return false;
    const auto* texture = impl.textures->find(paths, star.getTexture(), true, error);
    if (texture == nullptr)
        return false;
    if (star.getTexture() == util::TextureHandle::Invalid || texture->pending())
    {
        ColorTemperatureTable colors(ColorTableType::SunWhite);
        auto color = colors.lookupColor(star.getTemperature()).linearize(impl.context.linearRendering());
        parameters.diffuseColor = { color.red(), color.green(), color.blue(), 1 };
    }
    parameters.lighting = LitMeshPipeline::Parameters::Lighting::Star;
    if (!impl.prepareTextures(target, parameters, *texture, {}, error))
        return false;
    return impl.pipeline.draw(pass, *impl.sphere, *texture, parameters, error);
}

bool
EllipsoidRenderer::draw(const Observer& observer, const Body& body, const engine::TexturePaths& paths,
                         const RenderTarget& target, const DepthInterval& interval,
                         const wgpu::RenderPassEncoder& pass, std::string& error, bool cloudShadows,
                         const EclipseShadows* eclipses, bool ringShadows, const BodyLighting* lighting,
                         bool nightMaps)
{
    error.clear();
    if (!body.hasVisibleGeometry() || !body.extant(observer.getTime()))
        return true;
    if (body.getGeometry() != engine::GeometryHandle::Invalid)
    {
        error = "The experimental WebGPU ellipsoid pass does not yet support model geometry.";
        return false;
    }
    LitMeshPipeline::Parameters parameters;
    float aspect = static_cast<float>(target.width()) / static_cast<float>(target.height());
    if (!bodyParameters(observer, body, true, interval, aspect, parameters, error, lighting))
    {
        return false;
    }
    auto& impl = *m_impl;
    if (eclipses != nullptr)
        parameters.eclipses = *eclipses;
    if (!impl.initialize(target, error))
        return false;
    const auto& surface = bodySurface(observer, body);
    bool textured = util::is_set(surface.appearanceFlags, ::Surface::Flags::ApplyBaseTexture) &&
                    surface.baseTexture != util::TextureHandle::Invalid;
    const auto* texture = impl.textures->find(paths,
        textured ? surface.baseTexture : util::TextureHandle::Invalid, true, error);
    if (texture == nullptr)
        return false;
    if (!textured || texture->pending() || util::is_set(surface.appearanceFlags, ::Surface::Flags::BlendTexture))
    {
        const auto color = surface.color.linearize(impl.context.linearRendering());
        parameters.diffuseColor = { color.red(), color.green(), color.blue(), 1 };
    }
    parameters.lunarLambert = surface.lunarLambert;
    if (util::is_set(surface.appearanceFlags, ::Surface::Flags::Emissive))
    {
        parameters.ambientLight = 1.0f;
        parameters.lightColor = { 0, 0, 0 };
        parameters.additionalLightCount = 0;
    }
    LitMeshPipeline::Maps maps;
    if (ringShadows && !ringShadowParameters(observer, body, paths, *impl.textures, target, interval, parameters, maps, error))
        return false;
    const auto* atmosphere = GetBodyFeaturesManager()->getAtmosphere(&body);
    if (cloudShadows && atmosphere != nullptr && atmosphere->cloudShadowDepth > 0 &&
        atmosphere->cloudTexture != util::TextureHandle::Invalid &&
        !util::is_set(surface.appearanceFlags, ::Surface::Flags::Emissive))
    {
        maps.cloudShadow = impl.textures->find(paths, atmosphere->cloudTexture, true, error);
        if (maps.cloudShadow == nullptr)
            return false;
        if (maps.cloudShadow->pending())
            maps.cloudShadow = nullptr;
        double offset = observer.getTime() * atmosphere->cloudSpeed * 0.5 * std::numbers::inv_pi;
        parameters.cloudShadowOffset = static_cast<float>(-(offset - std::floor(offset)));
    }
    auto findMap = [&](::Surface::Flags flag, util::TextureHandle handle, const Texture2D*& result)
    {
        if (!util::is_set(surface.appearanceFlags, flag) || handle == util::TextureHandle::Invalid)
            return true;
        result = impl.textures->find(paths, handle, true, error);
        if (result == nullptr)
            return false;
        if (result->pending())
            result = nullptr;
        return true;
    };
    if (!findMap(::Surface::Flags::ApplyBumpMap, surface.bumpTexture, maps.normal) ||
        (nightMaps && !findMap(::Surface::Flags::ApplyNightMap, surface.nightTexture, maps.emissive)) ||
        !findMap(::Surface::Flags::ApplySpecularityMap, surface.specularTexture, maps.specular) ||
        !findMap(::Surface::Flags::ApplyOverlay, surface.overlayTexture, maps.overlay))
        return false;
    if (maps.normal != nullptr)
        maps.normalInAlphaGreen = maps.normal->normalInAlphaGreen();
    if (maps.emissive != nullptr)
    {
        parameters.emissiveColor = { 1, 1, 1 };
        parameters.nightMap = true;
    }
    if (util::is_set(surface.appearanceFlags, ::Surface::Flags::SpecularReflection))
    {
        const auto color = surface.specularColor.linearize(impl.context.linearRendering());
        parameters.specularColor = { color.red(), color.green(), color.blue() };
        parameters.specularPower = surface.specularPower;
        maps.specularInDiffuseAlpha = textured && maps.specular == nullptr &&
            !util::is_set(surface.appearanceFlags, ::Surface::Flags::SeparateSpecularMap);
    }
    if (!impl.prepareTextures(target, parameters, *texture, maps, error))
        return false;
    return impl.pipeline.draw(pass, *impl.sphere, *texture, parameters, error, std::nullopt, &maps);
}

bool
EllipsoidRenderer::drawClouds(const Observer& observer, const Body& body, const engine::TexturePaths& paths,
                               const RenderTarget& target, const DepthInterval& interval,
                               const wgpu::RenderPassEncoder& pass, std::string& error,
                               const ScatteringParameters* scattering, const EclipseShadows* eclipses,
                               bool ringShadows, const BodyLighting* lighting)
{
    error.clear();
    const auto* atmosphere = GetBodyFeaturesManager()->getAtmosphere(&body);
    if (atmosphere == nullptr || atmosphere->cloudTexture == util::TextureHandle::Invalid)
        return true;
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
    float scale = 1.0f + atmosphere->cloudHeight / body.getRadius();
    if (!std::isfinite(scale) || scale < 1.0f || !std::isfinite(atmosphere->cloudSpeed))
    {
        error = "Invalid WebGPU cloud height or rotation speed.";
        return false;
    }
    for (unsigned int column = 0; column < 3; ++column)
    {
        for (unsigned int row = 0; row < 4; ++row)
        {
            auto index = column * 4 + row;
            parameters.clipFromModel[index] *= scale;
            parameters.viewFromModel[index] *= scale;
            parameters.normalFromModel[index] /= scale;
        }
    }
    double offset = observer.getTime() * atmosphere->cloudSpeed * 0.5 * std::numbers::inv_pi;
    parameters.uvTransform[2] = static_cast<float>(-(offset - std::floor(offset)));
    parameters.cloudHorizon = std::sqrt(std::max(0.0f, 1.0f - 1.0f / (scale * scale)));
    parameters.lighting = LitMeshPipeline::Parameters::Lighting::Clouds;
    if (util::is_set(body.getSurface().appearanceFlags, ::Surface::Flags::Emissive))
    {
        parameters.ambientLight = 1.0f;
        parameters.lightColor = { 0, 0, 0 };
        parameters.additionalLightCount = 0;
    }
    auto* texture = impl.textures->find(paths, atmosphere->cloudTexture, true, error);
    if (texture == nullptr)
        return false;
    if (texture->pending())
        return true;
    LitMeshPipeline::Maps maps;
    if (ringShadows && !ringShadowParameters(observer, body, paths, *impl.textures, target, interval, parameters, maps, error))
        return false;
    if (atmosphere->cloudNormalMap != util::TextureHandle::Invalid)
    {
        maps.normal = impl.textures->find(paths, atmosphere->cloudNormalMap, true, error);
        if (maps.normal == nullptr)
            return false;
        if (maps.normal->pending())
            maps.normal = nullptr;
        else
            maps.normalInAlphaGreen = maps.normal->normalInAlphaGreen();
    }
    if (!impl.prepareTextures(target, parameters, *texture, maps, error))
        return false;
    Eigen::Map<const Eigen::Matrix4f> view(parameters.viewFromModel.data());
    Eigen::Vector3f eye = (view.inverse() * Eigen::Vector4f(0, 0, 0, 1)).head<3>();
    auto& pipeline = eye.squaredNorm() < 1.0f ? impl.insideClouds : impl.clouds;
    return pipeline.draw(pass, *impl.sphere, *texture, parameters, error, std::nullopt, &maps);
}

bool
EllipsoidRenderer::drawLegacyAtmosphere(const Observer& observer, const Body& body,
                                        const engine::TexturePaths& paths, const RenderTarget& target,
                                        const DepthInterval& interval, const wgpu::RenderPassEncoder& pass,
                                        std::string& error, const BodyLighting* lighting)
{
    error.clear();
    const auto* atmosphere = GetBodyFeaturesManager()->getAtmosphere(&body);
    if (atmosphere == nullptr || atmosphere->mieScaleHeight > 0 || atmosphere->height <= 0)
        return true;
    double radius = body.getRadius();
    Eigen::Vector3d relative = body.getPosition(observer.getTime()).offsetFromKm(observer.getPosition());
    auto orientation = body.getOrientation(observer.getTime()).cast<float>();
    Eigen::Vector3f eyeBody = orientation * relative.cast<float>();
    if ((eyeBody.cwiseQuotient(body.getSemiAxes())).squaredNorm() <= 1)
        return true;
    float pixelSize = 2.0f * std::tan(observer.getFOV() * 0.5f) / target.height();
    float thickness = relative.norm() > radius
        ? atmosphere->height / ((relative.norm() - radius) * pixelSize) : 1000;
    if (thickness <= 2)
        return true;
    auto& impl = *m_impl;
    LitMeshPipeline::Parameters parameters;
    float aspect = static_cast<float>(target.width()) / static_cast<float>(target.height());
    if (!bodyParameters(observer, body, true, interval, aspect, parameters, error, lighting) ||
        !impl.initialize(target, error))
        return false;
    auto normalized = *atmosphere;
    normalized.height /= radius;
    Eigen::Vector3f lightView(parameters.lightDirection.data());
    Eigen::Vector3f light = observer.getOrientationf().conjugate() * lightView;
    bool lit = !util::is_set(body.getSurface().appearanceFlags, ::Surface::Flags::Emissive);
    impl.legacyGeometry.compute(normalized, true, (relative / radius).cast<float>(), orientation,
        body.getSemiAxes() / radius, light, std::min(thickness, 1000.0f), lit, impl.context.linearRendering());
    const auto& source = impl.legacyGeometry;
    std::vector<MeshVertex> vertices;
    vertices.reserve(source.vertices.size());
    for (const auto& vertex : source.vertices)
    {
        vertices.push_back({ vertex.position, { 0, 0, 1 }, { 0, 0 },
            { vertex.color[0] / 255.0f, vertex.color[1] / 255.0f,
              vertex.color[2] / 255.0f, vertex.color[3] / 255.0f } });
    }
    std::vector<std::uint32_t> indices;
    for (std::size_t i = 2; i < source.indices.size(); ++i)
    {
        std::uint32_t a = source.indices[i - 2];
        std::uint32_t b = source.indices[i - 1];
        std::uint32_t c = source.indices[i];
        if (a == b || a == c || b == c)
            continue;
        if (i % 2 != 0)
            std::swap(a, b);
        indices.insert(indices.end(), { a, b, c });
    }
    auto mesh = Mesh::create(impl.context, vertices, indices, error);
    if (mesh == nullptr)
        return false;
    const auto* white = impl.textures->find(paths, util::TextureHandle::Invalid, true, error);
    if (white == nullptr)
        return false;
    Eigen::Matrix4f view = Eigen::Matrix4f::Identity();
    view.topLeftCorner<3, 3>() = observer.getOrientationf().toRotationMatrix();
    Eigen::Matrix4f clip = math::Perspective(math::radToDeg(observer.getFOV()), aspect,
        static_cast<float>(interval.nearPlaneKm / radius),
        static_cast<float>(interval.farPlaneKm / radius)) * view;
    std::copy_n(clip.data(), 16, parameters.clipFromModel.begin());
    std::copy_n(view.data(), 16, parameters.viewFromModel.begin());
    parameters.ambientLight = 1;
    parameters.lightColor = { 0, 0, 0 };
    parameters.additionalLightCount = 0;
    return impl.legacySky.draw(pass, *mesh, *white, parameters, error);
}

bool
EllipsoidRenderer::render(const Observer& observer, const Body& body, const engine::TexturePaths& paths,
                           RenderTarget& target, std::string& error)
{
    Eigen::Vector3d relative = body.getPosition(observer.getTime()).offsetFromKm(observer.getPosition());
    double depth = -(observer.getOrientation() * relative).z();
    double radius = body.getRadius();
    double near = std::max(0.001 * radius, depth - 1.1 * radius);
    DepthInterval interval{ near, std::max(near + radius, depth + 1.1 * radius) };
    auto encoder = m_impl->context.device().CreateCommandEncoder();
    auto pass = target.beginPass(encoder, {}, false);
    bool success = draw(observer, body, paths, target, interval, pass, error);
    pass.End();
    if (!success)
        return false;
    auto commands = encoder.Finish();
    m_impl->context.queue().Submit(1, &commands);
    return true;
}

} // namespace celestia::render::webgpu

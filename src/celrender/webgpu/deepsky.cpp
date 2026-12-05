// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "deepsky.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <unordered_map>
#include <vector>

#include <Eigen/Geometry>

#include <celastro/astro.h>
#include <celengine/dsodb.h>
#include <celengine/dsophotometry.h>
#include <celengine/galaxy.h>
#include <celengine/galaxyform.h>
#include <celengine/globular.h>
#include <celengine/nebula.h>
#include <celengine/observer.h>
#include <celmath/frustum.h>
#include <celmath/geomutil.h>
#include <celrender/galaxydata.h>
#include <celrender/globulardata.h>
#include <celutil/color.h>

#include "context.h"
#include "rendertarget.h"
#include "sprites.h"
#include "texture.h"

namespace celestia::render::webgpu
{

struct DeepSky::Impl : engine::DSOHandler
{
    struct Object
    {
        const DeepSkyObject* source;
        Eigen::Vector3f relative;
        double surfaceDistance;
    };

    struct GlobularResources
    {
        GlobularFormData form;
        std::unique_ptr<SpriteBatch> stars;
        std::unique_ptr<SpriteBatch> center;
        std::unique_ptr<Texture2D> cloud;
    };

    explicit Impl(Context& value) : context(value), pipeline(value) {}

    void process(const std::unique_ptr<DeepSkyObject>& object, double distance, float irradiance) override
    {
        auto type = object->getObjType();
        if (!object->isVisible() || distance > options.distanceLimit)
            return;
        Eigen::Vector3f relative = (object->getPosition() - position).cast<float>();
        if (frustum.testSphere(orientation * relative, object->getBoundingSphereRadius()) ==
            math::FrustumAspect::Outside)
            return;
        if (collectLabels)
            labels.push_back({ object.get(), relative, distance, irradiance });
        if (!((type == DeepSkyObjectType::Galaxy && options.showGalaxies) ||
              (type == DeepSkyObjectType::Globular && options.showGlobulars) ||
              (type == DeepSkyObjectType::Nebula && options.showNebulae)))
            return;
        auto& selected = type == DeepSkyObjectType::Galaxy ? galaxies :
            type == DeepSkyObjectType::Globular ? globulars : nebulae;
        selected.push_back({ object.get(), relative, distance });
    }

    template<typename Evaluate>
    std::unique_ptr<Texture2D> createMask(unsigned int size, Evaluate evaluate, std::string& error)
    {
        std::vector<std::byte> texels(size * size * 4, std::byte{ 255 });
        for (unsigned int y = 0; y < size; ++y)
            for (unsigned int x = 0; x < size; ++x)
                evaluate(2.0f * (x + 0.5f) / size - 1, 2.0f * (y + 0.5f) / size - 1,
                         texels.data() + (y * size + x) * 4 + 3);
        Texture2D::Options textureOptions;
        textureOptions.sRGB = false;
        textureOptions.addressU = textureOptions.addressV = wgpu::AddressMode::ClampToEdge;
        return Texture2D::create(context, size, size, texels, textureOptions, error);
    }

    bool initialize(const RenderTarget& target, std::string& error)
    {
        if (mask == nullptr)
        {
            std::vector<std::byte> texels(128 * 128 * 4, std::byte{ 255 });
            for (unsigned int y = 0; y < 128; ++y)
            {
                for (unsigned int x = 0; x < 128; ++x)
                    galaxyTextureEval(2.0f * (x + 0.5f) / 128 - 1, 2.0f * (y + 0.5f) / 128 - 1,
                                       texels.data() + (y * 128 + x) * 4 + 3);
            }
            Texture2D::Options textureOptions;
            textureOptions.sRGB = false;
            textureOptions.addressU = textureOptions.addressV = wgpu::AddressMode::ClampToEdge;
            mask = Texture2D::create(context, 128, 128, texels, textureOptions, error);
            if (mask == nullptr)
                return false;
            for (unsigned int i = 0; i < colors.size(); ++i)
            {
                std::array<std::byte, 4> rgba;
                galaxyColorTextureEval(2.0f * (i + 0.5f) / 256 - 1, 0, rgba.data());
                for (unsigned int channel = 0; channel < 3; ++channel)
                {
                    float value = std::to_integer<unsigned int>(rgba[channel]) / 255.0f;
                    colors[i][channel] = context.linearRendering() ? Color::linearizeScalar(value) : value;
                }
            }
        }
        if (samples != target.samples() || format != target.format())
        {
            SpritePipeline::Options pipelineOptions;
            pipelineOptions.samples = target.samples();
            pipelineOptions.colorFormat = target.format();
            if (!pipeline.initialize(pipelineOptions, error))
                return false;
            samples = target.samples();
            format = target.format();
        }
        return true;
    }

    const SpriteBatch* findForm(int id, std::string& error)
    {
        if (auto found = forms.find(id); found != forms.end())
            return found->second.get();
        auto* manager = engine::GalacticFormManager::get();
        const auto* form = id >= 0 && id < manager->getCount() ? manager->getForm(id) : nullptr;
        if (form == nullptr || form->blobs.empty())
        {
            error = "Could not load the WebGPU galaxy form.";
            return nullptr;
        }
        auto source = buildGalaxySprites(*form);
        std::vector<SpriteInstance> instances;
        instances.reserve(source.size());
        for (const auto& blob : source)
        {
            float coordinate = std::clamp(blob.colorIndex * (256.0f / 255.0f) - 0.5f, 0.0f, 255.0f);
            auto first = static_cast<unsigned int>(coordinate);
            auto second = std::min(first + 1, 255u);
            float fraction = coordinate - first;
            std::array<float, 4> color;
            for (unsigned int channel = 0; channel < 3; ++channel)
                color[channel] = std::lerp(colors[first][channel], colors[second][channel], fraction);
            color[3] = blob.brightness / 255.0f;
            instances.push_back({
                { blob.position[0] / 32767.0f, blob.position[1] / 32767.0f, blob.position[2] / 32767.0f },
                blob.size / 65535.0f, color });
        }
        auto uploaded = SpriteBatch::create(context, instances, error);
        if (uploaded == nullptr)
            return nullptr;
        return forms.emplace(id, std::move(uploaded)).first->second.get();
    }

    const GlobularResources* findGlobular(int id, std::string& error)
    {
        if (id < 0 || id >= Globular::GlobularBuckets)
        {
            error = "Invalid WebGPU globular concentration bin.";
            return nullptr;
        }
        auto& cached = globularForms[id];
        if (cached != nullptr)
            return cached.get();
        if (globularMask == nullptr)
        {
            globularMask = createMask(128, globularStarTextureEval, error);
            if (globularMask == nullptr)
                return nullptr;
            for (unsigned int i = 0; i < globularColors.size(); ++i)
            {
                std::array<std::byte, 4> rgba;
                globularColorTextureEval(2.0f * (i + 0.5f) / 256 - 1, 0, rgba.data());
                for (unsigned int channel = 0; channel < 3; ++channel)
                {
                    float value = std::to_integer<unsigned int>(rgba[channel]) / 255.0f;
                    globularColors[i][channel] = context.linearRendering() ? Color::linearizeScalar(value) : value;
                }
            }
        }
        auto result = std::make_unique<GlobularResources>();
        float concentration = Globular::MinC + (id + 0.5f) * Globular::BinWidth;
        float ratio = std::pow(10.0f, concentration);
        buildGlobularForm(result->form, concentration);
        result->cloud = createMask(512, [ratio](float u, float v, std::byte* pixel)
            { globularCenterTextureEval(u, v, ratio, pixel); }, error);
        if (result->cloud == nullptr)
            return nullptr;
        std::vector<SpriteInstance> instances;
        instances.reserve(result->form.gblobs.size());
        float size = 0.5f;
        std::size_t next = 128;
        for (std::size_t i = 0; i < result->form.gblobs.size(); ++i)
        {
            if ((i & next) != 0)
            {
                next <<= 1;
                size *= GlobularSpriteScale;
            }
            const auto& blob = result->form.gblobs[i];
            unsigned int index = next < 256 ? 255 : blob.colorIndex;
            float coordinate = std::clamp(index * (256.0f / 255.0f) - 0.5f, 0.0f, 255.0f);
            auto first = static_cast<unsigned int>(coordinate);
            auto second = std::min(first + 1, 255u);
            std::array<float, 4> color{ 0, 0, 0, 1 };
            for (unsigned int channel = 0; channel < 3; ++channel)
                color[channel] = std::lerp(globularColors[first][channel], globularColors[second][channel], coordinate - first);
            auto position = (blob.position * 32767.99f).cast<short>().eval();
            auto density = static_cast<std::uint8_t>(globularRelativeStarDensity(blob.radius_2d, ratio) * 255.99f);
            instances.push_back({
                { position.x() / 32767.0f, position.y() / 32767.0f, position.z() / 32767.0f },
                static_cast<std::uint8_t>(size * 255.99f) / 255.0f, color, density / 255.0f });
        }
        result->stars = SpriteBatch::create(context, instances, error);
        if (result->stars == nullptr)
            return nullptr;
        SpriteInstance center{ { 0, 0, 0 }, 1,
            { globularColors[0][0], globularColors[0][1], globularColors[0][2], 1 } };
        result->center = SpriteBatch::create(context, std::span(&center, 1), error);
        if (result->center == nullptr)
            return nullptr;
        cached = std::move(result);
        return cached.get();
    }

    bool renderGlobular(const Object& object, const Observer& observer, const RenderTarget& target,
                        const wgpu::RenderPassEncoder& pass, float pixelSize, std::string& error)
    {
        const auto& globular = static_cast<const Globular&>(*object.source);
        float radius = globular.getRadius();
        float bound = globular.getBoundingSphereRadius();
        if (!std::isfinite(radius) || radius <= 0 || !std::isfinite(bound) || bound <= 0 ||
            !std::isfinite(globular.getDetail()) || !object.relative.allFinite())
        {
            error = "Invalid WebGPU globular radius, detail, or position.";
            return false;
        }
        float featureSize = 0.5f * pixelSize * std::max(0.0f, object.relative.norm() - radius);
        float diskSize = radius / std::max(featureSize, 1e-20f);
        if (diskSize < 1)
            return true;
        const auto* resources = findGlobular(globular.getFormId(), error);
        if (resources == nullptr)
            return false;
        float weight = diskSize < 65 ? 1 : 1 / (0.75f + 0.25f * diskSize / 65);
        float correction = 2.3f * (options.faintestMagnitude - 4.75f) / options.faintestAt45Degrees;
        float brightness = engine::detail::dsoDisplayBrightness(globular.getLogReferenceIrradiance(),
            engine::detail::dsoIrradianceScale(object.surfaceDistance), 6.86 / astro::LN_MAG,
            -static_cast<double>(options.faintestMagnitude) / astro::LN_MAG, correction);
        if (brightness <= 0)
            return true;
        float near = std::max(static_cast<float>(object.surfaceDistance * 0.5), bound * 0.001f);
        float far = std::max(near * 2, static_cast<float>(object.surfaceDistance + bound * 3.4641016151377544));
        if (object.surfaceDistance * 0.5 < bound * 0.001f)
            far = near * 10000;
        Eigen::Matrix4f projection = math::Perspective(math::radToDeg(observer.getFOV()),
            static_cast<float>(target.width()) / target.height(), near / bound, far / bound);
        Eigen::Vector3f center = orientation * (object.relative / bound);
        Eigen::Matrix4f model = Eigen::Matrix4f::Identity();
        model.topRightCorner<3, 1>() = center;
        SpritePipeline::Parameters parameters;
        std::copy_n(projection.data(), 16, parameters.clipFromView.begin());
        std::copy_n(model.data(), 16, parameters.viewFromModel.begin());
        parameters.sprite = { 2, std::min(1.0f, 2 * brightness * weight), 0, 0 };
        if (!pipeline.draw(pass, *resources->center, 1, *resources->cloud, parameters, error))
            return false;
        model.topLeftCorner<3, 3>() = orientation * globular.getOrientation().conjugate().toRotationMatrix() * 2;
        std::copy_n(model.data(), 16, parameters.viewFromModel.begin());
        parameters.sprite = { 2 * brightness / bound, 2 * brightness, pixelSize, 0 };
        parameters.cluster = { weight, 100 / bound, std::max(std::abs(center.z()), near / bound),
                               options.screenDpi / 96 };
        auto count = globularSpriteCount(resources->form, globular.getDetail(), brightness, featureSize);
        if (!pipeline.draw(pass, *resources->stars, count, *globularMask, parameters, error))
            return false;
        ++visibleGlobulars;
        return true;
    }

    Context& context;
    SpritePipeline pipeline;
    std::unique_ptr<Texture2D> mask;
    std::unordered_map<int, std::unique_ptr<SpriteBatch>> forms;
    std::array<std::array<float, 3>, 256> colors;
    std::vector<Object> galaxies;
    std::vector<Object> globulars;
    std::vector<Object> nebulae;
    std::vector<engine::DeepSkyLabelCandidate> labels;
    bool collectLabels{ false };
    std::array<std::unique_ptr<GlobularResources>, Globular::GlobularBuckets> globularForms;
    std::unique_ptr<Texture2D> globularMask;
    std::array<std::array<float, 3>, 256> globularColors;
    math::InfiniteFrustum frustum{ 1.0f, 1.0f, 0.0001f };
    Eigen::Vector3d position{ Eigen::Vector3d::Zero() };
    Eigen::Matrix3f orientation{ Eigen::Matrix3f::Identity() };
    std::uint32_t samples{ 0 };
    wgpu::TextureFormat format{ wgpu::TextureFormat::Undefined };
    std::size_t visible{ 0 };
    std::size_t visibleGlobulars{ 0 };
    std::size_t visibleNebulae{ 0 };
    Options options;
};

DeepSky::DeepSky(Context& context) : m_impl(std::make_unique<Impl>(context)) {}
DeepSky::~DeepSky() = default;

std::span<const engine::DeepSkyLabelCandidate> DeepSky::labelCandidates() const { return m_impl->labels; }

bool
DeepSky::render(const Observer& observer, const DSODatabase& catalog, const Options& options,
                const RenderTarget& target, std::string& error, bool clear, const NebulaDraw& drawNebula,
                bool collectLabels, const wgpu::RenderPassEncoder& passOverride)
{
    error.clear();
    auto& impl = *m_impl;
    impl.visible = 0;
    impl.visibleGlobulars = 0;
    impl.visibleNebulae = 0;
    impl.galaxies.clear();
    impl.globulars.clear();
    impl.nebulae.clear();
    impl.labels.clear();
    impl.collectLabels = collectLabels;
    float fov = observer.getFOV();
    if (target.width() == 0 || target.height() == 0 || !std::isfinite(fov) ||
        fov <= 0 || fov >= std::numbers::pi_v<float> ||
        !std::isfinite(options.faintestMagnitude) || !std::isfinite(options.faintestAt45Degrees) ||
        options.faintestAt45Degrees <= 0 ||
        !std::isfinite(options.distanceLimit) || options.distanceLimit <= 0 ||
        !std::isfinite(options.screenDpi) || options.screenDpi <= 0)
    {
        error = "Invalid WebGPU deep-sky camera, brightness, or distance limit.";
        return false;
    }
    float aspect = static_cast<float>(target.width()) / target.height();
    impl.options = options;
    impl.position = observer.getPosition().toLy();
    impl.orientation = observer.getOrientationf().toRotationMatrix();
    impl.frustum = math::InfiniteFrustum(fov, aspect, 0.0001f);
    if (options.showGalaxies || options.showGlobulars || options.showNebulae || collectLabels)
        catalog.findVisibleDSOs(impl, impl.position, observer.getOrientationf(), fov, aspect,
                                astro::magToIrradiance(2 * options.faintestMagnitude));
    bool sprites = !impl.galaxies.empty() || !impl.globulars.empty();
    bool empty = !sprites && impl.nebulae.empty();
    if (sprites && !impl.initialize(target, error))
        return false;
    if (empty && !clear)
        return true;
    auto encoder = passOverride == nullptr ? impl.context.device().CreateCommandEncoder() : nullptr;
    auto pass = passOverride != nullptr ? passOverride : target.beginPass(encoder, { 0, 0, 0, 1 }, clear);
    auto endPass = [&]
    {
        if (passOverride == nullptr)
            pass.End();
    };
    float pixelSize = 2 * std::tan(fov * 0.5f) / target.height();
    for (const auto& object : impl.galaxies)
    {
        const auto& galaxy = static_cast<const Galaxy&>(*object.source);
        float radius = galaxy.getRadius();
        if (!std::isfinite(radius) || radius <= 0 || !std::isfinite(galaxy.getDetail()) ||
            !object.relative.allFinite())
        {
            endPass();
            error = "Invalid WebGPU galaxy radius, detail, or position.";
            return false;
        }
        float distance = object.relative.norm();
        float featureRatio = pixelSize * std::max(0.0f, distance - radius) / (2 * radius);
        if (featureRatio > 1 || galaxy.getDetail() <= 0)
            continue;
        const auto* batch = impl.findForm(galaxy.getFormId(), error);
        if (batch == nullptr)
        {
            endPass();
            return false;
        }
        auto count = galaxyPointCount(batch->size(), galaxy.getDetail(), featureRatio);
        if (count == 0)
            continue;
        float near = radius < 1000 ? std::max(static_cast<float>(object.surfaceDistance * 0.5), radius * 0.001f)
                                   : 0.0001f;
        float far = std::max(near * 2, static_cast<float>(object.surfaceDistance + radius * 3.4641016151377544));
        if (radius < 1000 && object.surfaceDistance * 0.5 < radius * 0.001)
            far = near * 10000;
        Eigen::Matrix4f projection = math::Perspective(math::radToDeg(fov), aspect, near / radius, far / radius);
        const auto* form = engine::GalacticFormManager::get()->getForm(galaxy.getFormId());
        Eigen::Matrix4f model = Eigen::Matrix4f::Identity();
        model.topLeftCorner<3, 3>() = galaxy.getOrientation().conjugate().toRotationMatrix() *
                                     (form->scale * 2).asDiagonal();
        model.topRightCorner<3, 1>() = object.relative / radius;
        Eigen::Matrix4f view = Eigen::Matrix4f::Identity();
        view.topLeftCorner<3, 3>() = impl.orientation;
        Eigen::Matrix4f viewModel = view * model;
        float correction = 2.3f * (options.faintestMagnitude - 4.75f) / options.faintestAt45Degrees;
        float brightness = engine::detail::dsoDisplayBrightness(galaxy.getLogReferenceIrradiance(),
            engine::detail::dsoIrradianceScale(object.surfaceDistance), 19.04 / astro::LN_MAG,
            -static_cast<double>(options.faintestMagnitude) / astro::LN_MAG, correction);
        brightness *= galaxy.getBrightnessCorrection(object.relative, impl.context.linearRendering());
        SpritePipeline::Parameters parameters;
        std::copy_n(projection.data(), 16, parameters.clipFromView.begin());
        std::copy_n(viewModel.data(), 16, parameters.viewFromModel.begin());
        parameters.sprite = { 2, brightness, 0.1f, 1.0f / radius };
        if (!impl.pipeline.draw(pass, *batch, static_cast<std::uint32_t>(count), *impl.mask, parameters, error))
        {
            endPass();
            return false;
        }
        ++impl.visible;
    }
    for (const auto& object : impl.globulars)
    {
        if (!impl.renderGlobular(object, observer, target, pass, pixelSize, error))
        {
            endPass();
            return false;
        }
    }
    if (!impl.nebulae.empty() && !drawNebula)
    {
        endPass();
        error = "No model renderer is available for WebGPU nebulae.";
        return false;
    }
    std::ranges::sort(impl.nebulae, [](const auto& first, const auto& second)
        { return first.relative.squaredNorm() > second.relative.squaredNorm(); });
    for (std::size_t i = 0; i < impl.nebulae.size(); ++i)
    {
        float count = static_cast<float>(impl.nebulae.size());
        pass.SetViewport(0, 0, static_cast<float>(target.width()), static_cast<float>(target.height()),
                         1 - static_cast<float>(i + 1) / count, 1 - static_cast<float>(i) / count);
        const auto& object = impl.nebulae[i];
        if (!drawNebula(static_cast<const Nebula&>(*object.source), object.relative,
                        object.surfaceDistance, pass, error))
        {
            endPass();
            return false;
        }
        ++impl.visibleNebulae;
    }
    endPass();
    if (passOverride == nullptr)
    {
        auto commands = encoder.Finish();
        impl.context.queue().Submit(1, &commands);
    }
    if (!impl.context.healthy())
    {
        error = "WebGPU deep-sky rendering failed.";
        return false;
    }
    return true;
}

std::size_t
DeepSky::visibleGalaxyCount() const
{
    return m_impl->visible;
}

std::size_t
DeepSky::visibleGlobularCount() const
{
    return m_impl->visibleGlobulars;
}

std::size_t
DeepSky::visibleNebulaCount() const
{
    return m_impl->visibleNebulae;
}

} // namespace celestia::render::webgpu

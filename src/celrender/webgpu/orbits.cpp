// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "orbits.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <vector>

#include <celengine/curveplot.h>
#include <celengine/frame.h>
#include <celengine/frametree.h>
#include <celengine/observer.h>
#include <celengine/solarsys.h>
#include <celengine/star.h>
#include <celengine/timelinephase.h>
#include <celengine/universe.h>
#include <celephem/orbit.h>
#include <celmath/frustum.h>
#include <celmath/geomutil.h>

#include "lines.h"
#include "context.h"
#include "rendertarget.h"

namespace celestia::render::webgpu
{

namespace
{

class OrbitSink final : public CurvePlotSink
{
public:
    explicit OrbitSink(Context& value) : context(value) {}
    void setup(const Color& value) override
    {
        auto rgb = value.linearize(context.linearRendering()).toVector3();
        color = { rgb.x(), rgb.y(), rgb.z(), value.alpha() };
        active = false;
    }
    void finish() override {}
    void end() override { active = false; }
    void flush() override {}
    void vertex(const Eigen::Vector4d& position, float opacity) override
    {
        Eigen::Vector3f next = position.head<3>().cast<float>();
        if (active && next == previous)
            return;
        if (active)
            lines.push_back({ { previous.x(), previous.y(), previous.z() }, { next.x(), next.y(), next.z() },
                              color, { previousOpacity, opacity } });
        previous = next;
        previousOpacity = opacity;
        active = true;
    }

    std::vector<LineSegment> lines;

private:
    Context& context;
    std::array<float, 4> color{};
    Eigen::Vector3f previous;
    float previousOpacity{ 1 };
    bool active{ false };
};

} // namespace

struct OrbitRenderer::Impl
{
    struct Path
    {
        const Body* body;
        const Star* star;
        Eigen::Vector3d origin;
        double centerZ;
        double radius;
        float opacity;
    };
    struct Cached
    {
        std::unique_ptr<CurvePlot> plot;
        std::uint32_t lastUsed;
    };

    explicit Impl(Context& context) : sink(context), pipeline(context) {}

    void add(const Body* body, const Star* star, const Eigen::Vector3d& origin,
              double distance, const Observer& observer, double pixelSize, const Options& options)
    {
        const auto* orbit = body == nullptr ? star->getOrbit() : body->getOrbit(observer.getTime());
        if (orbit == nullptr)
            return;
        double radius = orbit->getBoundingRadius();
        double pixels = radius / (distance * pixelSize);
        if (!origin.allFinite() || !std::isfinite(radius) || radius <= 0 ||
            std::isnan(pixels) || pixels <= options.minimumSize)
            return;
        double centerZ = (observer.getOrientation() * origin).z();
        if (centerZ - radius >= 0)
            return;
        paths.push_back({ body, star, origin, centerZ, radius,
                          static_cast<float>(std::clamp(pixels / options.minimumSize - 1, 0.0, 1.0)) });
    }

    void collect(const FrameTree& tree, const Observer& observer, double pixelSize, const Options& options)
    {
        double time = observer.getTime();
        for (unsigned int i = 0; i < tree.childCount(); ++i)
        {
            const auto* phase = tree.getChild(i);
            if (!phase->includes(time))
                continue;
            const Body* body = phase->body();
            if (const auto* children = body->getFrameTree(); children != nullptr)
                collect(*children, observer, pixelSize, options);
            auto visibility = body->getOrbitVisibility();
            if (!body->isVisible() ||
                (options.selection.body() != body && visibility != Body::AlwaysVisible &&
                 (visibility != Body::UseClassVisibility || !util::is_set(body->getOrbitClassification(), options.mask))))
                continue;
            Selection owner = phase->getFrameTree()->getOwner();
            Eigen::Vector3d origin = owner.getPosition(time).offsetFromKm(observer.getPosition());
            double distance = body->getPosition(time).offsetFromKm(observer.getPosition()).norm();
            add(body, nullptr, origin, distance, observer, pixelSize, options);
        }
    }

    OrbitSink sink;
    std::vector<Path> paths;
    std::unordered_map<const ephem::Orbit*, Cached> cache;
    std::uint32_t frame{ 0 };
    LinePipeline pipeline;
    std::uint32_t samples{ 0 };
    wgpu::TextureFormat format{ wgpu::TextureFormat::Undefined };
};

OrbitRenderer::OrbitRenderer(Context& context) : m_impl(std::make_unique<Impl>(context)) {}
OrbitRenderer::~OrbitRenderer() = default;

bool
OrbitRenderer::prepare(const Observer& observer, const Universe& universe, std::span<const Star* const> stars,
                       const Options& options, const RenderTarget& target, std::string& error)
{
    error.clear();
    auto& impl = *m_impl;
    impl.paths.clear();
    ++impl.frame;
    if (!options.enabled)
        return true;
    if (!std::isfinite(options.minimumSize) || options.minimumSize <= 0 ||
        !std::isfinite(options.width) || options.width <= 0 ||
        !std::isfinite(options.plot.windowEnd) || !std::isfinite(options.plot.periodsShown) ||
        options.plot.periodsShown <= 0 || !std::isfinite(options.plot.linearFadeFraction) ||
        options.plot.linearFadeFraction < 0 || options.plot.linearFadeFraction > 1 || target.height() == 0)
    {
        error = "Invalid WebGPU orbit size, width, or time window.";
        return false;
    }
    double pixelSize = 2 * std::tan(observer.getFOV() * 0.5) / target.height();
    for (const auto* star : stars)
    {
        if (star->getOrbit() != nullptr &&
            (util::is_set(options.mask, BodyClassification::Stellar) || options.selection.star() == star))
        {
            Eigen::Vector3d origin = star->getOrbitBarycenterPosition(observer.getTime())
                .offsetFromKm(observer.getPosition());
            impl.add(nullptr, star, origin, origin.norm(), observer, pixelSize, options);
        }
        const auto* system = universe.getSolarSystemCatalog() == nullptr ? nullptr : universe.getSolarSystem(star);
        if (system != nullptr && system->getFrameTree() != nullptr)
            impl.collect(*system->getFrameTree(), observer, pixelSize, options);
    }
    std::ranges::sort(impl.paths, std::greater{}, &Impl::Path::centerZ);
    for (const auto& path : impl.paths)
    {
        const auto* orbit = path.body == nullptr ? path.star->getOrbit() : path.body->getOrbit(observer.getTime());
        auto [entry, inserted] = impl.cache.try_emplace(orbit);
        auto& cached = entry->second;
        if (inserted)
        {
            cached.plot = std::make_unique<CurvePlot>(impl.sink);
            engine::initializeOrbitPlot(*cached.plot, *orbit, observer.getTime());
        }
        cached.lastUsed = impl.frame;
        engine::updateOrbitPlot(*cached.plot, *orbit, observer.getTime(), options.plot);
    }
    if (impl.cache.size() > 200)
        std::erase_if(impl.cache, [&](const auto& entry) { return impl.frame - entry.second.lastUsed > 16; });
    return true;
}

bool
OrbitRenderer::draw(const Observer& observer, const Options& options, const RenderTarget& target,
                    EllipsoidRenderer::DepthInterval interval, const wgpu::RenderPassEncoder& pass, std::string& error)
{
    auto& impl = *m_impl;
    if (impl.paths.empty())
        return true;
    if (impl.samples != target.samples() || impl.format != target.format())
    {
        LinePipeline::Options pipelineOptions;
        pipelineOptions.samples = target.samples();
        pipelineOptions.colorFormat = target.format();
        if (!impl.pipeline.initialize(pipelineOptions, error))
            return false;
        impl.samples = target.samples();
        impl.format = target.format();
    }
    float aspect = static_cast<float>(target.width()) / target.height();
    math::Frustum frustum(observer.getFOV(), aspect, interval.nearPlaneKm, interval.farPlaneKm);
    Eigen::Vector3d normals[4];
    for (unsigned int i = 0; i < 4; ++i)
        normals[i] = frustum.plane(static_cast<math::FrustumPlane>(i)).normal().cast<double>();
    double threshold = 40 * 2 * std::tan(observer.getFOV() * 0.5) / target.height();
    impl.sink.lines.clear();
    double time = observer.getTime();
    for (const auto& path : impl.paths)
    {
        if (-path.centerZ - path.radius >= interval.farPlaneKm || -path.centerZ + path.radius <= interval.nearPlaneKm)
            continue;
        const auto* body = path.body;
        const auto* orbit = body == nullptr ? path.star->getOrbit() : body->getOrbit(time);
        Eigen::Quaterniond orientation = body == nullptr ? Eigen::Quaterniond::Identity()
            : body->getOrbitFrame(time)->getOrientation(time);
        Eigen::Affine3d modelview = observer.getOrientation() * Eigen::Translation3d(path.origin) * orientation.conjugate();
        bool selected = body == nullptr ? options.selection.star() == path.star : options.selection.body() == body;
        auto color = engine::orbitPlotColor(body, selected, path.opacity, options.colors);
        engine::renderOrbitPlot(*impl.cache.at(orbit).plot, *orbit, time, options.plot, modelview,
                                -interval.nearPlaneKm, -interval.farPlaneKm, normals, threshold, color);
    }
    LinePipeline::Parameters parameters;
    Eigen::Matrix4f projection = math::Perspective(math::radToDeg(observer.getFOV()), aspect,
                                                 static_cast<float>(interval.nearPlaneKm),
                                                 static_cast<float>(interval.farPlaneKm));
    std::copy_n(projection.data(), 16, parameters.clipFromWorld.begin());
    parameters.viewport = { static_cast<float>(target.width()), static_cast<float>(target.height()) };
    parameters.width = options.width;
    return impl.pipeline.draw(pass, impl.sink.lines, parameters, error);
}

std::optional<float>
OrbitRenderer::nearestZ() const
{
    std::optional<float> result;
    for (const auto& path : m_impl->paths)
    {
        float near = static_cast<float>(std::min(-0.001, path.centerZ + path.radius));
        result = std::max(result.value_or(near), near);
    }
    return result;
}

std::optional<float>
OrbitRenderer::farthestZ() const
{
    std::optional<float> result;
    for (const auto& path : m_impl->paths)
    {
        float far = static_cast<float>(path.centerZ - path.radius);
        result = std::min(result.value_or(far), far);
    }
    return result;
}

std::size_t OrbitRenderer::count() const { return m_impl->paths.size(); }

} // namespace celestia::render::webgpu

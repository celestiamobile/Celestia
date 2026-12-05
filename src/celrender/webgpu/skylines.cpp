// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "skylines.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

#include <Eigen/Geometry>

#include <celengine/asterism.h>
#include <celengine/boundaries.h>
#include <celengine/observer.h>
#include <celengine/universe.h>
#include <celmath/geomutil.h>

#include "context.h"
#include "lines.h"
#include "rendertarget.h"
#include "text.h"

namespace celestia::render::webgpu
{

struct SkyLines::Impl
{
    explicit Impl(Context& value) : context(value), pipeline(value) {}

    void addChain(std::span<const Eigen::Vector3f> chain, const Eigen::Vector3f& eye,
                   const Color& color, float opacity, bool closed = false)
    {
        auto rgb = color.linearize(context.linearRendering()).toVector3();
        for (std::size_t i = 1; i < chain.size() + (closed ? 1 : 0); ++i)
        {
            Eigen::Vector3f a = chain[i - 1] - eye;
            Eigen::Vector3f b = chain[i % chain.size()] - eye;
            lines.push_back({ { a.x(), a.y(), a.z() }, { b.x(), b.y(), b.z() },
                              { rgb.x(), rgb.y(), rgb.z(), opacity } });
        }
    }

    void addGrid(double fov, double aspect, const Eigen::Quaterniond& camera, const engine::SkyGrid& grid)
    {
        auto geometry = buildSkyGridGeometry(fov, aspect, camera, grid);
        for (auto& vertex : geometry.arcs)
            vertex = geometry.worldFromGrid * vertex * 1000;
        constexpr std::size_t arcSize = SkyGridGeometry::ArcSubdivisions + 1;
        auto arcs = std::span<const Eigen::Vector3f>(geometry.arcs);
        for (std::size_t i = 0; i < arcs.size(); i += arcSize)
            addChain(arcs.subspan(i, arcSize), Eigen::Vector3f::Zero(), grid.lineColor, grid.lineColor.alpha());
        for (auto& vertex : geometry.crosses)
            vertex = geometry.worldFromGrid * vertex * 1000;
        auto crosses = std::span<const Eigen::Vector3f>(geometry.crosses);
        for (std::size_t i = 0; i < crosses.size(); i += 2)
            addChain(crosses.subspan(i, 2), Eigen::Vector3f::Zero(), grid.lineColor, grid.lineColor.alpha());
        for (auto& label : geometry.labels)
            labels.push_back(std::move(label));
    }

    bool renderLabels(const Observer& observer, const Options& options, RenderTarget& target, std::string& error)
    {
        if (labels.empty() || options.labelFonts.empty())
            return true;
        if (text == nullptr || fonts != options.labelFonts || dpi != options.screenDpi || scale != options.textScale)
        {
            auto replacement = TextRenderer::create(context, options.labelFonts, error, options.screenDpi, options.textScale);
            if (replacement == nullptr)
                return false;
            text = std::move(replacement);
            fonts = options.labelFonts;
            dpi = options.screenDpi;
            scale = options.textScale;
        }
        std::vector<TextRenderer::Run> runs;
        float focalLength = target.height() / (2 * std::tan(observer.getFOV() * 0.5f));
        for (const auto& label : labels)
        {
            Eigen::Vector3f camera = observer.getOrientationf() * label.position;
            if (!camera.allFinite() || camera.z() >= 0)
                continue;
            float x = target.width() * 0.5f - focalLength * camera.x() / camera.z();
            float y = target.height() * 0.5f - focalLength * camera.y() / camera.z();
            if (std::abs(std::round(x) - x) < 0.001f)
                x = std::round(x);
            if (std::abs(std::round(y) - y) < 0.001f)
                y = std::round(y);
            auto alignment = label.horizontal;
            float offset = alignment == engine::LabelHorizontalAlignment::Start ? 2.0f :
                           alignment == engine::LabelHorizontalAlignment::End ? -2.0f : 0.0f;
            if (options.rightToLeft)
            {
                offset = -offset;
                if (alignment != engine::LabelHorizontalAlignment::Center)
                    alignment = alignment == engine::LabelHorizontalAlignment::Start
                        ? engine::LabelHorizontalAlignment::End : engine::LabelHorizontalAlignment::Start;
            }
            if (label.vertical == engine::LabelVerticalAlignment::Center)
                y -= text->height() * 0.5f;
            else if (label.vertical == engine::LabelVerticalAlignment::Top)
                y -= text->height();
            auto rgb = label.color.linearize(context.linearRendering()).toVector3();
            runs.push_back({ label.text, { x + offset, y },
                             { rgb.x(), rgb.y(), rgb.z(), label.color.alpha() }, alignment });
        }
        return text->render(runs, target, error);
    }

    Context& context;
    LinePipeline pipeline;
    std::vector<LineSegment> lines;
    std::vector<SkyGridLabel> labels;
    std::unique_ptr<TextRenderer> text;
    std::vector<std::filesystem::path> fonts;
    int dpi{ 0 };
    float scale{ 0 };
    std::uint32_t samples{ 0 };
    wgpu::TextureFormat format{ wgpu::TextureFormat::Undefined };
};

SkyLines::SkyLines(Context& context) : m_impl(std::make_unique<Impl>(context)) {}
SkyLines::~SkyLines() = default;

bool
SkyLines::render(const Observer& observer, const Universe& universe, const Options& options,
                  RenderTarget& target, std::string& error)
{
    error.clear();
    auto& impl = *m_impl;
    impl.labels.clear();
    if (!options.showAsterisms && !options.showBoundaries && options.gridFlags == RenderFlags::ShowNothing)
        return true;
    auto validFade = [](const auto& range)
    {
        return std::isfinite(range[0]) && std::isfinite(range[1]) &&
               range[0] >= 0 && range[1] > range[0];
    };
    float fov = observer.getFOV();
    if (target.width() == 0 || target.height() == 0 || !std::isfinite(fov) ||
        fov <= 0 || fov >= std::numbers::pi_v<float> ||
        !std::isfinite(options.width) || options.width <= 0 ||
        options.screenDpi <= 0 || !std::isfinite(options.textScale) || options.textScale <= 0 ||
        !validFade(options.asterismFade) || !validFade(options.boundaryFade))
    {
        error = "Invalid WebGPU sky line dimensions, field of view, width, font scale, or distance fade.";
        return false;
    }
    impl.lines.clear();
    Eigen::Vector3f eye = observer.getPosition().offsetFromLy(Eigen::Vector3f::Zero());
    float distance = eye.norm();
    auto opacity = [distance](const auto& range)
    {
        return std::clamp((range[1] - distance) / (range[1] - range[0]), 0.0f, 1.0f);
    };
    if (const auto* asterisms = universe.getAsterisms(); options.showAsterisms && asterisms != nullptr)
    {
        float fade = opacity(options.asterismFade);
        if (fade > 0)
        {
            for (const auto& asterism : *asterisms)
            {
                if (!asterism.getActive())
                    continue;
                auto color = asterism.isColorOverridden() ? asterism.getOverrideColor() : options.asterismColor;
                for (int chain = 0; chain < asterism.getChainCount(); ++chain)
                    impl.addChain(asterism.getChain(chain), eye, color, fade);
            }
        }
    }
    if (const auto* boundaries = universe.getBoundaries(); options.showBoundaries && boundaries != nullptr)
    {
        float fade = opacity(options.boundaryFade);
        if (fade > 0)
            for (const auto& chain : boundaries->getChains())
                impl.addChain(chain, eye, options.boundaryColor, fade);
    }
    float aspect = static_cast<float>(target.width()) / target.height();
    for (const auto& grid : buildSkyGrids(observer, options.gridFlags, options.gridColors))
        impl.addGrid(fov, aspect, observer.getOrientation(), grid);
    if (util::is_set(options.gridFlags, RenderFlags::ShowEcliptic))
    {
        static const auto ecliptic = buildEclipticLine();
        impl.addChain(ecliptic, Eigen::Vector3f::Zero(), options.gridColors.Ecliptic,
                      options.gridColors.Ecliptic.alpha(), true);
    }
    if (impl.lines.empty())
        return impl.renderLabels(observer, options, target, error);
    if (impl.samples != target.samples() || impl.format != target.format())
    {
        LinePipeline::Options pipelineOptions;
        pipelineOptions.samples = target.samples();
        pipelineOptions.colorFormat = target.format();
        pipelineOptions.depthTest = false;
        if (!impl.pipeline.initialize(pipelineOptions, error))
            return false;
        impl.samples = target.samples();
        impl.format = target.format();
    }
    Eigen::Matrix4f view = Eigen::Matrix4f::Identity();
    view.topLeftCorner<3, 3>() = observer.getOrientationf().toRotationMatrix();
    Eigen::Matrix4f clip = math::Perspective(math::radToDeg(fov),
        static_cast<float>(target.width()) / target.height(), 0.0001f, 1.0e9f) * view;
    LinePipeline::Parameters parameters;
    std::copy_n(clip.data(), 16, parameters.clipFromWorld.begin());
    parameters.viewport = { static_cast<float>(target.width()), static_cast<float>(target.height()) };
    parameters.width = options.width;
    auto encoder = impl.context.device().CreateCommandEncoder();
    auto pass = target.beginPass(encoder, {}, false);
    bool success = impl.pipeline.draw(pass, impl.lines, parameters, error);
    pass.End();
    if (!success)
        return false;
    auto commands = encoder.Finish();
    impl.context.queue().Submit(1, &commands);
    return impl.renderLabels(observer, options, target, error);
}

std::span<const SkyGridLabel>
SkyLines::gridLabels() const
{
    return m_impl->labels;
}

} // namespace celestia::render::webgpu

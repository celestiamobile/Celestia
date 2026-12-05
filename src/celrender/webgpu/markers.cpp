// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "markers.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <vector>

#include <celengine/markergeometry.h>

#include "context.h"
#include "lines.h"
#include "mesh.h"
#include "rendertarget.h"
#include "texture.h"

namespace celestia::render::webgpu
{

struct MarkerRenderer::Impl
{
    explicit Impl(Context& value) :
        context(value), fills{ LitMeshPipeline(value), LitMeshPipeline(value) },
        lines{ LinePipeline(value), LinePipeline(value) } {}

    struct Batch
    {
        bool occludable;
        bool hollow;
        std::vector<MeshVertex> vertices;
        std::vector<std::uint32_t> indices;
        std::vector<LineSegment> segments;
    };

    Context& context;
    std::array<LitMeshPipeline, 2> fills;
    std::array<LinePipeline, 2> lines;
    std::unique_ptr<Texture2D> white;
    std::uint32_t samples{ 0 };
    wgpu::TextureFormat format{ wgpu::TextureFormat::Undefined };
};

MarkerRenderer::MarkerRenderer(Context& context) : m_impl(std::make_unique<Impl>(context)) {}
MarkerRenderer::~MarkerRenderer() = default;

bool
MarkerRenderer::render(std::span<const ScreenMarker> markers, int screenDpi, double time,
                        const RenderTarget& display, const RenderTarget* depthSource, std::string& error)
{
    error.clear();
    auto& impl = *m_impl;
    if (display.width() == 0 || display.height() == 0 || screenDpi <= 0 ||
        !std::isfinite(time) || !impl.context.healthy() ||
        (depthSource != nullptr &&
         (depthSource->width() != display.width() || depthSource->height() != display.height() ||
          depthSource->samples() != display.samples())))
    {
        error = "Invalid WebGPU marker viewport, DPI, time, depth attachment, or device.";
        return false;
    }
    float scale = static_cast<float>(screenDpi) / 96;
    std::vector<Impl::Batch> batches;
    for (const auto& marker : markers)
    {
        auto geometry = marker.pointerAngle.has_value()
            ? std::optional(engine::selectionPointerGeometry()) : engine::markerGeometry(marker.symbol, marker.size);
        if (!geometry.has_value() || !std::isfinite(marker.size) || marker.size <= 0 ||
            !std::isfinite(marker.depth) || marker.depth < 0 || marker.depth > 1 ||
            !std::ranges::all_of(marker.center, [](float value) { return std::isfinite(value); }) ||
            (marker.occludable && depthSource == nullptr) ||
            (marker.pointerAngle.has_value() && !std::isfinite(*marker.pointerAngle)))
        {
            error = "Invalid WebGPU marker symbol, size, position, depth, or missing scene depth.";
            return false;
        }
        bool hollow = geometry->primitive == engine::MarkerGeometry::Primitive::Lines;
        if (batches.empty() || batches.back().occludable != marker.occludable || batches.back().hollow != hollow)
            batches.push_back({ marker.occludable, hollow, {}, {}, {} });
        auto& batch = batches.back();
        auto rgba = marker.color.linearize(impl.context.linearRendering()).toVector4();
        std::array<float, 4> color{ rgba.x(), rgba.y(), rgba.z(), rgba.w() };
        auto position = [&](float x, float y) -> std::array<float, 3>
        {
            return { 2 * (marker.center[0] + x) / display.width() - 1,
                     2 * (marker.center[1] + y) / display.height() - 1, 2 * marker.depth - 1 };
        };
        auto coordinates = geometry->coordinates;
        if (hollow)
        {
            for (std::size_t i = 0; i < coordinates.size(); i += 4)
                batch.segments.push_back({ position(coordinates[i] * marker.size * 0.5f * scale,
                                                      coordinates[i + 1] * marker.size * 0.5f * scale),
                                           position(coordinates[i + 2] * marker.size * 0.5f * scale,
                                                      coordinates[i + 3] * marker.size * 0.5f * scale), color });
            continue;
        }
        std::size_t repetitions = marker.symbol == engine::MarkerSymbol::Crosshair && !marker.pointerAngle.has_value() ? 4 : 1;
        std::size_t vertexCount = coordinates.size() / 2;
        if (batch.vertices.size() > std::numeric_limits<std::uint32_t>::max() - repetitions * vertexCount)
        {
            error = "The WebGPU marker batch exceeds the index limit.";
            return false;
        }
        for (std::size_t mark = 0; mark < repetitions; ++mark)
        {
            auto first = static_cast<std::uint32_t>(batch.vertices.size());
            for (std::size_t i = 0; i < coordinates.size(); i += 2)
            {
                float x, y;
                if (marker.pointerAngle.has_value())
                {
                    float cosine = std::cos(*marker.pointerAngle), sine = std::sin(*marker.pointerAngle);
                    x = (coordinates[i] * cosine - coordinates[i + 1] * sine) * scale;
                    y = (coordinates[i] * sine + coordinates[i + 1] * cosine) * scale;
                }
                else if (marker.symbol == engine::MarkerSymbol::Crosshair)
                {
                    constexpr float pi = std::numbers::pi_v<float>;
                    float radius = marker.size + 6 + 4 *
                        (0.5f + 0.5f * std::sin(static_cast<float>(time) * 2 * pi / 1.5f));
                    float grow = std::clamp((marker.size - 10) / 100, 1.0f, 2.5f);
                    float angle = pi / 4 + 2 * pi * static_cast<float>(mark) / 4;
                    float localX = coordinates[i] * 7 * grow * scale + radius;
                    float localY = coordinates[i + 1] * 2 * grow * scale;
                    x = std::cos(angle) * localX - std::sin(angle) * localY;
                    y = std::sin(angle) * localX + std::cos(angle) * localY;
                }
                else
                {
                    x = coordinates[i] * marker.size * 0.5f * scale;
                    y = coordinates[i + 1] * marker.size * 0.5f * scale;
                }
                auto point = position(x, y);
                if (!std::ranges::all_of(point, [](float value) { return std::isfinite(value); }))
                {
                    error = "WebGPU marker geometry exceeds the finite coordinate range.";
                    return false;
                }
                batch.vertices.push_back({ point, { 0, 0, 1 }, { 0, 0 }, color });
            }
            if (geometry->primitive == engine::MarkerGeometry::Primitive::TriangleFan)
            {
                for (std::uint32_t i = 1; i + 1 < vertexCount; ++i)
                    for (auto index : { 0u, i, i + 1 })
                        batch.indices.push_back(first + index);
            }
            else
                for (std::uint32_t i = 0; i < vertexCount; ++i)
                    batch.indices.push_back(first + i);
        }
    }
    if (batches.empty())
        return true;
    if (impl.samples != display.samples() || impl.format != display.format())
    {
        for (std::size_t i = 0; i < 2; ++i)
        {
            LitMeshPipeline::Options fills;
            fills.samples = display.samples();
            fills.colorFormat = display.format();
            fills.blend = LitMeshPipeline::Options::Blend::Alpha;
            fills.cullMode = wgpu::CullMode::None;
            fills.depthTest = i == 1;
            fills.depthWrite = false;
            LinePipeline::Options lines;
            lines.samples = display.samples();
            lines.colorFormat = display.format();
            lines.depthTest = i == 1;
            if (!impl.fills[i].initialize(fills, error) || !impl.lines[i].initialize(lines, error))
                return false;
        }
        impl.samples = display.samples();
        impl.format = display.format();
    }
    if (impl.white == nullptr)
    {
        constexpr std::array<std::byte, 4> texel{
            std::byte{ 255 }, std::byte{ 255 }, std::byte{ 255 }, std::byte{ 255 },
        };
        Texture2D::Options options;
        options.mipmaps = false;
        impl.white = Texture2D::create(impl.context, 1, 1, texel, options, error);
        if (impl.white == nullptr)
            return false;
    }
    auto encoder = impl.context.device().CreateCommandEncoder();
    auto pass = display.beginPass(encoder, {}, false, false, true,
                                   depthSource != nullptr ? depthSource->depthView() : nullptr);
    bool success = true;
    for (const auto& batch : batches)
    {
        if (batch.hollow)
        {
            LinePipeline::Parameters parameters;
            parameters.viewport = { static_cast<float>(display.width()), static_cast<float>(display.height()) };
            parameters.width = scale;
            success = impl.lines[batch.occludable].draw(pass, batch.segments, parameters, error);
        }
        else
        {
            auto mesh = Mesh::create(impl.context, batch.vertices, batch.indices, error);
            if (mesh == nullptr)
            {
                success = false;
                break;
            }
            LitMeshPipeline::Parameters parameters;
            parameters.lighting = LitMeshPipeline::Parameters::Lighting::Unlit;
            success = impl.fills[batch.occludable].draw(pass, *mesh, *impl.white, parameters, error);
        }
        if (!success)
            break;
    }
    pass.End();
    if (!success)
        return false;
    auto commands = encoder.Finish();
    impl.context.queue().Submit(1, &commands);
    if (!impl.context.healthy())
    {
        error = "WebGPU marker rendering failed.";
        return false;
    }
    return true;
}

} // namespace celestia::render::webgpu

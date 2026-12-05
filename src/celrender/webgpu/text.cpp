// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "text.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

#include <celimage/image.h>
#include <celmath/geomutil.h>
#include <celttf/fontatlas.h>
#include <celutil/logger.h>

#include "context.h"
#include "rendertarget.h"
#include "texture.h"
#include "script.h"

namespace celestia::render::webgpu
{

TextRenderer::TextRenderer(Context& context, std::unique_ptr<ttf::FontAtlas> font) :
    m_context(context), m_font(std::move(font)), m_pipeline(context) {}
TextRenderer::~TextRenderer() = default;

std::unique_ptr<TextRenderer>
TextRenderer::create(Context& context, const std::filesystem::path& filename, std::string& error, int dpi, float scale)
{
    int index = 0, size = ttf::DefaultFontSize;
    auto path = ParseFontName(filename, index, size);
    auto font = ttf::FontAtlas::create(path, index, size, dpi, scale,
        static_cast<int>(context.limits().maxTextureDimension2D), error);
    if (font == nullptr)
        return nullptr;
    return std::unique_ptr<TextRenderer>(new TextRenderer(context, std::move(font)));
}

int TextRenderer::height() const { return m_font->ascent() + m_font->descent(); }
int TextRenderer::ascent() const { return m_font->ascent(); }
int TextRenderer::descent() const { return m_font->descent(); }

std::unique_ptr<TextRenderer>
TextRenderer::create(Context& context, std::span<const std::filesystem::path> paths,
                     std::string& error, int dpi, float scale)
{
    error = "No WebGPU label fonts were configured.";
    for (const auto& path : paths)
    {
        auto text = create(context, path, error, dpi, scale);
        if (text != nullptr)
            return text;
        util::GetLogger()->warn("Could not load WebGPU label font {}: {}\n", path, error);
    }
    return nullptr;
}

bool
TextRenderer::render(std::span<const Run> runs, const RenderTarget& target, std::string& error,
                     const RenderTarget* depthSource)
{
    error.clear();
    std::vector<std::vector<std::u16string>> lines(runs.size());
    std::vector<ShapedRun> shaped;
    for (std::size_t i = 0; i < runs.size(); ++i)
    {
        if (!ttf::shapeTextLines(runs[i].text, lines[i]))
        {
            error = "Could not decode or shape WebGPU text.";
            return false;
        }
        float y = runs[i].baseline[1];
        for (const auto& line : lines[i])
        {
            shaped.push_back({ line, { runs[i].baseline[0], y }, runs[i].linearColor, runs[i].alignment,
                               runs[i].clipFromPixel, runs[i].scissor });
            y -= height();
        }
    }
    return renderShaped(shaped, target, error, depthSource);
}

bool
TextRenderer::measure(std::u16string_view text, std::pair<float, float>& advance, std::string& error)
{
    std::vector<ttf::GlyphInstance> glyphs;
    return m_font->layout(text, 0, 0, glyphs, advance, error);
}

bool
TextRenderer::renderShaped(std::span<const ShapedRun> runs, const RenderTarget& target, std::string& error,
                           const RenderTarget* depthSource)
{
    error.clear();
    if (target.width() == 0 || target.height() == 0 || !m_context.healthy())
    {
        error = "Invalid WebGPU text target or unhealthy device.";
        return false;
    }
    if (depthSource != nullptr &&
        (depthSource->width() != target.width() || depthSource->height() != target.height() ||
         depthSource->samples() != target.samples()))
    {
        error = "WebGPU text color and depth attachments must have matching dimensions and samples.";
        return false;
    }
    for (const auto& run : runs)
    {
        if (!std::ranges::all_of(run.baseline, [](float value) { return std::isfinite(value); }) ||
            !std::ranges::all_of(run.linearColor, [](float value) { return std::isfinite(value) && value >= 0; }) ||
            run.linearColor[3] > 1 ||
            (run.scissor.has_value() && ((*run.scissor)[2] < 0 || (*run.scissor)[3] < 0)) ||
            (run.clipFromPixel.has_value() && !run.clipFromPixel->allFinite()) ||
            run.alignment < engine::LabelHorizontalAlignment::Center || run.alignment > engine::LabelHorizontalAlignment::End)
        {
            error = "Invalid WebGPU text position, color, alignment, or scissor.";
            return false;
        }
        if (!m_font->prepare(run.text, error))
            return false;
    }
    struct Batch
    {
        Eigen::Matrix4f transform;
        engine::ScriptGraphics::Clip scissor;
        std::vector<MeshVertex> vertices;
        std::vector<std::uint32_t> indices;
    };
    std::vector<Batch> batches;
    Eigen::Matrix4f orthographic = math::Ortho2D(0.0f, static_cast<float>(target.width()),
                                                0.0f, static_cast<float>(target.height()));
    std::vector<ttf::GlyphInstance> glyphs;
    for (const auto& run : runs)
    {
        const auto transform = run.clipFromPixel.value_or(orthographic);
        if (batches.empty() || !(batches.back().transform.array() == transform.array()).all() ||
            batches.back().scissor != run.scissor)
            batches.push_back({ transform, run.scissor, {}, {} });
        auto& vertices = batches.back().vertices;
        auto& indices = batches.back().indices;
        float x = run.baseline[0], y = run.baseline[1];
        if (run.alignment == engine::LabelHorizontalAlignment::Center)
            x -= m_font->width(run.text) * 0.5f;
        else if (run.alignment == engine::LabelHorizontalAlignment::End)
            x -= m_font->width(run.text);
        glyphs.clear();
        std::pair<float, float> end;
        if (!m_font->layout(run.text, x, y, glyphs, end, error))
            return false;
        for (const auto& glyph : glyphs)
        {
            if (vertices.size() > std::numeric_limits<std::uint32_t>::max() - 4)
            {
                error = "The WebGPU glyph batch exceeds the index limit.";
                return false;
            }
            auto first = static_cast<std::uint32_t>(vertices.size());
            for (auto corner : { Eigen::Vector2f(0, 0), Eigen::Vector2f(1, 0),
                                 Eigen::Vector2f(0, 1), Eigen::Vector2f(1, 1) })
            {
                Eigen::Vector2f position = glyph.position + glyph.size.cwiseProduct(corner);
                Eigen::Vector2f uv = glyph.texCoord + glyph.texSize.cwiseProduct(Eigen::Vector2f(corner.x(), 1 - corner.y()));
                vertices.push_back({ { position.x(), position.y(), 0 },
                                     { 0, 0, 1 }, { uv.x(), uv.y() }, run.linearColor });
            }
            for (auto offset : { 0u, 1u, 2u, 2u, 1u, 3u })
                indices.push_back(first + offset);
        }
    }
    if (std::ranges::all_of(batches, [](const auto& batch) { return batch.vertices.empty(); }))
        return true;
    if (m_revision != m_font->revision())
    {
        const auto& image = m_font->image();
        auto width = static_cast<unsigned int>(image.getWidth());
        auto height = static_cast<unsigned int>(image.getHeight());
        std::vector<std::byte> texels(static_cast<std::size_t>(width) * height * 4, std::byte{ 255 });
        for (unsigned int y = 0; y < height; ++y)
            for (unsigned int x = 0; x < width; ++x)
                texels[(static_cast<std::size_t>(y) * width + x) * 4 + 3] =
                    image.getPixels()[static_cast<std::size_t>(y) * image.getPitch() + x];
        Texture2D::Options options;
        options.sRGB = false;
        options.mipmaps = false;
        options.addressU = options.addressV = wgpu::AddressMode::ClampToEdge;
        auto texture = Texture2D::create(m_context, width, height, texels, options, error);
        if (texture == nullptr)
            return false;
        m_texture = std::move(texture);
        m_revision = m_font->revision();
    }
    if (m_samples != target.samples() || m_format != target.format() || m_depthTest != (depthSource != nullptr))
    {
        LitMeshPipeline::Options options;
        options.samples = target.samples();
        options.colorFormat = target.format();
        options.blend = LitMeshPipeline::Options::Blend::Alpha;
        options.cullMode = wgpu::CullMode::None;
        options.depthTest = depthSource != nullptr;
        options.depthWrite = false;
        if (!m_pipeline.initialize(options, error))
            return false;
        m_samples = target.samples();
        m_format = target.format();
        m_depthTest = options.depthTest;
    }
    auto encoder = m_context.device().CreateCommandEncoder();
    auto pass = target.beginPass(encoder, {}, false, false, true,
                                 depthSource != nullptr ? depthSource->depthView() : nullptr);
    bool success = true;
    for (const auto& batch : batches)
    {
        if (batch.vertices.empty() || !setScriptScissor(pass, batch.scissor, target))
            continue;
        auto mesh = Mesh::create(m_context, batch.vertices, batch.indices, error);
        if (mesh == nullptr)
        {
            success = false;
            break;
        }
        LitMeshPipeline::Parameters parameters;
        parameters.lighting = LitMeshPipeline::Parameters::Lighting::Unlit;
        std::copy_n(batch.transform.data(), 16, parameters.clipFromModel.begin());
        if (!m_pipeline.draw(pass, *mesh, *m_texture, parameters, error))
        {
            success = false;
            break;
        }
    }
    pass.End();
    if (!success)
        return false;
    auto commands = encoder.Finish();
    m_context.queue().Submit(1, &commands);
    if (!m_context.healthy())
    {
        error = "WebGPU text rendering failed.";
        return false;
    }
    return true;
}

} // namespace celestia::render::webgpu

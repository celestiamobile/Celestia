// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <Eigen/Core>

#include <celengine/labelalignment.h>
#include <celengine/scriptgraphics.h>
#include "mesh.h"

namespace celestia::ttf { class FontAtlas; }

namespace celestia::render::webgpu
{

class RenderTarget;

class TextRenderer
{
public:
    struct Run
    {
        std::string_view text;
        std::array<float, 2> baseline;
        std::array<float, 4> linearColor{ 1, 1, 1, 1 };
        engine::LabelHorizontalAlignment alignment{ engine::LabelHorizontalAlignment::Start };
        std::optional<Eigen::Matrix4f> clipFromPixel;
        engine::ScriptGraphics::Clip scissor;
    };

    struct ShapedRun
    {
        std::u16string_view text;
        std::array<float, 2> baseline;
        std::array<float, 4> linearColor{ 1, 1, 1, 1 };
        engine::LabelHorizontalAlignment alignment{ engine::LabelHorizontalAlignment::Start };
        std::optional<Eigen::Matrix4f> clipFromPixel;
        engine::ScriptGraphics::Clip scissor;
    };

    static std::unique_ptr<TextRenderer> create(Context&, const std::filesystem::path&, std::string& error,
                                                 int dpi = 96, float scale = 1);
    static std::unique_ptr<TextRenderer> create(Context&, std::span<const std::filesystem::path>, std::string& error,
                                                 int dpi = 96, float scale = 1);
    ~TextRenderer();
    bool render(std::span<const Run>, const RenderTarget&, std::string& error, const RenderTarget* depthSource = nullptr);
    bool renderShaped(std::span<const ShapedRun>, const RenderTarget&, std::string& error,
                      const RenderTarget* depthSource = nullptr);
    bool measure(std::u16string_view, std::pair<float, float>& advance, std::string& error);
    int height() const;
    int ascent() const;
    int descent() const;

private:
    TextRenderer(Context&, std::unique_ptr<ttf::FontAtlas>);
    Context& m_context;
    std::unique_ptr<ttf::FontAtlas> m_font;
    std::unique_ptr<Texture2D> m_texture;
    LitMeshPipeline m_pipeline;
    std::uint64_t m_revision{ 0 };
    std::uint32_t m_samples{ 0 };
    wgpu::TextureFormat m_format{ wgpu::TextureFormat::Undefined };
    bool m_depthTest{ false };
};

} // namespace celestia::render::webgpu

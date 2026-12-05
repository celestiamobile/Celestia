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
#include <span>
#include <string>
#include <vector>

#include <celengine/rendercolors.h>
#include <celrender/skygriddata.h>

class Observer;
class Universe;

namespace celestia::render::webgpu
{

class Context;
class RenderTarget;

class SkyLines
{
public:
    struct Options
    {
        bool showAsterisms{ false };
        bool showBoundaries{ false };
        Color asterismColor{ engine::RendererColors::defaults().Constellation };
        Color boundaryColor{ engine::RendererColors::defaults().Boundary };
        std::array<float, 2> asterismFade{ 600, 6.52e4f };
        std::array<float, 2> boundaryFade{ 6, 20 };
        float width{ 1 };
        RenderFlags gridFlags{ RenderFlags::ShowNothing };
        engine::RendererColors gridColors{ engine::RendererColors::defaults() };
        std::vector<std::filesystem::path> labelFonts;
        int screenDpi{ 96 };
        float textScale{ 1 };
        bool rightToLeft{ false };
    };

    explicit SkyLines(Context&);
    ~SkyLines();
    bool render(const Observer&, const Universe&, const Options&, RenderTarget&, std::string& error);
    std::span<const SkyGridLabel> gridLabels() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace celestia::render::webgpu

// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include <celengine/marker.h>

namespace celestia::render::webgpu
{

class Context;
class RenderTarget;

struct ScreenMarker
{
    engine::MarkerSymbol symbol;
    std::array<float, 2> center;
    float size;
    Color color;
    float depth{ 1 };
    bool occludable{ true };
    std::optional<float> pointerAngle;
};

class MarkerRenderer
{
public:
    explicit MarkerRenderer(Context&);
    ~MarkerRenderer();
    bool render(std::span<const ScreenMarker>, int screenDpi, double time,
                 const RenderTarget& display, const RenderTarget* depthSource, std::string& error);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace celestia::render::webgpu

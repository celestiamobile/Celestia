// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <optional>
#include <span>

#include <Eigen/Core>

namespace celestia::engine
{

class ScriptGraphics
{
public:
    enum class Primitive { Points, Lines, LineLoop, LineStrip, Triangles, TriangleStrip, TriangleFan };
    enum class Blend { Zero, One, SrcColor, OneMinusSrcColor, DstColor, OneMinusDstColor,
                       SrcAlpha, OneMinusSrcAlpha, DstAlpha, OneMinusDstAlpha, SrcAlphaSaturate };
    using Clip = std::optional<std::array<int, 4>>;
    struct Vertex
    {
        float x, y, u, v, r, g, b, a;
    };
    struct Parameters
    {
        Eigen::Matrix4f transform;
        std::array<float, 4> color;
        float pointSize;
        float lineWidth;
        bool textured;
        bool vertexColors;
        bool blendEnabled;
        Blend source;
        Blend destination;
    };

    virtual ~ScriptGraphics() = default;
    virtual void draw(Primitive, std::span<const Vertex>, const Parameters&) = 0;
    virtual void color(const std::array<float, 4>&) = 0;
    virtual void clip(const Clip&) = 0;
    virtual bool textureParameter(unsigned int name, int value) = 0;
};

} // namespace celestia::engine

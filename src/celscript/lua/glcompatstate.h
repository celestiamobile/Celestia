// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>

#include <celengine/scriptgraphics.h>

namespace celestia::scripts
{

struct GraphicsState
{
    GraphicsState();
    std::array<Eigen::Matrix4f, 8> modelViewStack;
    std::array<Eigen::Matrix4f, 4> projectionStack;
    int modelViewPosition{ 0 };
    int projectionPosition{ 0 };
    int matrixMode;
    float pointSize{ 1 };
    float lineWidth{ 1 };
    std::array<float, 4> color{ 1, 1, 1, 1 };
    bool blendEnabled{ false };
    unsigned int blendSrc;
    unsigned int blendDst;
    unsigned int primitive;
    int vertexCounter{ 0 };
    int texCoordCounter{ 0 };
    int colorCounter{ 0 };
    std::array<engine::ScriptGraphics::Vertex, 16> vertices{};
    engine::ScriptGraphics::Clip clip;
    engine::ScriptGraphics* backend{ nullptr };
};

class GraphicsScope
{
public:
    GraphicsScope(GraphicsState&, engine::ScriptGraphics*);
    ~GraphicsScope();
    GraphicsScope(const GraphicsScope&) = delete;
    GraphicsScope& operator=(const GraphicsScope&) = delete;

private:
    GraphicsState* m_previous;
};

} // namespace celestia::scripts

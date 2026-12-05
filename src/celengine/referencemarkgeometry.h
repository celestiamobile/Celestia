// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <cstdint>
#include <vector>
#include <Eigen/Core>

#include "bodylabels.h"

class Observer;

namespace celestia::engine
{

struct ReferencePrimitive
{
    enum class Mode { Triangles, Lines };
    Mode mode{ Mode::Triangles };
    std::vector<Eigen::Vector3f> vertices;
    std::vector<std::uint32_t> indices;
    Eigen::Matrix4f worldFromLocal{ Eigen::Matrix4f::Identity() };
    Color color{ Color::White };
    float width{ 1 };
    bool depthWrite{ true };
};

struct ReferenceMarkGeometry
{
    std::vector<ReferencePrimitive> primitives;
    std::vector<BodyLabel> labels;
};

struct ReferenceMarkParameters
{
    const Observer& observer;
    const RendererColors& colors;
    Eigen::Vector3f position;
    float discSize;
};

ReferencePrimitive referenceArrowGeometry();

} // namespace celestia::engine

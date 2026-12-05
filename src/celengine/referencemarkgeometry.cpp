// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "referencemarkgeometry.h"

#include <numbers>
#include <celmath/mathlib.h>

namespace celestia::engine
{

ReferencePrimitive referenceArrowGeometry()
{
    constexpr unsigned int sections = 30;
    ReferencePrimitive result;
    auto& vertices = result.vertices;
    vertices.reserve(sections * 3 + 3);
    vertices.emplace_back(Eigen::Vector3f::Zero());
    vertices.emplace_back(0, 0, 0.85f);
    vertices.emplace_back(0, 0, 0.85f + 0.10f);
    for (unsigned int i = 0; i < sections; ++i)
    {
        float s, c;
        math::sincos(i * 2.0f * std::numbers::pi_v<float> / sections, s, c);
        vertices.emplace_back(0.010f * s, 0.010f * c, 0);
        vertices.emplace_back(0.010f * s, 0.010f * c, 0.85f);
        vertices.emplace_back(0.025f * s, 0.025f * c, 0.85f);
    }
    constexpr unsigned int circleSize = (sections + 1) * 3;
    constexpr unsigned int shaftSize = 3 + sections * 6;
    constexpr unsigned int annulusSize = (sections + 1) * 3;
    constexpr unsigned int headSize = (sections + 1) * 3;
    result.indices.resize(circleSize + shaftSize + annulusSize + headSize);
    auto* circle = result.indices.data();
    auto* shaft = circle + circleSize;
    auto* annulus = shaft + shaftSize;
    auto* head = annulus + annulusSize;
    auto* c = circle;
    auto* s = shaft;
    auto* a = annulus;
    auto* h = head;
    for (unsigned int i = 0; i <= sections; ++i)
    {
        unsigned int index = i < sections ? i : 0;
        auto v0 = 3 + index * 3;
        auto v1 = v0 + 1, v2 = v0 + 2;
        if (i > 0)
            *c++ = v0;
        *c++ = 0;
        *c++ = v1;
        if (i > 0)
        {
            *s++ = v0;
            *s++ = v0;
            *s++ = index * 3 + 1;
            *s++ = v1;
        }
        *s++ = v0;
        *s++ = v1;
        if (i > 0)
            *a++ = v2;
        *a++ = v2;
        *a++ = 1;
        if (i > 0)
            *h++ = v2;
        *h++ = 2;
        *h++ = v2;
    }
    *c = circle[1];
    *s = shaft[0];
    *a = annulus[1];
    *h = head[1];
    return result;
}

} // namespace celestia::engine

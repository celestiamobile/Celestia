//
// warpmesh.cpp
//
// Copyright © 2020-2025 Celestia Development Team. All rights reserved.
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "warpmesh.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <fstream>
#include <istream>
#include <string_view>
#include <utility>

#include <celmath/mathlib.h>
#include <celutil/fsutils.h>
#include <celutil/logger.h>

using namespace std::string_view_literals;
using celestia::util::GetLogger;

namespace math = celestia::math;
namespace util = celestia::util;

namespace {

constexpr std::uint32_t MaxDimension = 1024;

constexpr std::string_view RegularGridError = "Only monotonic grid warp meshes are supported\n"sv;

bool
readVertex(std::istream& in, WarpMesh::WarpVertex* vertex,
           std::uint32_t nx, std::uint32_t x, std::uint32_t y)
{
    assert(vertex != nullptr);
    if (!(in >> vertex->x >> vertex->y >> vertex->u >> vertex->v >> vertex->i))
    {
        GetLogger()->error("Failed to read mesh data\n");
        return false;
    }

    if (vertex->u < 0.0f || vertex->u > 1.0f ||
        vertex->v < 0.0f || vertex->v > 1.0f ||
        vertex->i < 0.0f || vertex->i > 1.0f)
    {
        GetLogger()->error("Missing vertices are not supported\n");
        return false;
    }

    if (!(std::isfinite(vertex->x) && std::isfinite(vertex->y) &&
          std::isfinite(vertex->u) && std::isfinite(vertex->v) &&
          std::isfinite(vertex->i)))
    {
        GetLogger()->error("Mesh vertex properties must be finite\n");
        return false;
    }

    // Check that the points form a regular grid
    if (x > 0)
    {
        const WarpMesh::WarpVertex* left = vertex - 1;
        if (left->x >= vertex->x || left->y != vertex->y)
        {
            GetLogger()->error(RegularGridError);
            return false;
        }
    }

    if (y > 0)
    {
        const WarpMesh::WarpVertex* up = vertex - nx;
        if (up->x != vertex->x || up->y >= vertex->y)
        {
            GetLogger()->error(RegularGridError);
            return false;
        }
    }

    return true;
}

inline void
normalizeUV(float& u, float& v)
{
    // Texture coordinate is [0, 1], normalize to [-1, 1]
    u = u * 2 - 1;
    v = v * 2 - 1;
}

inline void
interpolateUV(float f, const WarpMesh::WarpVertex* a, const WarpMesh::WarpVertex* b, float& u, float& v)
{
    u = math::lerp(a->u, b->u, f);
    v = math::lerp(a->v, b->v, f);
    normalizeUV(u, v);
}

void
interpolateTriangle(const WarpMesh::WarpVertex* v1,
                    const WarpMesh::WarpVertex* v2,
                    const WarpMesh::WarpVertex* v3,
                    float w1, float w2,
                    float& u, float& v)
{
    float w3 = 1.0f - w1 - w2;
    u = w1 * v1->u + w2 * v2->u + w3 * v3->u;
    v = w1 * v1->v + w2 * v2->v + w3 * v3->v;
}

void
interpolateQuad(const WarpMesh::WarpVertex* bottomRight, std::uint32_t nx, float x, float y, float& u, float& v)
{
    const WarpMesh::WarpVertex* const bottomLeft = bottomRight - 1U;
    const WarpMesh::WarpVertex* const topLeft = bottomLeft - nx;
    const WarpMesh::WarpVertex* const topRight = bottomRight - nx;

    // Barycentric interpolation on the grid cell normalized to the unit square
    if (float fx = (x - topLeft->x) / (topRight->x - topLeft->x),
              fy = (y - topLeft->y) / (bottomLeft->y - topLeft->y);
        fx + fy < 1.0f)
    {
        // top left triangle
        interpolateTriangle(bottomLeft, topLeft, topRight, fy, 1.0f - fx - fy, u, v);
    }
    else
    {
        // bottom right triangle
        interpolateTriangle(bottomLeft, topRight, bottomRight, 1.0f - fx, 1.0f - fy, u, v);
    }

    normalizeUV(u, v);
}

} // end unnamed namespace

WarpMesh::WarpMesh(std::uint32_t nx, std::uint32_t ny,
                   std::vector<WarpVertex>&& data) :
    m_nx(nx),
    m_ny(ny),
    m_data(std::move(data))
{
    // to simplify interpolation, store the y coordinates of the grid rows
    // in a separate structure
    m_yCoords.reserve(ny);
    for (std::uint32_t i = 0; i < m_data.size(); i += m_nx)
        m_yCoords.push_back(m_data[i].y);
}

WarpMesh::~WarpMesh() = default;

std::vector<std::uint32_t>
WarpMesh::indices() const
{
    std::vector<std::uint32_t> result;
    result.reserve((m_nx - 1U) * (m_ny - 1U) * 6U);
    for (std::uint32_t y = 0; y < m_ny - 1; ++y)
        for (std::uint32_t x = 0; x < m_nx - 1; ++x)
        {
            auto index = y * m_nx + x;
            result.insert(result.end(), { index + m_nx, index, index + 1,
                                          index + m_nx, index + 1, index + m_nx + 1 });
        }
    return result;
}

bool WarpMesh::mapVertex(float x, float y, float& u, float& v) const
{
    if (x < m_data[0].x || x > m_data[m_nx - 1U].x || y < m_yCoords[0] || y > m_yCoords[m_ny - 1U])
        return false;

    const auto xStart = m_data.begin();
    const auto xEnd = xStart + m_nx;
    auto xIt = std::lower_bound(xStart, xEnd, x,
                                [](const WarpVertex& vtx, float xc) { return vtx.x < xc; });
    if (xIt == xEnd)
        return false;
    const auto xIndex = static_cast<std::uint32_t>(xIt - xStart);

    auto yStart = m_yCoords.begin();
    auto yEnd = m_yCoords.end();
    auto yIt = std::lower_bound(yStart, yEnd, y);
    if (yIt == yEnd)
        return false;
    const auto yIndex = static_cast<std::uint32_t>(yIt - yStart);

    const WarpVertex* vertex = m_data.data() + (yIndex * m_nx + xIndex);
    if (xIt->x == x || xIndex == 0)
    {
        // Special case: exactly on x gridline
        if (*yIt == y || yIndex == 0)
        {
            // Extra special case: exactly on grid point
            u = vertex->u;
            v = vertex->v;
            return true;
        }

        const WarpVertex* upVertex = vertex - m_nx;
        float f = (y - upVertex->y) / (vertex->y - upVertex->y);
        interpolateUV(f, upVertex, vertex, u, v);
        return true;
    }

    if (*yIt == y || yIndex == 0)
    {
        // Special case: exactly on y gridline
        const WarpVertex* leftVertex = vertex - 1U;
        float f = (x - leftVertex->x) / (vertex->x - leftVertex->x);
        interpolateUV(f, leftVertex, vertex, u, v);
        return true;
    }

    interpolateQuad(vertex, m_nx, x, y, u, v);
    return true;
}

std::unique_ptr<WarpMesh>
WarpMesh::load(const std::filesystem::path& name)
{
    constexpr std::uint32_t MESHTYPE_RECT = 2;

    std::ifstream f("warp" / name);
    if (!f.good())
        return nullptr;

    std::uint32_t type, nx, ny;
    if (!(f >> type))
    {
        GetLogger()->error("Failed to read mesh header\n");
        return nullptr;
    }

    if (type != MESHTYPE_RECT)
    {
        GetLogger()->error("Unsupported mesh type found: {}\n", type);
        return nullptr;
    }

    if (!(f >> nx >> ny))
    {
        GetLogger()->error("Failed to read mesh header\n");
        return nullptr;
    }

    if (nx < 2U || ny < 2U)
    {
        GetLogger()->error("Row and column numbers should be larger than 2\n");
        return nullptr;
    }

    if (nx > MaxDimension || ny > MaxDimension)
    {
        GetLogger()->error("Row and column numbers should be smaller than {}\n", MaxDimension);
        return nullptr;
    }

    std::vector<WarpVertex> data;
    data.reserve(nx * ny);
    for (std::uint32_t y = 0; y < ny; ++y)
    {
        for (std::uint32_t x = 0; x < nx; ++x)
        {
            WarpVertex* ptr = &data.emplace_back();
            if (!readVertex(f, ptr, nx, x, y))
                return nullptr;
        }
    }

    GetLogger()->info("Read a mesh of {} x {}\n", nx, ny);
    return std::make_unique<WarpMesh>(nx, ny, std::move(data));
}

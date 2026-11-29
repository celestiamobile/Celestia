// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>

#include <Eigen/Core>
#include <Eigen/Geometry>
#include <Eigen/LU>

namespace celestia::render::detail
{

// For a point on the ring, (clipX, clipY, clipW) = H * (ringX, ringZ, 1).
// Its inverse applied to (ndcX, ndcY, 1) gives (ringX, ringZ, 1) / eyeDepth.
inline std::optional<Eigen::Matrix3d>
ringFromNdc(const Eigen::Matrix4f& projection, const Eigen::Matrix4f& modelview)
{
    const Eigen::Matrix4d mvp = projection.cast<double>() * modelview.cast<double>();
    Eigen::Matrix3d plane;
    constexpr std::array<int, 3> rows{0, 1, 3};
    constexpr std::array<int, 3> cols{0, 2, 3};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            plane(i, j) = mvp(rows[i], cols[j]);

    if (!plane.fullPivLu().isInvertible())
        return std::nullopt;
    return plane.inverse().eval();
}

struct RingSlice
{
    // Clipping a rectangle by two half planes adds at most two vertices.
    std::array<std::array<float, 3>, 6> vertices{};
    std::size_t count{0};
};

enum class RingSlicePart { Surface, NearFringe, FarFringe };

inline RingSlice
makeRingSlice(const Eigen::Matrix3d& fromNdc, const Eigen::Matrix4f& mv, const Eigen::Matrix4f& projection,
              double nearDistance, double farDistance, bool excludeFar, double outerRadius,
              RingSlicePart part = RingSlicePart::Surface)
{
    RingSlice result;
    const Eigen::Vector3d invDepth = fromNdc.row(2);
    std::array<Eigen::Vector2d, 6> polygon{{{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}};
    std::size_t count = 4;
    std::optional<double> fixedDepth;
    if (mv(2, 0) == 0.0f && mv(2, 2) == 0.0f)
    {
        // A whole coplanar ring belongs to just one interval, including at equality.
        const double depth = -mv(2, 3);
        if (part != RingSlicePart::Surface || depth < nearDistance || depth > farDistance ||
            (excludeFar && depth == farDistance))
            return result;
    }
    else
    {
        auto clip = [&](const Eigen::Vector3d& line)
        {
            std::array<Eigen::Vector2d, 6> next;
            std::size_t n = 0;
            Eigen::Vector2d a = polygon[count - 1];
            double da = line.dot(a.homogeneous());
            for (std::size_t i = 0; i < count; ++i)
            {
                const auto& b = polygon[i];
                double db = line.dot(b.homogeneous());
                if ((da < 0 && db > 0) || (da > 0 && db < 0))
                    next[n++] = (db * a - da * b) / (db - da);
                if (db >= 0)
                    next[n++] = b;
                a = b;
                da = db;
            }
            std::copy_n(next.begin(), n, polygon.begin());
            count = n;
        };
        const double center = -mv(2, 3);
        const double extent = outerRadius * std::hypot(double(mv(2, 0)), double(mv(2, 2)));
        if (part == RingSlicePart::Surface)
        {
            nearDistance = std::max(nearDistance, center - extent);
            farDistance = std::min(farDistance, center + extent);
            if (nearDistance >= farDistance)
                return result;
            clip(invDepth - Eigen::Vector3d(0, 0, 1.0 / farDistance));
            if (count < 3)
                return result;
            clip(Eigen::Vector3d(0, 0, 1.0 / nearDistance) - invDepth);
        }
        else
        {
            // A covered line/MSAA sample may lie just beyond the projection
            // of the plane. Keep its ownership independent of unrelated far objects.
            const double depth = part == RingSlicePart::FarFringe ? center + extent : center - extent;
            if (depth < nearDistance || depth > farDistance || (excludeFar && depth == farDistance))
                return result;
            fixedDepth = 1.0 / depth;
            Eigen::Vector3d edge = invDepth - Eigen::Vector3d(0, 0, *fixedDepth);
            clip(part == RingSlicePart::FarFringe ? -edge : edge);
        }
    }

    for (std::size_t i = 0; i < count; ++i)
    {
        const auto& v = polygon[i];
        double z = -projection(2, 2) + projection(2, 3) * fixedDepth.value_or(invDepth.dot(v.homogeneous()));
        result.vertices[i] = {static_cast<float>(v.x()), static_cast<float>(v.y()),
                              static_cast<float>(std::clamp(z, -1.0, 1.0))};
    }
    result.count = count;
    return result;
}

} // namespace celestia::render::detail

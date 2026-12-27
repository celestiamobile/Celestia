// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <Eigen/Core>

namespace celestia::engine
{

struct alignas(16) SurfaceParams
{
    static constexpr unsigned int Slot = 2;
    Eigen::Matrix<float, 4, 4, Eigen::DontAlign> modelView, projection, mvp;
    Eigen::Vector4f ambient, eye;
    std::array<Eigen::Vector4f, 4> direction, diffuse;
    std::array<Eigen::Vector4f, 2> uv;
    float exposure, meshWeight, padding[2];
};

static_assert(sizeof(SurfaceParams) == 400);

} // namespace celestia::engine

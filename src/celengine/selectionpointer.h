// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <Eigen/Core>

namespace celestia::engine
{

struct alignas(16) SelectionPointerParams
{
    static constexpr unsigned int Slot = 1;
    using Matrix = Eigen::Matrix<float, 4, 4, Eigen::DontAlign>;
    Matrix modelView;
    Matrix projection;
    Matrix mvp;
    Eigen::Vector4f color;
    Eigen::Vector4f u;
    Eigen::Vector4f v;
    Eigen::Vector4f shape;
};

static_assert(sizeof(SelectionPointerParams) == 256);

struct alignas(16) CrosshairParams
{
    static constexpr unsigned int Slot = 1;
    SelectionPointerParams::Matrix mvp;
    Eigen::Vector4f color;
    Eigen::Vector4f shape;
    Eigen::Vector4f viewOrigin;
};

static_assert(sizeof(CrosshairParams) == 112);

} // namespace celestia::engine

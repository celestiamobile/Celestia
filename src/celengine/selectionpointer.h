// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <memory>
#include <Eigen/Core>
#include <celrender/commandencoder.h>
#include <celrender/vertexobject.h>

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

struct MarkerInstance
{
    SelectionPointerParams::Matrix mvp{ SelectionPointerParams::Matrix::Zero() };
    Eigen::Vector4f color{ Eigen::Vector4f::Zero() };
};

struct alignas(16) CrosshairParams
{
    static constexpr unsigned int Slot = 1;
    Eigen::Vector4f shape;
    Eigen::Vector4f viewOrigin;
    std::array<MarkerInstance, 16> markers;
};

static_assert(sizeof(CrosshairParams) == 1312);

struct MarkerBatch
{
    CrosshairParams params;
    gpu::VertexObject::Draw draw{};
    std::size_t count{};
    std::unique_ptr<gpu::CommandEncoder> encoder;
};

} // namespace celestia::engine

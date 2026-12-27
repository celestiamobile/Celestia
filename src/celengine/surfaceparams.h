// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <cstddef>
#include <Eigen/Core>

namespace celestia::engine
{

struct alignas(16) SurfaceParams
{
    static constexpr unsigned int Slot = 16;
    Eigen::Matrix<float, 4, 4, Eigen::DontAlign> modelView, projection, mvp;
    Eigen::Vector4f ambient, eye;
    std::array<Eigen::Vector4f, 4> direction, diffuse, specular, halfVector;
    std::array<Eigen::Vector4f, 6> uv;
    float exposure, meshWeight, shininess, nightScale;
    float emissionScale, eclipseLinear, cloudOffset, cloudHorizon;
    struct Eclipse
    {
        Eigen::Vector4f s, t, geometry, source;
    };
    std::array<Eclipse, 12> eclipses;

    static constexpr std::size_t size(bool shadowed)
    {
        return shadowed ? sizeof(SurfaceParams) : offsetof(SurfaceParams, eclipses);
    }

    void init(const Eigen::Matrix4f& mv, const Eigen::Matrix4f& proj, float cameraExposure)
    {
        modelView = mv;
        projection = proj;
        mvp = projection * modelView;
        direction.fill(Eigen::Vector4f::Zero());
        diffuse.fill(Eigen::Vector4f::Zero());
        specular.fill(Eigen::Vector4f::Zero());
        halfVector.fill(Eigen::Vector4f::Zero());
        uv.fill(Eigen::Vector4f::Zero());
        exposure = cameraExposure;
        meshWeight = 1.0f;
        shininess = 0.0f;
        nightScale = emissionScale = 1.0f;
        eclipseLinear = cloudOffset = cloudHorizon = 0.0f;
    }
};

static_assert(sizeof(SurfaceParams) == 1376);
static_assert(SurfaceParams::size(false) == 608);

} // namespace celestia::engine

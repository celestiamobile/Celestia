// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <cstddef>
#include <Eigen/Core>

namespace celestia::engine
{

struct LocalShadowParams
{
    static constexpr unsigned int TextureUnit = 13;
    static constexpr unsigned int DepthSlot = 35;
    Eigen::Matrix<float, 4, 4, Eigen::DontAlign> matrix;
    Eigen::Vector4f nearAndScale;

    void init(const Eigen::Matrix4f& light, const Eigen::Vector3f& nearMap, float depthPerKm)
    {
        matrix = light;
        matrix.topRows<3>() *= 0.5f;
        matrix.col(3).head<3>().array() += 0.5f;
        nearAndScale << nearMap, depthPerKm;
    }
};
static_assert(sizeof(LocalShadowParams) == 80);

struct alignas(16) RingParams
{
    static constexpr unsigned int Slot = 2;
    Eigen::Matrix<float, 4, 4, Eigen::DontAlign> modelView, projection, mvp;
    Eigen::Vector4f ambient, eye, dimensions, farPlane, settings;
    std::array<Eigen::Vector4f, 3> fromPixel;
    std::array<Eigen::Vector4f, 4> direction, diffuse, s, t;
};
static_assert(sizeof(RingParams) == 576);

struct alignas(16) SurfaceParams
{
    static constexpr unsigned int Slot = 16;
    static constexpr unsigned int HorizonSlot = 14;
    static constexpr unsigned int ScatteringSlot = 17;
    static constexpr unsigned int RingSlot = 19;
    static constexpr unsigned int HeightSlot = 21;
    static constexpr unsigned int DetailSlot = 23;
    static constexpr unsigned int ParentSlot = 25;
    static constexpr unsigned int RegionSlot = 27;
    Eigen::Matrix<float, 4, 4, Eigen::DontAlign> modelView;
    Eigen::Matrix<float, 4, 3, Eigen::DontAlign> atmosphereScale;
    Eigen::Vector3f modelUnitsPerRadius;
    float padding{};
    Eigen::Matrix<float, 4, 4, Eigen::DontAlign> mvp;
    Eigen::Vector4f ambient, eye;
    std::array<Eigen::Vector4f, 4> direction, diffuse, specular, halfVector;
    std::array<Eigen::Vector4f, 6> uv;
    Eigen::Vector2f meshWeights;
    float exposure, shininess, nightScale, emissionScale;
    float eclipseLinear, cloudOffset;
    Eigen::Vector3f atmosphereOrigin;
    float cloudHorizon;
    Eigen::Vector4f radii, mie, rayleigh, mieExtinction, extinction;
    Eigen::Vector4f ringPlane, ringCenter, ringScale, ringLOD;
    struct Eclipse
    {
        Eigen::Vector4f s, t, geometry, source;
    };
    std::array<Eclipse, 12> eclipses;
    Eigen::Vector4f terrainAxes, terrainEye, heightRange, groundTransform, cloudTransform;
    Eigen::Vector4f heightTile, heightParent, heightSurvey;
    Eigen::Vector4i heightPages;
    std::array<Eigen::Vector4f, 3> regionTransforms;
    Eigen::Vector4f regionLoaded, uncoveredColor;
    std::array<int, 64> regionalBase;

    void clearEclipses()
    {
        const auto zero = Eigen::Vector4f::Zero();
        eclipses.fill({ zero, zero, zero, zero });
    }

    static constexpr std::size_t size(unsigned int layout)
    {
        if (layout == 0)
            return offsetof(SurfaceParams, radii);
        if (layout == 1)
            return offsetof(SurfaceParams, eclipses);
        if (layout == 2)
            return offsetof(SurfaceParams, terrainAxes);
        return layout == 3 ? offsetof(SurfaceParams, regionTransforms) : sizeof(SurfaceParams);
    }

    void init(const Eigen::Matrix4f& mv, const Eigen::Matrix4f& proj, float cameraExposure)
    {
        modelView = mv;
        mvp = proj * modelView;
        atmosphereScale.setZero();
        modelUnitsPerRadius.setZero();
        direction.fill(Eigen::Vector4f::Zero());
        diffuse.fill(Eigen::Vector4f::Zero());
        specular.fill(Eigen::Vector4f::Zero());
        halfVector.fill(Eigen::Vector4f::Zero());
        uv.fill(Eigen::Vector4f::Zero());
        exposure = cameraExposure;
        meshWeights.setOnes();
        shininess = 0.0f;
        nightScale = emissionScale = 1.0f;
        eclipseLinear = cloudOffset = cloudHorizon = 0.0f;
        atmosphereOrigin.setZero();
        radii = mie = rayleigh = mieExtinction = extinction = Eigen::Vector4f::Zero();
        ringPlane = ringCenter = ringScale = ringLOD = Eigen::Vector4f::Zero();
    }
};

static_assert(sizeof(SurfaceParams) == 2016);
static_assert(SurfaceParams::size(3) == 1680);
static_assert(SurfaceParams::size(2) == 1536);
static_assert(SurfaceParams::size(0) == 624);
static_assert(SurfaceParams::size(1) == 768);

} // namespace celestia::engine

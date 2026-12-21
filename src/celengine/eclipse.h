// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#pragma once

#include <Eigen/Core>
#include <array>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <vector>

struct Atmosphere;
namespace celestia::util
{
class AssociativeArray;
}

namespace celestia::engine
{

constexpr unsigned int EclipseProfileSize = 512;
constexpr unsigned int EclipseTextureUnit = 15;

struct EclipseProfile
{
    Eigen::Vector3f sample(float distance) const;

    float                                           radius;
    bool                                            adaptive{ false };
    std::array<Eigen::Vector4f, EclipseProfileSize> pixels; // RGB transmission, radius in km
};

class ResourceSystem;
class EclipseProfileCache
{
public:
    std::shared_ptr<const EclipseProfile> find(ResourceSystem&, const Atmosphere&, double radius,
                                               double distance, double sunAngularRadius, double minimumRadius,
                                               double maximumRadius = std::numeric_limits<double>::infinity());

private:
    struct Entry;
    struct GrazingRay
    {
        double radius;
        double height;
        float refractivity;
        float refractionHeight;
        double impact;
        double bending;
    };
    std::vector<GrazingRay> m_grazingRays;
    std::vector<std::shared_ptr<Entry>> m_entries;
    std::uint64_t m_frame{};
};

double DiscVisibility(double sourceRadius, double occluderRadius, double separation);
double SolarDiscAboveHorizon(double axial, double offset, double radius, double sourceRatio);
double EclipseAtmosphereHeight(const Atmosphere &);
bool   ReadEclipseRefraction(const util::AssociativeArray &, Atmosphere &, double radius);
std::shared_ptr<const EclipseProfile>
GetEclipseProfile(const Atmosphere &, double radius, double distance, double sunAngularRadius,
                  double minimumRadius = 0);
std::string EclipseShaderFunctions();

} // namespace celestia::engine

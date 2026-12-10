// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#pragma once

#include <Eigen/Core>
#include <array>
#include <cstdint>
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
    float                                           radius;
    bool                                            adaptive{ false };
    std::array<Eigen::Vector4f, EclipseProfileSize> pixels; // RGB transmission, radius in km
};

class ResourceSystem;
class EclipseProfileCache
{
public:
    std::shared_ptr<const EclipseProfile> find(ResourceSystem&, const Atmosphere&, double radius,
                                               double distance, double sunAngularRadius, double minimumRadius);

private:
    struct Entry;
    std::vector<std::shared_ptr<Entry>> m_entries;
    std::uint64_t m_frame{};
};

double DiscVisibility(double sourceRadius, double occluderRadius, double separation);
double EclipseAtmosphereHeight(const Atmosphere &);
bool   ReadEclipseRefraction(const util::AssociativeArray &, Atmosphere &, double radius);
std::shared_ptr<const EclipseProfile>
GetEclipseProfile(const Atmosphere &, double radius, double distance, double sunAngularRadius,
                  double minimumRadius = 0);
std::string EclipseShaderFunctions();

} // namespace celestia::engine

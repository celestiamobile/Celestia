// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#pragma once

#include <Eigen/Core>
#include <array>
#include <memory>
#include <string>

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
    std::array<Eigen::Vector3f, EclipseProfileSize> transmission;
};

double DiscVisibility(double sourceRadius, double occluderRadius, double separation);
bool   ReadEclipseRefraction(const util::AssociativeArray &, Atmosphere &);
std::shared_ptr<const EclipseProfile>
GetEclipseProfile(const Atmosphere &, double radius, double distance, double sunAngularRadius);
std::string EclipseShaderFunctions();

} // namespace celestia::engine

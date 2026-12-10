// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#include "eclipse.h"

#include "atmosphere.h"

#include <algorithm>
#include <cassert>
#include <celutil/associativearray.h>
#include <celutil/logger.h>
#include <cmath>
#include <limits>
#include <list>
#include <numbers>
#include <optional>
#include <vector>

namespace celestia::engine
{
namespace
{
constexpr double Pi = std::numbers::pi_v<double>;

double
segment(double angle)
{
    if (angle < .01)
    {
        double a2 = angle * angle;
        return angle * a2 * (2.0 / 3.0 + a2 * (-2.0 / 15.0 + a2 * 4.0 / 315.0));
    }
    return angle - std::sin(angle) * std::cos(angle);
}

double
arcLength(double radius, double ringRadius, double sourceRadius)
{
    if (radius + ringRadius <= sourceRadius)
        return 2 * Pi;
    if (std::abs(radius - ringRadius) >= sourceRadius)
        return 0;
    return 2
           * std::acos(
               std::clamp(
                   (radius * radius + ringRadius * ringRadius - sourceRadius * sourceRadius)
                       / (2 * radius * ringRadius),
                   -1.0,
                   1.0));
}

struct Ray
{
    double          landingRadius;
    double          area;
    Eigen::Vector3d transmission;
};

struct ProfileKey
{
    double          radius;
    double          distance;
    double          angularRadius;
    float           refractivity;
    float           refractionHeight;
    float           rayleighHeight;
    float           mieHeight;
    Eigen::Vector3f rayleigh;
    Eigen::Vector3f absorption;
    float           mie;

    bool operator==(const ProfileKey &) const = default;
};

std::shared_ptr<const EclipseProfile>
buildProfile(const ProfileKey &key)
{
    constexpr unsigned int Annuli       = 2048;
    constexpr unsigned int RaySteps     = 96;
    const double           height       = 16
                                          * std::max(
                                              { static_cast<double>(key.refractionHeight),
                                                static_cast<double>(key.rayleighHeight),
                                                static_cast<double>(key.mieHeight) });
    const double           top          = key.radius + height;
    const double           sourceRadius = key.distance * key.angularRadius;
    std::vector<Ray>       rays;
    rays.reserve(Annuli);
    auto impact = [&](double altitude)
    {
        return (key.radius + altitude)
               * (1 + key.refractivity * std::exp(-altitude / key.refractionHeight));
    };
    for (unsigned int i = 0; i < Annuli; ++i)
    {
        const double    low           = height * i / Annuli;
        const double    high          = height * (i + 1) / Annuli;
        const double    altitude      = (low + high) * .5;
        const double    tangentRadius = key.radius + altitude;
        const double    b             = impact(altitude);
        const double    step          = std::sqrt(top - tangentRadius) / RaySteps;
        double          bending       = 0;
        Eigen::Vector3d opticalDepth  = Eigen::Vector3d::Zero();
        // r = r_tangent + t^2 removes the integrable tangent-point singularity.
        for (unsigned int j = 0; j < RaySteps; ++j)
        {
            double t           = (j + .5) * step;
            double r           = tangentRadius + t * t;
            double h           = r - key.radius;
            double nu          = key.refractivity * std::exp(-h / key.refractionHeight);
            double n           = 1 + nu;
            double nr          = n * r;
            double denominator = std::sqrt((nr - b) * (nr + b));
            double ds          = 4 * t * step / denominator;
            bending += b * nu / (n * key.refractionHeight) * ds;
            Eigen::Vector3d extinction = (key.rayleigh + key.absorption).cast<double>()
                                         * std::exp(-h / key.rayleighHeight);
            extinction.array() += key.mie * std::exp(-h / key.mieHeight);
            opticalDepth += extinction * (nr * ds);
        }
        double lowB  = impact(low);
        double highB = impact(high);
        rays.push_back(
            { std::abs(b - key.distance * bending),
              .5 * (highB - lowB) * (highB + lowB),
              (-opticalDepth.array()).exp().matrix() });
    }
    auto profile            = std::make_shared<EclipseProfile>();
    profile->radius         = static_cast<float>(top + sourceRadius);
    const double sourceArea = Pi * sourceRadius * sourceRadius;
    for (unsigned int i = 0; i < EclipseProfileSize; ++i)
    {
        double          r = static_cast<double>(profile->radius) * i / (EclipseProfileSize - 1);
        Eigen::Vector3d intensity = Eigen::Vector3d::Constant(DiscVisibility(sourceRadius, top, r));
        // Integrate incident ray area, not image area: this includes lens focusing
        // and both images across the axis without a singular point-source Jacobian.
        for (const auto &ray : rays)
            intensity += ray.transmission
                         * (ray.area * arcLength(r, ray.landingRadius, sourceRadius) / sourceArea);
        profile->transmission[i] = intensity.cast<float>();
        if (!profile->transmission[i].allFinite())
        {
            util::GetLogger()->error(
                "Cannot compute eclipse refraction: non-finite ray transmission\n");
            return nullptr;
        }
    }
    return profile;
}
} // namespace

double
DiscVisibility(double sourceRadius, double occluderRadius, double separation)
{
    assert(sourceRadius >= 0 && occluderRadius >= 0 && separation >= 0);
    if (occluderRadius == 0 || separation >= sourceRadius + occluderRadius)
        return 1;
    if (sourceRadius == 0)
        return separation >= occluderRadius ? 1 : 0;
    if (separation <= std::abs(sourceRadius - occluderRadius))
        return sourceRadius <= occluderRadius ? 0 : 1 - std::pow(occluderRadius / sourceRadius, 2);
    double x    = ((separation - occluderRadius) * (separation + occluderRadius)
                   + sourceRadius * sourceRadius)
                  / (2 * separation);
    double y    = std::sqrt(std::max(0.0, (sourceRadius - x) * (sourceRadius + x)));
    double area = sourceRadius * sourceRadius * segment(std::atan2(y, x))
                  + occluderRadius * occluderRadius * segment(std::atan2(y, separation - x));
    return std::clamp(1 - area / (Pi * sourceRadius * sourceRadius), 0.0, 1.0);
}

bool
ReadEclipseRefraction(const util::AssociativeArray &settings, Atmosphere &atmosphere)
{
    const auto *refractivity = settings.getValue("Refractivity");
    const auto *height       = settings.getValue("RefractionScaleHeight");
    if (refractivity == nullptr && height == nullptr)
        return true;
    auto nu = refractivity == nullptr ? std::optional<double>(atmosphere.refractivity) :
                                        refractivity->getNumber();
    auto h  = height == nullptr ? std::optional<double>(atmosphere.refractionScaleHeight) :
                                  settings.getLength<double>("RefractionScaleHeight");
    if (!nu || !h || !std::isfinite(*nu) || !std::isfinite(*h) || *nu < 0 || *nu > .01 || *h < 0
        || *h > std::numeric_limits<float>::max()
        || (*nu > 0 && (static_cast<float>(*nu) <= 0 || static_cast<float>(*h) <= 0)))
    {
        util::GetLogger()->error(
            "Eclipse refraction requires finite Refractivity in [0, 0.01] and a positive "
            "RefractionScaleHeight in km\n");
        return false;
    }
    atmosphere.refractivity          = static_cast<float>(*nu);
    atmosphere.refractionScaleHeight = static_cast<float>(*h);
    return true;
}

std::shared_ptr<const EclipseProfile>
GetEclipseProfile(
    const Atmosphere &atmosphere,
    double            radius,
    double            distance,
    double            sunAngularRadius)
{
    if (atmosphere.refractivity == 0)
        return nullptr;
    const double height       = 16
                                * std::max(
                                    { static_cast<double>(atmosphere.refractionScaleHeight),
                                      static_cast<double>(atmosphere.rayleighScaleHeight),
                                      static_cast<double>(atmosphere.mieScaleHeight) });
    const double sourceRadius = distance * sunAngularRadius;
    const double sourceArea   = Pi * sourceRadius * sourceRadius;
    if (!(std::isfinite(radius) && std::isfinite(distance) && std::isfinite(sunAngularRadius)
          && radius > 0 && distance > radius && sunAngularRadius > 0 && std::isfinite(sourceArea)
          && sourceArea > 0 && radius + height + sourceRadius <= std::numeric_limits<float>::max()
          && std::isfinite(atmosphere.refractivity) && atmosphere.refractivity > 0
          && std::isfinite(atmosphere.refractionScaleHeight) && atmosphere.refractionScaleHeight > 0
          && atmosphere.hasValidScaleHeights()
          && atmosphere.refractivity * (radius / atmosphere.refractionScaleHeight - 1) < 1)
        || !atmosphere.rayleighCoeff.allFinite() || !atmosphere.absorptionCoeff.allFinite()
        || (atmosphere.rayleighCoeff.array() < 0).any()
        || (atmosphere.absorptionCoeff.array() < 0).any() || !std::isfinite(atmosphere.mieCoeff)
        || atmosphere.mieCoeff < 0)
    {
        util::GetLogger()->error(
            "Cannot compute eclipse refraction: invalid geometry, extinction or a ducting "
            "atmospheric profile\n");
        return nullptr;
    }
    // At Earth-Moon distances these cache bins move refracted rays by < 20 m.
    ProfileKey key{ radius,
                    std::round(distance / (radius * 1.e-4)) * radius * 1.e-4,
                    sunAngularRadius < 1.e-6 ? sunAngularRadius :
                                               std::round(sunAngularRadius * 1.e8) / 1.e8,
                    atmosphere.refractivity,
                    atmosphere.refractionScaleHeight,
                    atmosphere.rayleighScaleHeight,
                    atmosphere.mieScaleHeight,
                    atmosphere.rayleighCoeff,
                    atmosphere.absorptionCoeff,
                    atmosphere.mieCoeff };
    using Entry = std::pair<ProfileKey, std::shared_ptr<const EclipseProfile>>;
    thread_local std::list<Entry> cache;
    if (auto found = std::find_if(
            cache.begin(),
            cache.end(),
            [&](const auto &entry) { return entry.first == key; });
        found != cache.end())
    {
        auto profile = found->second;
        cache.splice(cache.begin(), cache, found);
        return profile;
    }
    auto profile = buildProfile(key);
    if (profile == nullptr)
        return nullptr;
    cache.emplace_front(key, profile);
    if (cache.size() > 32)
        cache.pop_back();
    return profile;
}

std::string
EclipseShaderFunctions()
{
    return "const float eclipseProfileSize = " + std::to_string(EclipseProfileSize) + ".0;\n"
           + R"glsl(
uniform sampler2D eclipseProfileTex;
uniform float eclipseLinearOutput;

float eclipseSegment(float angle)
{
    float a2 = angle * angle;
    return angle < 0.01 ? angle * a2 * (0.666666666667 + a2 * (-0.133333333333 + a2 * 0.012698412698))
                       : angle - sin(angle) * cos(angle);
}

float eclipseDiscVisibility(float a, float b, float d)
{
    if (b <= 0.0 || d >= a + b) return 1.0;
    if (a <= 0.0) return d >= b ? 1.0 : 0.0;
    if (d <= abs(a - b)) return a <= b ? 0.0 : 1.0 - (b * b) / (a * a);
    float x = ((d - b) * (d + b) + a * a) / (2.0 * d);
    float y = sqrt(max(0.0, (a - x) * (a + x)));
    float area = a * a * eclipseSegment(atan(y, x))
               + b * b * eclipseSegment(atan(y, d - x));
    return clamp(1.0 - area / (3.14159265359 * a * a), 0.0, 1.0);
}

vec3 eclipseTransmission(float radius, vec4 geometry)
{
    vec3 transmission;
    if (geometry.z > 0.0)
    {
        float u = (clamp(radius * geometry.z, 0.0, 1.0) * (eclipseProfileSize - 1.0) + 0.5) / eclipseProfileSize;
        transmission = texture(eclipseProfileTex, vec2(u, geometry.w)).rgb;
    }
    else
        transmission = vec3(eclipseDiscVisibility(geometry.x, geometry.y, radius));
    // Compatibility for legacy gamma-space lighting; linear rendering is preferred.
    return eclipseLinearOutput > 0.5 ? transmission : pow(max(transmission, vec3(0.0)), vec3(1.0 / 2.2));
}
)glsl";
}

} // namespace celestia::engine

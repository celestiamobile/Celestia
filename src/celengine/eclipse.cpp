// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#include "eclipse.h"

#include "atmosphere.h"
#include "resourcesystem.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <celutil/associativearray.h>
#include <celutil/logger.h>
#include <cmath>
#include <limits>
#include <numbers>
#include <optional>
#include <span>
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

struct Ray
{
    double          landingRadius;
    double          impact;
    Eigen::Vector3d transmission;
};

struct Boundary
{
    double radius{ -1 };
    double visibility{};
};

// Interpolate between traced boundaries, keeping the two images separate
// when rays cross the axis. Each annulus carries its incident area, not its
// projected area, so refraction can concentrate light.
double
annulusWeight(const Ray &a, const Ray &b, double r, double sourceRadius, Boundary &previous)
{
    double first     = std::abs(a.landingRadius);
    double second    = std::abs(b.landingRadius);
    auto [low, high] = std::minmax(first, second);
    if (r >= high + sourceRadius || low >= r + sourceRadius)
        return 0;

    const Ray &inner = first > second ? b : a;
    const Ray &outer = first > second ? a : b;
    double width    = std::abs(outer.impact - inner.impact);
    double incident = width * (outer.impact + inner.impact);
    if (incident == 0)
        return 0;
    if (r + high <= sourceRadius)
        return incident / (sourceRadius * sourceRadius);

    // Near the focus, magnification varies as 1 / landingRadius. Integrate
    // incident area b db over the illuminated angle instead of treating the
    // entire overlap as having the same magnification.
    double start = std::max(low, r - sourceRadius);
    double end   = std::min(high, r + sourceRadius);
    double slope = (outer.impact - inner.impact) / (high - low);
    if (end - start > 0.02 * (start + end))
    {
        constexpr int Steps = 32;
        double fullEnd = std::clamp(sourceRadius - r, start, end);
        double impact  = inner.impact + slope * (fullEnd - low);
        double area    = (fullEnd - start) * (inner.impact + impact);
        double step    = (end - fullEnd) / Steps;
        for (int i = 0; i < Steps && step > 0; ++i)
        {
            double rho   = fullEnd + (i + 0.5) * step;
            double d     = rho - r;
            double sinSq = (sourceRadius - d) * (sourceRadius + d) / (4 * rho * r);
            double angle = 4 * std::asin(std::sqrt(std::clamp(sinSq, 0.0, 1.0)));
            area += (inner.impact + slope * (rho - low)) * step * angle / Pi;
        }
        return std::abs(slope) * area / (sourceRadius * sourceRadius);
    }
    double impacts = 2 * inner.impact + slope * ((start - low) + (end - low));
    // Adjacent annuli share a boundary, even on the reversed image past focus.
    double visibility = previous.radius == first ? previous.visibility
                                                 : DiscVisibility(sourceRadius, first, r);
    previous = { second, DiscVisibility(sourceRadius, second, r) };
    double overlap = first > second ? previous.visibility - visibility
                                    : visibility - previous.visibility;
    return std::max(0.0, overlap) * std::abs(slope) * impacts / (start + end);
}

struct ProfileKey
{
    double          radius;
    double          distance;
    double          sourceRadius;
    float           refractivity;
    float           refractionHeight;
    float           rayleighHeight;
    float           mieHeight;
    Eigen::Vector3f gasExtinction;
    Eigen::Vector3f mieExtinction;
    double          height;

    bool operator==(const ProfileKey &) const = default;
};

// Sample both the bending transition (uniform tangent heights) and extinction.
void
sampleAtmosphere(const std::vector<Ray> &rays, double height, std::span<float> radii)
{
    auto position = [height, &rays](const Ray &ray)
    {
        double altitude = (ray.impact - rays.front().impact) / height;
        return std::min(altitude, 1.0) + ray.transmission.sum() / 3;
    };
    const double first = position(rays.front());
    const double range = position(rays.back()) - first;
    auto         upper = rays.begin() + 1;
    for (std::size_t i = 0; i < radii.size(); ++i)
    {
        double target = first + range * (i + 0.5) / radii.size();
        while (upper + 1 != rays.end() && position(*upper) < target)
            ++upper;
        const auto &lower = *(upper - 1);
        double low = position(lower);
        double t   = (target - low) / (position(*upper) - low);
        radii[i] = static_cast<float>(std::abs(std::lerp(lower.landingRadius, upper->landingRadius, t)));
    }
}

Ray
traceRay(const ProfileKey &key, double altitude, double *rayBending = nullptr)
{
    constexpr int Steps = 96;
    const double tangentRadius = key.radius + altitude;
    const double b = tangentRadius * (1 + key.refractivity * std::exp(-altitude / key.refractionHeight));
    const double step = std::sqrt(key.height - altitude) / Steps;
    double bending = 0;
    Eigen::Vector3d opticalDepth = Eigen::Vector3d::Zero();
    // r = r_tangent + t^2 removes the integrable tangent-point singularity.
    for (int j = 0; j < Steps; ++j)
    {
        double t = (j + .5) * step;
        double r = tangentRadius + t * t;
        double h = r - key.radius;
        double nu = key.refractivity * std::exp(-h / key.refractionHeight);
        double n = 1 + nu;
        double nr = n * r;
        double ds = 4 * t * step / std::sqrt((nr - b) * (nr + b));
        bending += b * nu / (n * key.refractionHeight) * ds;
        Eigen::Vector3d extinction = key.gasExtinction.cast<double>()
                                     * std::exp(-h / key.rayleighHeight);
        extinction += key.mieExtinction.cast<double>() * std::exp(-h / key.mieHeight);
        opticalDepth += extinction * (nr * ds);
    }
    if (rayBending)
        *rayBending = bending;
    return { b - key.distance * bending, b, (-opticalDepth.array()).exp().matrix() };
}

std::vector<Ray>
traceRays(const ProfileKey &key)
{
    constexpr unsigned int Annuli       = 2048;
    const double           top          = key.radius + key.height;
    std::vector<Ray>       rays;
    rays.reserve(Annuli + 2);
    for (unsigned int i = 0; i <= Annuli; ++i)
    {
        // Concentrate tangent heights near the surface even when a taller
        // scattering layer sets the outer boundary.
        const double u = static_cast<double>(i) / Annuli;
        Ray ray = i == Annuli ? Ray{ top, top, Eigen::Vector3d::Ones() }
                              : traceRay(key, key.height * u * u);
        if (!rays.empty() && rays.back().landingRadius < 0 && ray.landingRadius > 0)
        {
            const auto &prev = rays.back();
            double      t    = -prev.landingRadius / (ray.landingRadius - prev.landingRadius);
            rays.push_back({ 0, std::lerp(prev.impact, ray.impact, t),
                             (1 - t) * prev.transmission + t * ray.transmission });
        }
        rays.push_back(ray);
    }
    return rays;
}

void
sampleRadii(std::span<float> radii, double extent, double sourceRadius,
            const std::vector<Ray> &rays, double refractionHeight, bool adaptive)
{
    constexpr unsigned int ContactSteps = 64;
    constexpr unsigned int AtmosphereSamples = 160;
    const auto extra = adaptive ? AtmosphereSamples + ContactSteps + 1 : 0;
    auto regular = radii.first(radii.size() - extra);
    for (std::size_t i = 0; i < regular.size(); ++i)
        regular[i] = static_cast<float>(extent * i / (regular.size() - 1));
    if (!adaptive)
        return;

    sampleAtmosphere(rays, 16 * refractionHeight, radii.last(AtmosphereSamples));
    // Extend past both contacts so rounding cannot leave an endpoint
    // inside the penumbra and spread partial light to a distant sample.
    double limb = std::abs(rays.front().landingRadius);
    float center = static_cast<float>(limb);
    float next = std::nextafter(center, std::numeric_limits<float>::max());
    double span = sourceRadius + 2.0 * (next - center);
    for (unsigned int i = 0; i <= ContactSteps; ++i)
    {
        double offset = 2.0 * i / ContactSteps - 1;
        radii[regular.size() + i] = static_cast<float>(std::min(extent, std::abs(limb + span * offset)));
    }
    const auto end = regular.size() / 4;
    const double peakRadius = std::max(sourceRadius, rays.front().landingRadius);
    if (peakRadius < regular[end])
    {
        // The 1/r tail starts at the grazing image before focus and at
        // the edge of the stellar disk once the axis is illuminated.
        constexpr int Peak = 16;
        for (int i = 0; i < Peak; ++i)
            regular[i] = static_cast<float>(peakRadius * i / Peak);
        for (auto i = std::size_t{Peak}; i < end; ++i)
        {
            double u = static_cast<double>(i - Peak) / (end - Peak);
            regular[i] = static_cast<float>(peakRadius * std::pow(regular[end] / peakRadius, u));
        }
    }
    std::sort(radii.begin(), radii.end());
}

std::shared_ptr<const EclipseProfile>
buildProfile(const ProfileKey &key)
{
    const double top = key.radius + key.height;
    const double sourceRadius = key.sourceRadius;
    const auto rays = traceRays(key);
    const double extent = std::max(top, std::abs(rays.front().landingRadius)) + sourceRadius;
    if (!std::isfinite(extent) || extent > std::numeric_limits<float>::max())
    {
        util::GetLogger()->error("Cannot represent refracted eclipse extent\n");
        return nullptr;
    }
    auto profile = std::make_shared<EclipseProfile>();
    profile->radius = static_cast<float>(extent);
    profile->adaptive = sourceRadius < extent / 32;
    std::array<float, EclipseProfileSize> radii;
    sampleRadii(radii, extent, sourceRadius, rays, key.refractionHeight, profile->adaptive);
    for (unsigned int i = 0; i < EclipseProfileSize; ++i)
    {
        double          r         = radii[i];
        Eigen::Vector3d intensity = Eigen::Vector3d::Constant(DiscVisibility(sourceRadius, top, r));
        Boundary        previous;
        for (std::size_t j = 1; j < rays.size(); ++j)
        {
            const auto &a      = rays[j - 1];
            const auto &b      = rays[j];
            double      weight = annulusWeight(a, b, r, sourceRadius, previous);
            intensity += (a.transmission + b.transmission) * (0.5 * weight);
        }
        profile->pixels[i] << intensity.cast<float>(), radii[i];
        if (!profile->pixels[i].allFinite())
        {
            util::GetLogger()->error(
                "Cannot compute eclipse refraction: non-finite ray transmission\n");
            return nullptr;
        }
    }
    return profile;
}

bool
isNonDucting(double radius, double refractivity, double scaleHeight)
{
    return refractivity * (radius / scaleHeight - 1) < 1;
}

bool
validExtinction(const Atmosphere &a)
{
    auto valid = [](const Eigen::Vector3f &scattering, const Eigen::Vector3f &absorption, float height)
    {
        return scattering.allFinite() && absorption.allFinite()
               && scattering.minCoeff() >= 0 && absorption.minCoeff() >= 0
               && std::isfinite(height)
               && (height > 0 || (height == 0 && scattering.isZero(0) && absorption.isZero(0)));
    };
    return valid(a.mieCoeff, a.mieAbsorption, a.mieScaleHeight)
           && valid(a.rayleighCoeff, a.absorptionCoeff,
                    a.rayleighScaleHeight == 0 ? a.mieScaleHeight : a.rayleighScaleHeight);
}

} // namespace

Eigen::Vector3f
EclipseProfile::sample(float distance) const
{
    if (distance >= radius)
        return Eigen::Vector3f::Ones();
    const auto it = std::upper_bound(pixels.begin(), pixels.end(), distance,
                                     [](float d, const Eigen::Vector4f& pixel) { return d < pixel.w(); });
    if (it == pixels.begin())
        return pixels.front().head<3>();
    if (it == pixels.end())
        return pixels.back().head<3>();
    const auto& a = *(it - 1);
    const auto& b = *it;
    const float t = (distance - a.w()) / (b.w() - a.w());
    return (1.0f - t) * a.head<3>() + t * b.head<3>();
}

double
SolarDiscAboveHorizon(double axial, double offset, double radius, double sourceRatio)
{
    const double angularRadius = std::asin(std::clamp(sourceRatio, 0.0, 1.0));
    const double tangent = std::sqrt(std::max(0.0, axial * axial + (offset - radius) * (offset + radius)));
    const double casterAngle = std::atan2(radius, tangent);
    const double separation = std::atan2(offset, axial);
    const double elevation = separation - casterAngle;
    if (angularRadius == 0.0)
        return elevation >= 0.0 ? 1.0 : 0.0;
    // A nearly straight limb needs the segment formula to avoid cancellation.
    // Both approximations use the same angular contacts.
    const double flat = segment(std::acos(std::clamp(-elevation / angularRadius, -1.0, 1.0))) / Pi;
    const double blend = std::clamp(2.0 - casterAngle / (64.0 * angularRadius), 0.0, 1.0);
    return std::lerp(flat, DiscVisibility(angularRadius, casterAngle, separation), blend);
}

double
DiscVisibility(double sourceRadius, double occluderRadius, double separation)
{
    assert(sourceRadius >= 0 && occluderRadius >= 0 && separation >= 0);
    if (occluderRadius == 0 || separation >= sourceRadius + occluderRadius)
        return 1;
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
ReadEclipseRefraction(const util::AssociativeArray &settings, Atmosphere &atmosphere, double radius)
{
    const auto *refractivity = settings.getValue("Refractivity");
    const auto *height       = settings.getValue("RefractionScaleHeight");
    if (refractivity == nullptr && height == nullptr && atmosphere.refractivity == 0)
        return true;
    auto nu = refractivity == nullptr ? std::optional<double>(atmosphere.refractivity) :
                                        refractivity->getNumber();
    auto h  = height == nullptr ? std::optional<double>(atmosphere.refractionScaleHeight) :
                                  settings.getLength<double>("RefractionScaleHeight");
    if (!nu || !h || !(*nu >= 0 && *nu <= .01 && *h >= 0 && *h <= std::numeric_limits<float>::max())
        || (*nu > 0 && static_cast<float>(*h) == 0))
    {
        util::GetLogger()->error(
            "Eclipse refraction requires finite Refractivity in [0, 0.01] and a positive "
            "RefractionScaleHeight in km\n");
        return false;
    }
    const auto newNu = static_cast<float>(*nu);
    const auto newHeight = static_cast<float>(*h);
    if (newNu > 0 && !validExtinction(atmosphere))
    {
        util::GetLogger()->error("Eclipse extinction requires nonnegative coefficients and positive scale heights for active layers\n");
        return false;
    }
    if (newNu > 0 && !isNonDucting(radius, newNu, newHeight))
    {
        util::GetLogger()->error("Eclipse refraction does not support atmospheric ducting\n");
        return false;
    }
    atmosphere.refractivity          = newNu;
    atmosphere.refractionScaleHeight = newHeight;
    return true;
}

double
EclipseAtmosphereHeight(const Atmosphere &a)
{
    return 16.0 * std::max({ a.refractionScaleHeight, a.rayleighScaleHeight, a.mieScaleHeight });
}

static std::optional<ProfileKey>
profileKey(
    const Atmosphere &atmosphere,
    double            radius,
    double            distance,
    double            sunAngularRadius)
{
    if (atmosphere.refractivity == 0 || distance <= 0 || sunAngularRadius <= 0
        || !validExtinction(atmosphere))
        return std::nullopt;
    const double sourceRadius = distance * sunAngularRadius;
    if (!(radius > 0 && sourceRadius > 0 && sourceRadius <= std::numeric_limits<float>::max()
          && atmosphere.refractivity > 0 && atmosphere.refractionScaleHeight > 0
          && isNonDucting(radius, atmosphere.refractivity, atmosphere.refractionScaleHeight)))
    {
        util::GetLogger()->error(
            "Cannot compute eclipse refraction: invalid geometry or a ducting "
            "atmospheric profile\n");
        return std::nullopt;
    }
    // A missing Mie layer contributes zero; keep its exponential well-defined.
    const float mieHeight = atmosphere.mieScaleHeight > 0 ? atmosphere.mieScaleHeight
                                                         : atmosphere.refractionScaleHeight;
    return ProfileKey{ radius,
                    distance,
                    sourceRadius,
                    atmosphere.refractivity,
                    atmosphere.refractionScaleHeight,
                    atmosphere.rayleighScaleHeight > 0 ? atmosphere.rayleighScaleHeight : mieHeight,
                    mieHeight,
                    atmosphere.rayleighCoeff + atmosphere.absorptionCoeff,
                    atmosphere.mieCoeff + atmosphere.mieAbsorption,
                    EclipseAtmosphereHeight(atmosphere) };
}

std::shared_ptr<const EclipseProfile>
GetEclipseProfile(const Atmosphere &atmosphere, double radius, double distance,
                  double sunAngularRadius, double minimumRadius)
{
    auto key = profileKey(atmosphere, radius, distance, sunAngularRadius);
    if (!key)
        return nullptr;
    const double inner = minimumRadius - key->sourceRadius;
    if (inner > radius + key->height && inner > -traceRay(*key, 0).landingRadius)
        return nullptr;
    return buildProfile(*key);
}

struct EclipseProfileCache::Entry
{
    ProfileKey key;
    std::shared_ptr<const EclipseProfile> profile;
    std::atomic<bool> ready{ false };
    bool visible{ false };
    std::uint64_t lastUsed{};
    double distanceTolerance{};

    bool matches(ProfileKey request, double fraction = 1) const
    {
        if (std::abs(request.distance - key.distance) > distanceTolerance * fraction
            || std::abs(request.sourceRadius - key.sourceRadius) > key.sourceRadius * fraction / 4096)
            return false;
        request.distance = key.distance;
        request.sourceRadius = key.sourceRadius;
        return request == key;
    }
};

std::shared_ptr<const EclipseProfile>
EclipseProfileCache::find(ResourceSystem &system, const Atmosphere &atmosphere, double radius,
                          double distance, double sunAngularRadius, double minimumRadius, double maximumRadius)
{
    auto key = profileKey(atmosphere, radius, distance, sunAngularRadius);
    if (!key)
        return nullptr;

    // Only a crossed grazing ray can reach beyond the outer atmosphere.
    // Its bending is independent of the receiver and extinction coefficients.
    constexpr std::size_t Capacity = 32;
    auto grazing = std::ranges::find_if(m_grazingRays, [&](const GrazingRay &ray)
    {
        return ray.radius == radius && ray.height == key->height &&
               ray.refractivity == key->refractivity && ray.refractionHeight == key->refractionHeight;
    });
    if (grazing == m_grazingRays.end())
    {
        double bending;
        const auto ray = traceRay(*key, 0, &bending);
        if (m_grazingRays.size() == Capacity)
            m_grazingRays.erase(m_grazingRays.begin());
        m_grazingRays.push_back({ radius, key->height, key->refractivity, key->refractionHeight, ray.impact, bending });
        grazing = m_grazingRays.end() - 1;
    }
    const double landingRadius = grazing->impact - distance * grazing->bending;
    // Before focus, even the most strongly bent ray can miss the entire receiver.
    if (maximumRadius + key->sourceRadius < std::min(radius, landingRadius))
        return nullptr;
    const double inner = minimumRadius - key->sourceRadius;
    if (inner > radius + key->height && inner > -landingRadius)
        return nullptr;

    // Publish completed rows together so both eyes see the same lighting.
    if (m_frame != system.firstViewFrame())
    {
        m_frame = system.firstViewFrame();
        for (auto &entry : m_entries)
            entry->visible = entry->ready.load();
    }
    auto oldest = m_entries.end();
    std::shared_ptr<const EclipseProfile> current;
    bool pending = false;
    for (auto it = m_entries.begin(); it != m_entries.end(); ++it)
    {
        const auto &entry = *it;
        if (entry->matches(*key))
        {
            entry->lastUsed = m_frame;
            if (!entry->visible)
                pending = true;
            else if (entry->matches(*key, .5))
                return entry->profile;
            else
                current = entry->profile;
        }
        if (entry->visible && entry->lastUsed < m_frame
            && (oldest == m_entries.end() || entry->lastUsed < (*oldest)->lastUsed))
            oldest = it;
    }
    // Start refreshing halfway through the tolerance while the current row
    // is still valid. Never display it outside the full tolerance.
    if (pending)
        return current;
    if (m_entries.size() == Capacity)
    {
        if (oldest == m_entries.end())
            return current;
        m_entries.erase(oldest);
    }
    auto entry = std::make_shared<Entry>();
    entry->key = *key;
    entry->lastUsed = m_frame;
    // The grazing image moves by bending * deltaDistance. Its float precision
    // depends on where it lands, not on the caster radius near the focus.
    const double bending = grazing->bending;
    const double resolution = std::abs(landingRadius) * std::numeric_limits<float>::epsilon() * .5;
    entry->distanceTolerance = bending > 0 ? std::max(key->sourceRadius / 512, resolution) / bending
                                           : std::numeric_limits<double>::infinity();
    m_entries.push_back(entry);
    system.submit([entry]
    {
        entry->profile = buildProfile(entry->key);
        entry->ready.store(true);
    });
    return current;
}

std::string
EclipseShaderFunctions()
{
    return "const float eclipseProfileSize = " + std::to_string(EclipseProfileSize) + ".0;\n"
           + R"glsl(
uniform highp sampler2D eclipseProfileTex;
uniform float eclipseLinearOutput;

float eclipseSegment(float angle)
{
    float a2 = angle * angle;
    return angle < 0.01 ? angle * a2 * (0.666666666667 + a2 * (-0.133333333333 + a2 * 0.012698412698))
                       : angle - sin(angle) * cos(angle);
}

float eclipseDiscVisibility(float a, float b, float d)
{
    float limb = d - b;
    if (b <= 0.0 || limb >= a) return 1.0;
    if (a <= 0.0) return limb >= 0.0 ? 1.0 : 0.0;
    if (-limb >= a) return 0.0;
    if (a - b >= d) return (a - b) * (a + b) / (a * a);
    float x = (limb * (d + b) + a * a) / (2.0 * d);
    float y = sqrt(max(0.0, (a - x) * (a + x)));
    float area = a * a * eclipseSegment(atan(y, x))
               + b * b * eclipseSegment(atan(y, d - x));
    return clamp(1.0 - area / (3.14159265359 * a * a), 0.0, 1.0);
}

// Preserve the dominant component for penumbrae just a few float ulps wide.
float eclipseRadius(vec2 center)
{
    vec2 components = abs(center);
    float major = max(components.x, components.y);
    if (major == 0.0)
        return 0.0;
    float ratio = min(components.x, components.y) / major;
    return major * sqrt(1.0 + ratio * ratio);
}

vec3 eclipseTransmission(vec2 center, vec4 geometry, float sourceRadius)
{
    vec3 transmission;
    if (geometry.z > 0.0)
    {
        float radius = geometry.x > 0.0 ? eclipseRadius(center) : length(center);
        if (radius >= geometry.z)
            return vec3(1.0);
        int row = int(geometry.w);
        int last = int(eclipseProfileSize) - 1;
        int i;
        if (geometry.x > 0.0)
        {
            // Adaptive rows store sorted distances in km. Find the last
            // sample at or below radius, skipping coincident contact points.
            i = 0;
            int hi = last;
            while (hi - i > 1)
            {
                int mid = (i + hi) / 2;
                if (texelFetch(eclipseProfileTex, ivec2(mid, row), 0).a <= radius)
                    i = mid;
                else
                    hi = mid;
            }
        }
        else
            i = min(int(radius / geometry.z * float(last)), last - 1);
        // GLES does not guarantee linear filtering for 32-bit float textures.
        vec4 a = texelFetch(eclipseProfileTex, ivec2(i, row), 0);
        vec4 b = texelFetch(eclipseProfileTex, ivec2(i + 1, row), 0);
        transmission = mix(a.rgb, b.rgb, clamp((radius - a.a) / (b.a - a.a), 0.0, 1.0));
    }
    else if (geometry.x < 0.0)
    {
        // Near the limb sourceRadius is signed. Recover each fragment's
        // axial distance and match SolarDiscAboveHorizon for point models.
        float sourceRatio = -geometry.x;
        float axial = sourceRadius / sourceRatio;
        float angular = asin(min(sourceRatio, 1.0));
        float radius = geometry.y;
        // Keep the small signed limb distance separate from the planet radius.
        float limb = geometry.w + center.x;
        float offset = eclipseRadius(vec2(radius + limb, center.y));
        float radialDelta = limb * (2.0 * radius + limb) + center.y * center.y;
        float tangent = sqrt(max(0.0, axial * axial + radialDelta));
        // GLSL atan(y, x) is undefined for x == 0 at the surface horizon.
        const float halfPi = 1.57079632679;
        float casterAngle = tangent == 0.0 ? halfPi : atan(radius, tangent);
        float separation = axial == 0.0 ? halfPi : atan(max(offset, 1e-10), axial);
        float elevation = separation - casterAngle;
        if (axial > 0.0 && tangent > 0.0)
            elevation = atan(radialDelta, axial * offset + radius * tangent);
        float fraction = eclipseSegment(acos(clamp(-elevation / angular, -1.0, 1.0))) / 3.14159265359;
        float blend = clamp(2.0 - casterAngle / (64.0 * angular), 0.0, 1.0);
        transmission = vec3(mix(fraction, eclipseDiscVisibility(angular, casterAngle, separation), blend));
    }
    else
        transmission = vec3(eclipseDiscVisibility(sourceRadius, geometry.y, eclipseRadius(center)));
    // Compatibility for legacy gamma-space lighting; linear rendering is preferred.
    return eclipseLinearOutput > 0.5 ? transmission : pow(max(transmission, vec3(0.0)), vec3(1.0 / 2.2));
}
)glsl";
}

} // namespace celestia::engine

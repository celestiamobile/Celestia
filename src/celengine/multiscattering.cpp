// Copyright (C) 2026, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "multiscattering.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

#include <Eigen/Geometry>
#include <Eigen/LU>

#include "atmosphere.h"

namespace celestia::engine
{

ScatteringMedium::ScatteringMedium(const Atmosphere& a, float planetRadius, float shellHeight) :
    rayleigh(a.rayleighCoeff),
    mie(a.mieCoeff),
    asymmetry(a.miePhaseAsymmetry),
    gasAbsorption(a.absorptionCoeff),
    mieAbsorption(a.mieAbsorption),
    gasHeight(a.hasValidScaleHeights() ? a.rayleighScaleHeight : a.mieScaleHeight),
    mieHeight(a.mieScaleHeight),
    radius(planetRadius),
    height(shellHeight)
{
}

bool
ScatteringMedium::operator==(const ScatteringMedium& other) const noexcept
{
    return radius == other.radius && height == other.height &&
           gasHeight == other.gasHeight && mieHeight == other.mieHeight &&
           (rayleigh == other.rayleigh).all() && (mie == other.mie).all() &&
           asymmetry == other.asymmetry &&
           (gasAbsorption == other.gasAbsorption).all() && (mieAbsorption == other.mieAbsorption).all();
}

float
schlickParameter(float g)
{
    // The HG fit can slightly exceed unity near the forward limit.
    return std::clamp(1.55f * g - 0.55f * g * g * g, -0.9999f, 0.9999f);
}

namespace
{

using RGB = Eigen::Array3f;
constexpr int PolarSamples = 8;
constexpr int AzimuthSamples = 6;
constexpr int Steps = 20;

float solarCosine(int x, int size)
{
    float u = 2.0f * x / (size - 1) - 1.0f;
    return u * std::abs(u);
}

struct Direction
{
    float horizontal;
    float rayleigh;
    float mie;
};

// The scattering angle is constant along a ray. Normalize the discrete
// phases for each Sun direction, even for a very narrow forward lobe.
auto incidentDirections(float g)
{
    using Ring = std::array<Direction, AzimuthSamples>;
    std::array<std::array<Ring, ScatterLutSize>, PolarSamples> directions;
    float k = schlickParameter(g);
    for (int u = 0; u < ScatterLutSize; ++u)
    {
        float sun = solarCosine(u, ScatterLutSize);
        float rayleigh = 0.0f;
        float mie = 0.0f;
        for (int j = 0; j < PolarSamples; ++j)
        {
            float mu = (2.0f * j + 1.0f) / PolarSamples - 1.0f;
            for (int i = 0; i < AzimuthSamples; ++i)
            {
                float phi = std::numbers::pi_v<float> * (i + 0.5f) / AzimuthSamples;
                float x = std::sqrt(1.0f - sun * sun) * std::cos(phi);
                float w = mu * sun + std::sqrt(1.0f - mu * mu) * x;
                float d = 1.0f - k * w;
                auto& dir = directions[j][u][i];
                dir = { x, 1.0f + w * w, 1.0f / (d * d) };
                rayleigh += dir.rayleigh;
                mie += dir.mie;
            }
        }
        for (auto& polar : directions)
            for (auto& dir : polar[u])
            {
                dir.rayleigh *= PolarSamples / rayleigh;
                dir.mie *= PolarSamples / mie;
            }
    }
    return directions;
}

// Match the finite-shell Chapman columns in shadermanager.cpp. Negative
// zenith cosines see both sides of the tangent point above the horizon.
float column(float r, float mu, float density, float scale, float radius)
{
    float grazing = std::sqrt(std::numbers::pi_v<float> * 0.5f * r / scale);
    float up = density * scale * grazing / (1.0f + (grazing - 1.0f) * std::abs(mu));
    if (mu >= 0.0f)
        return up;

    float sinTheta = std::sqrt(std::max(0.0f, 1.0f - mu * mu));
    return 2.0f * scale * grazing * std::sqrt(sinTheta) *
           std::exp(std::min(0.0f, (radius - r * sinTheta) / scale)) - up;
}

RGB beamTransmission(const ScatteringMedium& m, float r, float mu, float gas, float haze,
                     float gasTop, float mieTop)
{
    const float top = m.radius + m.height;
    float topMu = std::sqrt(std::max(0.0f, top * top - r * r * (1.0f - mu * mu))) / top;
    auto depth = [&](float density, float scale, float edge)
    {
        return std::max(0.0f, column(r, mu, density, scale, m.radius)
                            - column(top, topMu, edge, scale, m.radius));
    };
    RGB tau = (m.rayleigh + m.gasAbsorption) * depth(gas, m.gasHeight, gasTop)
            + (m.mie + m.mieAbsorption) * depth(haze, m.mieHeight, mieTop);
    return (-tau).exp();
}

// Every incident direction at one integration point shares the same
// altitude. Interpolate the two surrounding rows once for all of them.
using TransmissionRow = std::array<RGB, TransmissionSize>;

TransmissionRow transmissionRow(const TransmissionLut& lut, float h)
{
    constexpr int last = TransmissionSize - 1;
    float y = std::sqrt(std::clamp(h, 0.0f, 1.0f)) * last;
    int j = std::min(static_cast<int>(y), last - 1);
    float t = y - j;
    TransmissionRow row;
    for (int i = 0; i < TransmissionSize; ++i)
    {
        int k = j * TransmissionSize + i;
        row[i] = (1.0f - t) * RGB::Map(lut[k].data()) + t * RGB::Map(lut[k + TransmissionSize].data());
    }
    return row;
}

RGB sampleTransmission(const TransmissionRow& row, float mu)
{
    constexpr int last = TransmissionSize - 1;
    float x = (0.5f + 0.5f * std::copysign(std::sqrt(std::abs(mu)), mu)) * last;
    int i = std::clamp(static_cast<int>(x), 0, last - 1);
    float t = x - i;
    return (1.0f - t) * row[i] + t * row[i + 1];
}

RGB rayTransmission(const ScatteringMedium& m, double altitude, double mu)
{
    if (altitude >= m.height)
    {
        if (mu >= 0.0)
            return RGB::Ones();
        // Continue from the near shell crossing, preserving the ray's impact parameter.
        const double top = static_cast<double>(m.radius) + m.height;
        const double r = m.radius + altitude;
        const double entry = top * top - r * r * (1.0 - mu * mu);
        if (entry <= 0.0)
            return RGB::Ones();
        mu = -std::sqrt(entry) / top;
        altitude = m.height;
    }
    const float h = static_cast<float>(std::max(0.0, altitude));
    const float r = m.radius + h;
    // Eclipse shadows already account for the fraction of the solar disk
    // below the limb. Attenuate the remaining rays at most to grazing depth.
    const float horizon = -std::sqrt(h * (r + m.radius)) / r;
    return beamTransmission(m, r, std::clamp(static_cast<float>(mu), horizon, 1.0f),
                            std::exp(-h / m.gasHeight), std::exp(-h / m.mieHeight),
                            std::exp(-m.height / m.gasHeight), std::exp(-m.height / m.mieHeight));
}

} // namespace

double
minimumBeamDistance(const Eigen::Vector3d& planet, double outerRadius,
                    const Eigen::Vector3d& sun, double sunRadius)
{
    // Moving the receiver by x changes (planet - x) cross (sun - x)
    // by at most |x| |planet - sun|. The shell and solar disc terms can
    // grow by at most |x| times their radii. Allow for float light sizes.
    constexpr double padding = 1.0 + 2.0 * std::numeric_limits<float>::epsilon();
    const double miss = planet.cross(sun).norm() -
                        padding * (outerRadius * sun.norm() + sunRadius * planet.norm());
    if (miss <= 0.0)
        return 0.0;
    return miss / ((planet - sun).norm() + padding * (outerRadius + sunRadius));
}

Eigen::Array3f
solarBeamTransmission(const ScatteringMedium& m, double altitude, double mu,
                      double apparentRadius, bool eclipseShadows)
{
    const double h = std::max(0.0, altitude);
    const double r = m.radius + h;
    // A distant transit smaller than the stellar disk is handled by the
    // eclipse renderer. Do not apply that cutoff inside the atmosphere.
    const double distant = std::max(0.0, r - m.radius - m.height) * apparentRadius / m.radius;
    if (distant >= 1.0)
        return RGB::Ones();
    double weight = std::min(1.0, 2.0 * (1.0 - distant));
    const double horizon = -std::sqrt(h * (2.0 * m.radius + h)) / r;
    const double sine = std::sqrt(std::max(0.0, 1.0 - mu * mu));
    const double belowLimb = horizon * sine - mu * m.radius / r;
    if (!eclipseShadows && mu < horizon)
    {
        if (belowLimb >= apparentRadius || apparentRadius <= 0.0)
            return RGB::Ones();
        weight *= 1.0 - belowLimb / apparentRadius;
    }

    const float blend = apparentRadius > 0.0 && belowLimb < apparentRadius
        ? static_cast<float>(std::clamp(2.0 - mu / apparentRadius, 0.0, 1.0)) : 0.0f;
    RGB transmission = blend == 1.0f ? RGB::Zero() : rayTransmission(m, h, mu);
    if (blend > 0.0f)
    {
        // Average only the visible chords: the eclipse shader already
        // multiplies by the visible area. Avoid a black center-ray fallback
        // when the upper part of the star clears the dense lower atmosphere.
        constexpr int samples = 8;
        const double start = std::clamp(belowLimb / apparentRadius, -1.0, 1.0 - 1e-8);
        RGB sum = RGB::Zero();
        float area = 0.0f;
        for (int i = 0; i < samples; ++i)
        {
            const double y = start + (1.0 - start) * (i + 0.5) / samples;
            const float chord = static_cast<float>(std::sqrt(1.0 - y * y));
            const double offset = y * apparentRadius;
            const double sampleMu = mu * std::sqrt(std::max(0.0, 1.0 - offset * offset)) + sine * offset;
            sum += chord * rayTransmission(m, h, sampleMu);
            area += chord;
        }
        transmission += blend * (sum / area - transmission);
    }
    return transmission + static_cast<float>(1.0 - weight) * (1.0f - transmission);
}

// Tabulate direct-beam transmission separately from the diffuse return
// (Bruneton & Neyret 2008). Concentrate samples near the ground and horizon.
TransmissionLut
computeSolarTransmission(const ScatteringMedium& m)
{
    TransmissionLut lut(TransmissionSize * TransmissionSize);
    const float top = m.radius + m.height;
    const float width = 0.5f * (top + m.radius) * std::min(0.2f, std::sqrt(2.0f * m.mieHeight / m.radius));
    const float gasTop = std::exp(-m.height / m.gasHeight);
    const float mieTop = std::exp(-m.height / m.mieHeight);
    for (int y = 0; y < TransmissionSize; ++y)
    {
        float v = static_cast<float>(y) / (TransmissionSize - 1);
        float r = m.radius + m.height * v * v;
        float horizon = std::sqrt(std::max(0.0f, r * r - m.radius * m.radius));
        float gas = std::exp((m.radius - r) / m.gasHeight);
        float haze = std::exp((m.radius - r) / m.mieHeight);
        for (int x = 0; x < TransmissionSize; ++x)
        {
            float mu = solarCosine(x, TransmissionSize);
            float t = std::clamp(0.5f + 0.5f * (r * mu + horizon) / width, 0.0f, 1.0f);
            if (t == 0.0f)
                continue; // Fully occluded texels are already zero.

            RGB tr = beamTransmission(m, r, mu, gas, haze, gasTop, mieTop);
            tr *= t * t * (3.0f - 2.0f * t);
            lut[y * TransmissionSize + x] = { tr.x(), tr.y(), tr.z(), 0.0f };
        }
    }
    return lut;
}

namespace
{

// Extend Hillaire (2020), section 5.5, with a P1 diffuse source function
// (Rooney et al. 2023, eqs. 2-4). Each channel couples mean radiance J
// and vertical flux moment F at all altitudes, with a black lower boundary.
struct Transport
{
    static constexpr int n = ScatterLutSize;
    Eigen::MatrixXf system = PolarSamples * Eigen::MatrixXf::Identity(2 * n, 2 * n);
    Eigen::MatrixXf source = Eigen::MatrixXf::Zero(2 * n, n);
};

std::array<Transport, 3>
integrateTransport(const ScatteringMedium& m, const TransmissionLut& solar)
{
    constexpr int n = ScatterLutSize;
    std::array<Transport, 3> channels;
    const float top = m.radius + m.height;
    const RGB gasExt = m.rayleigh + m.gasAbsorption;
    const RGB mieExt = m.mie + m.mieAbsorption;
    auto directions = incidentDirections(m.asymmetry);

    for (int y = 0; y < ScatterLutSize; ++y)
    {
        float v = static_cast<float>(y) / (ScatterLutSize - 1);
        float r = m.radius + m.height * v * v;
        RGB loss = RGB::Zero();

        // Uniform in cos(theta) and azimuth. At fixed elevation the entire
        // view integral is shared across azimuths and solar directions.
        for (int j = 0; j < PolarSamples; ++j)
        {
            float mu = (2.0f * j + 1.0f) / PolarSamples - 1.0f;
            float sinTheta = std::sqrt(1.0f - mu * mu);
            float impact = r * sinTheta;
            float boundary = mu < 0.0f && impact < m.radius
                ? -std::sqrt(m.radius * m.radius - impact * impact)
                : std::sqrt(std::max(0.0f, top * top - impact * impact));
            float length = std::max(0.0f, boundary - r * mu);
            float start = 0.0f;
            RGB transmission = RGB::Ones();
            for (int k = 0; k < Steps && length > 0.0f; ++k)
            {
                float t = static_cast<float>(k + 1) / Steps;
                float end = length * t * t / (t * t + (1.0f - t) * (1.0f - t));
                float ds = end - start;
                float distance = 0.5f * (start + end);
                start = end;
                float midpoint = std::sqrt(r * r + distance * (2.0f * r * mu + distance));
                float gas = std::exp((m.radius - midpoint) / m.gasHeight);
                float haze = std::exp((m.radius - midpoint) / m.mieHeight);
                RGB extinction = gas * gasExt + haze * mieExt;
                RGB tau = extinction * ds;
                RGB tr = (-tau).exp();
                RGB weight = transmission * (tau < 0.001f).select(
                    ds * (1.0f - 0.5f * tau), (1.0f - tr) / extinction.max(1.0e-30f));
                RGB gasWeight = weight * gas * m.rayleigh;
                RGB hazeWeight = weight * haze * m.mie;
                loss += weight * (gas * m.gasAbsorption + haze * m.mieAbsorption);
                transmission *= tr;

                // Evaluate the source at the exponential centroid, not the
                // geometric midpoint of a potentially opaque interval.
                float q = tau.y();
                distance -= 0.5f * ds * q / (2.0f + std::sqrt(16.0f + q * q));
                float z = r + mu * distance;
                float x = sinTheta * distance;
                float s = std::sqrt(z * z + x * x);

                // Hold solar zenith fixed for the diffuse return. Rayleigh's
                // first moment vanishes; only aerosols contribute 3*g*mu*F.
                float h = std::clamp((s - m.radius) / m.height, 0.0f, 1.0f);
                float index = std::sqrt(h) * (ScatterLutSize - 1);
                int i = std::min(static_cast<int>(index), n - 2);
                float localMu = (r * mu + distance) / s;
                for (int layer = i; layer <= i + 1; ++layer)
                {
                    float fraction = 1.0f - std::abs(index - layer);
                    for (int c = 0; c < 3; ++c)
                    {
                        float mean = fraction * (gasWeight[c] + hazeWeight[c]);
                        float flux = fraction * hazeWeight[c] * (3.0f * m.asymmetry * localMu);
                        auto& system = channels[c].system;
                        system(y, layer) -= mean;
                        system(y, layer + n) -= flux;
                        system(y + n, layer) -= mu * mean;
                        system(y + n, layer + n) -= mu * flux;
                    }
                }
                float horizon = -std::sqrt(std::max(0.0f, s * s - m.radius * m.radius));
                auto row = transmissionRow(solar, h);
                for (int u = 0; u < ScatterLutSize; ++u)
                {
                    float sun = solarCosine(u, ScatterLutSize);
                    RGB incident = RGB::Zero();
                    for (const auto& dir : directions[j][u])
                    {
                        float projection = z * sun + x * dir.horizontal;
                        if (projection <= horizon)
                            continue;
                        incident += sampleTransmission(row, projection / s) *
                                    (gasWeight * dir.rayleigh + hazeWeight * dir.mie);
                    }
                    for (int c = 0; c < 3; ++c)
                    {
                        channels[c].source(y, u) += incident[c];
                        channels[c].source(y + n, u) += mu * incident[c];
                    }
                }
            }
            // Evaluate 1-f_ms as escape plus absorption to avoid catastrophic
            // cancellation in optically thick, nearly conservative media.
            loss += transmission;
        }
        for (int c = 0; c < 3; ++c)
        {
            auto& system = channels[c].system;
            system(y, y) = 0.0f;
            system(y, y) = std::max(loss[c], 1.0e-6f * PolarSamples) - system.row(y).head(n).sum();
        }
    }
    return channels;
}

} // namespace

// Solve (I - Lambda) [J,F] = first return for all solar angles together.
// Store 4*pi*Psi_ms so the phase normalization matches direct light.
ScatterLut
computeMultipleScattering(const ScatteringMedium& m, const TransmissionLut& solar)
{
    constexpr int n = ScatterLutSize;
    auto channels = integrateTransport(m, solar);
    ScatterLut lut{};
    for (int c = 0; c < 3; ++c)
    {
        const auto& [system, source] = channels[c];
        Eigen::MatrixXf total = system.partialPivLu().solve(source);
        // With a black lower boundary the vertical moment at the ground
        // is exactly the incoming diffuse irradiance divided by solar flux.
        for (int u = 0; u < n; ++u)
            lut[n * n + u][c] = std::max(0.0f, total(n, u));
        for (int y = 0; y < ScatterLutSize; ++y)
        {
            float v = static_cast<float>(y) / (ScatterLutSize - 1);
            float h = m.height * v * v;
            float aerosol = m.mie[c] * std::exp(-h / m.mieHeight);
            float gas = m.rayleigh[c] * std::exp(-h / m.gasHeight);
            float f = aerosol / std::max(1.0e-30f, aerosol + gas);
            for (int u = 0; u < ScatterLutSize; ++u)
            {
                auto& texel = lut[y * ScatterLutSize + u];
                texel[c] = std::max(0.0f, total(y, u));
                // A scattering event retains the first angular moment g*f.
                // Sum the moments of orders >= 2 using the effective return
                // fraction, then mix normalized isotropic and aerosol lobes.
                float first = std::min(texel[c], source(y, u) / PolarSamples);
                float retained = std::max(0.0f, m.asymmetry) * f;
                float denom = (1.0f - retained) * texel[c] + retained * first;
                texel[3] += texel[c] * retained * f * first / std::max(1.0e-30f, denom);
            }
        }
    }
    for (auto& texel : lut)
        texel[3] /= std::max(1.0e-30f, texel[0] + texel[1] + texel[2]);
    return lut;
}

} // namespace celestia::engine

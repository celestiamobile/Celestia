#include "blackhole.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <span>

namespace celestia::engine
{
namespace
{

constexpr float MaxGain = 100.0f;
constexpr double Step = 0.02;
constexpr double MaxAngle = 4.0 * std::numbers::pi;
constexpr float NoEscape = -3.0f * std::numbers::pi_v<float>;

// Schwarzschild null geodesic in the ray plane: u = Rs/r, v = du/dphi.
template<typename T>
T acceleration(const T& u)
{
    return u * (1.5 * u - 1.0);
}

// One fourth-order Runge-Kutta step, shared by the vector and scalar paths.
template<typename T>
T stepRay(const T& u, T& v)
{
    constexpr double h = Step;
    T a = acceleration(u);
    T b = acceleration<T>(u + h * v / 2.0);
    T c = acceleration<T>(u + h * (v + h * a / 2.0) / 2.0);
    T d = acceleration<T>(u + h * (v + h * b / 2.0));
    T next = u + h * (v + h * (a + b + c) / 6.0);
    v += h * (a + 2.0 * (b + c) + d) / 6.0;
    return next;
}

constexpr std::size_t RayCount = 8;
using Rays = Eigen::Array<double, RayCount, 1>;

void trace(double ratio, double shadow, std::span<float> angles, std::size_t first)
{
    const auto intervals = angles.size() - 1;
    const auto count = std::min(RayCount, intervals - first);
    Rays u = Rays::Constant(ratio);
    Rays v;
    for (std::size_t i = 0; i < RayCount; ++i)
    {
        double t = static_cast<double>(first + std::min(i, count - 1)) / intervals;
        v[i] = ratio * std::sqrt(1.0 - ratio) / std::tan(shadow + t * t * (std::numbers::pi - shadow));
    }

    // Adjacent rays escape at similar times. Advance them together until
    // the first crossing, then finish the remaining steps independently.
    for (double phi = 0.0; phi < MaxAngle; phi += Step)
    {
        Rays oldV = v;
        Rays next = stepRay(u, v);
        if (next.minCoeff() <= 0.0)
        {
            for (std::size_t i = 0; i < count; ++i)
            {
                double p = phi;
                while (next[i] > 0.0 && p < MaxAngle)
                {
                    p += Step;
                    u[i] = next[i];
                    oldV[i] = v[i];
                    next[i] = stepRay(u[i], v[i]);
                }
                // Interpolate the crossing using the asymptotic sinusoid.
                angles[first + i] = p < MaxAngle
                    ? static_cast<float>(std::numbers::pi - p - std::atan2(u[i], -oldV[i])) : NoEscape;
            }
            return;
        }
        u = next;
    }
    std::fill_n(angles.begin() + first, count, NoEscape);
}

} // namespace

void BlackHoleLens::update(double ratio)
{
    if (ratio == m_ratio)
        return;

    m_ratio = ratio;
    double shadow = std::asin(1.5 * std::numbers::sqrt3 * ratio * std::sqrt(1.0 - ratio));
    m_shadow = static_cast<float>(shadow);
    // Concentrate samples near the critical impact parameter.
    m_angles.front() = NoEscape;
    for (std::size_t i = 1; i < Intervals; i += RayCount)
        trace(ratio, shadow, m_angles, i);
    m_angles.back() = std::numbers::pi_v<float>;

    // Seed the inverse lookup with a uniform angle index. Keep the original
    // interpolation, including the steep part just outside the shadow.
    unsigned hi = 1;
    for (int i = -Bins; i <= Bins; ++i)
    {
        float angle = i * (std::numbers::pi_v<float> / Bins);
        while (hi < Intervals && m_angles[hi] < angle)
            ++hi;
        m_first[i + Bins] = hi;
    }

    // Bound each factor of sin(theta) * dtheta/dbeta / sin(beta)
    // separately, including every interpolation interval touching the bin.
    float scale = (std::numbers::pi_v<float> - m_shadow) / (Intervals * Intervals);
    unsigned first = 1;
    for (int k = 0; k < 2 * Bins; ++k)
    {
        // Visit signed source angles in increasing order from -pi to pi.
        int i = k < Bins ? k : 2 * Bins - 1 - k;
        float& limit = k < Bins ? m_limits[i].secondary : m_limits[i].primary;
        constexpr float padding = 1.0e-5f;
        float lo = 2.0f * i / Bins - 1.0f - padding;
        float upper = 2.0f * (i + 1) / Bins - 1.0f + padding;
        float maxCos = std::max(std::abs(lo), std::abs(upper));
        if (maxCos >= 1.0f)
        {
            limit = MaxGain;
            continue;
        }
        float start = k < Bins ? -std::acos(lo) : std::acos(upper);
        float end = k < Bins ? -std::acos(upper) : std::acos(lo);
        while (first < Intervals && m_angles[first] < start)
            ++first;
        float bound = 0.0f;
        for (unsigned j = first; j <= Intervals && m_angles[j - 1] <= end; ++j)
        {
            float derivative = 2.0f * j * scale / (m_angles[j] - m_angles[j - 1]);
            float sinLimit = std::min(1.0f, m_shadow + j * j * scale);
            bound = std::max(bound, derivative * sinLimit);
        }
        limit = std::min(MaxGain, 1.001f * bound / std::sqrt(1.0f - maxCos * maxCos));
    }
}

std::array<float, BlackHoleLens::Bins> BlackHoleLens::offscreenCutoffs(float primary, float secondary) const
{
    // Outside the frustum only a large primary glow or a secondary image
    // can contribute. Round down to retain stars on the flux boundary.
    std::array<float, Bins> result;
    for (int i = 0; i < Bins; ++i)
    {
        const auto& limits = m_limits[i];
        result[i] = 0.99999f * std::min(primary / limits.primary, secondary / limits.secondary);
    }
    return result;
}

BlackHoleLens::Image BlackHoleLens::image(float sourceAngle) const
{
    // Negative source angles select the image on the opposite side.
    int bin = std::clamp(static_cast<int>(sourceAngle * (Bins / std::numbers::pi_v<float>)), -Bins, Bins);
    unsigned hi = m_first[bin + Bins];
    while (hi > 1 && m_angles[hi - 1] >= sourceAngle)
        --hi;
    while (hi < Intervals && m_angles[hi] < sourceAngle)
        ++hi;
    float step = m_angles[hi] - m_angles[hi - 1];
    float index = static_cast<float>(hi) - (m_angles[hi] - sourceAngle) / step;
    float scale = (std::numbers::pi_v<float> - m_shadow) / (Intervals * Intervals);
    float theta = m_shadow + index * index * scale;
    float derivative = 2.0f * index * scale / step;
    // The outward radial ray has a regular limit, unlike the two caustics.
    if (sourceAngle >= std::numbers::pi_v<float> - 1.0e-5f)
        return {theta, derivative * derivative};
    float gain = std::sin(theta) * derivative / std::max(std::abs(std::sin(sourceAngle)), 1.0e-6f);
    return {theta, std::clamp(gain, 0.0f, MaxGain)};
}

} // namespace celestia::engine

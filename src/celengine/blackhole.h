#pragma once

#include <algorithm>
#include <array>
#include <Eigen/Core>

namespace celestia::engine
{

// Static observer outside the photon sphere, with light sources at infinity.
class BlackHoleLens
{
public:
    struct GainLimits
    {
        float primary;
        float secondary;
    };

    struct Image
    {
        float angle;
        float magnification;
    };

    void update(double radiusOverDistance);
    Image image(float sourceAngle) const;
    GainLimits gainLimits(float cosine) const { return m_limits[gainBin(cosine)]; }
    static constexpr int Bins = 256;
    static int gainBin(float cosine)
    {
        int bin = static_cast<int>((cosine + 1.0f) * (Bins / 2));
        return std::clamp(bin, 0, Bins - 1);
    }
    std::array<float, Bins> offscreenCutoffs(float primary, float secondary) const;
    float shadow() const { return m_shadow; }
    const auto& angles() const { return m_angles; }

    Eigen::Vector3f direction;

private:
    double m_ratio{ 0.0 };
    float m_shadow{ 0.0f };
    static constexpr std::size_t Intervals = 1024;
    std::array<float, Intervals + 1> m_angles;
    std::array<GainLimits, Bins> m_limits;
    std::array<unsigned, 2 * Bins + 1> m_first;
};

} // namespace celestia::engine

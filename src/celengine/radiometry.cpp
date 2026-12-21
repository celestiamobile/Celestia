// SPDX-License-Identifier: GPL-2.0-or-later

#include "radiometry.h"
#include "eclipse.h"

#include <iterator>

namespace celestia::engine::detail
{
namespace
{

// Seven-point Gauss-Legendre rule using symmetric pairs.
template<typename F>
double integrate(F f, double start, double end)
{
    constexpr double nodes[] = { 0.4058451513773972, 0.7415311855993944, 0.9491079123427585 };
    constexpr double weights[] = { 0.3818300505051189, 0.2797053914892767, 0.1294849661688697 };
    double halfWidth = (end - start) * 0.5;
    double mid = start + halfWidth;
    double sum = 0.4179591836734694 * f(mid);
    for (std::size_t i = 0; i < std::size(nodes); ++i)
    {
        double offset = halfWidth * nodes[i];
        sum += weights[i] * (f(mid - offset) + f(mid + offset));
    }
    return halfWidth * sum;
}

} // end unnamed namespace

// Keep the magnitude outside the 8-bit light color so dim products survive.
float
planetshineTint(Color surface, Color star, bool srgb, Color& tint)
{
    Eigen::Vector3f product = surface.toVector3();
    if (srgb)
        product = product.unaryExpr(&Color::linearizeScalar);
    product = product.cwiseProduct(star.toVector3());
    float magnitude = product.maxCoeff();
    if (magnitude > 0.0f)
        product /= magnitude;
    tint = Color(product);
    return magnitude;
}

float
planetshineVisibility(const Eigen::Vector3d& fromParent, const Eigen::Vector3d& fromStar,
                      double radius, double parentRadius, double starRadius)
{
    const Eigen::Vector3d starToParent = fromStar - fromParent;
    const double distance = starToParent.norm();
    const double axial = fromParent.dot(starToParent);
    if (axial <= 0.0 || distance == 0.0)
        return 1.0f;

    // Approximate the convolution of the reflector and projected stellar
    // discs by a uniform disc with the same variance along either axis.
    const double offset = fromParent.cross(starToParent).norm() / distance;
    const double projection = axial / (distance * distance);
    const double sourceRadius = std::hypot(radius, starRadius * projection);
    return static_cast<float>(DiscVisibility(sourceRadius, parentRadius * (1.0 + projection), offset));
}

// Integrate radiance over the apparent disc projected onto a plane facing
// the reflector. Its projected solid angle pi * (R/d)^2 is already accounted
// for by the inverse-square term and the geometric albedo normalization.
float
planetshinePhase(double radiusOverDistance, double cosPhase, float lunarLambert)
{
    constexpr double pi = std::numbers::pi;
    double q = radiusOverDistance;
    double c = std::clamp(cosPhase, -1.0, 1.0);
    double s = std::sqrt(1.0 - c * c);
    if (c <= 0.0 && s <= q)
        return 0.0f;

    // t is the complement of the emission angle. Rings beyond the terminator
    // are entirely lit or entirely dark. Split there to resolve thin crescents.
    double split = std::atan2(std::max(s - q, 0.0), std::abs(c));
    auto ring = [=](double t)
    {
        double mu = std::sin(t);
        double r = std::cos(t);
        double sinRay = q * r;
        double cosRay = std::sqrt(1.0 - sinRay * sinRay);
        // Incidence cosine around this ring is a + b*cos(azimuth).
        double a = c * (mu * cosRay + r * sinRay);
        double b = s * (r * cosRay - mu * sinRay);
        double arc = t < split ? std::acos(std::clamp(-a / b, -1.0, 1.0)) : pi;
        // Integrate the Lambert term analytically over the lit arc.
        double light = a * arc + b * std::sin(arc);
        if (lunarLambert != 0.0f)
        {
            light += integrate([=](double azimuth)
            {
                double x = std::cos(azimuth);
                double nl = a + b * x;
                double phase = std::acos(std::clamp(c * cosRay - s * sinRay * x, -1.0, 1.0));
                return lunarWeight(phase, lunarLambert) * (2.0 * nl / (nl + mu) - nl);
            }, 0.0, arc);
        }
        return 2.0 * mu * r * light / pi;
    };

    double mean = split > 0.0 ? integrate(ring, 0.0, split) : 0.0;
    if (c > 0.0)
        mean += integrate(ring, split, pi / 2.0);
    return static_cast<float>(mean) * geometricAlbedoScale(1.0f, lunarLambert);
}

} // namespace celestia::engine::detail

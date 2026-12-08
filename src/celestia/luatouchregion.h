// luatouchregion.h
//
// Copyright (C) 2026-present, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <algorithm>
#include <cmath>
#include <optional>
#include <variant>

namespace celestia
{

struct LuaTouchRegion
{
    struct AffineTransform
    {
        double a{ 1.0 };
        double b{ 0.0 };
        double c{ 0.0 };
        double d{ 1.0 };
        double tx{ 0.0 };
        double ty{ 0.0 };

        bool isValid() const noexcept
        {
            if (!std::isfinite(a) || !std::isfinite(b) ||
                !std::isfinite(c) || !std::isfinite(d) ||
                !std::isfinite(tx) || !std::isfinite(ty))
            {
                return false;
            }
            const double norm = std::max({ std::abs(a), std::abs(b), std::abs(c), std::abs(d) });
            if (!std::isfinite(norm) || norm == 0.0)
                return false;
            const double sa = a / norm;
            const double sb = b / norm;
            const double sc = c / norm;
            const double sd = d / norm;
            const double sdet = sa * sd - sb * sc;
            return std::isfinite(sdet) && std::abs(sdet) > 1e-12;
        }

        bool unproject(double px, double py, double& lx, double& ly) const noexcept
        {
            const double norm = std::max({ std::abs(a), std::abs(b), std::abs(c), std::abs(d) });
            const double sa = a / norm;
            const double sb = b / norm;
            const double sc = c / norm;
            const double sd = d / norm;
            const double sdet = sa * sd - sb * sc;
            const double dx = px - tx;
            const double dy = py - ty;
            lx = ((sd * dx - sc * dy) / sdet) / norm;
            ly = ((sa * dy - sb * dx) / sdet) / norm;
            return std::isfinite(lx) && std::isfinite(ly);
        }
    };

    // Planar 3x3 projective transform (homography) mapping local (lx, ly, 1)
    // to homogeneous screen coordinates (sx, sy, sw), where screen (px, py) = (sx/sw, sy/sw):
    //   sx = m11 * lx + m12 * ly + m13
    //   sy = m21 * lx + m22 * ly + m23
    //   sw = m31 * lx + m32 * ly + m33
    struct ProjectiveTransform
    {
        double m11{ 1.0 };
        double m12{ 0.0 };
        double m13{ 0.0 };
        double m21{ 0.0 };
        double m22{ 1.0 };
        double m23{ 0.0 };
        double m31{ 0.0 };
        double m32{ 0.0 };
        double m33{ 1.0 };

        bool isValid() const noexcept
        {
            if (!std::isfinite(m11) || !std::isfinite(m12) || !std::isfinite(m13) ||
                !std::isfinite(m21) || !std::isfinite(m22) || !std::isfinite(m23) ||
                !std::isfinite(m31) || !std::isfinite(m32) || !std::isfinite(m33))
            {
                return false;
            }
            const double c1 = std::max({ std::abs(m11), std::abs(m21), std::abs(m31) });
            const double c2 = std::max({ std::abs(m12), std::abs(m22), std::abs(m32) });
            const double c3 = std::max({ std::abs(m13), std::abs(m23), std::abs(m33) });
            if (!std::isfinite(c1) || !std::isfinite(c2) || !std::isfinite(c3) ||
                c1 == 0.0 || c2 == 0.0 || c3 == 0.0)
                return false;
            // Column-normalized determinant is invariant to uniform scaling and large translations.
            const double s11 = m11 / c1, s12 = m12 / c2, s13 = m13 / c3;
            const double s21 = m21 / c1, s22 = m22 / c2, s23 = m23 / c3;
            const double s31 = m31 / c1, s32 = m32 / c2, s33 = m33 / c3;
            const double sdet = s11 * (s22 * s33 - s23 * s32)
                              - s12 * (s21 * s33 - s23 * s31)
                              + s13 * (s21 * s32 - s22 * s31);
            return std::isfinite(sdet) && std::abs(sdet) > 1e-14;
        }

        bool unproject(double px, double py, double& lx, double& ly) const noexcept
        {
            if (m31 == 0.0 && m32 == 0.0)
            {
                if (!std::isfinite(m33) || m33 <= 0.0)
                    return false;
                const double a = m11 / m33, b = m12 / m33, tx = m13 / m33;
                const double c = m21 / m33, d = m22 / m33, ty = m23 / m33;
                const double det = a * d - b * c;
                const double scale = std::max({std::abs(a), std::abs(b), std::abs(c), std::abs(d)});
                if (!std::isfinite(det) || !std::isfinite(scale) || scale <= 0.0 || (det / scale) <= 1e-12 * scale)
                    return false;
                const double dx = px - tx;
                const double dy = py - ty;
                lx = (d * dx - b * dy) / det;
                ly = (-c * dx + a * dy) / det;
                return std::isfinite(lx) && std::isfinite(ly);
            }
            const double norm = std::max({
                std::abs(m11), std::abs(m12), std::abs(m13),
                std::abs(m21), std::abs(m22), std::abs(m23),
                std::abs(m31), std::abs(m32), std::abs(m33),
            });
            if (!std::isfinite(norm) || norm == 0.0)
                return false;
            const double s11 = m11 / norm, s12 = m12 / norm, s13 = m13 / norm;
            const double s21 = m21 / norm, s22 = m22 / norm, s23 = m23 / norm;
            const double s31 = m31 / norm, s32 = m32 / norm, s33 = m33 / norm;

            const double c11 = s22 * s33 - s23 * s32;
            const double c12 = s13 * s32 - s12 * s33;
            const double c13 = s12 * s23 - s13 * s22;
            const double c21 = s23 * s31 - s21 * s33;
            const double c22 = s11 * s33 - s13 * s31;
            const double c23 = s13 * s21 - s11 * s23;
            const double c31 = s21 * s32 - s22 * s31;
            const double c32 = s12 * s31 - s11 * s32;
            const double c33 = s11 * s22 - s12 * s21;

            const double u = c11 * px + c12 * py + c13;
            const double v = c21 * px + c22 * py + c23;
            const double lw = c31 * px + c32 * py + c33;
            const double lwScale = std::abs(c31 * px) + std::abs(c32 * py) + std::abs(c33);
            if (!std::isfinite(lw) || !std::isfinite(lwScale) || lwScale <= 0.0 || std::abs(lw) <= 1e-12 * lwScale)
                return false;

            lx = u / lw;
            ly = v / lw;
            if (!std::isfinite(lx) || !std::isfinite(ly))
                return false;

            // Reject back-facing regions (det(S) <= 0 with w > 0) and points behind the camera (w <= 0).
            const double sdet = s11 * c11 + s12 * c21 + s13 * c31;
            if (!std::isfinite(sdet) || sdet <= 0.0)
                return false;
            const double sw = s31 * lx + s32 * ly + s33;
            const double wScale = std::abs(s31 * lx) + std::abs(s32 * ly) + std::abs(s33);
            return std::isfinite(sw) && std::isfinite(wScale) && wScale > 0.0 && sw > 1e-9 * wScale;
        }

        bool isValidForRegion(double rx, double ry, double rw, double rh) const noexcept
        {
            if (!std::isfinite(m11) || !std::isfinite(m12) || !std::isfinite(m13) ||
                !std::isfinite(m21) || !std::isfinite(m22) || !std::isfinite(m23) ||
                !std::isfinite(m31) || !std::isfinite(m32) || !std::isfinite(m33))
            {
                return false;
            }
            const double norm = std::max({
                std::abs(m11), std::abs(m12), std::abs(m13),
                std::abs(m21), std::abs(m22), std::abs(m23),
                std::abs(m31), std::abs(m32), std::abs(m33),
            });
            if (!std::isfinite(norm) || norm == 0.0)
                return false;
            const double s11 = m11 / norm, s12 = m12 / norm, s13 = m13 / norm;
            const double s21 = m21 / norm, s22 = m22 / norm, s23 = m23 / norm;
            const double s31 = m31 / norm, s32 = m32 / norm, s33 = m33 / norm;

            // Recenter input/output around region center (or corner with largest |w|)
            // so determinant validation is invariant to large screen-space translations.
            const double pts[5][2] = {
                { rx + rw * 0.5, ry + rh * 0.5 },
                { rx,            ry            },
                { rx + rw,       ry            },
                { rx,            ry + rh       },
                { rx + rw,       ry + rh       },
            };
            int best = 0;
            double bestAbsW = std::abs(s31 * pts[0][0] + s32 * pts[0][1] + s33);
            if (!(bestAbsW > 1e-12))
            {
                for (int i = 1; i < 5; ++i)
                {
                    const double aw = std::abs(s31 * pts[i][0] + s32 * pts[i][1] + s33);
                    if (aw > bestAbsW)
                    {
                        bestAbsW = aw;
                        best = i;
                    }
                }
            }
            if (!std::isfinite(bestAbsW) || bestAbsW == 0.0)
                return isValid();

            const double cx = pts[best][0];
            const double cy = pts[best][1];
            const double cw = s31 * cx + s32 * cy + s33;
            const double qx = (s11 * cx + s12 * cy + s13) / cw;
            const double qy = (s21 * cx + s22 * cy + s23) / cw;
            if (!std::isfinite(qx) || !std::isfinite(qy))
                return false;

            // T(-qx, -qy) * S * T(cx, cy) has column 3 = [0, 0, cw], so det = (a*d - b*c) * cw.
            const double a = s11 - qx * s31;
            const double b = s12 - qx * s32;
            const double c = s21 - qy * s31;
            const double d = s22 - qy * s32;
            const double c1 = std::max({ std::abs(a), std::abs(c), std::abs(s31) });
            const double c2 = std::max({ std::abs(b), std::abs(d), std::abs(s32) });
            if (!std::isfinite(c1) || !std::isfinite(c2) || c1 == 0.0 || c2 == 0.0)
                return false;
            const double sdet = (a / c1) * (d / c2) - (b / c2) * (c / c1);
            return std::isfinite(sdet) && std::abs(sdet) > 1e-14;
        }
    };

    using Transform = std::variant<AffineTransform, ProjectiveTransform>;

    double x{ 0.0 };
    double y{ 0.0 };
    double width{ 0.0 };
    double height{ 0.0 };
    std::optional<Transform> transform;

    bool isValid() const noexcept
    {
        if (!std::isfinite(x) || !std::isfinite(y) ||
            !std::isfinite(width) || !std::isfinite(height) ||
            width <= 0.0 || height <= 0.0)
        {
            return false;
        }
        if (!transform.has_value())
        {
            const float fx = static_cast<float>(x);
            const float fy = static_cast<float>(y);
            const float fw = static_cast<float>(width);
            const float fh = static_cast<float>(height);
            return std::isfinite(fx) && std::isfinite(fy) &&
                   std::isfinite(fw) && std::isfinite(fh) &&
                   fw > 0.0f && fh > 0.0f &&
                   fx + fw > fx && fy + fh > fy;
        }
        if (const auto* proj = std::get_if<ProjectiveTransform>(&*transform))
            return proj->isValidForRegion(x, y, width, height);
        return std::get<AffineTransform>(*transform).isValid();
    }

    bool contains(float px, float py) const noexcept
    {
        if (!isValid() || !std::isfinite(px) || !std::isfinite(py))
            return false;
        if (!transform.has_value())
        {
            const float fx = static_cast<float>(x);
            const float fy = static_cast<float>(y);
            const float fw = static_cast<float>(width);
            const float fh = static_cast<float>(height);
            return px >= fx && px < fx + fw && py >= fy && py < fy + fh;
        }
        double lx = 0.0;
        double ly = 0.0;
        const bool ok = std::visit(
            [px, py, &lx, &ly](const auto& t) noexcept {
                return t.unproject(static_cast<double>(px), static_cast<double>(py), lx, ly);
            },
            *transform);
        return ok && lx >= x && lx < x + width && ly >= y && ly < y + height;
    }
};

} // namespace celestia

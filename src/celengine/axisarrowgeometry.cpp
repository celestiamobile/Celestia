// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "axisarrow.h"

#include <array>
#include <cmath>
#include <celmath/mathlib.h>
#include <celmath/geomutil.h>
#include "observer.h"
#include "referencemarkgeometry.h"

bool
ArrowReferenceMark::buildGeometry(const celestia::engine::ReferenceMarkParameters& parameters,
                                 celestia::engine::ReferenceMarkGeometry& result, std::string& error) const
{
    Eigen::Vector3d direction = getDirection(parameters.observer.getTime());
    if (!direction.allFinite() || !std::isfinite(size) || size < 0)
    {
        error = "Invalid reference arrow direction or size.";
        return false;
    }
    if (direction.norm() < 1e-12 || size == 0)
        return true;
    static const auto geometry = celestia::engine::referenceArrowGeometry();
    auto primitive = geometry;
    Eigen::Quaterniond orientation;
    orientation.setFromTwoVectors(Eigen::Vector3d::UnitZ(), direction.normalized());
    Eigen::Affine3f transform = Eigen::Translation3f(parameters.position) *
                               orientation.cast<float>() * Eigen::Scaling(size);
    primitive.worldFromLocal = transform.matrix();
    primitive.color = Color(color, 1.0f);
    result.primitives.push_back(std::move(primitive));
    return true;
}

bool
AxesReferenceMark::buildGeometry(const celestia::engine::ReferenceMarkParameters& parameters,
                                celestia::engine::ReferenceMarkGeometry& result, std::string& error) const
{
    Eigen::Quaterniond orientation = getOrientation(parameters.observer.getTime());
    if (!orientation.coeffs().allFinite() || !std::isfinite(size) || size < 0 ||
        !std::isfinite(opacity) || opacity < 0 || opacity > 1)
    {
        error = "Invalid reference axes orientation, size, or opacity.";
        return false;
    }
    if (size == 0 || opacity == 0)
        return true;
    static const auto geometry = celestia::engine::referenceArrowGeometry();
    Eigen::Affine3f transform = Eigen::Translation3f(parameters.position) *
                               orientation.cast<float>() * Eigen::Scaling(size);
    std::array<Eigen::Matrix4f, 3> rotations{
        celestia::math::YRot90Matrix<float>, celestia::math::YRot180Matrix<float>,
        celestia::math::XRot270Matrix<float>,
    };
    const std::array<std::vector<Eigen::Vector3f>, 3> labels{
        std::vector<Eigen::Vector3f>{ { 0, 0, 0 }, { 1, 0, 1 }, { 1, 0, 0 }, { 0, 0, 1 } },
        std::vector<Eigen::Vector3f>{ { 0, 0, 1 }, { 0.5f, 0, 0.5f }, { 1, 0, 1 }, { 0.5f, 0, 0.5f },
                                    { 0.5f, 0, 0 }, { 0.5f, 0, 0.5f } },
        std::vector<Eigen::Vector3f>{ { 0, 0, 1 }, { 1, 0, 1 }, { 1, 0, 1 }, { 0, 0, 0 },
                                    { 0, 0, 0 }, { 1, 0, 0 } },
    };
    Eigen::Affine3f labelTransform = Eigen::Translation3f(Eigen::Vector3f(0.1f, 0, 0.75f)) * Eigen::Scaling(0.1f);
    for (std::size_t i = 0; i < rotations.size(); ++i)
    {
        auto primitive = geometry;
        primitive.worldFromLocal = transform.matrix() * rotations[i];
        primitive.color = Color(i == 0 ? 1.0f : 0.0f, i == 1 ? 1.0f : 0.0f, i == 2 ? 1.0f : 0.0f, opacity);
        primitive.depthWrite = opacity == 1;
        auto line = primitive;
        line.mode = celestia::engine::ReferencePrimitive::Mode::Lines;
        line.worldFromLocal *= labelTransform.matrix();
        line.vertices = labels[i];
        line.indices.clear();
        result.primitives.push_back(std::move(primitive));
        result.primitives.push_back(std::move(line));
    }
    return true;
}

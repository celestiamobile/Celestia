// geometry.h
//
// Copyright (C) 2004-present, Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <cstddef>
#include <memory>
#include <numbers>

#include <Eigen/Geometry>

#include <celmodel/material.h>

class RenderContext;
namespace celestia::engine { class TextureManager; }

namespace celestia::gpu
{
class Device;
}

class RenderGeometry
{
public:
    virtual ~RenderGeometry() = default;

    virtual void render(RenderContext& rc, double t = 0.0) = 0;

    virtual bool isOpaque() const { return true; }
    virtual bool blendsDiffuse(celestia::engine::TextureManager&) const { return false; }
    struct ShadowRoles
    {
        bool casts{};
        bool receives{};
        bool collapsed{};
    };
    virtual ShadowRoles shadowRoles(double) { return { true, true }; }
    virtual bool canPrepassShadow() const { return false; }
    virtual bool isNormalized() const { return true; }
    virtual float boundingRadius() const { return std::numbers::sqrt3_v<float>; }
    virtual bool hasStaticBoundingRadius() const { return false; }
    virtual float poseRadius(double) { return boundingRadius(); }
    virtual const Eigen::AlignedBox3f* staticBounds() const { return nullptr; }
    virtual const Eigen::AlignedBox3f* shadowBounds(double, bool = false) { return staticBounds(); }
    virtual double animationDuration() const { return 0.0; }

    // Approximate GL memory held by this geometry (VBOs/index buffers).
    virtual std::size_t gpuBytes() const { return 0; }
};

class Geometry
{
public:
    virtual ~Geometry() = default;

    virtual std::unique_ptr<RenderGeometry> createRenderGeometry(celestia::gpu::Device&) const = 0;

    /*! Find the closest intersection between the ray and the
     *  model.  If the ray intersects the model, return true
     *  and set distance; otherwise return false and leave
     *  distance unmodified.
     */
    virtual bool pick(const Eigen::ParametrizedLine<double, 3>& r, double& distance, double t = 0.0) const = 0;

    virtual double animationDuration() const { return 0.0; }
    virtual float animationRadius() const { return 0.0f; }
    virtual bool isNormalized() const { return true; }
};

class EmptyGeometry : public Geometry
{
    std::unique_ptr<RenderGeometry> createRenderGeometry(celestia::gpu::Device&) const override;
    bool pick(const Eigen::ParametrizedLine<double, 3>&, double&, double = 0.0) const override { return false; }
};

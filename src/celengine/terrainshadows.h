// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include <Eigen/Core>

#include "framebuffer.h"

class CelestiaGLProgram;
class Observer;
class Renderer;
struct Surface;

namespace celestia::engine
{
struct TerrainView;

class TerrainShadows
{
public:
    bool prepare(Renderer&, const Eigen::Vector3f& sun, const Eigen::Vector3f& forward,
                 const Eigen::Vector3f& axes, const Eigen::Vector3f& eye, float low, float high,
                 float pixWidth, const Observer*, const Surface*, std::uint64_t frame, std::uint64_t previous);
    void reset() { detail.reset(); }
    void retire(std::uint64_t previous) { if (lastDetail < previous) reset(); }
    void extend(TerrainView&) const;
    CelestiaGLProgram& depthProgram() const { return *depth; }
    void render(CelestiaGLProgram&, GLsizei indices, GLsizei wideCount, GLsizei nearCount) const;

private:
    void drawMaps(GLsizei indices, GLsizei wideCount, GLsizei nearCount) const;
    struct Anchor
    {
        const Observer* observer;
        const Surface* surface;
        std::uint64_t frame;
        Eigen::Vector3f origin;
    };
    std::vector<Anchor> anchors;
    FramebufferObject* wide{};
    std::unique_ptr<FramebufferObject> detail;
    std::uint64_t lastDetail{};
    CelestiaGLProgram* depth{};
    Eigen::Matrix4f clip;
    Eigen::Vector2f focus;
    float pixelSize{}, depthScale{}, magnification{};
    float detailWeight{};
};
}

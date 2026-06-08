#pragma once

#include <celengine/projectionmode.h>
#include <celengine/glsupport.h>
#include <celengine/render.h>

namespace celestia::render
{

constexpr float SkyLineRadius = 1000.0f;

inline Eigen::Matrix4f
skyLineProjection(const Renderer& renderer, float zoom)
{
    const auto mode = renderer.getProjectionMode();
    if (gl::reverseZ && mode->isFisheye())
    {
        // Clip at the eye plane: a positive near distance hides forward arcs
        // at grazing angles. A tight far distance keeps rear arcs outside.
        return mode->getProjectionMatrix(0.0f, 2.0f * SkyLineRadius, zoom);
    }

    return renderer.getProjectionMatrix();
}

} // namespace celestia::render

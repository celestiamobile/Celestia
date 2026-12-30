#pragma once

#include <vector>

#include "mesh.h"

namespace cmod
{
class Model;

struct MeshLods
{
    struct Level
    {
        float error;
        PrimitiveGroup draw;
    };

    std::vector<std::vector<Level>> groups;
    std::vector<Index32> indices; // Appended to the mesh's original indices when uploaded.

    // Return the coarsest level within the error limit, or nullptr for full detail.
    const PrimitiveGroup* select(unsigned int group, float unitsPerPixel) const
    {
        const auto& levels = groups[group];
        for (auto it = levels.rbegin(); it != levels.rend(); ++it)
        {
            if (it->error <= unitsPerPixel)
                return &it->draw;
        }
        return nullptr;
    }
};

inline float
meshUnitsPerPixel(float distance, float depth, float radius, float pixelSize)
{
    if (depth <= radius)
        return -1.0f;

    // The maximum perspective magnification is proportional to distance / depth^2.
    const float nearest = depth - radius;
    return nearest * (nearest / (distance + radius)) * pixelSize;
}

// Return one entry per mesh, or nothing when meshoptimizer is unavailable.
std::vector<MeshLods> generateMeshLods(const Model&);

} // namespace cmod

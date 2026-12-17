#pragma once

#include <cgltf.h>
#include <Eigen/Geometry>
#include <vector>

namespace celestia::engine
{
bool readGltfTransforms(const cgltf_data&, std::vector<Eigen::Affine3d>&);
bool readGltfFloats(const cgltf_accessor&, cgltf_size index, float* dest, cgltf_size size);
}

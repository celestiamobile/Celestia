// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#pragma once

#include <Eigen/Core>
#include <array>
#include <celrender/gl/vertexobject.h>
#include <cstdint>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

class Galaxy;
class Renderer;

namespace celestia::render
{

class GalaxyVolumeRenderer
{
public:
    explicit GalaxyVolumeRenderer(Renderer &);
    ~GalaxyVolumeRenderer();

    void render(
        const Galaxy &,
        const Eigen::Vector3f &offset,
        const Eigen::Matrix4f &projection,
        float                  pixelSize);
    void flush();

private:
    struct Volume;
    struct Reference;

    Renderer                                                      &renderer;
    gl::VertexObject                                               quad;
    gl::Buffer::SharedPtr                                          pointBuffer;
    std::vector<std::array<float, 9>>                              points;
    std::map<int, std::unique_ptr<Volume>>                         volumes;
    std::unordered_map<const Galaxy *, std::unique_ptr<Reference>> references;
    std::uint64_t                                                  lastUse{ 0 };
};

} // namespace celestia::render

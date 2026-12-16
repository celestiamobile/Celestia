// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#pragma once

#include <Eigen/Core>
#include <array>
#include <celengine/galaxylight.h>
#include <celrender/gl/vertexobject.h>
#include <map>
#include <memory>
#include <vector>

class Galaxy;
enum class GalaxyType;
class Renderer;

namespace celestia::engine { class ResourceSystem; }

namespace celestia::render
{

class GalaxyVolumeRenderer
{
    struct Volume;

public:
    explicit GalaxyVolumeRenderer(Renderer &);
    ~GalaxyVolumeRenderer();

    enum class Detail { Point, Prewarm, Resolved };
    Volume* request(const Galaxy&, engine::ResourceSystem&, Detail = Detail::Resolved);
    bool render(
        const Galaxy &,
        const Eigen::Vector3f &offset,
        const Eigen::Matrix4f &projection,
        float                  pixelSize,
        engine::ResourceSystem&);
    void purgeStale(const engine::ResourceSystem&);
    bool flush();

private:
    struct HalfResView
    {
        const Galaxy* galaxy;
        Eigen::Vector3f offset;
        Eigen::Matrix3f eyeToGalaxy;
        Eigen::Matrix4f projection;
        int width, height, samplingGrid;
        float pixelSize, dpi, detail;
        bool resolvedStars;
        bool operator==(const HalfResView&) const = default;
    };

    Renderer                                                      &renderer;
    gl::VertexObject                                               quad;
    gl::VertexObject                                               pointQuad;
    gl::Buffer::SharedPtr                                          quadBuffer;
    gl::Buffer::SharedPtr                                          pointBuffer;
    std::vector<std::array<float, 9>>                              points;
    using VolumeKey = std::pair<GalaxyType, engine::GalaxyProfile>;
    std::map<VolumeKey, std::unique_ptr<Volume>>                    volumes;
    std::size_t                                                    frame{ 1 };
    GLuint                                                         noiseTexture{ 0 };
    GLuint                                                         dummy2DTexture{ 0 };
    struct HalfResTarget
    {
        GLuint fbo{}, texture{};
        int width{}, height{}, border{};
        HalfResView view{};
        float fieldScale{}, clusterWeight{}, area{};
        GLint scene{ -1 };
        std::size_t lastUsed{};
    };
    std::array<HalfResTarget, 4> targets{};
    bool                                                           halfResUnavailable{ false };
    bool                                                           deferredVolume{ false };
};

} // namespace celestia::render

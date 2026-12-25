// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#pragma once

#include <Eigen/Core>
#include <array>
#include <celengine/galaxylight.h>
#include <celengine/framebuffer.h>
#include <celengine/glsupport.h>
#include <celrender/vertexobject.h>
#include <map>
#include <memory>
#include <vector>

class CelestiaGLProgram;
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
    bool render(const Galaxy& galaxy, const Eigen::Vector3f& offset, const Eigen::Matrix4f& projection, float pixelSize, float legacyBrightness, engine::ResourceSystem& system);
    void purgeStale(const engine::ResourceSystem&);
    void flush();

private:
    void preparePoints(CelestiaGLProgram*, float sigma);

    struct HalfResView
    {
        const Galaxy* galaxy;
        Eigen::Vector3f offset;
        Eigen::Matrix3f eyeToGalaxy;
        Eigen::Matrix4f projection;
        int width, height, samplingGrid;
        float pixelSize, dpi, detail;
        bool resolvedStars, calibrated;
        bool operator==(const HalfResView&) const = default;
    };

    Renderer                                                      &renderer;
    gpu::VertexObject                                               quad;
    gpu::VertexObject                                               pointQuad;
    gpu::Buffer::SharedPtr                                          quadBuffer;
    gpu::Buffer::SharedPtr                                          pointBuffer;
    std::vector<std::array<float, 9>>                              points;
    using VolumeKey = std::pair<GalaxyType, engine::GalaxyProfile>;
    std::map<VolumeKey, std::unique_ptr<Volume>>                    volumes;
    std::size_t                                                    frame{ 1 };
    GLuint                                                         noiseTexture{ 0 };
    GLuint                                                         dummy2DTexture{ 0 };
    struct HalfResTarget
    {
        std::unique_ptr<FramebufferObject> field, preview;
        int border{};
        HalfResView view{};
        HalfResView previousView{};
        int repeatedFrames{}, motionHold{};
        float turnSquared{};
        int divisor{ 2 };
        bool showingPreview{};
        int completedRows{};
        Eigen::Vector2f rayCenter{};
        float planeDistance{}, filterWidth{};
        float fieldScale{}, clusterWeight{}, area{};
        gpu::TargetBinding scene;
        std::size_t lastUsed{};
    };
    std::array<HalfResTarget, 4> targets{};
    bool                                                           halfResUnavailable{ false };
};

} // namespace celestia::render

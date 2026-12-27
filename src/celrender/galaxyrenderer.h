// galaxyrenderer.h
//
// Copyright (C) 2001-present, the Celestia Development Team
// Original version by Chris Laurel, Fridger Schrempp, and Toti
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <vector>

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <celengine/galaxyform.h>
#include <celrender/buffer.h>
#include <celrender/commandencoder.h>

class Galaxy;
class Renderer;
class Texture;

namespace celestia::engine { class ResourceSystem; }

namespace celestia::render
{

class GalaxyVolumeRenderer;

struct alignas(16) GalaxyParams
{
    static constexpr unsigned int Slot = 2;
    using Matrix = Eigen::Matrix<float, 4, 4, Eigen::DontAlign>;
    Matrix modelView, projection, mvp, transform;
    Eigen::Vector4f viewAxis;
    float pixelWidth, pixelHeight, angularWidth, maxSpriteRadius;
    float size, brightness, calibratedSamples, cameraExposure;
};

static_assert(sizeof(GalaxyParams) == 304);

class GalaxyRenderer
{
public:
    explicit GalaxyRenderer(Renderer &renderer);
    ~GalaxyRenderer();

    void add(const Galaxy *galaxy, const Eigen::Vector3f &offset, float brightness, float nearZ, float farZ);

    void update(const Eigen::Quaternionf &viewerOrientation, float pixelSize, float fov, float zoom);

    void preload(const Galaxy&, engine::ResourceSystem&);
    void purgeStale(const engine::ResourceSystem&);
    bool prepareSprites(engine::ResourceSystem&, gpu::RenderPassEncoder*);
    void renderSprites(gpu::RenderPassEncoder&);

private:
    struct Object;
    struct RenderData;

    bool getRenderInfo(const Object &obj, GalaxyParams& params, int &nPoints) const;

    void initialize();

    std::vector<RenderData>  m_renderData;
    std::unique_ptr<GalaxyVolumeRenderer> m_volumeRenderer;

    // global state
    std::unique_ptr<Texture> m_galaxyTex;
    std::unique_ptr<Texture> m_colorTex;
    std::unique_ptr<gpu::SamplerState> m_galaxySampler;
    std::unique_ptr<gpu::SamplerState> m_colorSampler;
    std::unique_ptr<gpu::RenderPipeline> m_alphaPipeline;
    std::unique_ptr<gpu::RenderPipeline> m_additivePipeline;
    gpu::Buffer::SharedPtr m_uniform;
    std::size_t m_uniformCapacity{};
    std::vector<Object>      m_objects;
    Renderer                &m_renderer;

    // per-frame state
    Eigen::Quaternionf  m_viewerOrientation{ Eigen::Quaternionf::Identity() };
    Eigen::Matrix3f     m_viewMat{ Eigen::Matrix3f::Identity() };
    float               m_pixelSize{ 1.0f };
    float               m_fov{ 45.0f };
    float               m_zoom{ 1.0f };

    bool                m_initialized{ false };
};

} // namespace celestia::render

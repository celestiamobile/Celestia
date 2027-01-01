//
// viewporteffect.h
//
// Copyright © 2020 Celestia Development Team. All rights reserved.
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <cstdint>
#include <memory>

#include <celrender/buffer.h>
#include <celrender/pipeline.h>
#include <celrender/sampledtexture.h>
#include <celrender/vertexobject.h>
#include "framebuffer.h"
#include "shadermanager.h"

class Renderer;
class CelestiaGLProgram;

struct alignas(16) DisplayParams
{
    static constexpr unsigned int Slot = 1;
    static constexpr std::uint32_t Transparent = 1;
    static constexpr std::uint32_t SkipSRGB = 2;
    static constexpr std::uint32_t DepthOnly = 4;
    static constexpr std::uint32_t Dither = 8;
    float exposure;
    float bloomStrength;
    std::uint32_t curve;
    std::uint32_t flags;
    float inverseSceneScale;

    bool operator==(const DisplayParams&) const = default;
};

class ViewportEffect
{
public:
    explicit ViewportEffect(bool needsFloatSource = false, bool convertToSRGB = false,
                            bool preserveDepth = false);
    bool beginPass(Renderer*, celestia::gpu::TargetBinding dst);

    bool needsFloatSource() const { return m_needsFloatSource; }
    void setPreserveDepth(bool enabled, bool multisample = false);
    bool restoreDepth(Renderer&, FramebufferObject&);
    void setMetering(bool enabled) { m_metering = enabled; }
    void setSceneLightScale(float scale) { m_sceneLightScale = scale; }
    void setBloomSource(const FramebufferObject* source) { m_bloomSource = source; }
    FramebufferObject::Attachment sourceAttachments() const;
    bool render(Renderer*, FramebufferObject*, int width, int height);
    bool encode(Renderer&, celestia::gpu::RenderPassEncoder&, const FramebufferObject& source,
                const FramebufferObject& destination);

private:
    bool renderGL(Renderer&, FramebufferObject&, bool depthOnly);
    bool drawDisplay(Renderer&, celestia::gpu::RenderPassEncoder&, const FramebufferObject&,
                     const FramebufferObject::Layout&, const CelestiaGLProgram&, StaticShaderOptions, bool depthOnly = false);

    bool m_needsFloatSource;
    bool m_convertToSRGB;
    StaticShaderOptions m_baseOptions;
    const FramebufferObject* m_bloomSource{ nullptr };
    bool m_metering{ false };
    float m_sceneLightScale{ 1.0f };

    celestia::gpu::VertexObject vo;
    std::unique_ptr<celestia::gpu::SamplerState> m_sampler;
    struct DisplayPass
    {
        std::unique_ptr<celestia::gpu::RenderPipeline> pipeline;
        celestia::gpu::Buffer::SharedPtr params;
        DisplayParams uploaded{};
    };
    DisplayPass m_display;
    DisplayPass m_restore;
};

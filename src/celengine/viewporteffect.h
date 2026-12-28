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
#include <string>
#include <string_view>

#include <celrender/buffer.h>
#include <celrender/pipeline.h>
#include <celrender/sampledtexture.h>
#include <celrender/vertexobject.h>
#include "framebuffer.h"
#include "shadermanager.h"

class Renderer;
class CelestiaGLProgram;
class WarpMesh;

class ViewportEffect
{
public:
    virtual ~ViewportEffect() = default;

    virtual bool beginPass(Renderer*, celestia::gpu::TargetBinding dst);
    virtual bool render(Renderer*, FramebufferObject*, int width, int height) = 0;
    virtual bool encode(Renderer&, celestia::gpu::RenderPassEncoder&, const FramebufferObject& source,
                        const FramebufferObject& destination) = 0;
    virtual bool distortXY(float& x, float& y);
    virtual bool isIdentity() const { return false; }

    // Bitmask of FramebufferObject attachment flags this effect samples
    // from the source FBO. Anything else may be discarded before resolve.
    virtual FramebufferObject::Attachment sourceAttachments() const
    {
        return FramebufferObject::Attachment::Color;
    }

    // Whether this effect needs its source FBO to use a floating-point
    // color buffer (GL_RGBA16F) instead of the default GL_RGBA8.
    virtual bool needsFloatSource() const { return false; }
};

struct DisplayParams
{
    static constexpr unsigned int Slot = 1;
    static constexpr std::uint32_t Transparent = 1;
    static constexpr std::uint32_t SkipSRGB = 2;
    static constexpr std::uint32_t DepthOnly = 4;
    float exposure;
    float bloomStrength;
    std::uint32_t curve;
    std::uint32_t flags;

    bool operator==(const DisplayParams&) const = default;
};

class PassthroughViewportEffect : public ViewportEffect
{
public:
    explicit PassthroughViewportEffect(bool needsFloatSource = false, bool convertToSRGB = false,
                                       bool preserveDepth = false);
    ~PassthroughViewportEffect() override = default;

    bool needsFloatSource() const override { return m_needsFloatSource; }
    bool isIdentity() const override { return !m_convertToSRGB && m_baseOptions == StaticShaderOptions::None; }
    void setPreserveDepth(bool enabled, bool multisample = false);
    bool restoreDepth(Renderer&, FramebufferObject&);
    void setMetering(bool enabled) { m_metering = enabled; }
    void setBloomSource(const FramebufferObject* source) { m_bloomSource = source; }
    FramebufferObject::Attachment sourceAttachments() const override;
    bool render(Renderer*, FramebufferObject*, int width, int height) override;
    bool encode(Renderer&, celestia::gpu::RenderPassEncoder&, const FramebufferObject& source,
                const FramebufferObject& destination) override;

private:
    bool renderGL(Renderer&, FramebufferObject&, bool depthOnly);
    bool drawDisplay(Renderer&, celestia::gpu::RenderPassEncoder&, const FramebufferObject&,
                     const FramebufferObject::Layout&, const CelestiaGLProgram&, StaticShaderOptions, bool depthOnly = false);

    bool m_needsFloatSource;
    bool m_convertToSRGB;
    StaticShaderOptions m_baseOptions;
    const FramebufferObject* m_bloomSource{ nullptr };
    bool m_metering{ false };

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

class WarpMeshViewportEffect : public ViewportEffect //NOSONAR
{
public:
    explicit WarpMeshViewportEffect(std::unique_ptr<WarpMesh>&& mesh);
    ~WarpMeshViewportEffect() override;

    bool beginPass(Renderer*, celestia::gpu::TargetBinding dst) override;
    bool render(Renderer*, FramebufferObject*, int width, int height) override;
    bool encode(Renderer&, celestia::gpu::RenderPassEncoder&, const FramebufferObject& source,
                const FramebufferObject& destination) override;
    bool distortXY(float& x, float& y) override;

private:
    celestia::gpu::VertexObject vo;

    std::unique_ptr<WarpMesh> mesh;
    celestia::gpu::VertexObject m_clearQuad;
    std::unique_ptr<celestia::gpu::SamplerState> m_sampler;
    std::unique_ptr<celestia::gpu::RenderPipeline> m_pipeline;
    std::unique_ptr<celestia::gpu::RenderPipeline> m_clearPipeline;

    void initialize(celestia::gpu::Device&);

    bool initialized{ false };
};

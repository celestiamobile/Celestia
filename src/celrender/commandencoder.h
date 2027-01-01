// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <memory>

#include "pipelinestate.h"
#include "rendertarget.h"
#include "vertexobject.h"

namespace celestia::gpu
{

class Buffer;
class ComputePipeline;
struct ComputeDispatch;
class DataTexture;
class RenderPipeline;
class SamplerState;
class SampledTexture;

struct RenderPassDescriptor
{
    RenderTarget& target;
    PassLoad load{};
    PassStore store{};
};

class RenderPassEncoder : private util::NoMove
{
public:
    virtual RenderTarget::Layout targetLayout() const = 0;
    virtual const RenderTarget* target() const { return nullptr; }
    virtual void setDepthRange(float nearDepth, float farDepth) = 0;
    virtual void setStencilReference(unsigned int) {}
    virtual void setWireframe(bool) {}
    // Set before the first scene draw, once the light sources are known.
    virtual void setPhysicalLightScale(float) {}
    virtual bool trySetLineWidth(float) { return false; }
    // The pipeline and its resources must remain alive until replaced or the pass ends.
    [[nodiscard]] virtual bool setPipeline(const RenderPipeline&) = 0;
    // Bind the texture and its paired sampler declared by the current shader.
    [[nodiscard]] virtual bool setColorTexture(TextureSlot, const RenderTarget&, const SamplerState&) = 0;
    [[nodiscard]] virtual bool setMeterTexture(TextureSlot, const RenderTarget&, const SamplerState&) { return false; }
    [[nodiscard]] virtual bool setDepthTexture(const RenderTarget&) { return false; }
    [[nodiscard]] virtual bool setDataTexture(const DataTexture&) { return false; }
    [[nodiscard]] virtual bool setDataTexture(TextureSlot, const DataTexture&) { return false; }
    [[nodiscard]] virtual bool setTexture(TextureSlot, const SampledTexture&, const SamplerState&) = 0;
    [[nodiscard]] virtual bool setTexturedPipeline(const RenderPipeline& pipeline, const SampledTexture& texture,
                                                  const SamplerState& sampler)
    {
        return setPipeline(pipeline) && setTexture(0, texture, sampler);
    }
    // After setPipeline, bind the block's declared byte range at a device-aligned offset.
    [[nodiscard]] virtual bool setUniformBuffer(unsigned int slot, const Buffer&, std::size_t offset = 0) = 0;
    // first is relative to the bound range, in indices for indexed draws or vertices otherwise.
    [[nodiscard]] virtual bool draw(VertexObject&, int instances = 1, int first = 0, unsigned int firstInstance = 0) = 0;
    // Only for immediate passes inheriting the caller's shader, resources and raster state.
    [[nodiscard]] virtual bool drawBound(VertexObject&, const VertexObject::Draw&) { return false; }
    // Independent work for subsequent draws. May run before the entire command
    // buffer: inputs must already be uploaded and outputs must be fresh.
    [[nodiscard]] virtual bool prepareDraw(const ComputePipeline&, const ComputeDispatch&) { return false; }
    [[nodiscard]] virtual bool end() = 0;
    // Clip draws to this viewport, in bottom-left framebuffer coordinates.
    [[nodiscard]] virtual bool setRenderRegion(int, int, int, int) { return false; }
    // Bottom-left coordinates, without changing the viewport.
    virtual void setScissor(int, int, int, int) {}

protected:
    static bool issueDraw(VertexObject& vertices, const VertexObject::Draw& args) { return vertices.draw(args); }
    ~RenderPassEncoder() = default;
};

class CommandBuffer : private util::NoMove
{
public:
    virtual ~CommandBuffer() = default;
};

class CommandEncoder : private util::NoMove
{
public:
    virtual ~CommandEncoder() = default;

    // The pass is borrowed until end(). Immediate backends require exclusive
    // use of the device during a pass, including legacy draws.
    virtual RenderPassEncoder* beginRenderPass(const RenderPassDescriptor&) = 0;
    // Immediate backends can borrow an already loaded target, preserving viewport and scissor.
    virtual RenderPassEncoder* beginCurrentRenderPass() { return nullptr; }
    // One complete compute pass, outside render passes. Writes are visible to subsequent passes.
    [[nodiscard]] virtual bool dispatch(const ComputePipeline&, const ComputeDispatch&) { return false; }
    // Finish once, after the last pass. Submit the result to the creating device.
    [[nodiscard]] virtual std::unique_ptr<CommandBuffer> finish() = 0;
};

} // namespace celestia::gpu

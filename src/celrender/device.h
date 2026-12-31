// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "buffer.h"
#include "commandencoder.h"
#include "compute.h"
#include "pipeline.h"
#include "readback.h"
#include "rendertarget.h"
#include "sampledtexture.h"
#include "shaderprogram.h"
#include "vertexobject.h"

class Color;
class ShaderSourceProvider;

namespace celestia::gpu
{

class Device : private util::NoMove
{
public:
    virtual ~Device() = default;

    virtual void initializeRasterState() {}
    virtual TargetOperations& targets() = 0;
    virtual bool requiresExplicitPasses() const noexcept { return false; }
    // Set once before creating the renderer's shaders and depth targets.
    virtual void configureReverseZ(bool) {}
    virtual bool reversedDepth() const noexcept { return false; }
    virtual bool supportsWireframe() const noexcept { return false; }
    virtual bool supportsCompute() const noexcept { return false; }
    // Zero if shader storage buffers are unavailable.
    virtual std::size_t storageBufferOffsetAlignment() const noexcept { return 0; }
    virtual bool enableInvertedReadback() { return false; }
    // Texture decode workers query these capabilities without a graphics context.
    virtual int maxTextureSize() const noexcept = 0;
    virtual bool requiresUncompressedTextures() const noexcept { return false; }
    virtual bool supportsBlockAlignedBC() const noexcept { return false; }
    virtual bool needsRGBAExpansion(engine::PixelFormat, bool /*generateMipmaps*/) const { return false; }
    virtual unsigned int maxSamples() const noexcept = 0;
    virtual bool colorBufferHalfFloat() const noexcept = 0;
    virtual std::size_t uniformBufferOffsetAlignment() const noexcept = 0;

    // The device and renderer state must outlive the encoder.
    virtual std::unique_ptr<CommandEncoder> createCommandEncoder(PipelineStateCache&, bool transparentBackground) = 0;
    virtual RenderPassEncoder* beginImmediatePass() { return nullptr; }
    [[nodiscard]] virtual bool submit(std::unique_ptr<CommandBuffer>) = 0;

    virtual Buffer::SharedPtr createBuffer(Buffer::Type) = 0;
    virtual Buffer::SharedPtr createBuffer(Buffer::Type, std::size_t, Buffer::Usage) = 0;
    virtual Buffer::SharedPtr createCheckedBuffer(Buffer::Type type, std::size_t size, Buffer::Usage usage)
    {
        return createBuffer(type, size, usage);
    }

    Buffer::SharedPtr createBuffer(Buffer::Type type, std::span<const std::byte> data,
                                   Buffer::Usage usage = Buffer::Usage::Static)
    {
        auto buffer = createBuffer(type);
        buffer->setData(data, usage);
        return buffer;
    }

    virtual VertexObject createVertexObject(VertexObject::Primitive primitive) { return VertexObject(primitive); }
    virtual void setVertexConstant(unsigned int location, float x, float y = 0, float z = 0, float w = 1) = 0;
    virtual void setVertexConstant(unsigned int location, const Color&) = 0;
    virtual std::unique_ptr<RenderPipeline> createRenderPipeline(const PipelineDescriptor&) = 0;
    virtual std::unique_ptr<ComputePipeline> createComputePipeline(const ComputePipelineDescriptor&) { return nullptr; }
    // Storage buffers can also supply vertex/instance attributes. Storage textures are single-level RGBA16F.
    virtual Buffer::SharedPtr createStorageBuffer(std::size_t) { return {}; }
    virtual std::unique_ptr<DataTexture> createStorageTexture(int, int, Sampler) { return nullptr; }
    virtual std::unique_ptr<SamplerState> createSampler(const Sampler&) = 0;
    virtual std::unique_ptr<SampledTexture> createSampledTexture(SampledTexture::Type, const Sampler&) = 0;
    virtual std::unique_ptr<DataTexture> createDataTexture(DataTexture::Format, int width, int height, Sampler,
                                                           std::span<const DataTexture::Region> initial = {}) = 0;
    virtual std::unique_ptr<RenderTarget> createRenderTarget(unsigned int width, unsigned int height, Attachment,
                                                             int samples = 1, bool useFloatColor = false) = 0;
    virtual std::unique_ptr<PixelReadback> createPixelReadback() = 0;
    virtual bool readRGBA8(const RenderTarget&, int, int, int, int, std::byte*) { return false; }
    virtual void releaseFrameReadback() {}
    virtual std::unique_ptr<ShaderSourceProvider> createShaderSourceProvider() = 0;
    virtual std::unique_ptr<ShaderProgram> createShaderProgram(const ShaderProgram::Sources&,
                                                               ShaderProgram::Features = {}) = 0;
};

class ImmediatePass : private util::NoMove
{
public:
    explicit ImmediatePass(Device& device) : pass(device.beginImmediatePass()) {}
    ~ImmediatePass()
    {
        if (pass)
            static_cast<void>(pass->end());
    }

    bool draw(VertexObject& vertices, const VertexObject::Draw& args) const
    {
        return pass && pass->drawBound(vertices, args);
    }
    bool draw(VertexObject& vertices, int instances = 1) const
    {
        return draw(vertices, { vertices.primitive(), vertices.count(), 0, instances });
    }

private:
    RenderPassEncoder* pass;
};

} // namespace celestia::gpu

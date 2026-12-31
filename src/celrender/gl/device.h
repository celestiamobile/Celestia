// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <celrender/capabilities.h>
#include <celrender/device.h>

namespace celestia::gl
{

// Share one device per GL context. Keep the context current while encoding
// and during resource creation and teardown.
class Device : public gpu::Device
{
public:
    void initializeRasterState() override;
    void configureReverseZ(bool) override;
    bool reversedDepth() const noexcept override { return m_reversedDepth; }
    gpu::TargetOperations& targets() override;
    bool supportsWireframe() const noexcept override { return gpu::supportsWireframe(); }
    bool supportsCompute() const noexcept override;
    std::size_t storageBufferOffsetAlignment() const noexcept override;
    bool enableInvertedReadback() override;
    int maxTextureSize() const noexcept override { return gpu::SampledTexture::maxSize(); }
    bool needsRGBAExpansion(engine::PixelFormat format, bool generateMipmaps) const override
    {
        return gpu::SampledTexture::needsRGBAExpansion(format, generateMipmaps);
    }
    unsigned int maxSamples() const noexcept override { return gpu::maxSamples(); }
    bool colorBufferHalfFloat() const noexcept override { return gpu::colorBufferHalfFloat(); }
    std::size_t uniformBufferOffsetAlignment() const noexcept override;

    std::unique_ptr<gpu::CommandEncoder> createCommandEncoder(gpu::PipelineStateCache&, bool) override;
    gpu::RenderPassEncoder* beginImmediatePass() override;
    bool submit(std::unique_ptr<gpu::CommandBuffer>) override;

    using gpu::Device::createBuffer;

    gpu::Buffer::SharedPtr createBuffer(gpu::Buffer::Type) override;
    gpu::Buffer::SharedPtr createBuffer(gpu::Buffer::Type, std::size_t, gpu::Buffer::Usage) override;
    gpu::Buffer::SharedPtr createCheckedBuffer(gpu::Buffer::Type, std::size_t, gpu::Buffer::Usage) override;
    gpu::VertexObject createVertexObject(gpu::VertexObject::Primitive) override;
    void setVertexConstant(unsigned int, float, float, float, float) override;
    void setVertexConstant(unsigned int, const Color&) override;
    std::unique_ptr<gpu::RenderPipeline> createRenderPipeline(const gpu::PipelineDescriptor&) override;
    std::unique_ptr<gpu::ComputePipeline> createComputePipeline(const gpu::ComputePipelineDescriptor&) override;
    gpu::Buffer::SharedPtr createStorageBuffer(std::size_t) override;
    std::unique_ptr<gpu::DataTexture> createStorageTexture(int, int, gpu::Sampler) override;
    std::unique_ptr<gpu::SamplerState> createSampler(const gpu::Sampler&) override;
    std::unique_ptr<gpu::SampledTexture> createSampledTexture(gpu::SampledTexture::Type, const gpu::Sampler&) override;
    std::unique_ptr<gpu::DataTexture> createDataTexture(gpu::DataTexture::Format, int, int, gpu::Sampler,
                                                       std::span<const gpu::DataTexture::Region> = {}) override;
    std::unique_ptr<gpu::RenderTarget> createRenderTarget(unsigned int, unsigned int, gpu::Attachment,
                                                         int samples = 1, bool useFloatColor = false) override;
    std::unique_ptr<gpu::PixelReadback> createPixelReadback() override;
    std::unique_ptr<ShaderSourceProvider> createShaderSourceProvider() override;
    std::unique_ptr<gpu::ShaderProgram> createShaderProgram(const gpu::ShaderProgram::Sources&,
                                                           gpu::ShaderProgram::Features = {}) override;
    // Complete sources supplied by compatibility clients already have their own headers.
    std::unique_ptr<gpu::ShaderProgram> createRawShaderProgram(const gpu::ShaderProgram::Sources&);

private:
    bool m_reversedDepth{ false };
    bool m_passActive{ false };
    std::unique_ptr<gpu::CommandEncoder> m_immediate;
};

} // namespace celestia::gl

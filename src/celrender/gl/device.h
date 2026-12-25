// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <celrender/capabilities.h>
#include <celrender/device.h>

namespace celestia::gl
{

// The frontend keeps the GL context current for resource creation and teardown.
class Device : public gpu::Device
{
public:
    unsigned int maxSamples() const noexcept override { return gpu::maxSamples(); }
    bool colorBufferHalfFloat() const noexcept override { return gpu::colorBufferHalfFloat(); }

    using gpu::Device::createBuffer;

    gpu::Buffer::SharedPtr createBuffer(gpu::Buffer::Type) override;
    gpu::Buffer::SharedPtr createBuffer(gpu::Buffer::Type, std::size_t, gpu::Buffer::Usage) override;
    gpu::VertexObject createVertexObject(gpu::VertexObject::Primitive) override;
    std::unique_ptr<gpu::SampledTexture> createSampledTexture(gpu::SampledTexture::Type, const gpu::Sampler&) override;
    std::unique_ptr<gpu::DataTexture> createDataTexture(gpu::DataTexture::Format, int, int, gpu::Sampler,
                                                       std::span<const gpu::DataTexture::Region> = {}) override;
    std::unique_ptr<gpu::RenderTarget> createRenderTarget(unsigned int, unsigned int, gpu::Attachment,
                                                         int samples = 1, bool useFloatColor = false) override;
    std::unique_ptr<gpu::PixelReadback> createPixelReadback() override;
    std::unique_ptr<gpu::ShaderProgram> createShaderProgram(const gpu::ShaderProgram::Sources&,
                                                           gpu::ShaderProgram::Features = {}) override;
    // Complete sources supplied by compatibility clients already have their own headers.
    std::unique_ptr<gpu::ShaderProgram> createRawShaderProgram(const gpu::ShaderProgram::Sources&);
};

} // namespace celestia::gl

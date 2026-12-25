// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "buffer.h"
#include "readback.h"
#include "rendertarget.h"
#include "sampledtexture.h"
#include "shaderprogram.h"
#include "vertexobject.h"

namespace celestia::gpu
{

class Device : private util::NoMove
{
public:
    virtual ~Device() = default;

    virtual unsigned int maxSamples() const noexcept = 0;
    virtual bool colorBufferHalfFloat() const noexcept = 0;

    virtual Buffer::SharedPtr createBuffer(Buffer::Type) = 0;
    virtual Buffer::SharedPtr createBuffer(Buffer::Type, std::size_t, Buffer::Usage) = 0;

    Buffer::SharedPtr createBuffer(Buffer::Type type, std::span<const std::byte> data,
                                   Buffer::Usage usage = Buffer::Usage::Static)
    {
        auto buffer = createBuffer(type);
        buffer->setData(data, usage);
        return buffer;
    }

    virtual VertexObject createVertexObject(VertexObject::Primitive) = 0;
    virtual std::unique_ptr<SampledTexture> createSampledTexture(SampledTexture::Type, const Sampler&) = 0;
    virtual std::unique_ptr<DataTexture> createDataTexture(DataTexture::Format, int width, int height, Sampler,
                                                           std::span<const DataTexture::Region> initial = {}) = 0;
    virtual std::unique_ptr<RenderTarget> createRenderTarget(unsigned int width, unsigned int height, Attachment,
                                                             int samples = 1, bool useFloatColor = false) = 0;
    virtual std::unique_ptr<PixelReadback> createPixelReadback() = 0;
    virtual std::unique_ptr<ShaderProgram> createShaderProgram(const ShaderProgram::Sources&,
                                                               ShaderProgram::Features = {}) = 0;
};

} // namespace celestia::gpu

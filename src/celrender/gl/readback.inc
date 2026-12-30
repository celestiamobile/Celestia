// SPDX-License-Identifier: GPL-2.0-or-later

#include <celrender/readback.h>
#include <celimage/pixelformat.h>

#include <algorithm>
#include <cstring>

namespace celestia::gl
{

class PixelReadback final : public gpu::PixelReadback
{
public:
    ~PixelReadback() override
    {
        if (fence)
            glDeleteSync(fence);
        if (buffer)
            glDeleteBuffers(1, &buffer);
    }

    bool initialize()
    {
        glGenBuffers(1, &buffer);
        if (!buffer)
            return false;
        GLint previous;
        glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &previous);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, buffer);
        glBufferData(GL_PIXEL_PACK_BUFFER, sizeof(Pixel), nullptr, GL_STREAM_READ);
        GLint size;
        glGetBufferParameteriv(GL_PIXEL_PACK_BUFFER, GL_BUFFER_SIZE, &size);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, previous);
        return size == sizeof(Pixel);
    }

    bool pending() const override { return fence != nullptr; }

    bool start(const gpu::RenderTarget& target) override
    {
        if (pending())
            return false;
        source = &target;
        return submitFence();
    }

    Status poll(Pixel& pixel) override
    {
        if (!pending())
            return Status::Failed;
        auto status = glClientWaitSync(fence, 0, 0);
        if (status == GL_TIMEOUT_EXPIRED)
            return Status::Pending;
        glDeleteSync(fence);
        fence = nullptr;
        if (status == GL_WAIT_FAILED)
            return Status::Failed;

        // Defer even the PBO transfer until rendering finishes to avoid a driver stall.
        GLint previous;
        glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &previous);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, buffer);
        if (source)
        {
            GLint framebuffer, skipPixels, skipRows;
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &framebuffer);
            glGetIntegerv(GL_PACK_SKIP_PIXELS, &skipPixels);
            glGetIntegerv(GL_PACK_SKIP_ROWS, &skipRows);
            source->bindForReadback();
            glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
            glPixelStorei(GL_PACK_SKIP_ROWS, 0);
            glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glPixelStorei(GL_PACK_SKIP_PIXELS, skipPixels);
            glPixelStorei(GL_PACK_SKIP_ROWS, skipRows);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, previous);
            source = nullptr;
            return submitFence() ? Status::Pending : Status::Failed;
        }

        const void* mapped = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, pixel.size(), GL_MAP_READ_BIT);
        if (mapped)
            std::memcpy(pixel.data(), mapped, pixel.size());
        bool valid = mapped && glUnmapBuffer(GL_PIXEL_PACK_BUFFER) == GL_TRUE;
        glBindBuffer(GL_PIXEL_PACK_BUFFER, previous);
        return valid ? Status::Ready : Status::Failed;
    }

private:
    bool submitFence()
    {
        fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        if (!fence)
            return false;
        glFlush();
        return true;
    }

    GLuint buffer{};
    GLsync fence{};
    const gpu::RenderTarget* source{};
};

std::unique_ptr<gpu::PixelReadback> Device::createPixelReadback()
{
    auto result = std::make_unique<gl::PixelReadback>();
    if (!result->initialize())
        return nullptr;
    return result;
}

bool Device::enableInvertedReadback()
{
#ifndef GL_ES
    if (gl::MESA_pack_invert)
    {
        glPixelStorei(GL_PACK_INVERT_MESA, GL_TRUE);
        return true;
    }
#endif
    return false;
}

} // namespace celestia::gl

namespace celestia::gpu
{

using engine::PixelFormat;

constexpr int formatWidth(PixelFormat format)
{
    return format == PixelFormat::RGB
#ifndef GL_ES
           || format == PixelFormat::BGR
#endif
           ? 3 : 4;
}

PixelFormat
preferredCaptureFormat() noexcept
{
#ifdef GL_ES
    return PixelFormat::RGBA;
#else
    return PixelFormat::RGB;
#endif
}

FrameReadBuffer::FrameReadBuffer(Source source)
{
    GLint previous;
    glGetIntegerv(GL_READ_BUFFER, &previous);
    if (source == Source::Selected && previous != GL_NONE)
        return;

    GLint readFbo, drawFbo;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFbo);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
    if (readFbo != drawFbo)
        return;

    GLint color;
    glGetIntegerv(GL_DRAW_BUFFER0, &color);
#ifndef GL_ES
    if (color == GL_FRONT_AND_BACK)
        color = GL_FRONT;
#endif
    if (color != GL_NONE && previous != color)
    {
        m_previous = previous;
        glReadBuffer(color);
    }
}

FrameReadBuffer::~FrameReadBuffer()
{
    if (m_previous != -1)
        glReadBuffer(m_previous);
}

bool captureFrame(int x, int y, int w, int h, PixelFormat format, std::byte* buffer, bool inverted)
{
    // Preserve explicit read sources, including read-only framebuffers.
    FrameReadBuffer readBuffer(FrameReadBuffer::Source::Selected);
    glReadPixels(x, y, w, h, static_cast<GLenum>(format), GL_UNSIGNED_BYTE, buffer);
    if (glGetError() != GL_NO_ERROR)
        return false;

    if (!inverted)
    {
        const auto pitch = (static_cast<std::size_t>(w) * formatWidth(format) + 3) & ~std::size_t{3};
        for (int row = 0; row < h / 2; ++row)
            std::swap_ranges(buffer + row * pitch, buffer + (row + 1) * pitch, buffer + (h - 1 - row) * pitch);
    }
    return true;
}

} // namespace celestia::gpu

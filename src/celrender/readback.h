// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <cstddef>
#include <memory>

namespace celestia::engine { enum class PixelFormat; }

namespace celestia::gpu
{
class RenderTarget;

engine::PixelFormat preferredCaptureFormat() noexcept;
bool enableInvertedReadback();
bool captureFrame(int x, int y, int width, int height, engine::PixelFormat, std::byte*, bool inverted);

// One asynchronous RGBA8 measurement at a time. Keep the source unchanged until completion.
class PixelReadback
{
public:
    enum class Status { Pending, Ready, Failed };
    using Pixel = std::array<unsigned char, 4>;

    static std::unique_ptr<PixelReadback> create();
    virtual ~PixelReadback() = default;
    virtual bool start(const RenderTarget&) = 0;
    virtual bool pending() const = 0;
    virtual Status poll(Pixel&) = 0;
};
} // namespace celestia::gpu

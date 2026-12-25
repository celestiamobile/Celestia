// Copyright (C) 2026-present, Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>

#include <celrender/texturebinding.h>
#include <celutil/classops.h>
#include <celutil/flag.h>

namespace celestia::gpu
{

enum class Attachment : unsigned int
{
    None    = 0,
    Color   = 0x1,
    Depth   = 0x2,
    Stencil = 0x4,
    Meter   = 0x8,
};

ENUM_CLASS_BITWISE_OPS(Attachment)

// Unlisted attachments retain their contents. Clear/resolve and discard are disjoint.
struct PassLoad
{
    Attachment clear{ Attachment::None };
    Attachment discard{ Attachment::None };
    std::array<float, 4> color{};
};

struct PassStore
{
    Attachment resolve{ Attachment::None };
    Attachment discard{ Attachment::None };
};

// A borrowed destination, including the output supplied by the frontend.
class TargetBinding
{
public:
    TargetBinding() = default;
    static TargetBinding current();
    int depthBitsWhileBound() const;
    bool supportsDirectReadbackWhileBound() const;
    static int currentSamples();
    static void setMetering(bool);

    // These operations affect the current draw target, including frontend output.
    static void setViewport(int x, int y, int width, int height);
    static std::array<float, 2> depthRange();
    static void setDepthRange(float nearDepth, float farDepth);
    static void clearAttachments(Attachment, const std::array<float, 4>& color = {});

    // Borrowed destinations keep the caller's viewport and scissor.
    bool beginPass(const PassLoad&) const;

    bool bind() const;
    void bindForDrawing() const;
    bool operator==(const TargetBinding&) const = default;

private:
    friend class RenderTarget;
    explicit TargetBinding(std::uintptr_t value) : m_value(value) {}
    std::optional<std::uintptr_t> m_value;
};

// Borrowed for one draw. The frontend owns the attachments, synchronization
// and presentation. Output samples are independent of scene MSAA.
struct FrameTarget
{
    TargetBinding binding;
    int width{ 0 };
    int height{ 0 };
    int depthBits{ 0 };
    int samples{ 1 };
};

class RenderTarget : private util::NoMove
{
public:
    using Attachment = gpu::Attachment;

    enum class ColorFormat { None, RGBA8, RGBA16F };
    enum class DepthFormat { None, Depth24, Depth24Stencil8 };
    struct Layout
    {
        ColorFormat color;
        ColorFormat meter;
        DepthFormat depth;
        int samples;

        bool operator==(const Layout&) const = default;
    };

    virtual Layout layout() const = 0;
    virtual ~RenderTarget() = default;
    virtual bool isValid() const = 0;
    unsigned int width() const { return m_width; }
    unsigned int height() const { return m_height; }
    int samples() const { return m_samples; }
    int requestedSamples() const { return m_requestedSamples; }
    bool useFloatColor() const { return m_useFloatColor; }
    virtual bool isMultisample() const = 0;
    virtual TargetBinding binding() const = 0;
    bool bind() const { return binding().bind(); }
    // Owned passes use the full viewport. Switching targets stores by default;
    // request resolves or discards before switching away from the draw target.
    bool beginPass(const PassLoad&) const;
    bool endPass(const PassStore&);

    virtual bool hasMeter() const = 0;
    virtual bool hasMultisampleDepth() const = 0;
    virtual void bindColor(TextureSlot = {}) const = 0;
    virtual void bindDepth(TextureSlot = {}) const = 0;
    virtual void bindShadowMap(TextureSlot) const = 0;
    virtual void bindMultisampleDepth(TextureSlot = {}) const = 0;
    virtual void bindMeter(TextureSlot = {}) const = 0;
    virtual void bindForReadback() const = 0;
    virtual bool resolve(Attachment = Attachment::Color) = 0;

protected:
    RenderTarget(unsigned int width, unsigned int height, int samples, bool useFloatColor) :
        m_width(width), m_height(height), m_samples(samples > 1 ? samples : 1),
        m_requestedSamples(m_samples), m_useFloatColor(useFloatColor) {}

    static TargetBinding makeBinding(std::uintptr_t value) { return TargetBinding(value); }
    unsigned int m_width;
    unsigned int m_height;
    int m_samples;
    int m_requestedSamples;
    bool m_useFloatColor;
};

} // namespace celestia::gpu

// Copyright (C) 2026-present, Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <memory>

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
    float physicalLightScale{ 1.0f };
};

struct PassStore
{
    Attachment resolve{ Attachment::None };
    Attachment discard{ Attachment::None };
    // A later partial draw may still need the original color samples.
    bool preserveResolvedColor{ false };
};

class TargetOperations;
class RenderTarget;

// The backend and the destination it identifies must outlive the binding.
class TargetBinding
{
public:
    TargetBinding() = default;
    bool belongsTo(const TargetOperations& ops) const { return m_ops == &ops; }
    RenderTarget* renderTarget() const;
    bool bind() const;
    void bindForDrawing() const;
    bool beginPass(const PassLoad&) const;
    int depthBitsWhileBound() const;
    bool supportsDirectReadbackWhileBound() const;
    bool operator==(const TargetBinding&) const = default;

private:
    friend class TargetOperations;
    TargetBinding(TargetOperations& ops, std::uintptr_t value) : m_ops(&ops), m_value(value) {}
    TargetOperations* m_ops{};
    std::uintptr_t m_value{};
};

// Backends with implicit draw state can supply a current destination. Others
// receive a borrowed frame target explicitly from the frontend.
class TargetOperations : private util::NoMove
{
public:
    virtual ~TargetOperations() = default;
    virtual TargetBinding current() { return {}; }
    virtual int currentSamples() const { return 1; }
    virtual bool deferPresentation(TargetBinding) const { return false; }
    virtual bool supportsMetering() const { return true; }
    virtual void setMetering(bool) = 0;
    virtual void setMeterWrites(bool enabled) { setMetering(enabled); }
    virtual void setViewport(int x, int y, int width, int height) = 0;
    virtual std::array<float, 2> depthRange() const = 0;
    virtual void setDepthRange(float nearDepth, float farDepth) = 0;
    virtual void clearAttachments(Attachment, const std::array<float, 4>& color = {}) = 0;

protected:
    TargetBinding makeBinding(std::uintptr_t value) { return TargetBinding(*this, value); }

private:
    friend class TargetBinding;
    virtual bool bind(std::uintptr_t, bool drawOnly) = 0;
    // Borrowed destinations keep the caller's viewport and scissor.
    virtual bool beginPass(std::uintptr_t, const PassLoad&) = 0;
    virtual int depthBits(std::uintptr_t) const { return 0; }
    virtual bool supportsDirectReadback(std::uintptr_t) const { return false; }
    virtual RenderTarget* renderTarget(std::uintptr_t) const { return nullptr; }
};

inline RenderTarget* TargetBinding::renderTarget() const { return m_ops ? m_ops->renderTarget(m_value) : nullptr; }
inline bool TargetBinding::bind() const { return m_ops && m_ops->bind(m_value, false); }
inline void TargetBinding::bindForDrawing() const
{
    if (m_ops)
        m_ops->bind(m_value, true);
}
inline bool TargetBinding::beginPass(const PassLoad& load) const
{
    return m_ops && m_ops->beginPass(m_value, load);
}
inline int TargetBinding::depthBitsWhileBound() const
{
    return m_ops ? m_ops->depthBits(m_value) : 0;
}
inline bool TargetBinding::supportsDirectReadbackWhileBound() const
{
    return m_ops && m_ops->supportsDirectReadback(m_value);
}

// Explicit passes may defer borrowing the window drawable until first use.
class FrameSource
{
public:
    virtual bool acquireDrawable() = 0;
    virtual void discard() = 0;

protected:
    ~FrameSource() = default;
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
    FrameSource* source{};
};

class RenderTarget : private util::NoMove
{
public:
    using Attachment = gpu::Attachment;

    enum class ColorFormat { None, RGBA8, RGBA16F, BGRA8 };
    enum class DepthFormat { None, Depth24, Depth24Stencil8, Depth32Float, Depth32FloatStencil8 };

    static DepthFormat selectDepthFormat(Attachment attachments, bool reversed)
    {
        if (!util::is_set(attachments, Attachment::Depth))
            return DepthFormat::None;

        // Depth-only shadow maps keep their forward projection and comparison sampler.
        const bool stencil = util::is_set(attachments, Attachment::Stencil);
        if (reversed && util::is_set(attachments, Attachment::Color))
            return stencil ? DepthFormat::Depth32FloatStencil8 : DepthFormat::Depth32Float;
        return stencil ? DepthFormat::Depth24Stencil8 : DepthFormat::Depth24;
    }

    struct Layout
    {
        ColorFormat color;
        ColorFormat meter;
        DepthFormat depth;
        int samples;
        bool maskMeter{};

        bool hasStencil() const
        {
            return depth == DepthFormat::Depth24Stencil8 || depth == DepthFormat::Depth32FloatStencil8;
        }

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
    virtual bool beginPass(const PassLoad&) const = 0;
    virtual bool endPass(const PassStore&) = 0;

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

    unsigned int m_width;
    unsigned int m_height;
    int m_samples;
    int m_requestedSamples;
    bool m_useFloatColor;
};

} // namespace celestia::gpu

#pragma once

namespace celestia::gpu
{

enum class Blend
{
    Disabled,
    Alpha,
    PremultipliedAlpha,
    Additive,
    AdditiveAlpha,
    Multiply,
    DualSource,
};

struct PipelineState
{
    Blend blend{ Blend::Disabled };
    bool depthTest{ false };
    bool depthMask{ false };
    bool operator==(const PipelineState&) const = default;
};

struct PipelineDescriptor;

class PipelineStateCache
{
public:
    void bind(const PipelineDescriptor&);
    void apply(const PipelineState&, bool transparentBackground) noexcept;
    PipelineState current() const noexcept
    {
        return { m_blending ? m_state.blend : Blend::Disabled, m_state.depthTest, m_state.depthMask };
    }
    void setDepthMask(bool) noexcept;
    bool depthMask() const noexcept { return m_state.depthMask; }

    // These settings persist across draw-state changes.
    void setScissor(int x, int y, int width, int height) noexcept;
    void removeScissor() noexcept;
    void setMultisample(bool) noexcept;
    bool multisample() const noexcept { return m_multisample; }

private:
    PipelineState m_state;
    bool m_blending{ false };
    bool m_transparentBackground{ false };
    bool m_scissor{ false };
    bool m_multisample{ false };
};

} // namespace celestia::gpu

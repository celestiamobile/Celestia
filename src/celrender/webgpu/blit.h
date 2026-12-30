// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <map>

#include "context.h"

namespace celestia::webgpu
{

// Successful blits passed submission validation; GPU completion remains asynchronous.
class TextureBlitter
{
public:
    explicit TextureBlitter(const Context&);

    // Submit a linear stretch between distinct single-sample 2D textures on this device.
    // Source: RGBA8/BGRA8 unorm (linear or sRGB) or RGBA16Float. Destination: color attachment.
    // For already encoded RGB in a linear texture, cancel the destination's sRGB encoding.
    [[nodiscard]] bool blit(const wgpu::Texture& source, const wgpu::Texture& destination,
                            bool preserveEncodedRGB = false);

    // Copy sample zero from depthTexture() to a same-size, single-sample Depth32Float attachment.
    [[nodiscard]] bool blitDepth(const wgpu::Texture& source, const wgpu::Texture& destination);

private:
    enum class Mode { Color, DecodeSRGB, Depth, MultisampleDepth };
    wgpu::RenderPipeline createPipeline(wgpu::TextureFormat, Mode);
    bool submit(const wgpu::Texture&, const wgpu::Texture&, Mode);

    wgpu::Instance m_instance;
    wgpu::Device m_device;
    wgpu::ShaderModule m_shader;
    wgpu::Sampler m_sampler;
    std::map<std::pair<wgpu::TextureFormat, Mode>, wgpu::RenderPipeline> m_pipelines;
};

} // namespace celestia::webgpu

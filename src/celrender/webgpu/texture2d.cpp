// SPDX-License-Identifier: GPL-2.0-or-later

#include "resources.h"

#include <algorithm>
#include <bit>
#include <celimage/image.h>
#include <celrender/capabilities.h>
#include <celutil/color.h>

namespace celestia::webgpu
{

void Texture2D::setBorderColor(Color) {}

bool Texture2D::allocate(unsigned int width, unsigned int height, unsigned int levels,
                         wgpu::TextureFormat format, bool generate)
{
    if (!width || !height || width > maxSize || height > maxSize || !levels ||
        levels > static_cast<unsigned int>(std::bit_width(std::max(width, height))))
        return false;
    wgpu::TextureDescriptor desc;
    desc.size = { width, height, 1 };
    desc.format = format;
    desc.mipLevelCount = levels;
    desc.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst;
    if (generate)
        desc.usage |= wgpu::TextureUsage::RenderAttachment;
    owner.PushErrorScope(wgpu::ErrorFilter::OutOfMemory);
    texture = owner.CreateTexture(&desc);
    if (!endErrorScope(instance, owner) || !texture)
    {
        texture = nullptr;
        return false;
    }
    if (format == wgpu::TextureFormat::RGBA8Unorm && levels == 1)
        version = std::make_shared<Version>();
    return true;
}

void Texture2D::write(unsigned int level, const void* data, std::size_t size, bool compressed)
{
    wgpu::TexelCopyTextureInfo dest;
    dest.texture = texture;
    dest.mipLevel = level;
    wgpu::Extent3D extent{ std::max(1u, texture.GetWidth() >> level), std::max(1u, texture.GetHeight() >> level), 1 };
    wgpu::TexelCopyBufferLayout layout;
    if (compressed)
    {
        // Copies cover whole blocks, including the physical padding of the last mips.
        extent.width = (extent.width + 3) & ~3u;
        extent.height = (extent.height + 3) & ~3u;
        layout.bytesPerRow = static_cast<std::uint32_t>(size / (extent.height / 4));
    }
    else
    {
        const auto format = texture.GetFormat();
        const auto components = format == wgpu::TextureFormat::R8Unorm ? 1u :
                                format == wgpu::TextureFormat::RG8Unorm ? 2u : 4u;
        layout.bytesPerRow = (extent.width * components + 3) & ~3u;
    }
    owner.GetQueue().WriteTexture(&dest, data, size, &layout, &extent);
}

void Texture2D::updateR8(int x, int y, int width, int height, std::span<const std::uint8_t> pixels)
{
    if (!texture || texture.GetFormat() != wgpu::TextureFormat::R8Unorm ||
        x < 0 || y < 0 || width <= 0 || height <= 0 ||
        static_cast<unsigned>(x) + width > texture.GetWidth() ||
        static_cast<unsigned>(y) + height > texture.GetHeight() ||
        pixels.size() / height < static_cast<std::size_t>(width))
        return;

    wgpu::TexelCopyTextureInfo dest;
    dest.texture = texture;
    dest.origin = { static_cast<unsigned>(x), static_cast<unsigned>(y), 0 };
    wgpu::Extent3D extent{ static_cast<unsigned>(width), static_cast<unsigned>(height), 1 };
    wgpu::TexelCopyBufferLayout layout;
    layout.bytesPerRow = extent.width;
    owner.GetQueue().WriteTexture(&dest, pixels.data(), pixels.size(), &layout, &extent);
}

void Texture2D::uploadRGBA8(int width, int height, std::span<const std::uint8_t> pixels)
{
    if (width <= 0 || height <= 0 || pixels.size() / 4 / width < static_cast<std::size_t>(height))
    {
        reset();
        return;
    }
    if (!view || version.use_count() > 1 || texture.GetWidth() != static_cast<unsigned>(width) ||
        texture.GetHeight() != static_cast<unsigned>(height) || texture.GetMipLevelCount() != 1 ||
        texture.GetFormat() != wgpu::TextureFormat::RGBA8Unorm)
    {
        reset();
        if (!allocate(width, height, 1, wgpu::TextureFormat::RGBA8Unorm, false))
            return;
        view = texture.CreateView();
    }
    write(0, pixels.data(), pixels.size());
}

void Texture2D::upload(const engine::Image& image, Mipmaps mode, int face)
{
    using F = engine::PixelFormat;
    reset();
    if (!image.isValid() || image.getMipLevelCount() <= 0 || face != 0)
        return;
    using T = wgpu::TextureFormat;
    const bool compressed = image.isCompressed();
    if (compressed && (mode == Mipmaps::Generate || image.getWidth() % 4 != 0 || image.getHeight() % 4 != 0 ||
                       !owner.HasFeature(wgpu::FeatureName::TextureCompressionBC)))
        return;
    T format;
    switch (image.getFormat())
    {
    case F::RGBA:       format = T::RGBA8Unorm; break;
    case F::sRGBA:      format = gpu::sRGBRendering() ? T::RGBA8UnormSrgb : T::RGBA8Unorm; break;
    case F::R8:         format = T::R8Unorm; break;
    case F::RG8:        format = T::RG8Unorm; break;
    case F::BGRA:       format = T::BGRA8Unorm; break;
    case F::DXT1:       format = T::BC1RGBAUnorm; break;
    case F::DXT1_sRGBA: format = gpu::sRGBRendering() ? T::BC1RGBAUnormSrgb : T::BC1RGBAUnorm; break;
    case F::DXT3:       format = T::BC2RGBAUnorm; break;
    case F::DXT3_sRGBA: format = gpu::sRGBRendering() ? T::BC2RGBAUnormSrgb : T::BC2RGBAUnorm; break;
    case F::DXT5:       format = T::BC3RGBAUnorm; break;
    case F::DXT5_sRGBA: format = gpu::sRGBRendering() ? T::BC3RGBAUnormSrgb : T::BC3RGBAUnorm; break;
    case F::BC7:        format = T::BC7RGBAUnorm; break;
    case F::BC7_sRGBA:  format = gpu::sRGBRendering() ? T::BC7RGBAUnormSrgb : T::BC7RGBAUnorm; break;
    default: return;
    }
    const auto levels = mode == Mipmaps::Supplied ? image.getMipLevelCount() : 1;
    const bool generate = mode == Mipmaps::Generate;
    const int count = generate ? std::bit_width(static_cast<unsigned>(std::max(image.getWidth(), image.getHeight()))) : levels;
    if (!allocate(image.getWidth(), image.getHeight(), count, format, generate))
        return;
    for (int i = 0; i < levels; ++i)
        write(i, image.getMipLevel(i), image.getMipLevelSize(i), compressed);
    if (!generate || count == 1)
        view = texture.CreateView();
}

bool Texture2D::prepareMipmaps(wgpu::RenderPipeline& pipeline)
{
    auto shader = mipmaps->shader;
    if (!shader)
    {
        const auto code = readShader("shaders/mipmap.wgsl");
        if (code.empty())
            return false;
        wgpu::ShaderSourceWGSL source;
        source.code = std::string_view(code);
        wgpu::ShaderModuleDescriptor module;
        module.nextInChain = &source;
        owner.PushErrorScope(wgpu::ErrorFilter::Validation);
        shader = owner.CreateShaderModule(&module);
        if (!endErrorScope(instance, owner) || !shader)
            return false;
        mipmaps->shader = shader;
        wgpu::SamplerDescriptor linear;
        linear.minFilter = linear.magFilter = wgpu::FilterMode::Linear;
        mipmaps->sampler = owner.CreateSampler(&linear);
    }
    owner.PushErrorScope(wgpu::ErrorFilter::Validation);
    wgpu::RenderPipelineDescriptor desc;
    desc.vertex.module = shader;
    wgpu::ColorTargetState target;
    target.format = texture.GetFormat();
    wgpu::FragmentState fragment;
    fragment.module = desc.vertex.module;
    fragment.targetCount = 1;
    fragment.targets = &target;
    desc.fragment = &fragment;
    auto result = owner.CreateRenderPipeline(&desc);
    if (!endErrorScope(instance, owner) || !result)
        return false;
    pipeline = std::move(result);
    return true;
}

void Texture2D::generateMipmaps()
{
    if (!texture || texture.GetMipLevelCount() <= 1 || !(texture.GetUsage() & wgpu::TextureUsage::RenderAttachment))
        return;
    auto& pipeline = mipmaps->pipelines[texture.GetFormat()];
    if (!pipeline && !prepareMipmaps(pipeline))
        return;

    wgpu::BindGroupEntry entries[2];
    entries[0].binding = 0;
    entries[1].binding = 1;
    entries[1].sampler = mipmaps->sampler;
    wgpu::BindGroupDescriptor group;
    group.layout = pipeline.GetBindGroupLayout(0);
    group.entryCount = 2;
    group.entries = entries;
    wgpu::TextureViewDescriptor level;
    level.mipLevelCount = 1;
    wgpu::RenderPassColorAttachment color;
    color.loadOp = wgpu::LoadOp::Clear;
    color.storeOp = wgpu::StoreOp::Store;
    color.view = texture.CreateView(&level);
    wgpu::RenderPassDescriptor pass;
    pass.colorAttachmentCount = 1;
    pass.colorAttachments = &color;
    auto encoder = owner.CreateCommandEncoder();
    for (unsigned int i = 1; i < texture.GetMipLevelCount(); ++i)
    {
        entries[0].textureView = color.view;
        level.baseMipLevel = i;
        color.view = texture.CreateView(&level);
        auto render = encoder.BeginRenderPass(&pass);
        render.SetPipeline(pipeline);
        render.SetBindGroup(0, owner.CreateBindGroup(&group));
        render.Draw(3);
        render.End();
    }
    auto commands = encoder.Finish();
    owner.GetQueue().Submit(1, &commands);
    view = texture.CreateView();
}

} // namespace celestia::webgpu

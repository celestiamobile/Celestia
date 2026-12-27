// SPDX-License-Identifier: GPL-2.0-or-later

#include "resources.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <celimage/image.h>
#include <celrender/capabilities.h>
#include <celutil/color.h>

namespace celestia::webgpu
{
static std::vector<Eigen::half> halfPixels(std::span<const std::byte> pixels, std::size_t count)
{
    std::vector<Eigen::half> data(count);
    for (std::size_t i = 0; i < count; ++i)
    {
        float value;
        std::memcpy(&value, pixels.data() + i * sizeof(float), sizeof(float));
        data[i] = Eigen::half(value);
    }
    return data;
}

void DataTexture::update(const Region& region)
{
    const auto format = texture.GetFormat();
    const unsigned int bytes = format == wgpu::TextureFormat::R8Unorm ? 1u :
                               format == wgpu::TextureFormat::RG8Unorm ? 2u : 4u * sizeof(float);
    const auto pitch = (static_cast<unsigned>(region.width) * bytes + 3u) & ~3u;
    if (region.x < 0 || region.y < 0 || region.width <= 0 || region.height <= 0 ||
        static_cast<unsigned>(region.x) + region.width > texture.GetWidth() ||
        static_cast<unsigned>(region.y) + region.height > texture.GetHeight() ||
        region.pixels.size() / pitch < static_cast<unsigned>(region.height))
        return;
    wgpu::TexelCopyTextureInfo dest;
    dest.texture = texture;
    dest.origin = { static_cast<unsigned>(region.x), static_cast<unsigned>(region.y), 0 };
    wgpu::TexelCopyBufferLayout layout;
    layout.bytesPerRow = pitch;
    wgpu::Extent3D size{ static_cast<unsigned>(region.width), static_cast<unsigned>(region.height), 1 };
    if (format == wgpu::TextureFormat::RGBA16Float)
    {
        auto data = halfPixels(region.pixels, static_cast<std::size_t>(region.width) * region.height * 4);
        layout.bytesPerRow = size.width * 4 * sizeof(Eigen::half);
        owner.GetQueue().WriteTexture(&dest, data.data(), data.size() * sizeof(Eigen::half), &layout, &size);
        return;
    }
    owner.GetQueue().WriteTexture(&dest, region.pixels.data(), region.pixels.size(), &layout, &size);
}

void SampledTexture::setBorderColor(Color) {}

bool SampledTexture::allocate(unsigned int width, unsigned int height, unsigned int levels,
                              wgpu::TextureFormat format, bool generate, unsigned int depth)
{
    if (!width || !height || !depth || width > maxSize || height > maxSize || depth > maxSize || !levels ||
        levels > static_cast<unsigned int>(std::bit_width(std::max({ width, height, depth }))))
        return false;
    wgpu::TextureDescriptor desc;
    desc.size = { width, height, depth };
    desc.dimension = kind == Type::Volume ? wgpu::TextureDimension::e3D : wgpu::TextureDimension::e2D;
    desc.format = format;
    desc.mipLevelCount = levels;
    desc.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst;
    if (generate)
        desc.usage |= kind == Type::Volume ? wgpu::TextureUsage::StorageBinding : wgpu::TextureUsage::RenderAttachment;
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

void SampledTexture::write(unsigned int level, const void* data, std::size_t size, bool compressed)
{
    wgpu::TexelCopyTextureInfo dest;
    dest.texture = texture;
    dest.mipLevel = level;
    wgpu::Extent3D extent{ std::max(1u, texture.GetWidth() >> level), std::max(1u, texture.GetHeight() >> level),
                           std::max(1u, texture.GetDepthOrArrayLayers() >> level) };
    wgpu::TexelCopyBufferLayout layout;
    if (kind == Type::Volume || texture.GetFormat() == wgpu::TextureFormat::RGBA16Float)
    {
        layout.bytesPerRow = extent.width * (texture.GetFormat() == wgpu::TextureFormat::R8Unorm ? 1u : 8u);
        layout.rowsPerImage = extent.height;
    }
    else if (compressed)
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

void SampledTexture::updateR8(int x, int y, int width, int height, std::span<const std::uint8_t> pixels)
{
    if (kind != Type::Image2D || !texture || texture.GetFormat() != wgpu::TextureFormat::R8Unorm ||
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

void SampledTexture::uploadRGBA8(int width, int height, std::span<const std::uint8_t> pixels)
{
    if (kind != Type::Image2D || width <= 0 || height <= 0 || pixels.size() / 4 / width < static_cast<std::size_t>(height))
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

void SampledTexture::uploadR8Volume(int width, int height, int depth, std::span<const std::uint8_t> pixels)
{
    reset();
    if (kind != Type::Volume || width <= 0 || height <= 0 || depth <= 0 ||
        pixels.size() / depth / height < static_cast<std::size_t>(width) ||
        !allocate(width, height, 1, wgpu::TextureFormat::R8Unorm, false, depth))
        return;
    write(0, pixels.data(), pixels.size());
    view = texture.CreateView();
}

void SampledTexture::uploadRGBA16F(int width, int height, int depth, std::span<const std::byte> pixels)
{
    reset();
    if (width <= 0 || height <= 0 || depth <= 0 || (kind == Type::Image2D && depth != 1) ||
        pixels.size() / (4 * sizeof(float)) / depth / height < static_cast<std::size_t>(width))
        return;
    auto levels = std::bit_width(static_cast<unsigned int>(std::max({ width, height, depth })));
    if (!allocate(width, height, levels, wgpu::TextureFormat::RGBA16Float, levels > 1, depth))
        return;

    auto data = halfPixels(pixels, static_cast<std::size_t>(width) * height * depth * 4);
    write(0, data.data(), data.size() * sizeof(Eigen::half));
    wgpu::TextureViewDescriptor base;
    base.mipLevelCount = 1;
    view = texture.CreateView(&base);
}

void SampledTexture::upload(const engine::Image& image, Mipmaps mode, int face)
{
    using F = engine::PixelFormat;
    reset();
    if (kind != Type::Image2D || !image.isValid() || image.getMipLevelCount() <= 0 || face != 0)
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

bool SampledTexture::prepareMipmaps(wgpu::RenderPipeline& pipeline)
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

void SampledTexture::generateVolumeMipmaps()
{
    auto& pipeline = mipmaps->volumePipeline;
    if (!pipeline)
    {
        const auto code = readShader("shaders/mipmap3d.wgsl");
        if (code.empty())
            return;
        wgpu::ShaderSourceWGSL source;
        source.code = std::string_view(code);
        wgpu::ShaderModuleDescriptor module;
        module.nextInChain = &source;
        owner.PushErrorScope(wgpu::ErrorFilter::Validation);
        wgpu::ComputePipelineDescriptor desc;
        desc.compute.module = owner.CreateShaderModule(&module);
        auto result = owner.CreateComputePipeline(&desc);
        if (!endErrorScope(instance, owner) || !result)
            return;
        pipeline = std::move(result);
    }

    wgpu::BindGroupEntry entries[2];
    entries[0].binding = 0;
    entries[1].binding = 1;
    wgpu::BindGroupDescriptor group;
    group.layout = pipeline.GetBindGroupLayout(0);
    group.entryCount = 2;
    group.entries = entries;
    wgpu::TextureViewDescriptor level;
    level.mipLevelCount = 1;
    entries[1].textureView = texture.CreateView(&level);
    auto encoder = owner.CreateCommandEncoder();
    auto compute = encoder.BeginComputePass();
    compute.SetPipeline(pipeline);
    for (unsigned int i = 1; i < texture.GetMipLevelCount(); ++i)
    {
        entries[0].textureView = entries[1].textureView;
        level.baseMipLevel = i;
        entries[1].textureView = texture.CreateView(&level);
        compute.SetBindGroup(0, owner.CreateBindGroup(&group));
        auto groups = [i](unsigned int size) { return (std::max(1u, size >> i) + 3) / 4; };
        compute.DispatchWorkgroups(groups(texture.GetWidth()), groups(texture.GetHeight()), groups(texture.GetDepthOrArrayLayers()));
    }
    compute.End();
    auto commands = encoder.Finish();
    owner.GetQueue().Submit(1, &commands);
    view = texture.CreateView();
}

void SampledTexture::generateMipmaps()
{
    if (!texture || texture.GetMipLevelCount() <= 1)
        return;
    if (kind == Type::Volume)
        return generateVolumeMipmaps();
    if (!(texture.GetUsage() & wgpu::TextureUsage::RenderAttachment))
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

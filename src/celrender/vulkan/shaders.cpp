// SPDX-License-Identifier: GPL-2.0-or-later

#include "resources.h"

#include <cstring>
#include <fstream>
#include <iterator>

#include <celrender/offscreenshaders.h>

namespace celestia::vulkan
{
namespace
{
std::string readModule(const std::string& name)
{
    std::ifstream file("shaders/" + name + ".spv", std::ios::binary);
    return { std::istreambuf_iterator<char>(file), {} };
}
} // namespace

std::unique_ptr<ShaderSourceProvider> createShaderSources()
{
    return std::make_unique<gpu::OffscreenShaderSources>(readModule);
}

Program::Program(Context& c, const Sources& src, Features features) :
    ctx(c), pairs(src.textureSamplers.begin(), src.textureSamplers.end()),
    fallbackPairs(src.fallbackSamplers.begin(), src.fallbackSamplers.end()), depth(src.depthTexture.slot),
    data(src.fallbackData ? gpu::TextureSlot(15) : src.dataTexture.slot), fallbackData(src.fallbackData),
    multisampleDepth(features.multisampleDepth), compareDepth(src.compareDepth), sceneLight(src.sceneLight)
{
    using D = vk::DescriptorType;
    using S = vk::ShaderStageFlagBits;
    std::vector<vk::DescriptorSetLayoutBinding> entries;
    constexpr auto both = S::eFragment | S::eVertex;
    for (auto group : { src.textureSamplers, src.fallbackSamplers })
    {
        for (const auto& pair : group)
        {
            if (!pair.texture.specified())
                return;
            entries.emplace_back(pair.texture.index(), D::eSampledImage, 1, both);
            entries.emplace_back(pair.sampler, D::eSampler, 1, both);
        }
    }
    if (depth.specified())
        entries.emplace_back(depth.index(), D::eSampledImage, 1, S::eFragment);
    if (compareDepth)
        entries.emplace_back(depth.index() + 1, D::eSampler, 1, S::eFragment);
    if (data.specified())
        entries.emplace_back(data.index(), D::eSampledImage, 1, both);
    if (sceneLight)
        entries.emplace_back(ScaleBinding, D::eUniformBuffer, 1, S::eFragment);
    if (!src.specialization.empty())
    {
        entries.emplace_back(SpecializationBinding, D::eUniformBuffer, 1, both);
        specialization = std::make_shared<Storage>(ctx, src.specialization.size_bytes(), vk::BufferUsageFlagBits::eUniformBuffer);
        std::memcpy(specialization->data, src.specialization.data(), specialization->size);
    }
    if (!src.uniformBlocks.empty())
    {
        uniform = src.uniformBlocks.front().slot;
        uniformSize = src.uniformBlocks.front().size;
        entries.emplace_back(uniform, D::eUniformBuffer, 1, both);
    }
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.binding < b.binding; });
    for (std::size_t i = 1; i < entries.size(); ++i)
        if (entries[i - 1].binding == entries[i].binding)
            return;
    bindings = ctx.device->createDescriptorSetLayoutUnique({ {}, entries });
    layout = ctx.device->createPipelineLayoutUnique({ {}, *bindings });
    auto module = [&](std::string_view bytes)
    {
        std::vector<std::uint32_t> words(bytes.size() / 4);
        std::memcpy(words.data(), bytes.data(), words.size() * 4);
        return ctx.device->createShaderModuleUnique({ {}, words.size() * 4, words.data() });
    };
    vertex = module(src.vertex);
    if (src.fragment != src.vertex)
        fragment = module(src.fragment);
}

Pipeline::Pipeline(const gpu::PipelineDescriptor& desc, const Program& p) :
    gpu::RenderPipeline(desc), shader(p)
{
    using V = gpu::VertexObject;
    using T = vk::PrimitiveTopology;
    vk::PipelineInputAssemblyStateCreateInfo assembly;
    switch (desc.vertices.primitive)
    {
    case V::Primitive::Lines: assembly.topology = T::eLineList; break;
    case V::Primitive::LineStrip: assembly.topology = T::eLineStrip; break;
    case V::Primitive::Triangles: assembly.topology = T::eTriangleList; break;
    case V::Primitive::TriangleStrip: assembly.topology = T::eTriangleStrip; break;
    default: return;
    }
    std::vector<vk::VertexInputAttributeDescription> attributes;
    std::vector<vk::VertexInputBindingDescription> buffers;
    for (const auto& attr : desc.vertices.attributes)
    {
        if (attr.location < 0 || unsigned(attr.location) >= shader.ctx.limits.maxVertexInputAttributes ||
            attr.stride < 0 || unsigned(attr.stride) > shader.ctx.limits.maxVertexInputBindingStride ||
            attr.stride % 4 || attr.offset % 4 ||
            std::any_of(attributes.begin(), attributes.end(), [&](const auto& a) { return a.location == unsigned(attr.location); }))
            return;
        using F = vk::Format;
        using D = V::DataType;
        F format;
        unsigned int width;
        if (attr.type == D::Float && attr.components >= 1 && attr.components <= 4 && !attr.normalized)
        {
            constexpr F formats[]{ F::eR32Sfloat, F::eR32G32Sfloat, F::eR32G32B32Sfloat, F::eR32G32B32A32Sfloat };
            format = formats[attr.components - 1];
            width = attr.components * 4;
        }
        else if (attr.normalized && attr.components == 4 && attr.type == D::UnsignedByte)
        {
            format = F::eR8G8B8A8Unorm;
            width = 4;
        }
        else if (attr.normalized && attr.components == 4 && (attr.type == D::Short || attr.type == D::UnsignedShort))
        {
            format = attr.type == D::Short ? F::eR16G16B16A16Snorm : F::eR16G16B16A16Unorm;
            width = 8;
        }
        else if (!attr.normalized && attr.components == 2 && attr.type == D::UnsignedShort)
        {
            format = F::eR16G16Uint;
            width = 4;
        }
        else
            return;
        widths.push_back(width);
        const auto slot = static_cast<unsigned int>(attributes.size());
        attributes.emplace_back(attr.location, slot, format, 0);
        buffers.emplace_back(slot, attr.stride ? attr.stride : width,
                             attr.perInstance ? vk::VertexInputRate::eInstance : vk::VertexInputRate::eVertex);
    }
    vk::PipelineVertexInputStateCreateInfo input({}, buffers, attributes);
    vk::PipelineViewportStateCreateInfo viewport({}, 1, nullptr, 1, nullptr);
    vk::PipelineRasterizationStateCreateInfo raster;
    raster.lineWidth = 1.0f;
    raster.frontFace = desc.clockwise ? vk::FrontFace::eClockwise : vk::FrontFace::eCounterClockwise;
    if (desc.cullBackFaces)
        raster.cullMode = vk::CullModeFlagBits::eBack;
    vk::PipelineMultisampleStateCreateInfo samples;
    samples.rasterizationSamples = target.samples == 4 ? vk::SampleCountFlagBits::e4 : vk::SampleCountFlagBits::e1;
    const bool depthOnly = target.color == gpu::RenderTarget::ColorFormat::None;
    if (assembly.topology == T::eTriangleList || assembly.topology == T::eTriangleStrip)
    {
        raster.depthBiasEnable = depthOnly || desc.depthBias != 0;
        raster.depthBiasConstantFactor = static_cast<float>(desc.depthBias);
        raster.depthBiasSlopeFactor = depthOnly ? 0.001f : static_cast<float>(desc.depthBias);
    }
    vk::PipelineDepthStencilStateCreateInfo depth({}, state.depthTest, state.depthTest && state.depthMask,
                                                 desc.overwriteDepth ? vk::CompareOp::eAlways : vk::CompareOp::eLessOrEqual);
    const bool stencilWrite = desc.stencil == gpu::StencilMode::Write;
    if (desc.stencil != gpu::StencilMode::Disabled)
    {
        depth.stencilTestEnable = true;
        depth.front.compareOp = stencilWrite ? vk::CompareOp::eAlways : vk::CompareOp::eEqual;
        depth.front.passOp = stencilWrite ? vk::StencilOp::eReplace : vk::StencilOp::eKeep;
        depth.front.compareMask = 0xff;
        depth.front.writeMask = stencilWrite ? 0xff : 0;
        depth.back = depth.front;
    }
    vk::PipelineColorBlendAttachmentState blend;
    using C = vk::ColorComponentFlagBits;
    if (!stencilWrite)
        blend.colorWriteMask = C::eR | C::eG | C::eB | C::eA;
    using B = gpu::Blend;
    using F = vk::BlendFactor;
    if (desc.colorBlend)
    {
        constexpr F factors[]{ F::eZero, F::eOne, F::eSrcColor, F::eOneMinusSrcColor, F::eSrcAlpha,
                               F::eOneMinusSrcAlpha, F::eDstAlpha, F::eOneMinusDstAlpha, F::eDstColor,
                               F::eOneMinusDstColor, F::eSrcAlphaSaturate };
        blend.blendEnable = true;
        blend.srcColorBlendFactor = factors[static_cast<unsigned>(desc.colorBlend->source)];
        blend.dstColorBlendFactor = factors[static_cast<unsigned>(desc.colorBlend->destination)];
        blend.srcAlphaBlendFactor = F::eZero;
        blend.dstAlphaBlendFactor = F::eOne;
    }
    else if (state.blend != B::Disabled)
    {
        const bool alpha = state.blend == B::Alpha;
        const bool over = alpha || state.blend == B::PremultipliedAlpha;
        if (!over && state.blend != B::Additive && state.blend != B::AdditiveAlpha && state.blend != B::Multiply)
            return;
        blend.blendEnable = true;
        blend.srcColorBlendFactor = alpha || state.blend == B::AdditiveAlpha ? F::eSrcAlpha : F::eOne;
        blend.dstColorBlendFactor = over ? F::eOneMinusSrcAlpha : F::eOne;
        if (state.blend == B::Multiply)
        {
            blend.srcColorBlendFactor = F::eZero;
            blend.dstColorBlendFactor = F::eSrcColor;
        }
        blend.srcAlphaBlendFactor = over && transparentBackground ? F::eOne : F::eZero;
        blend.dstAlphaBlendFactor = over && transparentBackground ? F::eOneMinusSrcAlpha : F::eOne;
    }
    vk::PipelineColorBlendAttachmentState attachments[]{ blend, blend };
    if (!shader.sceneLight || target.maskMeter)
        attachments[1].colorWriteMask = vk::ColorComponentFlags{};
    vk::PipelineColorBlendStateCreateInfo colors;
    colors.attachmentCount = depthOnly ? 0 : 1;
    colors.pAttachments = attachments;
    constexpr vk::DynamicState states[]{ vk::DynamicState::eViewport, vk::DynamicState::eScissor,
                                         vk::DynamicState::eStencilReference };
    vk::PipelineDynamicStateCreateInfo dynamic({}, states);
    using S = vk::ShaderStageFlagBits;
    const vk::PipelineShaderStageCreateInfo stages[]{
        { {}, S::eVertex, *shader.vertex, "vs" },
        { {}, S::eFragment, shader.fragment ? *shader.fragment : *shader.vertex, "fs" },
    };
    vk::Format formats[]{ colorFormat(target.color), colorFormat(target.meter) };
    vk::PipelineRenderingCreateInfo rendering;
    rendering.colorAttachmentCount = colors.attachmentCount;
    rendering.pColorAttachmentFormats = formats;
    rendering.depthAttachmentFormat = depthFormat(shader.ctx, target.depth);
    if (target.depth == gpu::RenderTarget::DepthFormat::Depth24Stencil8)
        rendering.stencilAttachmentFormat = rendering.depthAttachmentFormat;
    vk::GraphicsPipelineCreateInfo info({}, stages, &input, &assembly, nullptr, &viewport, &raster, &samples,
                                        &depth, &colors, &dynamic, *shader.layout);
    info.pNext = &rendering;
    auto create = [&]()
    {
        return std::make_shared<vk::UniquePipeline>(shader.ctx.device->createGraphicsPipelineUnique({}, info).value);
    };
    handle = create();
    if (target.meter != gpu::RenderTarget::ColorFormat::None)
    {
        colors.attachmentCount = rendering.colorAttachmentCount = 2;
        metered = create();
    }
}

} // namespace celestia::vulkan

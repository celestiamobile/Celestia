// SPDX-License-Identifier: GPL-2.0-or-later

#include "resources.h"

#include <cstring>
#include <fstream>
#include <iterator>

#include <celengine/shadermanager.h>

namespace celestia::vulkan
{
namespace
{
std::string readModule(const std::string& name)
{
    std::ifstream file("shaders/" + name + ".spv", std::ios::binary);
    return { std::istreambuf_iterator<char>(file), {} };
}

class ShaderSources final : public ShaderSourceProvider
{
    Sources load(const ShaderProperties&, bool) override { return {}; }
    Sources error() const override { return {}; }
    Sources load(StaticShaderProperties props, std::string_view, bool) override
    {
        using S = StaticShader;
        using O = StaticShaderOptions;
        auto has = [&](O option) { return util::is_set(props.options, option); };
        std::string name;
        switch (props.shader)
        {
        case S::Galaxy: name = "galaxy"; break;
        case S::Text:
        case S::Crosshair:
            if (props.options != O::PreserveDepth)
                return {};
            name = props.shader == S::Text ? "text" : "crosshair";
            break;
        case S::SelPointer: name = "selpointer"; break;
        case S::SkyLine:
            name = has(O::Orbit) ? "orbit" : "skyline";
            name += has(O::LineAsTriangles) ? "_wide" : "_native";
            if (has(O::PreserveDepth))
                name += "_depth";
            break;
        case S::Star:
        case S::PsfStarPoint:
        case S::PsfStarGlow:
            if (props.options != O::Billboard)
                return {};
            if (props.shader != S::Star)
                return { readModule("psfstar_vert"), readModule("psfstar_frag") };
            name = "star";
            break;
        case S::sRGB:
            if (props.options != O::Bloom)
                return {};
            return { readModule("quad_vert"), readModule("srgb_frag") };
        case S::BloomDownsample:
        case S::BloomUpsample:
            if (props.options == O::BloomPrefilter && props.shader == S::BloomDownsample)
                return { readModule("quad_vert"), readModule("bloomprefilter_frag") };
            if (props.options != O::None && props.options != O::BloomCoarse)
                return {};
            name = props.shader == S::BloomDownsample ? "bloomdownsample" : "bloomupsample";
            return { readModule("quad_vert"), readModule(name + (has(O::BloomCoarse) ? "_coarse_frag" : "_frag")) };
        default: return {};
        }
        auto code = readModule(name);
        return { code, std::move(code) };
    }
};
} // namespace

std::unique_ptr<ShaderSourceProvider> createShaderSources()
{
    return std::make_unique<ShaderSources>();
}

Program::Program(Context& c, const Sources& src) :
    ctx(c), pairs(src.textureSamplers.begin(), src.textureSamplers.end()), depth(src.depthTexture.slot)
{
    using D = vk::DescriptorType;
    using S = vk::ShaderStageFlagBits;
    std::vector<vk::DescriptorSetLayoutBinding> entries;
    for (const auto& pair : pairs)
    {
        entries.emplace_back(pair.texture.index(), D::eSampledImage, 1, S::eFragment | S::eVertex);
        entries.emplace_back(pair.sampler, D::eSampler, 1, S::eFragment | S::eVertex);
    }
    if (depth.specified())
        entries.emplace_back(depth.index(), D::eSampledImage, 1, S::eFragment);
    if (!src.uniformBlocks.empty())
    {
        uniform = src.uniformBlocks.front().slot;
        uniformSize = src.uniformBlocks.front().size;
        entries.emplace_back(uniform, D::eUniformBuffer, 1, S::eVertex | S::eFragment);
    }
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
        else
            return;
        const auto slot = static_cast<unsigned int>(attributes.size());
        attributes.emplace_back(attr.location, slot, format, 0);
        buffers.emplace_back(slot, attr.stride ? attr.stride : width,
                             attr.perInstance ? vk::VertexInputRate::eInstance : vk::VertexInputRate::eVertex);
    }
    vk::PipelineVertexInputStateCreateInfo input({}, buffers, attributes);
    vk::PipelineViewportStateCreateInfo viewport({}, 1, nullptr, 1, nullptr);
    vk::PipelineRasterizationStateCreateInfo raster;
    raster.lineWidth = 1.0f;
    raster.frontFace = vk::FrontFace::eCounterClockwise;
    if (desc.cullBackFaces)
        raster.cullMode = vk::CullModeFlagBits::eBack;
    vk::PipelineMultisampleStateCreateInfo samples;
    vk::PipelineDepthStencilStateCreateInfo depth({}, state.depthTest, state.depthMask, vk::CompareOp::eLessOrEqual);
    vk::PipelineColorBlendAttachmentState blend;
    using C = vk::ColorComponentFlagBits;
    blend.colorWriteMask = C::eR | C::eG | C::eB | C::eA;
    using B = gpu::Blend;
    using F = vk::BlendFactor;
    if (state.blend != B::Disabled)
    {
        const bool alpha = state.blend == B::Alpha;
        const bool over = alpha || state.blend == B::PremultipliedAlpha;
        if (!over && state.blend != B::Additive && state.blend != B::AdditiveAlpha)
            return;
        blend.blendEnable = true;
        blend.srcColorBlendFactor = alpha || state.blend == B::AdditiveAlpha ? F::eSrcAlpha : F::eOne;
        blend.dstColorBlendFactor = over ? F::eOneMinusSrcAlpha : F::eOne;
        blend.srcAlphaBlendFactor = over && transparentBackground ? F::eOne : F::eZero;
        blend.dstAlphaBlendFactor = over && transparentBackground ? F::eOneMinusSrcAlpha : F::eOne;
    }
    vk::PipelineColorBlendStateCreateInfo colors({}, false, vk::LogicOp::eCopy, blend);
    constexpr vk::DynamicState states[]{ vk::DynamicState::eViewport, vk::DynamicState::eScissor };
    vk::PipelineDynamicStateCreateInfo dynamic({}, states);
    using S = vk::ShaderStageFlagBits;
    const vk::PipelineShaderStageCreateInfo stages[]{
        { {}, S::eVertex, *shader.vertex, "vs" },
        { {}, S::eFragment, shader.fragment ? *shader.fragment : *shader.vertex, "fs" },
    };
    auto format = colorFormat(target.color);
    vk::PipelineRenderingCreateInfo rendering(0, format, depthFormat(shader.ctx, target.depth));
    if (target.depth == gpu::RenderTarget::DepthFormat::Depth24Stencil8)
        rendering.stencilAttachmentFormat = rendering.depthAttachmentFormat;
    vk::GraphicsPipelineCreateInfo info({}, stages, &input, &assembly, nullptr, &viewport, &raster, &samples,
                                        &depth, &colors, &dynamic, *shader.layout);
    info.pNext = &rendering;
    handle = shader.ctx.device->createGraphicsPipelineUnique({}, info).value;
}

} // namespace celestia::vulkan

// SPDX-License-Identifier: GPL-2.0-or-later

#include "resources.h"

namespace celestia::metal
{

Pipeline::Pipeline(const gpu::PipelineDescriptor& desc, const Program& p) :
    gpu::RenderPipeline(desc), shader(p), cull(desc.cullBackFaces ? MTLCullModeBack : MTLCullModeNone)
{
    using V = gpu::VertexObject;
    switch (desc.vertices.primitive)
    {
    case V::Primitive::Lines: primitive = MTLPrimitiveTypeLine; break;
    case V::Primitive::LineStrip: primitive = MTLPrimitiveTypeLineStrip; break;
    case V::Primitive::Triangles: primitive = MTLPrimitiveTypeTriangle; break;
    case V::Primitive::TriangleStrip: primitive = MTLPrimitiveTypeTriangleStrip; break;
    default: return;
    }
    if (primitive == MTLPrimitiveTypeTriangle || primitive == MTLPrimitiveTypeTriangleStrip)
    {
        bias = static_cast<float>(desc.depthBias);
        slope = target.color == gpu::RenderTarget::ColorFormat::None ? 0.001f : bias;
    }
    auto* vertices = [MTLVertexDescriptor new];
    unsigned int slot = FirstVertexBuffer;
    for (const auto& attr : desc.vertices.attributes)
    {
        using D = V::DataType;
        if (attr.location < 0 || attr.location >= 31 || slot >= MaxBufferSlots || attr.stride < 0 || attr.stride > 2048 ||
            attr.stride % 4 || attr.offset % 4 || vertices.attributes[attr.location].format != MTLVertexFormatInvalid)
            return;
        MTLVertexFormat format;
        int width;
        if (attr.type == D::Float && attr.components >= 1 && attr.components <= 4 && !attr.normalized)
        {
            constexpr MTLVertexFormat formats[]{ MTLVertexFormatFloat, MTLVertexFormatFloat2,
                                                 MTLVertexFormatFloat3, MTLVertexFormatFloat4 };
            format = formats[attr.components - 1];
            width = attr.components * 4;
        }
        else if (attr.normalized && attr.components == 4 && attr.type == D::UnsignedByte)
        {
            format = MTLVertexFormatUChar4Normalized;
            width = 4;
        }
        else if (attr.normalized && attr.components == 4 && (attr.type == D::Short || attr.type == D::UnsignedShort))
        {
            format = attr.type == D::Short ? MTLVertexFormatShort4Normalized : MTLVertexFormatUShort4Normalized;
            width = 8;
        }
        else if (!attr.normalized && attr.components == 2 && attr.type == D::UnsignedShort)
        {
            format = MTLVertexFormatUShort2;
            width = 4;
        }
        else
            return;
        widths[slot - FirstVertexBuffer] = width;
        vertices.attributes[attr.location].format = format;
        vertices.attributes[attr.location].bufferIndex = slot;
        vertices.layouts[slot].stride = attr.stride ? attr.stride : width;
        vertices.layouts[slot].stepFunction = attr.perInstance ? MTLVertexStepFunctionPerInstance : MTLVertexStepFunctionPerVertex;
        ++slot;
    }
    auto* info = [MTLRenderPipelineDescriptor new];
    info.rasterSampleCount = target.samples;
    info.vertexDescriptor = vertices;
    info.vertexFunction = p.vertex;
    info.fragmentFunction = p.fragment;
    info.depthAttachmentPixelFormat = depthFormat(target.depth);
    if (target.depth == gpu::RenderTarget::DepthFormat::Depth24Stencil8)
        info.stencilAttachmentPixelFormat = info.depthAttachmentPixelFormat;
    auto* color = info.colorAttachments[0];
    color.pixelFormat = colorFormat(target.color);
    if (desc.stencil == gpu::StencilMode::Write)
        color.writeMask = MTLColorWriteMaskNone;
    using B = gpu::Blend;
    if (desc.colorBlend)
    {
        constexpr MTLBlendFactor factors[]{
            MTLBlendFactorZero, MTLBlendFactorOne, MTLBlendFactorSourceColor, MTLBlendFactorOneMinusSourceColor,
            MTLBlendFactorSourceAlpha, MTLBlendFactorOneMinusSourceAlpha, MTLBlendFactorDestinationAlpha,
            MTLBlendFactorOneMinusDestinationAlpha, MTLBlendFactorDestinationColor, MTLBlendFactorOneMinusDestinationColor,
            MTLBlendFactorSourceAlphaSaturated,
        };
        color.blendingEnabled = YES;
        color.sourceRGBBlendFactor = factors[static_cast<unsigned>(desc.colorBlend->source)];
        color.destinationRGBBlendFactor = factors[static_cast<unsigned>(desc.colorBlend->destination)];
        color.sourceAlphaBlendFactor = MTLBlendFactorZero;
        color.destinationAlphaBlendFactor = MTLBlendFactorOne;
    }
    else if (state.blend != B::Disabled)
    {
        const bool alpha = state.blend == B::Alpha;
        const bool over = alpha || state.blend == B::PremultipliedAlpha;
        if (!over && state.blend != B::Additive && state.blend != B::AdditiveAlpha && state.blend != B::Multiply)
            return;
        color.blendingEnabled = YES;
        color.sourceRGBBlendFactor = alpha || state.blend == B::AdditiveAlpha ? MTLBlendFactorSourceAlpha : MTLBlendFactorOne;
        color.destinationRGBBlendFactor = over ? MTLBlendFactorOneMinusSourceAlpha : MTLBlendFactorOne;
        if (state.blend == B::Multiply)
        {
            color.sourceRGBBlendFactor = MTLBlendFactorZero;
            color.destinationRGBBlendFactor = MTLBlendFactorSourceColor;
        }
        color.sourceAlphaBlendFactor = over && transparentBackground ? MTLBlendFactorOne : MTLBlendFactorZero;
        color.destinationAlphaBlendFactor = over && transparentBackground ? MTLBlendFactorOneMinusSourceAlpha : MTLBlendFactorOne;
    }
    NSError* error = nil;
    handle = [p.queue.device newRenderPipelineStateWithDescriptor:info error:&error];
    if (!handle)
    {
        NSLog(@"Metal pipeline %@/%@ failed: %@", p.vertex.name, p.fragment.name, error);
        return;
    }
    if (target.meter != gpu::RenderTarget::ColorFormat::None)
    {
        // The same scene target alternates between ordinary and exposure passes.
        info.colorAttachments[1] = [color copy];
        info.colorAttachments[1].pixelFormat = colorFormat(target.meter);
        if (!p.sceneLight || target.maskMeter)
            info.colorAttachments[1].writeMask = MTLColorWriteMaskNone;
        metered = [p.queue.device newRenderPipelineStateWithDescriptor:info error:&error];
        if (!metered)
        {
            NSLog(@"Metal meter pipeline %@/%@ failed: %@", p.vertex.name, p.fragment.name, error);
            return;
        }
    }
    auto* depthInfo = [MTLDepthStencilDescriptor new];
    depthInfo.depthCompareFunction = state.depthTest && !desc.overwriteDepth ? MTLCompareFunctionLessEqual : MTLCompareFunctionAlways;
    depthInfo.depthWriteEnabled = state.depthTest && state.depthMask;
    if (desc.stencil != gpu::StencilMode::Disabled)
    {
        auto* stencil = [MTLStencilDescriptor new];
        if (desc.stencil == gpu::StencilMode::Write)
            stencil.depthStencilPassOperation = MTLStencilOperationReplace;
        else
        {
            stencil.stencilCompareFunction = MTLCompareFunctionEqual;
            stencil.writeMask = 0;
        }
        depthInfo.frontFaceStencil = stencil;
        depthInfo.backFaceStencil = stencil;
    }
    depth = [p.queue.device newDepthStencilStateWithDescriptor:depthInfo];
}

} // namespace celestia::metal

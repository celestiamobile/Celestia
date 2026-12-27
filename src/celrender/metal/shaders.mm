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
    auto* vertices = [MTLVertexDescriptor new];
    unsigned int slot = FirstVertexBuffer;
    for (const auto& attr : desc.vertices.attributes)
    {
        using D = V::DataType;
        if (attr.location < 0 || attr.location >= 31 || slot >= MaxBufferSlots || attr.stride < 0 || attr.stride > 2048)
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
        else
            return;
        vertices.attributes[attr.location].format = format;
        vertices.attributes[attr.location].bufferIndex = slot;
        vertices.layouts[slot].stride = attr.stride ? attr.stride : width;
        vertices.layouts[slot].stepFunction = attr.perInstance ? MTLVertexStepFunctionPerInstance : MTLVertexStepFunctionPerVertex;
        ++slot;
    }
    auto* info = [MTLRenderPipelineDescriptor new];
    info.vertexDescriptor = vertices;
    info.vertexFunction = p.vertex;
    info.fragmentFunction = p.fragment;
    info.depthAttachmentPixelFormat = depthFormat(target.depth);
    if (target.depth == gpu::RenderTarget::DepthFormat::Depth24Stencil8)
        info.stencilAttachmentPixelFormat = info.depthAttachmentPixelFormat;
    auto* color = info.colorAttachments[0];
    color.pixelFormat = colorFormat(target.color);
    using B = gpu::Blend;
    if (state.blend != B::Disabled)
    {
        const bool alpha = state.blend == B::Alpha;
        const bool over = alpha || state.blend == B::PremultipliedAlpha;
        if (!over && state.blend != B::Additive && state.blend != B::AdditiveAlpha)
            return;
        color.blendingEnabled = YES;
        color.sourceRGBBlendFactor = alpha || state.blend == B::AdditiveAlpha ? MTLBlendFactorSourceAlpha : MTLBlendFactorOne;
        color.destinationRGBBlendFactor = over ? MTLBlendFactorOneMinusSourceAlpha : MTLBlendFactorOne;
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
    auto* depthInfo = [MTLDepthStencilDescriptor new];
    depthInfo.depthCompareFunction = state.depthTest ? MTLCompareFunctionLessEqual : MTLCompareFunctionAlways;
    depthInfo.depthWriteEnabled = state.depthTest && state.depthMask;
    depth = [p.queue.device newDepthStencilStateWithDescriptor:depthInfo];
}

} // namespace celestia::metal

// SPDX-License-Identifier: GPL-2.0-or-later

#include "resources.h"

namespace celestia::d3d12
{

Pipeline::Pipeline(const gpu::PipelineDescriptor& desc, const Program& p, DXGI_FORMAT mipFormat) :
    gpu::RenderPipeline(desc), shader(p)
{
    using V = gpu::VertexObject;
    switch (desc.vertices.primitive)
    {
    case V::Primitive::Lines: primitive = D3D_PRIMITIVE_TOPOLOGY_LINELIST; break;
    case V::Primitive::LineStrip: primitive = D3D_PRIMITIVE_TOPOLOGY_LINESTRIP; break;
    case V::Primitive::Triangles: primitive = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST; break;
    case V::Primitive::TriangleStrip: primitive = D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP; break;
    default: return;
    }
    std::vector<D3D12_INPUT_ELEMENT_DESC> elements;
    for (const auto& attr : desc.vertices.attributes)
    {
        using D = V::DataType;
        if (attr.location < 0 || attr.location >= 32 || elements.size() >= 32 || attr.stride < 0 ||
            attr.stride > 2048 || attr.stride % 4 || attr.offset % 4)
            return;
        DXGI_FORMAT format;
        int width;
        if (attr.type == D::Float && attr.components >= 1 && attr.components <= 4 && !attr.normalized)
        {
            constexpr DXGI_FORMAT formats[]{ DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32G32_FLOAT,
                                             DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT };
            format = formats[attr.components - 1];
            width = attr.components * 4;
        }
        else if (attr.normalized && attr.components == 4 && attr.type == D::UnsignedByte)
        {
            format = DXGI_FORMAT_R8G8B8A8_UNORM;
            width = 4;
        }
        else if (!attr.normalized && attr.components == 2 && attr.type == D::UnsignedShort)
        {
            format = DXGI_FORMAT_R16G16_UINT;
            width = 4;
        }
        else if (attr.normalized && attr.components == 4 && (attr.type == D::Short || attr.type == D::UnsignedShort))
        {
            format = attr.type == D::Short ? DXGI_FORMAT_R16G16B16A16_SNORM : DXGI_FORMAT_R16G16B16A16_UNORM;
            width = 8;
        }
        else
            return;
        elements.push_back({ "TEXCOORD", UINT(attr.location), format, UINT(elements.size()), 0,
                             attr.perInstance ? D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA :
                                                D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, UINT(attr.perInstance) });
        strides.push_back(attr.stride ? attr.stride : width);
        widths.push_back(width);
    }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC info{};
    info.InputLayout = { elements.data(), UINT(elements.size()) };
    info.PrimitiveTopologyType = primitive == D3D_PRIMITIVE_TOPOLOGY_LINELIST || primitive == D3D_PRIMITIVE_TOPOLOGY_LINESTRIP
        ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE : D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    info.pRootSignature = p.root.Get();
    info.VS = { p.vertex.data(), p.vertex.size() };
    info.PS = { p.fragment.data(), p.fragment.size() };
    info.SampleMask = UINT_MAX;
    info.SampleDesc.Count = mipFormat == DXGI_FORMAT_UNKNOWN ? UINT(target.samples) : 1u;
    info.RasterizerState.MultisampleEnable = info.SampleDesc.Count > 1;
    info.RTVFormats[0] = mipFormat == DXGI_FORMAT_UNKNOWN ? colorFormat(target.color) : mipFormat;
    info.NumRenderTargets = info.RTVFormats[0] != DXGI_FORMAT_UNKNOWN;
    info.DSVFormat = depthFormat(target.depth);
    info.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    info.RasterizerState.CullMode = desc.cullBackFaces ? D3D12_CULL_MODE_BACK : D3D12_CULL_MODE_NONE;
    info.RasterizerState.FrontCounterClockwise = !desc.clockwise;
    info.RasterizerState.DepthClipEnable = TRUE;
    if (info.PrimitiveTopologyType == D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE && info.DSVFormat != DXGI_FORMAT_UNKNOWN)
    {
        info.RasterizerState.DepthBias = desc.depthBias;
        info.RasterizerState.SlopeScaledDepthBias = info.NumRenderTargets ? float(desc.depthBias) : 0.001f;
    }
    auto& depth = info.DepthStencilState;
    depth.DepthEnable = state.depthTest && info.DSVFormat != DXGI_FORMAT_UNKNOWN;
    depth.DepthFunc = desc.overwriteDepth ? D3D12_COMPARISON_FUNC_ALWAYS : D3D12_COMPARISON_FUNC_LESS_EQUAL;
    depth.DepthWriteMask = depth.DepthEnable && state.depthMask ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    const bool writeStencil = desc.stencil == gpu::StencilMode::Write;
    depth.StencilEnable = desc.stencil != gpu::StencilMode::Disabled;
    depth.StencilReadMask = D3D12_DEFAULT_STENCIL_READ_MASK;
    depth.StencilWriteMask = D3D12_DEFAULT_STENCIL_WRITE_MASK;
    depth.FrontFace = { D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP,
                        writeStencil ? D3D12_STENCIL_OP_REPLACE : D3D12_STENCIL_OP_KEEP,
                        writeStencil ? D3D12_COMPARISON_FUNC_ALWAYS : D3D12_COMPARISON_FUNC_EQUAL };
    depth.BackFace = depth.FrontFace;
    auto& color = info.BlendState.RenderTarget[0];
    color.RenderTargetWriteMask = writeStencil ? 0 : D3D12_COLOR_WRITE_ENABLE_ALL;
    color.LogicOp = D3D12_LOGIC_OP_NOOP;
    color.BlendOp = color.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    color.SrcBlend = color.SrcBlendAlpha = D3D12_BLEND_ONE;
    color.DestBlend = color.DestBlendAlpha = D3D12_BLEND_ZERO;
    using B = gpu::Blend;
    if (desc.colorBlend)
    {
        constexpr D3D12_BLEND factors[]{ D3D12_BLEND_ZERO, D3D12_BLEND_ONE, D3D12_BLEND_SRC_COLOR,
            D3D12_BLEND_INV_SRC_COLOR, D3D12_BLEND_SRC_ALPHA, D3D12_BLEND_INV_SRC_ALPHA,
            D3D12_BLEND_DEST_ALPHA, D3D12_BLEND_INV_DEST_ALPHA, D3D12_BLEND_DEST_COLOR,
            D3D12_BLEND_INV_DEST_COLOR, D3D12_BLEND_SRC_ALPHA_SAT };
        color.BlendEnable = TRUE;
        color.SrcBlend = factors[UINT(desc.colorBlend->source)];
        color.DestBlend = factors[UINT(desc.colorBlend->destination)];
        color.SrcBlendAlpha = D3D12_BLEND_ZERO;
        color.DestBlendAlpha = D3D12_BLEND_ONE;
    }
    else if (state.blend != B::Disabled)
    {
        const bool alpha = state.blend == B::Alpha;
        const bool over = alpha || state.blend == B::PremultipliedAlpha;
        if (!over && state.blend != B::Additive && state.blend != B::AdditiveAlpha && state.blend != B::Multiply)
            return;
        color.BlendEnable = TRUE;
        color.SrcBlend = alpha || state.blend == B::AdditiveAlpha ? D3D12_BLEND_SRC_ALPHA : D3D12_BLEND_ONE;
        color.DestBlend = over ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_ONE;
        if (state.blend == B::Multiply)
        {
            color.SrcBlend = D3D12_BLEND_ZERO;
            color.DestBlend = D3D12_BLEND_SRC_COLOR;
        }
        color.SrcBlendAlpha = over && transparentBackground ? D3D12_BLEND_ONE : D3D12_BLEND_ZERO;
        color.DestBlendAlpha = over && transparentBackground ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_ONE;
    }
    p.queue.device->CreateGraphicsPipelineState(&info, IID_PPV_ARGS(&handle));
    if (handle && target.meter != gpu::RenderTarget::ColorFormat::None)
    {
        info.NumRenderTargets = 2;
        info.RTVFormats[1] = colorFormat(target.meter);
        info.BlendState.IndependentBlendEnable = TRUE;
        auto& meter = info.BlendState.RenderTarget[1];
        meter = color;
        if (!p.sceneLight || target.maskMeter)
        {
            meter.RenderTargetWriteMask = 0;
            meter.BlendEnable = FALSE;
        }
        p.queue.device->CreateGraphicsPipelineState(&info, IID_PPV_ARGS(&metered));
    }
}

} // namespace celestia::d3d12

// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <vector>

#include <celrender/pipelinestate.h>
#include <celrender/rendertarget.h>
#include <celrender/vertexobject.h>

namespace celestia::gpu
{

class ShaderProgram;
enum class StencilMode { Disabled, Write, Test };

// Borrowed for pipeline creation or an immediate legacy bind.
struct PipelineDescriptor
{
    const ShaderProgram& program;
    const VertexObject::Layout vertices;
    const RenderTarget::Layout target;
    const PipelineState state;
    const bool transparentBackground;
    bool cullBackFaces{ false };
    bool clockwise{};
    int depthBias{};
    StencilMode stencil{};
};

// Only the shader must outlive the pipeline. Buffer identities and target
// dimensions are dynamic; the formats and topology are fixed.
class RenderPipeline : private util::NoMove
{
public:
    explicit RenderPipeline(const PipelineDescriptor& desc) :
        program(desc.program), target(desc.target), state(desc.state),
        transparentBackground(desc.transparentBackground), cullBackFaces(desc.cullBackFaces), clockwise(desc.clockwise),
        m_primitive(desc.vertices.primitive), m_indexType(desc.vertices.indexType),
        m_attributes(desc.vertices.attributes.begin(), desc.vertices.attributes.end())
    {
    }
    virtual ~RenderPipeline() = default;

    bool accepts(VertexObject::Layout layout) const
    {
        return layout.primitive == m_primitive && layout.indexType == m_indexType
            && std::equal(m_attributes.begin(), m_attributes.end(), layout.attributes.begin(), layout.attributes.end(),
                          [](VertexObject::AttributeFormat format, const VertexObject::Attribute& attr)
                          {
                              // Both backends bind byte offsets at draw time.
                              format.offset = attr.offset;
                              return format == attr;
                          });
    }

    const ShaderProgram& program;
    const RenderTarget::Layout target;
    const PipelineState state;
    const bool transparentBackground;
    const bool cullBackFaces;
    const bool clockwise;

private:
    const VertexObject::Primitive m_primitive;
    const std::optional<VertexObject::IndexType> m_indexType;
    const std::vector<VertexObject::AttributeFormat> m_attributes;
};

} // namespace celestia::gpu

// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <optional>

#include "commandencoder.h"
#include "linerenderer.h"
#include "pipeline.h"

namespace celestia::render
{

struct alignas(16) SkyLineParams
{
    static constexpr unsigned int Slot = 1;
    using Matrix = Eigen::Matrix<float, 4, 4, Eigen::DontAlign>;
    Matrix modelView;
    Matrix projection;
    Matrix mvp;
    Eigen::Vector4f color;
    float widthX, widthY, edge, fisheye;
    Eigen::Vector4f annotation;
};

static_assert(sizeof(SkyLineParams) == 240);

class SkyLineRenderer : private LineRenderer
{
public:
    explicit SkyLineRenderer(const Renderer& renderer, PrimType type = PrimType::Lines,
                             StorageType storage = StorageType::Static,
                             VertexFormat format = VertexFormat::P3F) :
        LineRenderer(renderer, 1.0f, type, storage, format)
    {}

    using LineRenderer::addSegment;
    using LineRenderer::addVertex;
    using LineRenderer::clear;
    using LineRenderer::dropLast;
    int stripVertexCount() const;
    void finishCurve();
    void startUpdate(gpu::RenderPassEncoder&);
    bool begin(gpu::RenderPassEncoder& pass, const Matrices& mvp, std::size_t maxDraws = 1)
    {
        return begin(pass, mvp, *this, maxDraws);
    }
    bool begin(gpu::RenderPassEncoder&, const Matrices&, SkyLineRenderer& pipelineOwner, std::size_t maxDraws = 1);
    void draw(gpu::RenderPassEncoder&, const Color&, int count, int offset = 0);
    void beginBorders()
    {
        m_offset = 0;
        m_border = true;
    }
    void drawBorder(gpu::RenderPassEncoder&, const Matrices&, const Color&, float width);
    void beginMarkers(bool multisampleDepth)
    {
        m_offset = 0;
        m_marker = true;
        m_multisampleDepth = multisampleDepth;
    }
    void drawMarker(gpu::RenderPassEncoder*, const Matrices&, const Color&, const gpu::VertexObject::Draw&,
                    const gpu::RenderTarget*, const Eigen::Vector2f& origin, bool depthTest);

private:
    struct PipelineKey
    {
        gpu::RenderTarget::Layout target;
        bool transparent;
        bool triangles;
        bool multisampleDepth;
        bool operator==(const PipelineKey&) const = default;
    };

    SkyLineParams m_params;
    std::optional<PipelineKey> m_key;
    std::unique_ptr<gpu::RenderPipeline> m_pipeline;
    gpu::Buffer::SharedPtr m_uniform;
    std::size_t m_stride{};
    std::size_t m_offset{};
    std::size_t m_capacity{};
    bool m_growthFailed{};
    bool m_marker{};
    bool m_border{};
    bool m_multisampleDepth{};
};

} // namespace celestia::render

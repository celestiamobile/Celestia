// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <Eigen/Core>
#include <celrender/buffer.h>
#include <celrender/pipeline.h>
#include <celrender/sampledtexture.h>

namespace celestia::engine
{
struct FontInstance
{
    Eigen::Vector2f position;
    Eigen::Vector2f size;
    Eigen::Vector2f texCoord;
    Eigen::Vector2f texSize;
    Eigen::Vector4f color;
};

struct alignas(16) AnnotationTextParams
{
    static constexpr unsigned int Slot = 1;
    static constexpr std::size_t MaxInstances = 128;
    Eigen::Matrix<float, 4, 4, Eigen::DontAlign> mvp;
    Eigen::Vector4f viewOrigin;
    std::array<FontInstance, MaxInstances> glyphs;
};

static_assert(sizeof(FontInstance) == 48);
static_assert(sizeof(AnnotationTextParams) == 80 + 48 * AnnotationTextParams::MaxInstances);

struct AnnotationText
{
    std::unique_ptr<gpu::SamplerState> sampler;
    std::unique_ptr<gpu::RenderPipeline> pipeline, overlayPipeline;
    gpu::Buffer::SharedPtr params;
    std::size_t offset{};
    std::size_t capacity{};
    bool growthFailed{};
};
}

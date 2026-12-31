// Copyright (C) 2026 Celestia Development Team. All rights reserved.
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include "framebuffer.h"

#include <array>
#include <celrender/buffer.h>
#include <celrender/commandencoder.h>
#include <celrender/pipeline.h>
#include <celrender/readback.h>
#include <celrender/sampledtexture.h>
#include <celrender/vertexobject.h>
#include <memory>

class Renderer;

struct alignas(16) ExposureParams
{
    static constexpr unsigned int Slot = 1;
    float cameraEV, whiteRadiance, maxEV, middleGray;
    float radiancePerNit, compensationEV, pointArea, weightedTotal;
};

// Owned by a view. Completed GPU measurements drive the next scene's CPU and GPU exposure.
class AutoExposure
{
public:
    static constexpr float MaximumExposure       = 32.0f;
    static constexpr float MiddleGray            = 0.18f;
    static constexpr float MaximumCompensationEV = 6.0f;

    explicit AutoExposure(float initialExposure);
    ~AutoExposure();
    AutoExposure(const AutoExposure &)            = delete;
    AutoExposure &operator=(const AutoExposure &) = delete;

    bool  advance(double now);
    float exposure() const;
    float meterExposure() const;
    bool  needsMetering(const Renderer &) const;
    // Call after advance() when needsMetering() is true and the physical-light attachment
    // has been resolved. Caller restores destination, viewport and scissor.
    bool meter(Renderer &, const FramebufferObject &scene, celestia::gpu::CommandEncoder &);
    bool startReadback();

private:
    bool initialize(Renderer&);
    bool initializeFragmentMeter(celestia::gpu::Device&);
    bool readMeasurement();

    std::unique_ptr<FramebufferObject> m_samples;
    std::unique_ptr<FramebufferObject> m_histogramStrips;
    const celestia::gpu::ComputePipeline* m_compute{};
    std::unique_ptr<celestia::gpu::DataTexture> m_computeStrips;
    std::unique_ptr<FramebufferObject> m_histogram;
    std::unique_ptr<FramebufferObject> m_target;
    celestia::gpu::VertexObject         m_quad;
    celestia::gpu::Buffer::SharedPtr    m_params;
    std::unique_ptr<celestia::gpu::SamplerState> m_sampler;
    std::array<std::unique_ptr<celestia::gpu::RenderPipeline>, 4> m_pipelines;
    std::unique_ptr<celestia::gpu::PixelReadback> m_readback;
    double                             m_ev;
    double                             m_targetEV;
    float                              m_meterExposure;
    double                             m_lastTime{ -1.0 };
    double                             m_lastMeterTime{ -1.0 };
    bool                               m_hasMeasurement{ false };
};

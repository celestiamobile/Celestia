// Copyright (C) 2026 Celestia Development Team. All rights reserved.
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "autoexposure.h"

#include "bloom.h"
#include "radiometry.h"
#include "render.h"
#include "shadermanager.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <celrender/buffer.h>
#include <celutil/logger.h>
#include <cmath>
#include <span>

namespace gpu = celestia::gpu;
using celestia::util::GetLogger;

namespace
{
constexpr int    SampleSize       = 256;
constexpr int    HistogramWidth   = 17; // 16 packed bin columns (64 bins) + 1 stats column
constexpr int    HistogramStrips  = SampleSize; // one independent histogram per sample row
constexpr float  WhiteLuminance   = 1000.0f; // cd/m²
constexpr float  NormalizedScreenArea = 16384.0f;

// The Gaussian in exposuresample_frag.glsl is separable and the grid is fixed.
float
weightedScreenArea()
{
    double sum = 0.0;
    for (int i = 0; i < SampleSize; ++i)
    {
        double d = (i + 0.5) / SampleSize * 2.0 - 1.0;
        sum += std::exp(-1.5 * d * d);
    }
    double mean = sum / SampleSize;
    return static_cast<float>(NormalizedScreenArea * (0.25 + 0.75 * mean * mean));
}
} // namespace

AutoExposure::AutoExposure(float initialExposure) :
    m_ev(std::log2(initialExposure)), m_targetEV(m_ev), m_meterExposure(initialExposure)
{
}

AutoExposure::~AutoExposure() = default;

bool
AutoExposure::initialize(gpu::Device& device)
{
    if (m_readback)
        return true;

    m_samples = device.createRenderTarget(
        SampleSize,
        SampleSize,
        FramebufferObject::Attachment::Color,
        1,
        true);
    m_histogramStrips = device.createRenderTarget(
        HistogramWidth,
        HistogramStrips,
        FramebufferObject::Attachment::Color,
        1,
        true);
    m_histogram = device.createRenderTarget(
        HistogramWidth,
        1,
        FramebufferObject::Attachment::Color,
        1,
        true);
    m_target = device.createRenderTarget(1, 1, FramebufferObject::Attachment::Color);
    if (!m_samples || !m_samples->isValid() || !m_histogramStrips || !m_histogramStrips->isValid()
        || !m_histogram || !m_histogram->isValid() || !m_target || !m_target->isValid())
    {
        GetLogger()->error("Unable to allocate auto camera exposure buffers.\n");
        return false;
    }

    m_readback = device.createPixelReadback();
    if (!m_readback)
    {
        GetLogger()->error("Unable to allocate auto camera exposure readback.\n");
        return false;
    }

    m_sampler = device.createSampler({ .mipFilter = gpu::Sampler::MipFilter::None });
    m_params = device.createCheckedBuffer(gpu::Buffer::Type::Uniform, sizeof(ExposureParams), gpu::Buffer::Usage::Dynamic);
    return m_sampler && m_sampler->isValid() && m_params && celestia::engine::initializeFullscreenQuad(device, m_quad);
}

bool
AutoExposure::readMeasurement()
{
    if (!m_readback || !m_readback->pending())
        return true;

    gpu::PixelReadback::Pixel bytes;
    auto status = m_readback->poll(bytes);
    if (status == gpu::PixelReadback::Status::Pending)
        return true;
    if (status == gpu::PixelReadback::Status::Failed)
    {
        GetLogger()->error("Invalid auto camera exposure readback.\n");
        return false;
    }

    const double maxValidEV = std::log2(MaximumExposure) + MaximumCompensationEV + 0.01;
    // ExposureTarget packs the display and measurement exposures separately.
    double meterEV = (static_cast<double>(bytes[2]) * 256.0 + bytes[3]) * (64.0 / 65535.0) - 40.0;
    if (meterEV < -39.01 || meterEV > maxValidEV)
    {
        GetLogger()->error("Invalid physical-light meter exposure.\n");
        return false;
    }
    double previousMeterEV = std::log2(static_cast<double>(m_meterExposure));
    m_meterExposure = static_cast<float>(std::exp2(meterEV));
    if (bytes[0] == 0 && bytes[1] == 0)
    {
        if (previousMeterEV <= -38.99)
        {
            GetLogger()->error("Physical-light meter exceeds its HDR range.\n");
            return false;
        }
        // A clipped measurement adjusts the sensor range, not the displayed exposure.
        return true;
    }
    double targetEV = (static_cast<double>(bytes[0]) * 256.0 + bytes[1]) * (64.0 / 65535.0) - 40.0;
    if (targetEV < -39.01 || targetEV > maxValidEV)
    {
        GetLogger()->error("Invalid auto camera exposure measurement.\n");
        return false;
    }
    m_targetEV = targetEV;
    if (!m_hasMeasurement)
        m_ev = m_targetEV;
    m_hasMeasurement = true;
    return true;
}

bool
AutoExposure::advance(double now)
{
    if (!std::isfinite(now))
    {
        GetLogger()->error("Auto camera exposure requires a finite time.\n");
        return false;
    }
    double dt   = m_lastTime < 0.0 ? 0.0 : std::clamp(now - m_lastTime, 0.0, 0.25);
    double rate = m_targetEV < m_ev ? 3.0 : 1.0;
    m_ev += (m_targetEV - m_ev) * -std::expm1(-rate * dt);
    m_lastTime = now;
    return readMeasurement();
}

float
AutoExposure::exposure() const
{
    return static_cast<float>(std::exp2(m_ev));
}

float
AutoExposure::meterExposure() const
{
    return m_meterExposure;
}

bool
AutoExposure::needsMetering(const Renderer &renderer) const
{
    const double interval = 1.0 / renderer.getAutoExposureMeteringRate();
    const double elapsed = m_lastTime - m_lastMeterTime;
    return (!m_readback || !m_readback->pending()) && (elapsed < 0.0 || elapsed >= interval);
}

bool
AutoExposure::meter(Renderer &renderer, const FramebufferObject &scene, gpu::CommandEncoder &encoder)
{
    assert(needsMetering(renderer));
    assert(scene.useFloatColor());
    if (!scene.hasMeter())
    {
        GetLogger()->error("Auto camera exposure requires a physical-light attachment.\n");
        return false;
    }
    auto &shaders = renderer.getShaderManager();
    auto *sample    = shaders.getShader(StaticShader::ExposureSample);
    auto *histogram = shaders.getShader(StaticShader::ExposureHistogram);
    auto *reduce    = shaders.getShader(StaticShader::ExposureReduce);
    auto *target    = shaders.getShader(StaticShader::ExposureTarget);
    if (sample == nullptr || histogram == nullptr || reduce == nullptr || target == nullptr)
    {
        GetLogger()->error("Unable to load auto camera exposure shaders.\n");
        return false;
    }
    if (!initialize(renderer.device()))
        return false;

    const float whiteRadiance = celestia::engine::detail::luminanceToSceneRadiance(
        WhiteLuminance, renderer.getLogicalPixelAngularWidth());
    const float compensationEV = renderer.getAutoExposureCompensation();
    static const float weightedTotal = weightedScreenArea();
    const float diameter = 2.0f * renderer.getStarPointRadius() * renderer.getScaleFactor();
    const ExposureParams params{
        std::log2(m_meterExposure), whiteRadiance, std::log2(MaximumExposure) + compensationEV,
        MiddleGray * std::exp2(compensationEV), whiteRadiance / WhiteLuminance, compensationEV,
        NormalizedScreenArea * diameter * diameter / (static_cast<float>(scene.width()) * scene.height()),
        weightedTotal,
    };
    m_params->setSubData(0, std::as_bytes(std::span{ &params, 1 }));

    const std::array programs{ sample, histogram, reduce, target };
    const std::array outputs{ m_samples.get(), m_histogramStrips.get(), m_histogram.get(), m_target.get() };
    const bool transparent = renderer.getTransparentBackground();
    for (std::size_t i = 0; i < programs.size(); ++i)
    {
        auto& pipeline = m_pipelines[i];
        const auto& program = programs[i]->shaderProgram();
        if (!pipeline || &pipeline->program != &program || pipeline->transparentBackground != transparent)
            pipeline = renderer.device().createRenderPipeline(
                { program, m_quad.layout(), outputs[i]->layout(), {}, transparent });
        if (!pipeline)
            return false;
        const auto load = outputs[i] == m_target.get() ? gpu::PassLoad{ .clear = gpu::Attachment::Color }
                                                     : gpu::PassLoad{ .discard = gpu::Attachment::Color };
        auto* pass = encoder.beginRenderPass({ *outputs[i], load });
        if (!pass)
            return false;
        const bool usesParams = programs[i] == histogram || programs[i] == target;
        const bool drawn = pass->setPipeline(*pipeline)
            && (!usesParams || pass->setUniformBuffer(ExposureParams::Slot, *m_params))
            && (i == 0 ? pass->setMeterTexture(0, scene, *m_sampler)
                       : pass->setColorTexture(0, *outputs[i - 1], *m_sampler))
            && pass->draw(m_quad);
        if (!pass->end() || !drawn)
            return false;
    }
    return true;
}

bool
AutoExposure::startReadback()
{
    if (!m_readback->start(*m_target))
    {
        GetLogger()->error("Unable to fence auto camera exposure measurement.\n");
        return false;
    }
    m_lastMeterTime = m_lastTime;
    return true;
}

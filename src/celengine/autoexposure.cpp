// Copyright (C) 2026 Celestia Development Team. All rights reserved.
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "autoexposure.h"

#include "radiometry.h"
#include "render.h"
#include "shadermanager.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <celrender/gl/buffer.h>
#include <celutil/logger.h>
#include <cmath>
#include <cstring>
#include <span>

namespace gl = celestia::gl;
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

AutoExposure::~AutoExposure()
{
    if (m_fence != nullptr)
        glDeleteSync(m_fence);
    if (m_readback != 0)
        glDeleteBuffers(1, &m_readback);
}

bool
AutoExposure::initialize()
{
    if (m_readback != 0)
        return true;

    m_samples = std::make_unique<FramebufferObject>(
        SampleSize,
        SampleSize,
        FramebufferObject::Attachment::Color,
        1,
        true);
    m_histogramStrips = std::make_unique<FramebufferObject>(
        HistogramWidth,
        HistogramStrips,
        FramebufferObject::Attachment::Color,
        1,
        true);
    m_histogram = std::make_unique<FramebufferObject>(
        HistogramWidth,
        1,
        FramebufferObject::Attachment::Color,
        1,
        true);
    m_target = std::make_unique<FramebufferObject>(1, 1, FramebufferObject::Attachment::Color);
    if (!m_samples->isValid() || !m_histogramStrips->isValid() || !m_histogram->isValid()
        || !m_target->isValid())
    {
        GetLogger()->error("Unable to allocate auto camera exposure buffers.\n");
        return false;
    }

    GLint previousBuffer = 0;
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &previousBuffer);
    glGenBuffers(1, &m_readback);
    if (m_readback == 0)
    {
        GetLogger()->error("Unable to create auto camera exposure readback.\n");
        return false;
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, m_readback);
    glBufferData(GL_PIXEL_PACK_BUFFER, 4, nullptr, GL_STREAM_READ);
    GLint bufferSize = 0;
    glGetBufferParameteriv(GL_PIXEL_PACK_BUFFER, GL_BUFFER_SIZE, &bufferSize);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, previousBuffer);
    if (bufferSize != 4)
    {
        glDeleteBuffers(1, &m_readback);
        m_readback = 0;
        GetLogger()->error("Unable to allocate auto camera exposure readback.\n");
        return false;
    }

    static constexpr std::array vertices = {
        -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, -1.0f,
        -1.0f, 1.0f,  1.0f, -1.0f, 1.0f,  1.0f,
    };
    m_quad      = gl::VertexObject(gl::VertexObject::Primitive::Triangles);
    auto buffer = gl::Buffer::create(
        gl::Buffer::TargetHint::Array,
        std::as_bytes(std::span{ vertices }),
        gl::Buffer::BufferUsage::StaticDraw);
    m_quad.setCount(6);
    m_quad.addVertexBuffer(
        buffer,
        CelestiaGLProgram::VertexCoordAttributeIndex,
        2,
        gl::VertexObject::DataType::Float,
        false,
        2 * sizeof(float),
        0);
    return true;
}

bool
AutoExposure::readMeasurement()
{
    if (m_fence == nullptr)
        return true;
    GLenum status = glClientWaitSync(m_fence, 0, 0);
    if (status == GL_TIMEOUT_EXPIRED)
        return true;
    if (status == GL_WAIT_FAILED)
    {
        GetLogger()->error("Unable to poll auto camera exposure readback.\n");
        return false;
    }

    if (!m_readbackQueued)
    {
        // Even a PBO read can wait for unfinished rendering on some drivers.
        // Queue the transfer only after the measurement's rendering fence has signaled.
        GLint previousFramebuffer = 0;
        GLint previousBuffer      = 0;
        GLint skipPixels          = 0;
        GLint skipRows            = 0;
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previousFramebuffer);
        glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &previousBuffer);
        glGetIntegerv(GL_PACK_SKIP_PIXELS, &skipPixels);
        glGetIntegerv(GL_PACK_SKIP_ROWS, &skipRows);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, m_target->id());
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
        glPixelStorei(GL_PACK_SKIP_ROWS, 0);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, m_readback);
        glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, previousBuffer);
        glPixelStorei(GL_PACK_SKIP_PIXELS, skipPixels);
        glPixelStorei(GL_PACK_SKIP_ROWS, skipRows);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, previousFramebuffer);
        glDeleteSync(m_fence);
        m_fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        if (m_fence == nullptr)
        {
            GetLogger()->error("Unable to fence auto camera exposure readback.\n");
            return false;
        }
        m_readbackQueued = true;
        glFlush();
        return true;
    }

    GLint previousBuffer = 0;
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &previousBuffer);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, m_readback);
    const void *mapped = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, 4, GL_MAP_READ_BIT);
    if (mapped == nullptr)
    {
        glBindBuffer(GL_PIXEL_PACK_BUFFER, previousBuffer);
        GetLogger()->error("Unable to map auto camera exposure readback.\n");
        return false;
    }
    std::array<unsigned char, 4> bytes;
    std::memcpy(bytes.data(), mapped, bytes.size());
    bool valid = glUnmapBuffer(GL_PIXEL_PACK_BUFFER) == GL_TRUE;
    glBindBuffer(GL_PIXEL_PACK_BUFFER, previousBuffer);
    glDeleteSync(m_fence);
    m_fence = nullptr;
    if (!valid)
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
    return m_fence == nullptr && (elapsed < 0.0 || elapsed >= interval);
}

bool
AutoExposure::meter(Renderer &renderer, const FramebufferObject &scene)
{
    assert(needsMetering(renderer));
    assert(scene.useFloatColor());
    if (scene.meterTexture() == 0)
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
    if (!initialize())
        return false;

    renderer.removeScissor();
    renderer.setPipelineState({});
    glActiveTexture(GL_TEXTURE0);
    float cameraEV = std::log2(m_meterExposure);
    if (!m_samples->bind())
    {
        GetLogger()->error("Unable to bind auto camera exposure samples.\n");
        return false;
    }
    glViewport(0, 0, SampleSize, SampleSize);
    sample->use();
    sample->samplerParam("tex") = 0;
    sample->intParam("outputSize") = SampleSize;
    glBindTexture(GL_TEXTURE_2D, scene.meterTexture());
    m_quad.draw();

    if (!m_histogramStrips->bind())
    {
        GetLogger()->error("Unable to bind auto camera exposure histogram strips.\n");
        return false;
    }
    glViewport(0, 0, HistogramWidth, HistogramStrips);
    histogram->use();
    histogram->samplerParam("tex") = 0;
    histogram->floatParam("cameraEV") = cameraEV;
    const float whiteRadiance = celestia::engine::detail::luminanceToSceneRadiance(
        WhiteLuminance, renderer.getLogicalPixelAngularWidth());
    histogram->floatParam("whiteRadiance") = whiteRadiance;
    glBindTexture(GL_TEXTURE_2D, m_samples->colorTexture());
    m_quad.draw();

    if (!m_histogram->bind())
    {
        GetLogger()->error("Unable to bind auto camera exposure histogram.\n");
        return false;
    }
    glViewport(0, 0, HistogramWidth, 1);
    reduce->use();
    reduce->samplerParam("tex") = 0;
    glBindTexture(GL_TEXTURE_2D, m_histogramStrips->colorTexture());
    m_quad.draw();
    glBindTexture(GL_TEXTURE_2D, m_histogram->colorTexture());

    if (!m_target->bind())
    {
        GetLogger()->error("Unable to bind auto camera exposure target.\n");
        return false;
    }
    glViewport(0, 0, 1, 1);
    constexpr std::array invalidMeasurement{ 0.0f, 0.0f, 0.0f, 0.0f };
    glClearBufferfv(GL_COLOR, 0, invalidMeasurement.data());
    const float compensationEV = renderer.getAutoExposureCompensation();
    target->use();
    target->samplerParam("meterTex") = 0;
    target->floatParam("maxEV")      = std::log2(MaximumExposure) + compensationEV;
    target->floatParam("middleGray") = MiddleGray * std::exp2(compensationEV);
    target->floatParam("cameraEV")   = cameraEV;
    static const float weightedTotal = weightedScreenArea();
    target->floatParam("weightedTotal") = weightedTotal;
    target->floatParam("whiteRadiance") = whiteRadiance;
    target->floatParam("radiancePerNit") = whiteRadiance / WhiteLuminance;
    target->floatParam("compensationEV") = compensationEV;
    const float diameter = 2.0f * renderer.getStarPointRadius() * renderer.getScaleFactor();
    target->floatParam("pointArea") = NormalizedScreenArea * diameter * diameter /
                                     (static_cast<float>(scene.width()) * scene.height());
    m_quad.draw();
    glBindTexture(GL_TEXTURE_2D, 0);

    m_readbackQueued = false;
    m_fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    if (m_fence == nullptr)
    {
        GetLogger()->error("Unable to fence auto camera exposure measurement.\n");
        return false;
    }
    glFlush();
    m_lastMeterTime = m_lastTime;
    return true;
}

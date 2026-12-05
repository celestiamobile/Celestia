// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <memory>
#include <numbers>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <OpenGL/OpenGL.h>

#include <celengine/body.h>
#include <celengine/deepskyobj.h>
#include <celengine/framebuffer.h>
#include <celengine/glsupport.h>
#include <celengine/observer.h>
#include <celengine/simulation.h>
#include <celengine/star.h>
#include <celestia/celestiacore.h>
#include <celestia/configfile.h>
#include <celestia/webgpu/renderer.h>
#include <celimage/pixelformat.h>
#include <celimage/image.h>
#include <celmath/randutils.h>
#include <celrender/webgpu/context.h>
#include <celutil/filetype.h>
#include <celutil/logger.h>

namespace gpu = celestia::render::webgpu;
using Clock = std::chrono::steady_clock;

namespace
{

struct NativeGL
{
    ~NativeGL()
    {
        if (context != nullptr)
        {
            CGLSetCurrentContext(nullptr);
            CGLDestroyContext(context);
        }
    }

    bool initialize()
    {
        CGLPixelFormatAttribute attributes[]{
            kCGLPFAOpenGLProfile, static_cast<CGLPixelFormatAttribute>(kCGLOGLPVersion_3_2_Core),
            kCGLPFAAllowOfflineRenderers, static_cast<CGLPixelFormatAttribute>(0),
        };
        CGLPixelFormatObj format = nullptr;
        GLint count = 0;
        auto result = CGLChoosePixelFormat(attributes, &format, &count);
        if (result != kCGLNoError || format == nullptr)
            return false;
        result = CGLCreateContext(format, nullptr, &context);
        CGLDestroyPixelFormat(format);
        return result == kCGLNoError && CGLSetCurrentContext(context) == kCGLNoError && celestia::gl::init();
    }

    CGLContextObj context{ nullptr };
};

struct Scene
{
    std::string_view name;
    std::string_view target;
    double distance;
    double time{ 2451545.0 };
    bool atmospheres{ true };
    bool clouds{ true };
};

constexpr std::array Scenes{
    Scene{ "earth", "Sol/Earth", 4 },
    Scene{ "earth-close", "Sol/Earth", 1.16 },
    Scene{ "earth-night", "Sol/Earth", -4 },
    Scene{ "earth-surface", "Sol/Earth", 4, 2451545.0, false, false },
    Scene{ "earth-no-clouds", "Sol/Earth", 4, 2451545.0, true, false },
    Scene{ "earth-close-surface", "Sol/Earth", 1.16, 2451545.0, false, false },
    Scene{ "earth-close-no-clouds", "Sol/Earth", 1.16, 2451545.0, true, false },
    Scene{ "saturn", "Sol/Saturn", 7 },
    Scene{ "stars", "", 0 },
    Scene{ "m31", "M 31", 4 },
    Scene{ "m13", "M 13", 4 },
    Scene{ "sun", "Sol", 4 },
    Scene{ "iss", "Sol/Earth/ISS", 4 },
    Scene{ "cassini", "Sol/Saturn/Cassini", 4, 2453371.5 },
};

bool integer(std::string_view text, unsigned int minimum, unsigned int maximum, unsigned int& result)
{
    auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() &&
        result >= minimum && result <= maximum;
}

int failure(const std::string& message)
{
    std::fprintf(stderr, "Render check: %s\n", message.c_str());
    return 1;
}

double milliseconds(Clock::time_point start, Clock::time_point end)
{
    return std::chrono::duration<double, std::milli>(end - start).count();
}

double threadMilliseconds()
{
    timespec time{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time) != 0)
        return -1;
    return static_cast<double>(time.tv_sec) * 1000 + static_cast<double>(time.tv_nsec) / 1000000;
}

} // namespace

int main(int argc, const char* argv[])
{
    unsigned int size = 512, samples = 4, frames = 0, warmup = 180, inFlight = 1;
    bool linearRendering = argc <= 10 || std::string_view(argv[10]) == "linear";
    if (argc < 5 || argc > 11 || (std::string_view(argv[1]) != "gl" && std::string_view(argv[1]) != "webgpu") ||
        (argc > 5 && !integer(argv[5], 64, 4096, size)) ||
        (argc > 6 && (!integer(argv[6], 1, 4, samples) || (samples != 1 && samples != 4))) ||
        (argc > 7 && !integer(argv[7], 0, 100000, frames)) ||
        (argc > 8 && !integer(argv[8], 1, 10000, warmup)) ||
        (argc > 9 && !integer(argv[9], 1, 8, inFlight)) ||
        (argc > 10 && !linearRendering && std::string_view(argv[10]) != "legacy"))
    {
        std::fprintf(stderr, "Usage: %s gl|webgpu data-dir scene output-prefix [size=512] [scene-samples=4] "
                     "[measured-frames=0] [warmup-frames=180] [frames-in-flight=1] [linear|legacy]\n", argv[0]);
        return 1;
    }
    auto scene = std::ranges::find(Scenes, std::string_view(argv[3]), &Scene::name);
    if (scene == Scenes.end())
        return failure("Unknown scene; use earth, earth-close, earth-night, earth-surface, earth-no-clouds, "
                       "earth-close-surface, earth-close-no-clouds, saturn, stars, m31, m13, sun, iss or cassini.");
    std::error_code fileError;
    auto prefix = std::filesystem::absolute(argv[4], fileError);
    if (fileError)
        return failure(fileError.message());
    std::filesystem::current_path(argv[2], fileError);
    if (fileError)
        return failure(fileError.message());
    bool webgpu = std::string_view(argv[1]) == "webgpu";
    celestia::util::CreateLogger(celestia::util::Level::Error);
    std::string error;
    std::unique_ptr<NativeGL> native;
    std::unique_ptr<gpu::Context> context;
    std::string adapter;
    if (webgpu)
    {
        gpu::Context::Options options;
        if (const char* dump = std::getenv("CELESTIA_WEBGPU_DUMP_SHADERS"); dump != nullptr)
        {
            if (std::string_view(dump) != "0" && std::string_view(dump) != "1")
                return failure("CELESTIA_WEBGPU_DUMP_SHADERS must be 0 or 1.");
            options.dumpShaders = std::string_view(dump) == "1";
        }
        context = gpu::Context::create(options, error);
        if (context == nullptr)
            return failure(error);
        adapter = context->adapterName();
    }
    else
    {
        native = std::make_unique<NativeGL>();
        if (!native->initialize())
            return failure("Could not initialize the native GL context.");
        adapter = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
        glDisable(GL_FRAMEBUFFER_SRGB);
    }
    celestia::math::getRNG().seed(2026);
    CelestiaCore core;
    if (!core.initSimulation())
        return failure("Could not initialize the catalog.");
    core.setScreenDpi(96);
    std::unique_ptr<gpu::CoreRenderer> renderer;
    std::unique_ptr<FramebufferObject> output;
    std::unique_ptr<FramebufferObject> readback;
    if (webgpu)
    {
        renderer = std::make_unique<gpu::CoreRenderer>(*context, core);
        if (!renderer->initialize(celestia::engine::TextureResolution::medres, error, linearRendering))
            return failure(error);
    }
    else
    {
        if (!core.initRenderer(celestia::engine::TextureResolution::medres, linearRendering, samples, false))
            return failure("Could not initialize the GL renderer.");
        output = std::make_unique<FramebufferObject>(size, size,
            FramebufferObject::Attachment::Color | FramebufferObject::Attachment::Depth,
            core.getConfig()->renderDetails.output.presentAaSamples >= 4 ? 4 : 1);
        readback = std::make_unique<FramebufferObject>(size, size, FramebufferObject::Attachment::Color);
        if (!output->isValid() || !readback->isValid())
            return failure("Could not allocate the GL output framebuffers.");
    }
    core.resize(size, size);
    core.setSceneMSAASamples(samples);
    core.getHud().detail(0);
    auto* settings = core.getRenderer();
    const auto& details = core.getConfig()->renderDetails;
    settings->setRenderFlags(RenderFlags::DefaultRenderFlags & ~RenderFlags::ShowAutoMag);
    if (!scene->atmospheres)
        settings->setRenderFlags(settings->getRenderFlags() & ~RenderFlags::ShowAtmospheres);
    if (!scene->clouds)
        settings->setRenderFlags(settings->getRenderFlags() &
                                ~(RenderFlags::ShowCloudMaps | RenderFlags::ShowCloudShadows));
    settings->setLabelMode(RenderLabels::NoLabels);
    settings->setStarStyle(StarStyle::PointSpreadFunction);
    settings->setStarColorTable(ColorTableType::SunWhite);
    settings->setStarPointRadius(details.stars.pointRadius);
    settings->setStarOptimization(details.stars.optimization);
    settings->setStarExposure(details.stars.exposure);
    settings->setStarMaxIrradiance(details.stars.maxIrradiance);
    settings->setStarDimClipFactor(details.stars.dimClipFactor);
    settings->setToneMappingMode(details.output.toneMapping);
    settings->setToneMappingExposure(details.output.toneMappingExposure);
    settings->setAmbientLightLevel(0);
    auto* simulation = core.getSimulation();
    simulation->setTime(scene->time);
    simulation->setTimeScale(0);
    simulation->setFaintestVisible(8);
    simulation->update(0);
    auto* observer = simulation->getActiveObserver();
    observer->setFOV(std::numbers::pi_v<float> / 4);
    core.setZoomFromFOV();
    if (scene->target.empty())
    {
        settings->setRenderFlags(settings->getRenderFlags() & ~RenderFlags::ShowSolarSystemObjects);
        observer->setPosition(UniversalCoord::Zero());
        observer->setOrientation(Eigen::Quaterniond::Identity());
    }
    else
    {
        auto selection = simulation->findObjectFromPath(std::string(scene->target));
        if (selection.empty())
            return failure("Missing scene target: " + std::string(scene->target));
        if (const auto* dso = selection.deepsky(); dso != nullptr)
        {
            observer->setPosition(UniversalCoord::CreateLy(dso->getPosition() +
                Eigen::Vector3d(0, 0, scene->distance * dso->getBoundingSphereRadius())));
            observer->setOrientation(Eigen::Quaterniond::Identity());
        }
        else
        {
            auto position = selection.getPosition(scene->time);
            auto sun = simulation->findObjectFromPath("Sol");
            Eigen::Vector3d direction = sun.getPosition(scene->time).offsetFromKm(position);
            direction = direction.isZero() ? Eigen::Vector3d::UnitZ().eval() : direction.normalized().eval();
            if (scene->name == "saturn")
                direction = (direction + Eigen::Vector3d(0, 0.35, 0)).normalized();
            observer->setPosition(position.offsetKm(direction * scene->distance * selection.radius()));
            if (scene->distance < 0)
                direction = -direction;
            observer->setOrientation(Eigen::Quaterniond::FromTwoVectors(direction, Eigen::Vector3d::UnitZ()));
        }
    }
    simulation->setSelection({});
    celestia::WindowMetrics metrics;
    metrics.width = metrics.height = size;
    metrics.screenDpi = 96;
    auto draw = [&]()
    {
        core.tick(0);
        if (webgpu)
            return renderer->render(metrics, error);
        if (!output->bind())
            return false;
        glViewport(0, 0, size, size);
        core.draw();
        glBindFramebuffer(GL_READ_FRAMEBUFFER, output->id());
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, readback->id());
        glBlitFramebuffer(0, 0, size, size, 0, 0, size, size, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        if (glGetError() != GL_NO_ERROR)
        {
            error = "GL rendering or output resolve failed.";
            return false;
        }
        return true;
    };
    auto complete = [&]()
    {
        if (!webgpu)
        {
            glFinish();
            return true;
        }
        bool success = false;
        auto future = context->queue().OnSubmittedWorkDone(wgpu::CallbackMode::WaitAnyOnly,
            [&](wgpu::QueueWorkDoneStatus status, wgpu::StringView message)
            {
                success = status == wgpu::QueueWorkDoneStatus::Success;
                if (!success)
                    error.assign(message.data, message.length);
            });
        if (!context->wait(future, error) || !success)
            return false;
        auto errors = context->takeErrors();
        if (!errors.empty())
        {
            error = errors.front();
            return false;
        }
        return context->healthy();
    };
    for (unsigned int frame = 0; frame < warmup; ++frame)
    {
        if (!draw() || !complete())
            return failure(error);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    std::ofstream measurements;
    if (frames > 0)
    {
        struct Completion
        {
            bool success{ false };
            std::string error;
        };
        struct PendingFrame
        {
            GLsync fence{ nullptr };
            wgpu::Future future{};
            std::shared_ptr<Completion> completion;
        };
        std::deque<PendingFrame> pending;
        auto enqueue = [&]()
        {
            PendingFrame frame;
            if (webgpu)
            {
                frame.completion = std::make_shared<Completion>();
                frame.future = context->queue().OnSubmittedWorkDone(wgpu::CallbackMode::WaitAnyOnly,
                    [result = frame.completion](wgpu::QueueWorkDoneStatus status, wgpu::StringView message)
                    {
                        result->success = status == wgpu::QueueWorkDoneStatus::Success;
                        if (!result->success && message.data != nullptr)
                            result->error.assign(message.data, message.length);
                    });
            }
            else
            {
                frame.fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
                if (frame.fence == nullptr)
                {
                    error = "Could not create the GL frame completion fence.";
                    return false;
                }
                glFlush();
            }
            pending.push_back(std::move(frame));
            return true;
        };
        auto retire = [&]()
        {
            auto frame = std::move(pending.front());
            pending.pop_front();
            if (webgpu)
            {
                if (!context->wait(frame.future, error))
                    return false;
                if (!frame.completion->success)
                {
                    error = "WebGPU pipelined frame completion failed: " + frame.completion->error;
                    return false;
                }
                auto errors = context->takeErrors();
                if (!errors.empty())
                {
                    error = errors.front();
                    return false;
                }
                return context->healthy();
            }
            auto status = glClientWaitSync(frame.fence, GL_SYNC_FLUSH_COMMANDS_BIT, 30'000'000'000);
            glDeleteSync(frame.fence);
            if (status != GL_ALREADY_SIGNALED && status != GL_CONDITION_SATISFIED)
            {
                error = "GL pipelined frame completion failed or timed out.";
                return false;
            }
            return true;
        };
        for (unsigned int frame = 1; frame < inFlight; ++frame)
            if (!draw() || !enqueue())
                return failure(error);
        measurements.open(prefix.string() + ".csv");
        if (!measurements)
            return failure("Could not create the timing CSV.");
        measurements << "frame,submit_ms,completed_ms,thread_cpu_ms\n";
        for (unsigned int frame = 0; frame < frames; ++frame)
        {
            double cpuStart = threadMilliseconds();
            if (cpuStart < 0)
                return failure("Could not read the render thread CPU clock.");
            auto start = Clock::now();
            if (!draw())
                return failure(error);
            auto submitted = Clock::now();
            if (inFlight == 1 ? !complete() : (!enqueue() || !retire()))
                return failure(error);
            auto completed = Clock::now();
            double cpuEnd = threadMilliseconds();
            if (cpuEnd < 0)
                return failure("Could not read the render thread CPU clock.");
            measurements << frame << ',' << milliseconds(start, submitted) << ','
                         << milliseconds(start, completed) << ',' << cpuEnd - cpuStart << '\n';
        }
        if (!measurements)
            return failure("Could not write the timing CSV.");
        while (!pending.empty())
            if (!retire())
                return failure(error);
    }
    if (!webgpu && !readback->bind())
        return failure("Could not bind the GL readback framebuffer.");
    if (!webgpu)
        glReadBuffer(GL_COLOR_ATTACHMENT0);
    celestia::engine::Image image(celestia::engine::PixelFormat::RGBA, size, size);
    if (!core.captureImage(image.getPixels(), std::array<int, 4>{ 0, 0, static_cast<int>(size), static_cast<int>(size) },
                            celestia::engine::PixelFormat::RGBA) ||
        !image.save(prefix.string() + ".png", ContentType::PNG))
        return failure("Could not save the capture.");
    std::ofstream metadata(prefix.string() + ".json");
    metadata << "{\n  \"backend\": " << std::quoted(argv[1]) << ",\n  \"adapter\": " << std::quoted(adapter)
             << ",\n  \"scene\": " << std::quoted(std::string(scene->name))
             << ",\n  \"linear_rendering\": " << (linearRendering ? "true" : "false")
             << ",\n  \"size\": " << size << ",\n  \"scene_samples\": " << core.getSceneMSAASamples()
             << ",\n  \"presentation_samples\": " << (details.output.presentAaSamples >= 4 ? 4 : 1)
             << ",\n  \"time\": " << std::setprecision(16) << scene->time
             << ",\n  \"fov_radians\": " << observer->getFOV()
             << ",\n  \"zoom\": " << observer->getZoom()
             << ",\n  \"render_flags\": " << static_cast<std::uint64_t>(settings->getRenderFlags())
             << ",\n  \"webgpu_dual_source_blending\": "
             << (webgpu && context->device().HasFeature(wgpu::FeatureName::DualSourceBlending) ? "true" : "false")
             << ",\n  \"texture_anisotropy\": " << std::clamp(details.textures.anisotropy, 1, 16)
             << ",\n  \"tone_mapping\": " << static_cast<int>(details.output.toneMapping)
             << ",\n  \"tone_mapping_exposure\": " << details.output.toneMappingExposure
             << ",\n  \"faintest_magnitude\": " << simulation->getFaintestVisible()
             << ",\n  \"warmup_frames\": " << warmup << ",\n  \"measured_frames\": " << frames
             << ",\n  \"frames_in_flight\": " << inFlight
             << ",\n  \"seed\": 2026,\n  \"timing\": "
             << std::quoted(inFlight == 1
                ? "Serialized offscreen frame completion including queue wait; not isolated GPU time or onscreen FPS."
                : "Steady-state offscreen frame intervals with bounded frames in flight; includes queue waits; "
                  "excludes initial pipeline fill and final drain; not input latency or onscreen FPS.")
             << ",\n  \"cpu_timing\": \"submit_ms is render-thread CPU wall time; thread_cpu_ms includes "
                "render-thread work only, not worker or driver threads; excludes capture readback and presentation\"\n}\n";
    if (!metadata)
        return failure("Could not write capture metadata.");
    std::printf("%s %s: %ux%u, %ux scene MSAA, %u measured frames; %s\n",
                argv[1], argv[3], size, size, samples, frames, prefix.string().c_str());
    return 0;
}

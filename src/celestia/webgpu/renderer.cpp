// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "renderer.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <vector>

#include <celengine/observer.h>
#include <celengine/resourcesystem.h>
#include <celengine/simulation.h>
#include <celengine/warpmesh.h>
#include <celestia/celestiacore.h>
#include <celestia/configfile.h>
#include <celestia/viewmanager.h>
#include <celimage/pixelformat.h>
#include <celrender/webgpu/blit.h>
#include <celrender/webgpu/context.h>
#include <celrender/webgpu/overlay.h>
#include <celrender/webgpu/rendertarget.h>
#include <celrender/webgpu/scene.h>
#include <celutil/gettext.h>
#include <celutil/logger.h>

namespace celestia::render::webgpu
{

struct CoreRenderer::Impl : CelestiaCore::FrameCapture
{
    bool capture(std::byte*, std::span<const int, 4>, engine::PixelFormat) const override;
    struct ViewTargets
    {
        explicit ViewTargets(Context& context) : scene(context), display(context) {}
        RenderTarget scene;
        RenderTarget display;
        bool used{ false };
    };

    Impl(Context& context, CelestiaCore& core) :
        context(context), core(core), output(context), mapping(context), presentation(context),
        scene(context, core.getGeometryManager(), core.getResourceSystem()) {}

    Context& context;
    CelestiaCore& core;
    RenderTarget output;
    TextureBlitter mapping;
    TextureBlitter presentation;
    Scene scene;
    Scene::Options options;
    Statistics statistics;
    std::unordered_map<const View*, std::unique_ptr<ViewTargets>> targets;
    OverlayRenderer* overlay{ nullptr };
    std::vector<TextureBlitter::WarpVertex> warpVertices;
    std::vector<std::uint32_t> warpIndices;
    unsigned int samples{ 0 };
    unsigned int presentationSamples{ 0 };
    int dpi{ 0 };
    float textScale{ 0 };
    bool selectionAnnotations{ true };
};

CoreRenderer::CoreRenderer(Context& context, CelestiaCore& core) : m_impl(std::make_unique<Impl>(context, core)) {}
CoreRenderer::~CoreRenderer()
{
    m_impl->core.setFrameCapture(nullptr);
    m_impl->core.getRenderer()->setTexturePreloader({});
}

bool CoreRenderer::initialize(engine::TextureResolution resolution, std::string& error,
                               std::optional<bool> linearRendering)
{
    error.clear();
    auto& impl = *m_impl;
    const auto* config = impl.core.getConfig();
    if (config == nullptr || impl.core.getSimulation() == nullptr || impl.overlay != nullptr)
    {
        error = "WebGPU core rendering requires an initialized simulation and a fresh renderer.";
        return false;
    }
    if (config->viewportEffect == "warpmesh")
    {
        auto mesh = WarpMesh::load(config->paths.warpMeshFile);
        if (mesh == nullptr)
        {
            error = "Could not load the configured WebGPU presentation warp mesh.";
            return false;
        }
        for (const auto& vertex : mesh->vertices())
            impl.warpVertices.push_back({ { vertex.x, vertex.y }, { vertex.u, vertex.v }, vertex.i });
        impl.warpIndices = mesh->indices();
    }
    impl.context.setLinearRendering(linearRendering.value_or(config->renderDetails.output.sRGB));
    auto overlay = std::make_unique<OverlayRenderer>(impl.context);
    auto* overlayPointer = overlay.get();
    impl.dpi = impl.core.getScreenDpi();
    impl.textScale = impl.core.getTextScaleFactor();
    if (!overlay->setMetrics(impl.dpi, impl.textScale, error))
        return false;
    if (!impl.core.initRenderer(std::move(overlay), resolution, impl.context.linearRendering(), std::nullopt, false) ||
        impl.core.getHud().font() == nullptr)
    {
        error = "Could not initialize the WebGPU core settings or HUD font.";
        return false;
    }
    impl.overlay = overlayPointer;
    impl.core.setFrameCapture(&impl);
    impl.core.getRenderer()->setTexturePreloader([&impl](util::TextureHandle texture, bool clampU)
    {
        std::string error;
        if (!impl.scene.preloadTexture(*impl.core.getTexturePaths(), texture,
                                       impl.core.getRenderer()->getResolution(), clampU, error))
            util::GetLogger()->error("WebGPU texture preload: {}\n", error);
    });
    const auto& fonts = config->fonts;
    auto addFont = [&](const std::filesystem::path& path)
    {
        impl.options.skyLines.labelFonts.push_back(path.is_absolute() ? path : std::filesystem::path("fonts") / path);
    };
    const auto& configured = fonts.labelFont.empty() ? fonts.mainFont : fonts.labelFont;
    if (!configured.empty())
        addFont(configured);
    const char* key = fonts.labelFont.empty() ? N_("DEFAULT_MAIN_FONT") : N_("DEFAULT_LABEL_FONT");
    const char* translated = _(key);
    addFont(translated == key ? std::filesystem::path("NotoSans-Regular.ttf,9") : translated);
    impl.options.annotations.fonts = impl.options.skyLines.labelFonts;
    impl.options.asynchronousTextures = true;
    impl.options.textureAnisotropy = std::clamp(config->renderDetails.textures.anisotropy, 1, 16);
    impl.options.externalResourceFrame = true;
    return true;
}

bool CoreRenderer::render(const WindowMetrics& metrics, std::string& error)
{
    error.clear();
    auto& impl = *m_impl;
    if (impl.overlay == nullptr || metrics.width <= 0 || metrics.height <= 0)
    {
        error = "Cannot render an uninitialized WebGPU core or an empty window.";
        return false;
    }
    auto* settings = impl.core.getRenderer();
    impl.statistics = {};
    impl.core.beginDraw();
    auto* simulation = impl.core.getSimulation();
    const auto& details = impl.core.getConfig()->renderDetails;
    const auto sceneFormat = impl.context.linearRendering()
        ? wgpu::TextureFormat::RGBA16Float : wgpu::TextureFormat::RGBA8Unorm;
    auto sceneSamples = impl.core.getSceneMSAASamples();
    auto presentationSamples = details.output.presentAaSamples >= 4 ? 4u : 1u;
    if (impl.samples != sceneSamples)
    {
        if (!impl.mapping.initialize(sceneFormat, error, sceneSamples))
            return false;
        impl.samples = sceneSamples;
    }
    if (impl.presentationSamples != presentationSamples)
    {
        bool initialized = impl.warpIndices.empty()
            ? impl.presentation.initialize(sceneFormat, error, presentationSamples)
            : impl.presentation.initializeWarped(sceneFormat, impl.warpVertices,
                                                 impl.warpIndices, error, presentationSamples);
        if (!initialized)
            return false;
        impl.presentationSamples = presentationSamples;
    }
    if (!impl.output.resize(metrics.width, metrics.height, presentationSamples, error, sceneFormat) ||
        !impl.overlay->setMetrics(metrics.screenDpi, metrics.textScaleFactor, error))
        return false;
    impl.core.setScreenDpi(metrics.screenDpi);
    impl.core.setTextScaleFactor(metrics.textScaleFactor);
    settings->setRTL(metrics.layoutDirection == LayoutDirection::RightToLeft);
    if (impl.dpi != metrics.screenDpi || impl.textScale != metrics.textScaleFactor)
    {
        settings->updateFonts();
        impl.core.getHud().updateFonts();
        impl.dpi = metrics.screenDpi;
        impl.textScale = metrics.textScaleFactor;
    }
    if (impl.core.getWindowDimension() != std::make_tuple(metrics.width, metrics.height))
        impl.core.resize(metrics.width, metrics.height);
    impl.options.distanceToScreen = static_cast<float>(impl.core.getDistanceToScreen());
    auto resources = impl.core.getResourceSystem();
    resources->beginFrame();
    resources->drainCaches();
    resources->purgeIfDue();
    DisplayMapping display;
    display.exposure = settings->getToneMappingExposure();
    switch (settings->getToneMappingMode())
    {
    case ToneMappingMode::None: display.curve = DisplayMapping::Curve::None; break;
    case ToneMappingMode::Manual: display.curve = DisplayMapping::Curve::Exponential; break;
    case ToneMappingMode::ACES: display.curve = DisplayMapping::Curve::ACES; break;
    case ToneMappingMode::Reinhard: display.curve = DisplayMapping::Curve::Reinhard; break;
    }
    if (!impl.context.linearRendering())
        display.curve = DisplayMapping::Curve::None;
    auto encoder = impl.context.device().CreateCommandEncoder();
    auto pass = impl.output.beginPass(encoder, { 0, 0, 0, 1 });
    pass.End();
    auto commands = encoder.Finish();
    impl.context.queue().Submit(1, &commands);
    for (auto& [view, targets] : impl.targets)
        targets->used = false;
    for (const auto* view : impl.core.getViewManager().views())
    {
        if (view->type != View::ViewWindow)
            continue;
        auto width = static_cast<unsigned int>(view->width * metrics.width);
        auto height = static_cast<unsigned int>(view->height * metrics.height);
        if (width == 0 || height == 0)
            continue;
        auto& targets = impl.targets[view];
        if (targets == nullptr)
            targets = std::make_unique<Impl::ViewTargets>(impl.context);
        targets->used = true;
        if (!targets->scene.resize(width, height, sceneSamples, error, sceneFormat))
            return false;
        const auto* observer = view->getObserver();
        float faintest = simulation->getFaintestVisible();
        if (util::is_set(settings->getRenderFlags(), RenderFlags::ShowAutoMag))
            settings->autoMag(faintest, observer->getZoom());
        impl.options.applyRendererSettings(*settings, faintest, simulation->getSelection(), impl.core.getRealTime());
        impl.options.annotations.showSelection &= impl.selectionAnnotations;
        if (!impl.scene.render(*observer, *simulation->getUniverse(), *impl.core.getTexturePaths(),
                               impl.options, targets->scene, error))
            return false;
        impl.statistics.bodies += impl.scene.visibleBodyCount();
        impl.statistics.stars += impl.scene.visibleStarCount();
        impl.statistics.galaxies += impl.scene.visibleGalaxyCount();
        impl.statistics.globulars += impl.scene.visibleGlobularCount();
        impl.statistics.nebulae += impl.scene.visibleNebulaCount();
        impl.statistics.orbits += impl.scene.visibleOrbitCount();
        bool direct = display.curve == DisplayMapping::Curve::None && !impl.scene.hasAnnotations();
        if (!direct)
        {
            if (!targets->display.resize(width, height, sceneSamples, error, sceneFormat))
                return false;
            auto mappingEncoder = impl.context.device().CreateCommandEncoder();
            if (!impl.mapping.encode(mappingEncoder, targets->scene.colorView(), targets->display, display, error))
                return false;
            auto mappingCommands = mappingEncoder.Finish();
            impl.context.queue().Submit(1, &mappingCommands);
            if (!impl.scene.renderAnnotations(*observer, targets->scene, targets->display, error))
                return false;
        }
        TextureBlitter::Region region{
            static_cast<unsigned int>(view->x * metrics.width),
            metrics.height - static_cast<unsigned int>(view->y * metrics.height) - height,
            width, height,
        };
        auto presentationEncoder = impl.context.device().CreateCommandEncoder();
        const auto& source = direct ? targets->scene.colorView() : targets->display.colorView();
        if (!impl.presentation.encodeRegion(presentationEncoder, source, impl.output, region, error))
            return false;
        auto presentationCommands = presentationEncoder.Finish();
        impl.context.queue().Submit(1, &presentationCommands);
    }
    std::erase_if(impl.targets, [](const auto& entry) { return !entry.second->used; });
    impl.core.getHud().setWindowSize(metrics.width, metrics.height);
    impl.core.getHud().setTextAlignment(metrics.layoutDirection);
    impl.core.renderOverlay(metrics);
    if (!impl.overlay->render(impl.output, error))
        return false;
    impl.core.endDraw();
    return true;
}

bool CoreRenderer::Impl::capture(std::byte* buffer, std::span<const int, 4> viewport,
                                 engine::PixelFormat format) const
{
    const auto [x, y, width, height] = std::array{ viewport[0], viewport[1], viewport[2], viewport[3] };
    bool rgba = format == engine::PixelFormat::RGBA || format == engine::PixelFormat::RGBA8;
    bool rgb = format == engine::PixelFormat::RGB || format == engine::PixelFormat::RGB8;
    bool bgra = format == engine::PixelFormat::BGRA || format == engine::PixelFormat::BGRA8;
    bool bgr = format == engine::PixelFormat::BGR;
    if (buffer == nullptr || (!rgba && !rgb && !bgra && !bgr) ||
        x < 0 || y < 0 || width <= 0 || height <= 0 ||
        static_cast<unsigned int>(width) > output.width() ||
        static_cast<unsigned int>(height) > output.height() ||
        static_cast<unsigned int>(x) > output.width() - width ||
        static_cast<unsigned int>(y) > output.height() - height)
        return false;
    std::string error;
    RenderTarget target(context);
    TextureBlitter blitter(context);
    if (!target.resize(output.width(), output.height(), 1, error, wgpu::TextureFormat::RGBA8UnormSrgb) ||
        !blitter.initialize(target.format(), error))
    {
        util::GetLogger()->error("WebGPU capture: {}\n", error);
        return false;
    }
    auto encoder = context.device().CreateCommandEncoder();
    DisplayMapping mapping;
    mapping.decodeSRGB = !context.linearRendering();
    if (!blitter.encode(encoder, output.colorView(), target.colorView(), mapping, error))
    {
        util::GetLogger()->error("WebGPU capture: {}\n", error);
        return false;
    }
    auto commands = encoder.Finish();
    context.queue().Submit(1, &commands);
    std::vector<std::byte> pixels;
    if (!target.readPixels(pixels, error))
    {
        util::GetLogger()->error("WebGPU capture: {}\n", error);
        return false;
    }
    std::size_t channels = rgba || bgra ? 4 : 3;
    for (int row = 0; row < height; ++row)
    {
        const auto* source = pixels.data() +
            ((output.height() - y - height + row) * output.width() + x) * 4;
        auto* destination = buffer + row * static_cast<std::size_t>(width) * channels;
        if (rgba)
            std::memcpy(destination, source, static_cast<std::size_t>(width) * 4);
        else
            for (int column = 0; column < width; ++column)
            {
                destination[column * channels] = source[column * 4 + (bgr || bgra ? 2 : 0)];
                destination[column * channels + 1] = source[column * 4 + 1];
                destination[column * channels + 2] = source[column * 4 + (bgr || bgra ? 0 : 2)];
                if (bgra)
                    destination[column * channels + 3] = source[column * 4 + 3];
            }
    }
    return true;
}

const RenderTarget& CoreRenderer::output() const { return m_impl->output; }
DisplayMapping CoreRenderer::outputMapping() const
{
    DisplayMapping mapping;
    mapping.decodeSRGB = !m_impl->context.linearRendering();
    return mapping;
}
const CoreRenderer::Statistics& CoreRenderer::statistics() const { return m_impl->statistics; }
void CoreRenderer::setSelectionAnnotationsEnabled(bool enabled) { m_impl->selectionAnnotations = enabled; }

} // namespace celestia::render::webgpu

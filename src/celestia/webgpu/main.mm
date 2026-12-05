// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#import <Cocoa/Cocoa.h>
#import <QuartzCore/CAMetalLayer.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <numbers>
#include <string>
#include <string_view>

#include <Eigen/Geometry>

#include <celengine/body.h>
#include <celengine/axisarrow.h>
#include <celengine/planetgrid.h>
#include <celengine/visibleregion.h>
#include <celengine/deepskyobj.h>
#include <celengine/observer.h>
#include <celengine/simulation.h>
#include <celengine/star.h>
#include <celengine/stardb.h>
#include <celengine/universe.h>
#include <celestia/celestiacore.h>
#include <celestia/configfile.h>
#include <celestia/webgpu/renderer.h>
#include <celrender/webgpu/context.h>
#include <celrender/webgpu/rendertarget.h>
#include <celrender/webgpu/surface.h>

namespace gpu = celestia::render::webgpu;

namespace
{

class PreviewAlerter final : public CelestiaCore::Alerter
{
public:
    void fatalError(const std::string& message) override
    {
        std::fprintf(stderr, "Celestia: %s\n", message.c_str());
    }
};

}

@interface CelestiaWebGpuView : NSView
{
    std::unique_ptr<CelestiaCore> _core;
    std::unique_ptr<gpu::Context> _context;
    std::unique_ptr<gpu::Surface> _surface;
    std::unique_ptr<gpu::CoreRenderer> _renderer;
    double _lastFrameTime;
    const Body* _body;
    std::string _targetName;
    NSTimer* _timer;
    std::string _failure;
    bool _showSelection;
    NSPoint _lastMousePosition;
}
- (BOOL)initializeRenderer:(std::unique_ptr<CelestiaCore>)core target:(const std::string&)target;
- (BOOL)focusTarget:(const std::string&)target;
- (void)renderFrame;
- (void)reportFailure;
- (const std::string&)rendererError;
@end

@implementation CelestiaWebGpuView

- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent*)event
{
    (void)event;
    return YES;
}

- (BOOL)initializeRenderer:(std::unique_ptr<CelestiaCore>)core target:(const std::string&)target
{
    _core = std::move(core);
    _context = gpu::Context::create({}, _failure);
    if (_context == nullptr)
        return NO;
    self.wantsLayer = YES;
    CAMetalLayer* metal = [CAMetalLayer layer];
    metal.contentsScale = self.window.backingScaleFactor;
    self.layer = metal;
    wgpu::SurfaceSourceMetalLayer source;
    source.layer = (__bridge void*)metal;
    wgpu::SurfaceDescriptor descriptor;
    descriptor.nextInChain = &source;
    _surface = std::make_unique<gpu::Surface>(*_context);
    if (!_surface->initialize(descriptor, _failure))
        return NO;
    _core->setScreenDpi(static_cast<int>(std::lround(96 * self.window.backingScaleFactor)));
    _renderer = std::make_unique<gpu::CoreRenderer>(*_context, *_core);
    if (!_renderer->initialize(celestia::engine::TextureResolution::medres, _failure))
        return NO;
    _core->setSceneMSAASamples(4);
    NSSize initialSize = [self convertRectToBacking:self.bounds].size;
    _core->resize(std::max(1, static_cast<int>(std::lround(initialSize.width))),
                  std::max(1, static_cast<int>(std::lround(initialSize.height))));
    auto* settings = _core->getRenderer();
    const auto& details = _core->getConfig()->renderDetails;
    settings->setStarPointRadius(details.stars.pointRadius);
    settings->setStarOptimization(details.stars.optimization);
    settings->setStarExposure(details.stars.exposure);
    settings->setStarMaxIrradiance(details.stars.maxIrradiance);
    settings->setStarDimClipFactor(details.stars.dimClipFactor);
    settings->setToneMappingExposure(details.output.toneMappingExposure);
    settings->setStarStyle(StarStyle::PointSpreadFunction);
    settings->setStarColorTable(ColorTableType::SunWhite);
    settings->setAmbientLightLevel(0);
    settings->setRenderFlags(RenderFlags::ShowStars | RenderFlags::ShowSolarSystemObjects |
        RenderFlags::ShowPlanetRings | RenderFlags::ShowAtmospheres | RenderFlags::ShowCloudMaps |
        RenderFlags::ShowNightMaps | RenderFlags::ShowCloudShadows | RenderFlags::ShowRingShadows |
        RenderFlags::ShowEclipseShadows | RenderFlags::ShowCometTails | RenderFlags::ShowGalaxies |
        RenderFlags::ShowGlobulars | RenderFlags::ShowNebulae | RenderFlags::ShowMarkers);
    settings->setLabelMode(RenderLabels::PlanetLabels | RenderLabels::MoonLabels);
    _showSelection = true;
    _core->getSimulation()->getActiveObserver()->setFOV(std::numbers::pi_v<float> / 4.0f);
    _core->setZoomFromFOV();
    _core->getSimulation()->setFaintestVisible(8);
    _core->getSimulation()->setTime(2451545.0);
    _core->getSimulation()->setTimeScale(0);
    _core->getSimulation()->update(0.0);
    if (![self focusTarget:target])
        return NO;
    _lastFrameTime = NSProcessInfo.processInfo.systemUptime;
    std::fprintf(stdout, "WebGPU adapter: %s\n", _context->adapterName().c_str());
    __weak CelestiaWebGpuView* weakSelf = self;
    _timer = [NSTimer scheduledTimerWithTimeInterval:1.0 / 60.0 repeats:YES
                                             block:^(NSTimer*)
    {
        [weakSelf renderFrame];
    }];
    return YES;
}

- (BOOL)focusTarget:(const std::string&)target
{
    auto* simulation = _core->getSimulation();
    auto* observer = simulation->getActiveObserver();
    auto selection = simulation->getUniverse()->findPath(target, {});
    simulation->setSelection(selection);
    _body = selection.body();
    auto* settings = _core->getRenderer();
    auto flags = settings->getRenderFlags() & ~RenderFlags::ShowSolarSystemObjects;
    if (_body != nullptr)
        flags |= RenderFlags::ShowSolarSystemObjects;
    settings->setRenderFlags(flags);
    _targetName = target.empty() ? "stars only" : target;
    if (target.empty())
    {
        observer->setPosition(UniversalCoord::Zero());
        observer->setOrientation(Eigen::Quaterniond::Identity());
        return YES;
    }
    if (const auto* dso = selection.deepsky(); dso != nullptr)
    {
        double radius = dso->getBoundingSphereRadius();
        observer->setPosition(UniversalCoord::CreateLy(dso->getPosition() + Eigen::Vector3d(0, 0, 4 * radius)));
        observer->setOrientation(Eigen::Quaterniond::Identity());
    }
    else if (_body != nullptr)
    {
        if (_body->getSystem() == nullptr || _body->getSystem()->getStar() == nullptr)
        {
            _failure = "Could not resolve a planet with a host star: " + target;
            return NO;
        }
        auto position = _body->getPosition(observer->getTime());
        Eigen::Vector3d direction = _body->getSystem()->getStar()->getPosition(observer->getTime())
            .offsetFromKm(position).normalized();
        observer->setPosition(position.offsetKm(direction * (4.0 * _body->getRadius())));
        observer->setOrientation(Eigen::Quaterniond::FromTwoVectors(direction, Eigen::Vector3d::UnitZ()));
    }
    else
    {
        _failure = "Could not resolve a planet or deep-sky target: " + target;
        return NO;
    }
    return YES;
}

- (void)renderFrame
{
    if (_context == nullptr || !_failure.empty() || !self.window.visible)
        return;
    NSSize size = [self convertRectToBacking:self.bounds].size;
    auto width = static_cast<std::uint32_t>(std::max(0.0, std::round(size.width)));
    auto height = static_cast<std::uint32_t>(std::max(0.0, std::round(size.height)));
    if (width == 0 || height == 0)
    {
        _surface->resize(0, 0, _failure);
        return;
    }
    if (width != _surface->width() || height != _surface->height())
    {
        self.layer.contentsScale = self.window.backingScaleFactor;
        if (!_surface->resize(width, height, _failure))
        {
            [self reportFailure];
            return;
        }
    }
    double now = NSProcessInfo.processInfo.systemUptime;
    _core->tick(now - _lastFrameTime);
    _lastFrameTime = now;
    celestia::WindowMetrics metrics;
    metrics.width = static_cast<int>(width);
    metrics.height = static_cast<int>(height);
    metrics.screenDpi = static_cast<int>(std::lround(96 * self.window.backingScaleFactor));
    metrics.textScaleFactor = _core->getTextScaleFactor();
    metrics.layoutDirection = _core->getLayoutDirection();
    if (!_renderer->render(metrics, _failure) ||
        _surface->present(_renderer->output().colorView(), _renderer->outputMapping(), _failure) ==
            gpu::Surface::PresentResult::Error)
    {
        [self reportFailure];
        return;
    }
    const auto& statistics = _renderer->statistics();
    self.window.title = [NSString stringWithFormat:
        @"Celestia WebGPU Preview - %s - %zu bodies, %zu stars, %zu galaxies, %zu globulars, %zu nebulae, %zu orbits",
        _targetName.c_str(),
        statistics.bodies, statistics.stars, statistics.galaxies,
        statistics.globulars, statistics.nebulae, statistics.orbits];
}

- (void)reportFailure
{
    [_timer invalidate];
    std::fprintf(stderr, "Celestia WebGPU: %s\n", _failure.c_str());
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = @"WebGPU rendering failed";
    alert.informativeText = [NSString stringWithUTF8String:_failure.c_str()];
    [alert runModal];
}

- (const std::string&)rendererError { return _failure; }

- (void)mouseDown:(NSEvent*)event
{
    _lastMousePosition = [self convertPoint:event.locationInWindow fromView:nil];
}

- (void)mouseDragged:(NSEvent*)event
{
    NSPoint position = [self convertPoint:event.locationInWindow fromView:nil];
    float dx = static_cast<float>(position.x - _lastMousePosition.x);
    float dy = static_cast<float>(_lastMousePosition.y - position.y);
    _lastMousePosition = position;
    auto* observer = _core->getSimulation()->getActiveObserver();
    float scale = observer->getFOV() / static_cast<float>(std::max(1.0, self.bounds.size.height));
    Eigen::Quaternionf rotation =
        Eigen::AngleAxisf(dy * scale, Eigen::Vector3f::UnitX()) *
        Eigen::AngleAxisf(dx * scale, Eigen::Vector3f::UnitY());
    observer->setOrientation((rotation * observer->getOrientationf()).normalized());
}

- (void)scrollWheel:(NSEvent*)event
{
    auto* observer = _core->getSimulation()->getActiveObserver();
    float fov = observer->getFOV() * std::exp(static_cast<float>(event.scrollingDeltaY) * 0.01f);
    observer->setFOV(std::clamp(fov, 0.001f, std::numbers::pi_v<float> * 0.9f));
    _core->setZoomFromFOV();
}

- (void)keyDown:(NSEvent*)event
{
    NSString* characters = event.characters;
    auto* settings = _core->getRenderer();
    auto toggleFlag = [settings](RenderFlags flag) { settings->setRenderFlags(settings->getRenderFlags() ^ flag); };
    auto toggleLabels = [settings](RenderLabels labels) { settings->setLabelMode(settings->getLabelMode() ^ labels); };
    if (characters.length == 1)
    {
        switch ([characters characterAtIndex:0])
        {
        case NSHomeFunctionKey:
        case NSEndFunctionKey:
            if (_body != nullptr)
            {
                auto* observer = _core->getSimulation()->getActiveObserver();
                auto center = _body->getPosition(observer->getTime());
                Eigen::Vector3d offset = observer->getPosition().offsetFromKm(center);
                double scale = [characters characterAtIndex:0] == NSHomeFunctionKey ? 0.5 : 2;
                observer->setPosition(center.offsetKm(offset * scale));
            }
            return;
        case '/':
            toggleFlag(RenderFlags::ShowDiagrams);
            return;
        case ';':
            toggleFlag(RenderFlags::ShowCelestialSphere);
            return;
        case 'o':
            toggleFlag(RenderFlags::ShowOrbits);
            return;
        case 'v':
            _core->getHud().detail(_core->getHud().detail() + 1);
            return;
        case 'l':
            toggleLabels(RenderLabels::PlanetLabels | RenderLabels::MoonLabels);
            return;
        case 'n':
            toggleLabels(RenderLabels::StarLabels | RenderLabels::GalaxyLabels |
                RenderLabels::GlobularLabels | RenderLabels::NebulaLabels | RenderLabels::OpenClusterLabels);
            return;
        case 'c':
            _showSelection = !_showSelection;
            _renderer->setSelectionAnnotationsEnabled(_showSelection);
            return;
        case 'p':
            toggleLabels(RenderLabels::LocationLabels);
            return;
        case 'g':
        case 'a':
        case 't':
        {
            auto* body = _core->getSimulation()->getSelection().body();
            if (body == nullptr)
                return;
            std::unique_ptr<ReferenceMark> mark;
            auto key = [characters characterAtIndex:0];
            if (key == 'g')
                mark = std::make_unique<PlanetographicGrid>(*body);
            else if (key == 'a')
                mark = std::make_unique<BodyAxisArrows>(*body);
            else
            {
                auto* system = body->getSystem();
                if (system == nullptr || system->getStar() == nullptr)
                    return;
                mark = std::make_unique<VisibleRegion>(*body, Selection(system->getStar()));
            }
            auto* features = GetBodyFeaturesManager();
            if (features->findReferenceMark(body, mark->getTag()) != nullptr)
                features->removeReferenceMark(body, mark->getTag());
            else
                features->addReferenceMark(body, std::move(mark));
            return;
        }
        case 'm':
        {
            auto* simulation = _core->getSimulation();
            auto selection = simulation->getSelection();
            if (!selection.empty())
            {
                auto* universe = simulation->getUniverse();
                if (universe->isMarked(selection, 1))
                    universe->unmarkObject(selection, 1);
                else
                    universe->markObject(selection,
                        celestia::engine::MarkerRepresentation(celestia::engine::MarkerSymbol::Diamond,
                                                              16, Color(0.0f, 1.0f, 0.0f), "Marked"), 1);
            }
            return;
        }
        case 'u':
            toggleFlag(RenderFlags::ShowGalaxies);
            return;
        case 'U':
            toggleFlag(RenderFlags::ShowGlobulars);
            return;
        case '^':
            toggleFlag(RenderFlags::ShowNebulae);
            return;
        case '1':
        case '2':
        case '3':
        {
            std::string target = [characters characterAtIndex:0] == '1' ? "Sol/Earth" :
                [characters characterAtIndex:0] == '2' ? "M 31" : "M 13";
            if (![self focusTarget:target])
                [self reportFailure];
            return;
        }
        case 2: // Ctrl+B, matching the production constellation-boundary shortcut.
            toggleFlag(RenderFlags::ShowBoundaries);
            return;
        }
    }
    [super keyDown:event];
}

- (void)dealloc
{
    [_timer invalidate];
    _renderer.reset();
    _core.reset();
}

@end

@interface CelestiaWebGpuDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate>
@property(strong) NSWindow* window;
@end

@implementation CelestiaWebGpuDelegate
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)application
{
    (void)application;
    return YES;
}
@end

int main(int argc, const char* argv[])
{
    std::filesystem::path directory{ WEBGPU_PREVIEW_DATA_DIR };
    std::filesystem::path config;
    std::string target = "Sol/Earth";
    for (int i = 1; i < argc; ++i)
    {
        std::string_view argument(argv[i]);
        if ((argument == "--dir" || argument == "--conf" || argument == "--target") && i + 1 < argc)
        {
            if (argument == "--dir")
                directory = argv[++i];
            else if (argument == "--conf")
                config = std::filesystem::absolute(argv[++i]);
            else
                target = argv[++i];
        }
        else if (argument == "--stars-only")
        {
            target.clear();
        }
        else
        {
            std::fprintf(stderr, "Usage: %s [--dir data-directory] [--conf config-file] "
                         "[--target body-or-deep-sky-path | --stars-only]\n", argv[0]);
            return 1;
        }
    }
    if (!directory.empty())
    {
        std::error_code error;
        std::filesystem::current_path(directory, error);
        if (error)
        {
            std::fprintf(stderr, "Could not open data directory: %s\n", error.message().c_str());
            return 1;
        }
    }
    @autoreleasepool
    {
        NSApplication* application = [NSApplication sharedApplication];
        [application setActivationPolicy:NSApplicationActivationPolicyRegular];
        CelestiaWebGpuDelegate* delegate = [[CelestiaWebGpuDelegate alloc] init];
        application.delegate = delegate;
        delegate.window = [[NSWindow alloc]
            initWithContentRect:NSMakeRect(0, 0, 960, 600)
            styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                      NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
            backing:NSBackingStoreBuffered defer:NO];
        delegate.window.title = @"Celestia WebGPU Preview";
        delegate.window.delegate = delegate;
        CelestiaWebGpuView* view = [[CelestiaWebGpuView alloc] initWithFrame:delegate.window.contentView.bounds];
        view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        delegate.window.contentView = view;
        PreviewAlerter alerter;
        auto core = std::make_unique<CelestiaCore>();
        core->setAlerter(&alerter);
        if (!core->initSimulation(config, {}, {}) ||
            ![view initializeRenderer:std::move(core) target:target])
        {
            std::fprintf(stderr, "Could not initialize the Celestia WebGPU preview: %s\n",
                         [view rendererError].c_str());
            return 1;
        }
        [delegate.window center];
        [delegate.window makeKeyAndOrderFront:nil];
        [delegate.window makeFirstResponder:view];
        [application run];
    }
    return 0;
}

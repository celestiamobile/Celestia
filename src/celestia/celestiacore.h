// celestiacore.h
//
// Copyright (C) 2001-2009, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <config.h>

#include <bitset>
#include <cstddef>
#include <fstream>
#include <locale>
#include <string>
#include <functional>
#include <span>
#include <string_view>
#include <tuple>
#include <optional>
#include <utility>
#include <vector>
#include <celestia/luatouchregion.h>
#include <celutil/filetype.h>
#include <celutil/timer.h>
#include <celengine/solarsys.h>
#include <celengine/overlay.h>
#include <celengine/texture.h>
#include <celengine/universe.h>
#include <celengine/render.h>
#include <celengine/simulation.h>
#include <celengine/imageoverlay.h>
#ifdef USE_FFMPEG
#include <celengine/videooverlay.h>
#endif
#include <celengine/viewporteffect.h>
#include <celimage/pixelformat.h>
#include <celutil/flag.h>
#include <celutil/tee.h>
#include "configfile.h"
#include "favorites.h"
#include "destination.h"
#include "hud.h"
#include "moviecapture.h"
#include "timeinfo.h"
#include "view.h"
#include "windowmetrics.h"
#ifdef CELX
#include <celscript/lua/celx.h>
#include <celscript/lua/luascript.h>
#endif
#include <celscript/common/httprequest.h>
#include <celscript/common/textrequest.h>
#include <celscript/common/script.h>
#include <celscript/common/scriptrunner.h>
#include <celscript/legacy/legacyscript.h>
#include <celscript/common/scriptmaps.h>

class Console;
class ProgressNotifier;

namespace celestia
{
namespace engine
{
class GeometryManager;
class GeometryPaths;
class ResourceSystem;
class TexturePaths;
}

namespace ttf
{
class TextureFont;
}

class TextPrintPosition;
class ViewManager;
#ifdef USE_MINIAUDIO
class AudioSession;
#endif
}

class CelestiaCore // : public Watchable<CelestiaCore>
{
public:
    enum
    {
        LeftButton   = 0x01,
        MiddleButton = 0x02,
        RightButton  = 0x04,
        ShiftKey     = 0x08,
        ControlKey   = 0x10,
#ifdef __APPLE__
        AltKey       = 0x20,
#endif
        Touch        = 0x40,
    };

    enum CursorShape
    {
        ArrowCursor         = 0,
        UpArrowCursor       = 1,
        CrossCursor         = 2,
        InvertedCrossCursor = 3,
        WaitCursor          = 4,
        BusyCursor          = 5,
        IbeamCursor         = 6,
        SizeVerCursor       = 7,
        SizeHorCursor       = 8,
        SizeBDiagCursor     = 9,
        SizeFDiagCursor     = 10,
        SizeAllCursor       = 11,
        SplitVCursor        = 12,
        SplitHCursor        = 13,
        PointingHandCursor  = 14,
        ForbiddenCursor     = 15,
        WhatsThisCursor     = 16,
    };

    enum class JoyAxis
    {
        X           = 0,
        Y           = 1,
        Z           = 2,
        RX          = 3,
        RY          = 4,
        RZ          = 5,
    };

    enum
    {
        JoyButton1          = 0,
        JoyButton2          = 1,
        JoyButton3          = 2,
        JoyButton4          = 3,
        JoyButton5          = 4,
        JoyButton6          = 5,
        JoyButton7          = 6,
        JoyButton8          = 7,
        JoyButton9          = 8,
        JoyButton10         = 9,
        JoyButtonCount      = 10,
    };

    enum
    {
        Key_Left            =  1,
        Key_Right           =  2,
        Key_Up              =  3,
        Key_Down            =  4,
        Key_Home            =  5,
        Key_End             =  6,
        Key_PageUp          =  7,
        Key_PageDown        =  8,
        Key_Insert          =  9,
        Key_Delete          = 10,
        Key_F1              = 11,
        Key_F2              = 12,
        Key_F3              = 13,
        Key_F4              = 14,
        Key_F5              = 15,
        Key_F6              = 16,
        Key_F7              = 17,
        Key_F8              = 18,
        Key_F9              = 19,
        Key_F10             = 20,
        Key_F11             = 21,
        Key_F12             = 22,
        Key_NumPadDecimal   = 23,
        Key_NumPad0         = 24,
        Key_NumPad1         = 25,
        Key_NumPad2         = 26,
        Key_NumPad3         = 27,
        Key_NumPad4         = 28,
        Key_NumPad5         = 29,
        Key_NumPad6         = 30,
        Key_NumPad7         = 31,
        Key_NumPad8         = 32,
        Key_NumPad9         = 33,
        Key_BackTab         = 127,
        KeyCount            = 128,
    };

    enum class ScriptSystemAccessPolicy
    {
        Ask         = 0,
        Allow       = 1,
        Deny        = 2,
    };

    enum class ScriptRunMode
    {
        Replace,
        Concurrent,
        Default,
    };

    enum class InteractionFlags : unsigned int
    {
        None                = 0x0,
        ReverseWheel        = 0x1,
        RayBasedDragging    = 0x2,
        FocusZooming        = 0x4,
        InteractionInertia  = 0x8,
    };

    enum class InteractionPhase { Begin = 0, Update = 1, End = 2, Cancel = 3 };
    // Input timestamps are monotonic seconds in one clock per gesture.
    // inputAge includes the elapsed time waiting for the render thread.
    void interactionUpdate(InteractionPhase phase, double timestamp = 0.0, double inputAge = 0.0);

    CelestiaCore();
    ~CelestiaCore();

    void setFontProvider(std::shared_ptr<celestia::font::Provider> provider);

    static constexpr int apiVersion() noexcept { return CELESTIA_API_VERSION; }
    static void initLocale();
    // Startup hooks can load GPU resources. Supply a GL-compatible device on
    // the first initialization, or omit it to use the current GL context.
    bool initSimulation(const std::filesystem::path& configFileName = std::filesystem::path(),
                        const std::vector<std::filesystem::path>& extrasDirs = {},
                        const std::vector<std::filesystem::path>& luaHooks = {},
                        ProgressNotifier* progressNotifier = nullptr,
                        bool meshLod = false,
                        std::shared_ptr<celestia::gpu::Device> device = {});
    bool initRenderer(celestia::engine::TextureResolution,
                      std::optional<unsigned int> aaSamples = std::nullopt,
                      bool useMesaPackInvert = true);
    unsigned int getSceneMSAASamples() const;
    unsigned int getMaxSceneMSAASamples() const;
    // Applied on the next draw; no current GL context is required.
    void setSceneMSAASamples(unsigned int samples);
    void start(double t);
    void start();
    void getLightTravelDelay(double distanceKm, int&, int&, float&);
    void setLightTravelDelay(double distanceKm);

    // URL handling
    void setStartURL(const std::string& url);
    bool goToUrl(std::string_view urlStr);

    // event processing methods
    void charEntered(const char*, int modifiers = 0);
    void charEntered(char, int modifiers = 0);
    void keyDown(int key, int modifiers = 0);
    void keyUp(int key, int modifiers = 0);
    void mouseWheel(float, int);
    void mouseButtonDown(float, float, int);
    void mouseButtonUp(float, float, int);
    void mouseButtonCancel(float, float, int);
    void mouseMove(float, float, int);
    void mouseMove(float, float);
    bool touchDown(int id, float x, float y);
    bool touchMove(int id, float x, float y);
    bool touchUp(int id, float x, float y, bool cancelled = false);
    using LuaTouchRegion = celestia::LuaTouchRegion;
    using LuaTouchRegionsChangedHandler = std::function<void(std::vector<LuaTouchRegion>)>;
    void setLuaTouchRegionsChangedHandler(LuaTouchRegionsChangedHandler handler);
    void setLuaTouchRegions(const void* owner, std::vector<LuaTouchRegion> regions);
    void setLuaTouchOwner(int id, const void* owner);
    bool isLuaTouchOwnedBy(int id, const void* owner) const;
    void cancelActiveLuaTouches(const void* owner, const std::function<bool(int, float, float)>& cancelFn);
    void clearLuaTouchRegions();
    bool hasLuaTouchRegionAt(float x, float y) const;
    void joystickAxis(JoyAxis axis, float amount);
    void joystickButton(int button, bool down);
    void pinchUpdate(float focusX, float focusY, float scale, bool zoomFOV);
    // Rotation is measured in clockwise radians.
    void rotateUpdate(float focusX, float focusY, float rotation, bool orbit);
    void panUpdate(float focusX, float focusY, float dx, float dy, bool orbit, bool begin);
    void resize(int w, int h);
    // Preserve scene depth in depth-equipped outputs even without annotations.
    void setSceneDepthRequired(bool required);
    void setPhysicalSize(int w, int h);
    Eigen::Vector3f pickView(const Eigen::Vector3f);
    std::string messageText() const;
    void enableHudMessages(bool enabled);
    void enableHudOverlayImage(bool enabled);
    void pinchUpdate(const Eigen::Vector3f&, float scale);
    void touchDown(const Eigen::Vector3f&);
    void touchMove(const Eigen::Vector3f&, const Eigen::Vector3f&, const Eigen::Vector3f&);
    void touchUp(const Eigen::Vector3f&);
    void draw();
    void draw(celestia::View*);
    // Resize to the target's pixel extent. Immediate backends leave it bound.
    void draw(const celestia::gpu::FrameTarget&);
    void draw(celestia::View*, const celestia::gpu::FrameTarget&);
    void tick();
    // Tick with elapsed time in seconds after last update, useful when
    // app provides a presentation time for the next frame to render
    void tick(double dt);

    Simulation* getSimulation() const;
    Renderer* getRenderer() const;
    void showText(std::string_view s,
                  int horig = 0, int vorig = 0,
                  int hoff = 0, int voff = 0,
                  double duration = 1.0e9);
    void showTextAtPixel(std::string_view s,
                         int x = 0, int y = 0,
                         double duration = 1.0e9);
    int getTextWidth(std::string_view) const;

    void readFavoritesFile();
    void writeFavoritesFile();
    void activateFavorite(FavoritesEntry&);
    void addFavorite(const std::string&, const std::string&, FavoritesList::iterator* iter=nullptr);
    void addFavoriteFolder(const std::string&, FavoritesList::iterator* iter=nullptr);
    FavoritesList* getFavorites();

    bool viewUpdateRequired() const;

    std::span<const Destination> getDestinations() const;

    int getTimeZoneBias() const;
    void setTimeZoneBias(int);
    std::string getTimeZoneName() const;
    void setTimeZoneName(const std::string&);
    void setTextEnterMode(celestia::Hud::TextEnterMode);
    void updateScriptKeyboardInput(std::optional<bool> request = std::nullopt);
    std::weak_ptr<const bool> acquireScriptKeyboardCapture();
    celestia::Hud::TextEnterMode getTextEnterMode() const;

    void initMovieCapture(MovieCapture*);
    void recordBegin();
    void recordPause();
    void recordEnd();
    bool isCaptureActive();
    bool isRecording();

    void runScript(const std::filesystem::path& filename, ScriptRunMode mode = ScriptRunMode::Default, bool i18n = true);
    void cancelScript();

    int getHudDetail();
    void setHudDetail(int);
    const Color& getTextColor() const;
    void setTextColor(const Color&);
    celestia::astro::Date::Format getDateFormat() const;
    const celestia::Hud& getHud() const { return *hud; }
    void setDateFormat(celestia::astro::Date::Format format);
    celestia::HudElements getOverlayElements() const;
    void setOverlayElements(celestia::HudElements);

    void setFaintest(float);
    void setFaintestAutoMag();

    std::vector<Observer*> getObservers() const;
    celestia::View* getViewByObserver(const Observer*) const;
    void splitView(celestia::View::Type type, celestia::View* av = nullptr, float splitPos = 0.5f);
    void singleView(const celestia::View* av = nullptr);
    void deleteView(celestia::View* v = nullptr);
    void setActiveView(const celestia::View* v = nullptr);
    bool getFramesVisible() const;
    void setFramesVisible(bool);
    bool getActiveFrameVisible() const;
    void setActiveFrameVisible(bool);
    bool getLightDelayActive() const;
    void setLightDelayActive(bool);
    bool getAltAzimuthMode() const;
    void setAltAzimuthMode(bool);
    int getScreenDpi() const;
    void setScreenDpi(int);
    void setTextScaleFactor(float);
    float getTextScaleFactor() const;
    void setPickTolerance(float);
    int getDistanceToScreen() const;
    void setDistanceToScreen(int);
    void setSafeAreaInsets(int left, int top, int right, int bottom);
    std::tuple<int, int, int, int> getSafeAreaInsets() const;  // left, top, right, bottom
    std::tuple<int, int> getWindowDimension() const;
    void setAccelerationCoefficient(float);
    void setDecelerationCoefficient(float);

    InteractionFlags getInteractionFlags() const;
    void setInteractionFlags(InteractionFlags);

    celestia::engine::ObserverFlags getObserverFlags() const;
    void setObserverFlags(celestia::engine::ObserverFlags);

    void setFOVFromZoom();
    void setZoomFromFOV();

    void flash(const std::string&, double duration = 1.0);

    const CelestiaConfig* getConfig() const;

    void setLogFile(const std::filesystem::path&);

    class Alerter
    {
    public:
        virtual ~Alerter() {};
        virtual void fatalError(const std::string&) = 0;
    };

    void setAlerter(Alerter*);
    Alerter* getAlerter() const;

    class CursorHandler
    {
    public:
        virtual ~CursorHandler() {};
        virtual void setCursorShape(CursorShape) = 0;
        virtual CursorShape getCursorShape() const = 0;
        virtual bool warpsCursor() const = 0;
    };

    void setCursorHandler(CursorHandler*);
    CursorHandler* getCursorHandler() const;

    class ContextMenuHandler
    {
    public:
        virtual ~ContextMenuHandler() = default;
        virtual void requestContextMenu(float, float, Selection) = 0;
    };

    void setContextMenuHandler(ContextMenuHandler*);
    ContextMenuHandler* getContextMenuHandler() const;

    bool setHudFont(const std::filesystem::path& fontPath, unsigned int collectionIndex, float fontSize);
    bool setHudTitleFont(const std::filesystem::path& fontPath, unsigned int collectionIndex, float fontSize);
    bool setRendererFont(const std::filesystem::path& fontPath, unsigned int collectionIndex, float fontSize, Renderer::FontStyle fontStyle);

    void toggleReferenceMark(const std::string& refMark, Selection sel = Selection());
    bool referenceMarkEnabled(const std::string& refMark, Selection sel = Selection()) const;

    void fatalError(const std::string&, bool visual = true);

    // Append an overlay image. Each call adds another image without
    // displacing existing ones; expired images are pruned automatically.
    // Returns the freshly-assigned image id (0 means the image was null).
    ImageOverlay::Id addScriptImage(std::unique_ptr<ImageOverlay>&&);
    // Remove a specific overlay image by id. Returns true when an image
    // was actually removed.
    bool removeScriptImage(ImageOverlay::Id);
    bool setImageOverlaySize(ImageOverlay::Id, float width, float height) const;
    bool setImageOverlayOffset(ImageOverlay::Id, float x, float y) const;
    // Remove every currently-displayed overlay image.
    void clearScriptImages();

#ifdef USE_FFMPEG
    VideoOverlay::Id addVideoOverlay(std::unique_ptr<VideoOverlay>&&);
    void retainVideoTexture(const std::shared_ptr<VideoOverlay>& video)
    { hud->overlayManager().retainVideoTexture(video); }
    bool removeVideoOverlay(VideoOverlay::Id);
    bool seekVideoOverlay(VideoOverlay::Id, double seconds) const;
    bool pauseVideoOverlay(VideoOverlay::Id) const;
    bool resumeVideoOverlay(VideoOverlay::Id) const;
    bool setVideoOverlaySize(VideoOverlay::Id, float width, float height) const;
    bool setVideoOverlayOffset(VideoOverlay::Id, float x, float y) const;
    void clearVideoOverlays();
#endif

    std::string_view getTypedText() const;
    void setTypedText(const char *);

    void setScriptHook(std::unique_ptr<celestia::scripts::IScriptHook> &&hook)
    {
        cancelActiveLuaTouches(nullptr, [this](int id, float x, float y) {
            return m_scriptHook != nullptr && m_scriptHook->call("touchup", x, y, id, true);
        });
        m_scriptHook = std::move(hook);
        clearLuaTouchRegions();
    }
    celestia::scripts::ScriptMaps& scriptMaps() { return m_scriptMaps; }

    void getCaptureInfo(std::span<int, 4> viewport, celestia::engine::PixelFormat& format) const;
    bool captureImage(std::byte* buffer, std::span<const int, 4> viewport, celestia::engine::PixelFormat format) const;
    bool saveScreenShot(const std::filesystem::path&, ContentType = ContentType::Unknown) const;

    void loadAsterismsFile(const std::filesystem::path &path);

#ifdef USE_MINIAUDIO
    bool isPlayingAudio(int channel) const;
    bool playAudio(int channel, const std::filesystem::path& path, double startTime, float volume, float pan, bool loop, bool nopause);
    bool resumeAudio(int channel);
    void pauseAudio(int channel);
    void stopAudio(int channel);
    bool seekAudio(int channel, double time);
    void setAudioVolume(int channel, float volume);
    void setAudioPan(int channel, float pan);
    void setAudioLoop(int channel, bool loop);
    void setAudioNoPause(int channel, bool nopause);

    void pauseAudioIfNeeded();
    void resumeAudioIfNeeded();
#endif

    void setMeasurementSystem(celestia::MeasurementSystem);
    celestia::MeasurementSystem getMeasurementSystem() const;
    void setTemperatureScale(celestia::TemperatureScale);
    celestia::TemperatureScale getTemperatureScale() const;

    ScriptSystemAccessPolicy getScriptSystemAccessPolicy() const;
    void setScriptSystemAccessPolicy(ScriptSystemAccessPolicy);

    ScriptRunMode getScriptRunMode() const;
    void setScriptRunMode(ScriptRunMode mode);

    using ScriptSystemAccessHandler = std::function<ScriptSystemAccessPolicy(const std::string&)>;
    ScriptSystemAccessPolicy requestScriptSystemAccessPolicy(const std::string& scriptPath);

    void setScriptSystemAccessHandler(const std::optional<ScriptSystemAccessHandler>&);
    std::optional<ScriptSystemAccessHandler> getScriptSystemAccessHandler() const;

    void setTextRequestHandler(celestia::scripts::TextRequestHandler);
    std::shared_ptr<celestia::scripts::TextRequest>
    createTextRequest(const celestia::scripts::TextRequestOptions&, const char*& error);

    void setHttpRequestHandler(celestia::scripts::HttpRequestHandler);
    std::unique_ptr<celestia::scripts::HttpRequest>
    createHttpRequest(const celestia::scripts::HttpRequestOptions &) const;

    celestia::LayoutDirection getLayoutDirection() const;
    void setLayoutDirection(celestia::LayoutDirection);

    celestia::engine::TexturePaths* getTexturePaths() const noexcept { return texturePaths.get(); }
    celestia::engine::GeometryPaths* getGeometryPaths() const noexcept { return m_geometryPaths.get(); }

private:
    void finishMouseButton(float x, float y, int button, bool cancelled);
    void charEnteredAutoComplete(const char*);
    void updateSelectionFromInput();
    void renderOverlay();
    celestia::gpu::FrameTarget currentFrameTarget();
    bool prepareFrameTarget(const celestia::gpu::FrameTarget&, const celestia::View* = nullptr);
    void drawFrame(const celestia::gpu::FrameTarget&);
    enum class ViewOutput { Direct, Resolve, Defer };
    bool drawView(celestia::View*, const celestia::gpu::FrameTarget&, ViewOutput = ViewOutput::Direct);
    bool presentViews(const celestia::gpu::FrameTarget&);
    Eigen::Vector3f getPickRay(float x, float y, const celestia::View *view) const;
    struct SurfaceDrag
    {
        const celestia::View* view{};
        const Observer* observer{};
        std::optional<bool> started;
        std::optional<Observer::DragAnchor> held;
        Eigen::Vector4f viewport{ Eigen::Vector4f::Zero() };
    };
    void dragUpdate(const Eigen::Vector2f &delta, const std::optional<Eigen::Vector2f> &from,
                    bool orbit, SurfaceDrag& drag);
    void updateFOV(float fov, const std::optional<Eigen::Vector2f> &focus, const celestia::View *view);
#ifdef CELX
    bool initLuaHook(ProgressNotifier*);
#endif // CELX

    // Outlive HUD and script resources even after the renderer is deleted.
    std::shared_ptr<celestia::gpu::Device> m_device;
    std::unique_ptr<CelestiaConfig> config;

    std::unique_ptr<FavoritesList> favorites;
    std::unique_ptr<const DestinationList> destinations;

    std::unique_ptr<Simulation> sim;
    Renderer* renderer{ nullptr };

    std::shared_ptr<celestia::engine::ObserverSettings> observerSettings{ std::make_shared<celestia::engine::ObserverSettings>() };

    static std::locale loc;

    celestia::WindowMetrics metrics;
    std::unique_ptr<celestia::Hud> hud;

    bool wireframe{ false };
    bool editMode{ false };
    bool altAzimuthMode{ false };
    bool showConsole{ false };
    float accelerationCoefficient{ 1.0f };
    float decelerationCoefficient{ 1.0f };

    celestia::TimeInfo timeInfo;
    Timer* timer{ nullptr };

    celestia::scripts::ScriptRunner                         m_scripts;
    bool                                                    m_scriptKeyboardRequested{ false };
    std::shared_ptr<const bool>                             m_keyboardCapture;
    std::unique_ptr<celestia::scripts::IScriptHook>         m_scriptHook;
    struct LuaTouchRegionEntry
    {
        const void* owner{ nullptr };
        std::vector<LuaTouchRegion> regions;
    };
    struct ActiveLuaTouch
    {
        int id{ 0 };
        float x{ 0.0f };
        float y{ 0.0f };
        const void* owner{ nullptr };
        bool cancelling{ false };
    };
    LuaTouchRegionsChangedHandler                           m_luaTouchRegionsChangedHandler;
    std::vector<LuaTouchRegionEntry>                        m_luaTouchRegions;
    std::vector<ActiveLuaTouch>                             m_activeLuaTouches;
    void notifyLuaTouchRegionsChanged() const;
    std::unique_ptr<celestia::scripts::LegacyScriptPlugin>  m_legacyPlugin;
#ifdef CELX
    std::unique_ptr<celestia::scripts::LuaScriptPlugin>     m_luaPlugin;
    // Scripts can finish without a current graphics context.
    std::shared_ptr<struct LuaDrawResources> m_luaDrawResources;
    friend struct LuaDrawResources;
#endif

    bool m_shuttingDown{ false };

    celestia::scripts::ScriptMaps m_scriptMaps;

    std::string timeZoneName;      // Name of the current time zone

    // Frame rate counter variables
    int nFrames{ 0 };
    double fpsCounterStartTime{ 0.0 };

    float oldFOV;
    float mouseMotion{ 0.0f };
    float touchMotion{ 0.0f };
    double dollyMotion{ 0.0 };
    double dollyTime{ 0.0 };
    double zoomMotion{ 0.0 };
    double zoomTime{ 0.0 };

    double sysTime{ 0.0 };

    Eigen::Vector3f joystickRotation{ Eigen::Vector3f::Zero() };
    Eigen::Vector3f joystickRightRotation{ Eigen::Vector3f::Zero() };
    std::bitset<JoyButtonCount> joyButtonsPressed;
    std::bitset<KeyCount> keysPressed;
    std::bitset<KeyCount> shiftKeysPressed;
    double KeyAccel{ 1.0 };

    MovieCapture* movieCapture{ nullptr };
    bool recording{ false };

#ifdef USE_MINIAUDIO
    std::map<int, std::shared_ptr<celestia::AudioSession>> audioSessions;

    std::shared_ptr<celestia::AudioSession> getAudioSession(int channel) const;
#endif

    Alerter* alerter{ nullptr };
    CursorHandler* cursorHandler{ nullptr };
    CursorShape defaultCursorShape{ CelestiaCore::CrossCursor };
    ContextMenuHandler* contextMenuHandler{ nullptr };
    std::optional<ScriptSystemAccessHandler> scriptSystemAccessHandler{ std::nullopt };
    std::shared_ptr<celestia::scripts::HttpRequestHandler> m_httpRequestHandler;
    celestia::scripts::TextRequestHandler m_textRequestHandler;
    std::weak_ptr<celestia::scripts::TextRequest> m_textRequest;

    std::string startURL;

    std::unique_ptr<celestia::ViewManager> viewManager;

    int distanceToScreen{ 400 };

    float pickTolerance { 4.0f };

    InteractionFlags interactionFlags { InteractionFlags::None };

    struct DragInertia;
    std::unique_ptr<DragInertia> dragInertia;

    std::optional<Eigen::Vector2f> dragLocation { std::nullopt };
    SurfaceDrag mouseDrag;
    SurfaceDrag panDrag;
    std::optional<Eigen::Vector2f> dragStart{ std::nullopt };

    std::vector<std::unique_ptr<ViewportEffect>> viewportEffects;
    ViewportEffect* sceneDisplayEffect{ nullptr };
    bool sceneDepthRequired{ false };
    int sceneSamples{ 1 };
    unsigned int maxSceneSamples{ 1 };
    std::unique_ptr<ViewportEffect> presentationEffect;
    bool needsUpdateFonts{ false };

    ScriptSystemAccessPolicy scriptSystemAccessPolicy { ScriptSystemAccessPolicy::Ask };
    std::optional<ScriptSystemAccessPolicy> m_policyBeforeCatalogLoad;
    ScriptRunMode scriptRunMode { ScriptRunMode::Replace };

    std::unique_ptr<Console> console;
    std::ofstream m_logfile;
    teestream m_tee;
    std::streambuf* m_savedClogBuf{ nullptr };
    std::streambuf* m_savedCerrBuf{ nullptr };

    std::vector<celestia::astro::LeapSecondRecord> leapSeconds;

    std::shared_ptr<celestia::engine::ResourceSystem> resourceSystem;
    std::shared_ptr<celestia::engine::GeometryPaths> m_geometryPaths;
    std::shared_ptr<celestia::engine::GeometryManager> geometryManager;
    std::shared_ptr<celestia::engine::TexturePaths> texturePaths;

#ifdef CELX
    friend celestia::View* getViewByObserver(const CelestiaCore*, const Observer*);
    friend void getObservers(const CelestiaCore*, std::vector<Observer*>&);
    friend std::shared_ptr<celestia::ttf::TextureFont> getFont(const CelestiaCore*);
    friend std::shared_ptr<celestia::ttf::TextureFont> getTitleFont(const CelestiaCore*);
#endif
};

ENUM_CLASS_BITWISE_OPS(CelestiaCore::InteractionFlags);

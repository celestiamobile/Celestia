// celestiacore.cpp
//
// Platform-independent UI handling and initialization for Celestia.
// winmain, sdlmain and qtmain are thin, platform-specific modules
// that sit directly on top of CelestiaCore and feed it mouse and
// keyboard events.  CelestiaCore then turns those events into calls
// to Renderer and Simulation.
//
// Copyright (C) 2001-2023, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "celestiacore.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <cctype>
#include <cwctype>
#include <cstring>
#include <ctime>
#include <cinttypes>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <memory>
#include <set>

#include <Eigen/Geometry>
#include <fmt/ostream.h>
#if FMT_VERSION < 90000
#include <fmt/format.h>
#endif

#include <celastro/astro.h>
#include <celastro/date.h>
#include <celengine/asterism.h>
#include <celengine/autoexposure.h>
#include <celengine/bloom.h>
#include <celengine/axisarrow.h>
#include <celengine/body.h>
#include <celengine/boundaries.h>
#include <celengine/console.h>
#include <celengine/resourcesystem.h>
#include <celengine/framebuffer.h>
#include <celengine/frametree.h>
#if defined(GL_ES) && defined(__APPLE__)
#include <celengine/glsupport.h>
#endif
#include <celengine/galaxy.h>
#include <celengine/location.h>
#include <celengine/overlay.h>
#include <celengine/perspectiveprojectionmode.h>
#include <celengine/planetgrid.h>
#include <celengine/starname.h>
#include <celengine/textlayout.h>
#include <celengine/timeline.h>
#include <celengine/timelinephase.h>
#include <celengine/texture.h>
#include <celengine/rectangle.h>
#include <celengine/urlmanager.h>
#include <celengine/visibleregion.h>
#include <celestia/celestiastate.h>
#include <celestia/configfile.h>
#include <celestia/favorites.h>
#include <celestia/interactioninertia.h>
#include <celestia/loaddso.h>
#include <celestia/loadsso.h>
#include <celestia/loadstars.h>
#include <celestia/progressnotifier.h>
#include <celestia/textprintposition.h>
#include <celestia/viewmanager.h>
#include <celimage/imageformats.h>
#include <celmath/geomutil.h>
#include <celrender/capabilities.h>
#include <celscript/legacy/execution.h>
#include <celscript/legacy/cmdparser.h>
#include <celttf/fontcache.h>
#include <celttf/texturefont.h>
#include <celutil/color.h>
#include <celutil/filetype.h>
#include <celutil/fsutils.h>
#include <celutil/logger.h>
#include <celutil/gettext.h>
#include <celutil/utf8.h>

#ifdef USE_MINIAUDIO
#include "miniaudiosession.h"
#endif

#ifdef CELX
#include <celephem/scriptobject.h>
#endif
#ifdef USE_SPICE
#include <celephem/spiceinterface.h>
#endif

using namespace Eigen;
using namespace std;
using namespace celestia;
using namespace celestia::astro::literals;
using namespace celestia::engine;
using namespace celestia::scripts;
using namespace celestia::util;
namespace ttf = celestia::ttf;

constexpr int DragThreshold = 3;

// Perhaps you'll want to put this stuff in configuration file.
constexpr double CoarseTimeScaleFactor = 10.0;
constexpr double FineTimeScaleFactor = 2.0;
constexpr double fMaxKeyAccel = 20.0;
constexpr float RotationBraking = 10.0f;
constexpr float RotationDecay = 2.0f;
constexpr double MaximumTimeRate = 1.0e15;
constexpr auto stdFOV = static_cast<float>(45.0_deg);
static float KeyRotationAccel = 120.0_deg;
static float MouseRotationSensitivity = 1.0_deg;

std::locale CelestiaCore::loc = std::locale();

namespace
{
static constexpr float dragAngleThreshold = celestia::math::degToRad(1.0f);

bool ReadLeapSecondsFile(const std::filesystem::path& path, std::vector<astro::LeapSecondRecord> &leapSeconds)
{
    std::ifstream file(path);
    if (!file.good())
    {
        GetLogger()->error(_("Failed to open leapseconds file {}\n"), path);
        return false;
    }

    std::string s;
    for (int line = 1; std::getline(file, s); line++)
    {
        // skip comments and empty lines
        const char *ptr = &s[0];
        while (*ptr != 0 && std::isspace(static_cast<unsigned char>(*ptr)))
            ptr++;
        if (*ptr == '#' || *ptr == '\0')
            continue;

        std::uint_least32_t timestamp = UINT32_C(0); // NTP timestamp is 32 bit unsigned value
        int seconds = 0;
        if (std::sscanf(ptr, "%" SCNuLEAST32 " %i", &timestamp, &seconds) != 2)
        {
            GetLogger()->error(_("Failed to parse leapseconds file {}, line {}, column {}\n"),
                               path, line, ptr - &s[0]);
            leapSeconds.clear();
            return false;
        }
        double jd = static_cast<double>(timestamp - UINT32_C(2208988800)) / 86400.0 + 2440587.5;
        leapSeconds.push_back({seconds, jd});
    }

    std::sort(std::begin(leapSeconds), std::end(leapSeconds), [](const auto &a, const auto &b)
    {
        return a.t < b.t;
    });

    astro::setLeapSeconds(leapSeconds);
    return true;
}

} // anonymous namespace

struct CelestiaCore::DragInertia
{
    using Clock = std::chrono::steady_clock;

    DragInertia(double timestamp, const Simulation& sim, const View* activeView) :
        motion(timestamp),
        observer(sim.getActiveObserver()),
        view(activeView),
        frame(sim.getFrame()),
        selection(sim.getSelection()),
        trackedObject(sim.getTrackedObject()),
        fov(observer->getFOV())
    {}

    bool matches(const Simulation& sim, const View* activeView) const
    {
        return observer == sim.getActiveObserver() && view == activeView &&
               frame == sim.getFrame() && selection == sim.getSelection() &&
               trackedObject == sim.getTrackedObject() &&
               fov == sim.getActiveObserver()->getFOV() &&
               sim.getActiveObserver()->getMode() == Observer::ObserverMode::Free;
    }

    InteractionInertia motion;
    const Observer* observer;
    const View* view;
    ObserverFrame::SharedConstPtr frame;
    Selection selection;
    Selection trackedObject;
    float fov;
    Clock::time_point lastTick{ Clock::now() };
};

CelestiaCore::CelestiaCore() :
    /* Get a renderer here so it may be queried for capabilities of the
       underlying engine even before rendering is enabled. It's initRenderer()
       routine will be called much later. */
    renderer(new Renderer()),
    timer(new Timer()),
    m_legacyPlugin(std::make_unique<LegacyScriptPlugin>(this)),
#ifdef CELX
    m_luaPlugin(std::make_unique<LuaScriptPlugin>(this)),
#endif
    oldFOV(stdFOV),
    console(new Console(*renderer, 200, 120)),
    m_tee(std::cout, std::cerr)
{

    CreateLogger();

    m_savedClogBuf = clog.rdbuf(console->rdbuf());
    m_savedCerrBuf = cerr.rdbuf(console->rdbuf());
    console->setWindowHeight(Console::PageRows);
}

CelestiaCore::~CelestiaCore()
{
    m_shuttingDown = true;
    m_luaTouchRegionsChangedHandler = nullptr;
    cancelScript();
    m_scriptHook.reset();

    if (movieCapture != nullptr)
        recordEnd();

    // Join the resource worker threads before tearing down the renderer (and
    // the geometry manager), so no in-flight decode task can post to a cache
    // that has already been destroyed.
    if (resourceSystem != nullptr)
        resourceSystem->shutdown();

    viewManager.reset();
#ifdef CELX
    m_luaDrawResources.reset();
#endif
    delete timer;
    delete renderer;

    // The CPU GeometryManager is kept alive by the Universe (inside sim), which
    // is declared before resourceSystem and would otherwise outlive it. Its
    // cache unregisters from the ResourceSystem in its destructor, so drop sim
    // now while resourceSystem is still alive.
    sim.reset();

    if (m_logfile.good())
        m_logfile.close();

    DestroyLogger();

    // Restore std::clog and std::cerr rdbuf before console is destroyed by
    // its member destructor. Without this, the dangling rdbuf causes a crash
    // in DoIOSInit::~DoIOSInit() which flushes std::clog during C++ teardown.
    if (m_savedClogBuf != nullptr)
        clog.rdbuf(m_savedClogBuf);
    if (m_savedCerrBuf != nullptr)
        cerr.rdbuf(m_savedCerrBuf);
}

void CelestiaCore::readFavoritesFile()
{
    // Set up favorites list
    std::filesystem::path path;
    if (!config->paths.favoritesFile.empty())
        path = config->paths.favoritesFile;
    else
        path = "favorites.cel";

#ifndef PORTABLE_BUILD
    if (path.is_relative())
        path = WriteableDataPath() / path;
#endif

    ifstream in(path, ios::in);
    if (in.good())
    {
        favorites = ReadFavoritesList(in);
        if (favorites == nullptr)
            GetLogger()->error(_("Error reading favorites file {}.\n"), path);
    }
}

void CelestiaCore::writeFavoritesFile()
{
    std::filesystem::path path;
    if (!config->paths.favoritesFile.empty())
        path = config->paths.favoritesFile;
    else
        path = "favorites.cel";

#ifndef PORTABLE_BUILD
    if (path.is_relative())
        path = WriteableDataPath() / path;
#endif

    error_code ec;
    bool isDir = std::filesystem::is_directory(path.parent_path(), ec);
    if (ec)
    {
        GetLogger()->error(_("Failed to check directory existance for favorites file {}\n"), path);
        return;
    }
    if (!isDir)
    {
        std::filesystem::create_directory(path.parent_path(), ec);
        if (ec)
        {
            GetLogger()->error(_("Failed to create a directory for favorites file {}\n"), path);
            return;
        }
    }

    ofstream out(path, ios::out);
    if (out.good())
        WriteFavoritesList(*favorites, out);
}

void CelestiaCore::activateFavorite(FavoritesEntry& fav)
{
    sim->cancelMotion();
    sim->setTime(fav.jd);
    sim->setObserverPosition(fav.position);
    sim->setObserverOrientation(fav.orientation);
    sim->setSelection(sim->findObjectFromPath(fav.selectionName));
    sim->setFrame(fav.coordSys, sim->getSelection());
}

void CelestiaCore::addFavorite(const string &name, const string &parentFolder, FavoritesList::iterator* iter)
{
    FavoritesList::iterator pos;
    if(!iter)
        pos = favorites->end();
    else
        pos = *iter;
    auto fav = std::make_unique<FavoritesEntry>();
    fav->jd = sim->getTime();
    fav->position = sim->getObserver().getPosition();
    fav->orientation = sim->getObserver().getOrientationf();
    fav->name = name;
    fav->isFolder = false;
    fav->parentFolder = parentFolder;

    Selection sel = sim->getSelection();
    if (const DeepSkyObject* dso = sel.deepsky(); dso != nullptr)
        fav->selectionName = sim->getUniverse()->getDSOCatalog()->getDSOName(dso);
    else if (const Star* star = sel.star(); star != nullptr)
        fav->selectionName = sim->getUniverse()->getStarCatalog()->getStarName(*star);
    else if (const Body* body = sel.body(); body != nullptr)
        fav->selectionName = body->getPath(sim->getUniverse()->getStarCatalog());
    else if (const Location* location = sel.location(); location != nullptr)
        fav->selectionName = location->getPath(sim->getUniverse()->getStarCatalog());
    else
        return;

    fav->coordSys = sim->getFrame()->getCoordinateSystem();

    favorites->insert(pos, std::move(fav));
}

void CelestiaCore::addFavoriteFolder(const string &name, FavoritesList::iterator* iter)
{
    FavoritesList::iterator pos;
    if(!iter)
        pos = favorites->end();
    else
        pos = *iter;
    auto fav = std::make_unique<FavoritesEntry>();
    fav->name = name;
    fav->isFolder = true;

    favorites->insert(pos, std::move(fav));
}

FavoritesList* CelestiaCore::getFavorites()
{
    return favorites.get();
}


std::span<const Destination>
CelestiaCore::getDestinations() const
{
    if (!destinations)
        return {};
    return *destinations;
}


// Used in the super-secret edit mode
void showSelectionInfo(const Selection& sel)
{
    Quaternionf orientation;
    if (const DeepSkyObject* dso = sel.deepsky(); dso != nullptr)
        orientation = sel.deepsky()->getOrientation();
    else if (sel.body() != nullptr)
        orientation = sel.body()->getGeometryOrientation();
    else
        return;

    AngleAxisf aa(orientation);

    GetLogger()->info("Orientation: [{}, {}, {}], {:.1f}\n", aa.axis().x(), aa.axis().y(), aa.axis().z(), math::radToDeg(aa.angle()));
}


void CelestiaCore::cancelScript()
{
    if (!m_scripts.empty())
    {
        m_scripts.clear();
        updateScriptKeyboardInput(false);
    }
}

std::weak_ptr<const bool> CelestiaCore::acquireScriptKeyboardCapture()
{
    // Starting capture after a frontend release must not reactivate earlier requests.
    if (!m_keyboardCapture || !is_set(hud->textEnterMode(), Hud::TextEnterMode::PassToScript))
        m_keyboardCapture = std::make_shared<const bool>(true);
    return m_keyboardCapture;
}

void CelestiaCore::updateScriptKeyboardInput(std::optional<bool> request)
{
    const auto mode = hud->textEnterMode();
    constexpr auto passToScript = Hud::TextEnterMode::PassToScript;
    const bool requested = request.value_or(false) || m_scripts.wantsKeyboard() ||
                           (m_scriptHook && m_scriptHook->wantsKeyboard());
    if (requested == m_scriptKeyboardRequested && request != requested)
    {
        // An unchanged request must not undo a frontend's explicit release.
        return;
    }

    m_scriptKeyboardRequested = requested;
    setTextEnterMode(requested ? mode | passToScript : mode & ~passToScript);
}


void CelestiaCore::runScript(const std::filesystem::path& filename, ScriptRunMode mode, bool i18n)
{
    dragInertia.reset();
    if (m_shuttingDown)
    {
        GetLogger()->warn("Cannot launch a script during shutdown\n");
        return;
    }

    if (m_scripts.isCanceling())
    {
        GetLogger()->warn("Cannot launch a script during script cancellation\n");
        return;
    }

    if (mode == ScriptRunMode::Default)
        mode = scriptRunMode;
    if (mode == ScriptRunMode::Replace)
        cancelScript();
    auto maybeLocaleFilename = i18n ? LocaleFilename(filename) : filename;

    std::unique_ptr<celestia::scripts::IScript> script;
    if (m_legacyPlugin->isOurFile(maybeLocaleFilename))
    {
        script = m_legacyPlugin->loadScript(maybeLocaleFilename);
    }
#ifdef CELX
    else if (m_luaPlugin->isOurFile(maybeLocaleFilename))
    {
        script = m_luaPlugin->loadScript(maybeLocaleFilename);
    }
#endif
    else
    {
        fatalError(_("Invalid filetype"));
    }

    if (script != nullptr)
    {
        auto state = sim->getPauseState() ? ScriptRunner::State::Paused : ScriptRunner::State::Running;
        m_scripts.add(std::move(script), state);
    }
}


static bool checkMask(int modifiers, int mask)
{
    return (modifiers & mask) == mask;
}

void CelestiaCore::mouseButtonDown(float x, float y, int button)
{
    dragInertia.reset();
    mouseMotion = 0.0f;

    Eigen::Vector2f newLocation(x, y);

    dragLocation = newLocation;
    mouseDrag = {};
    dragStart = newLocation;

#ifdef CELX
    if (!m_scripts.empty())
    {
        bool handled = m_scripts.handleMouseButtonEvent(x, y, button, true);
        updateScriptKeyboardInput();
        if (handled)
            return;
    }
#endif
   if (m_scriptHook != nullptr && m_scriptHook->call("mousebuttondown", x, y, button))
        return;

    if (viewManager->views().size() < 2)
        return;

    // To select the clicked into view before a drag.
    viewManager->pickView(sim.get(), metrics, x, y);

    if (button == LeftButton) // look if click is near a view border
        viewManager->tryStartResizing(metrics, x, y);
}

void CelestiaCore::mouseButtonUp(float x, float y, int button)
{
    finishMouseButton(x, y, button, false);
}

void CelestiaCore::finishMouseButton(float x, float y, int button, bool cancelled)
{
    dragLocation = std::nullopt;
    mouseDrag = {};
    dragStart = std::nullopt;

    // Four pixel tolerance for picking
    float obsPickTolerance = sim->getActiveObserver()->getFOV() / static_cast<float>(metrics.height) * this->pickTolerance;

    if (viewManager->stopResizing())
    {
        dragInertia.reset();
        return;
    }

#ifdef CELX
    if (!m_scripts.empty())
    {
        bool handled = m_scripts.handleMouseButtonEvent(x, y, button, false, cancelled);
        updateScriptKeyboardInput();
        if (handled)
        {
            dragInertia.reset();
            return;
        }
    }
#endif
    if (m_scriptHook != nullptr && m_scriptHook->call("mousebuttonup", x, y, button, cancelled))
    {
        dragInertia.reset();
        return;
    }

    // If the mouse hasn't moved much since it was pressed, treat this
    // as a selection or context menu event.  Otherwise, assume that the
    // mouse was dragged and ignore the event.
    if (!cancelled && mouseMotion < DragThreshold)
    {
        dragInertia.reset();
        if (button == LeftButton)
        {
            viewManager->pickView(sim.get(), metrics, x, y);

            Vector3f pickRay = getPickRay(x, y, viewManager->activeView());

            Selection oldSel = sim->getSelection();
            Selection newSel = sim->pickObject(pickRay, renderer->getRenderFlags(), obsPickTolerance,
                                               renderer->usesVolumetricGalaxies(), renderer->showTerrainMesh());
            sim->setSelection(newSel);
            if (!oldSel.empty() && oldSel == newSel)
                sim->centerSelection();
        }
        else if (button == RightButton)
        {
            Eigen::Vector3f pickRay = getPickRay(x, y, viewManager->activeView());

            Selection sel = sim->pickObject(pickRay, renderer->getRenderFlags(), obsPickTolerance,
                                            renderer->usesVolumetricGalaxies(), renderer->showTerrainMesh());
            if (!sel.empty())
            {
                if (contextMenuHandler != nullptr)
                    contextMenuHandler->requestContextMenu(x, y, sel);
            }
        }
        else if (button == MiddleButton)
        {
            auto observer = viewManager->activeView()->getObserver();
            auto currentZoom = observer->getZoom();
            if (currentZoom != 1.0f)
            {
                observer->setAlternateZoom(currentZoom);
                observer->setZoom(1.0f);
            }
            else
            {
                observer->setZoom(observer->getAlternateZoom());
            }
            setFOVFromZoom();

            // If AutoMag, adapt the faintestMag to the new fov
            if (util::is_set(renderer->getRenderFlags(), RenderFlags::ShowAutoMag))
                setFaintestAutoMag();
        }
    }
}

void CelestiaCore::mouseButtonCancel(float x, float y, int button)
{
    dragInertia.reset();
    finishMouseButton(x, y, button, true);
}

bool CelestiaCore::touchDown(int id, float x, float y)
{
    if (m_scriptHook == nullptr)
        return false;
    bool updated = false;
    for (auto& t : m_activeLuaTouches)
    {
        if (t.id == id)
        {
            t.x = x;
            t.y = y;
            t.owner = nullptr;
            t.cancelling = false;
            updated = true;
            break;
        }
    }
    if (!updated)
        m_activeLuaTouches.push_back({ id, x, y, nullptr, false });
    bool handled = m_scriptHook->call("touchdown", x, y, id);
    if (!handled)
    {
        for (auto it = m_activeLuaTouches.begin(); it != m_activeLuaTouches.end(); ++it)
        {
            if (it->id == id)
            {
                m_activeLuaTouches.erase(it);
                break;
            }
        }
    }
    return handled;
}

bool CelestiaCore::touchMove(int id, float x, float y)
{
    bool active = false;
    for (auto& t : m_activeLuaTouches)
    {
        if (t.id == id)
        {
            if (!t.cancelling)
            {
                t.x = x;
                t.y = y;
                active = true;
            }
            break;
        }
    }
    return active && m_scriptHook != nullptr && m_scriptHook->call("touchmove", x, y, id);
}

bool CelestiaCore::touchUp(int id, float x, float y, bool cancelled)
{
    bool active = false;
    for (auto& t : m_activeLuaTouches)
    {
        if (t.id == id)
        {
            if (!t.cancelling)
            {
                t.x = x;
                t.y = y;
                t.cancelling = true;
                active = true;
            }
            break;
        }
    }
    if (!active)
        return false;
    bool handled = m_scriptHook != nullptr && m_scriptHook->call("touchup", x, y, id, cancelled);
    for (auto it = m_activeLuaTouches.begin(); it != m_activeLuaTouches.end(); ++it)
    {
        if (it->id == id)
        {
            m_activeLuaTouches.erase(it);
            break;
        }
    }
    return handled;
}

void CelestiaCore::setLuaTouchOwner(int id, const void* owner)
{
    for (auto& t : m_activeLuaTouches)
    {
        if (t.id == id)
        {
            t.owner = owner;
            break;
        }
    }
}

bool CelestiaCore::isLuaTouchOwnedBy(int id, const void* owner) const
{
    for (const auto& t : m_activeLuaTouches)
    {
        if (t.id == id)
            return t.owner == owner;
    }
    return false;
}

void CelestiaCore::cancelActiveLuaTouches(const void* owner, const std::function<bool(int, float, float)>& cancelFn)
{
    if (m_activeLuaTouches.empty())
        return;
    if (!cancelFn)
    {
        for (auto it = m_activeLuaTouches.begin(); it != m_activeLuaTouches.end(); )
        {
            if (owner == nullptr || it->owner == owner)
                it = m_activeLuaTouches.erase(it);
            else
                ++it;
        }
        return;
    }
    // Snapshot IDs so re-entrant callbacks cannot invalidate iteration.
    std::vector<ActiveLuaTouch> snapshot = m_activeLuaTouches;
    for (const auto& t : snapshot)
    {
        if (owner != nullptr && t.owner != owner)
            continue;
        float curX = t.x;
        float curY = t.y;
        bool canCancel = false;
        for (auto& cur : m_activeLuaTouches)
        {
            if (cur.id == t.id)
            {
                if (!cur.cancelling && (owner == nullptr || cur.owner == owner))
                {
                    cur.cancelling = true;
                    curX = cur.x;
                    curY = cur.y;
                    canCancel = true;
                }
                break;
            }
        }
        if (!canCancel)
            continue;
        cancelFn(t.id, curX, curY);
        for (auto it = m_activeLuaTouches.begin(); it != m_activeLuaTouches.end(); ++it)
        {
            if (it->id == t.id)
            {
                m_activeLuaTouches.erase(it);
                break;
            }
        }
    }
}

void CelestiaCore::setLuaTouchRegionsChangedHandler(LuaTouchRegionsChangedHandler handler)
{
    m_luaTouchRegionsChangedHandler = std::move(handler);
    notifyLuaTouchRegionsChanged();
}

void CelestiaCore::notifyLuaTouchRegionsChanged() const
{
    if (!m_luaTouchRegionsChangedHandler)
        return;

    std::vector<LuaTouchRegion> regions;
    if (m_scriptHook != nullptr)
    {
        std::size_t count = 0;
        for (const auto& entry : m_luaTouchRegions)
            count += entry.regions.size();
        regions.reserve(count);
        for (const auto& entry : m_luaTouchRegions)
        {
            for (const auto& r : entry.regions)
            {
                if (r.isValid())
                    regions.push_back(r);
            }
        }
    }
    m_luaTouchRegionsChangedHandler(std::move(regions));
}

void CelestiaCore::setLuaTouchRegions(const void* owner, std::vector<LuaTouchRegion> regions)
{
    if (regions.empty())
    {
        for (auto it = m_luaTouchRegions.begin(); it != m_luaTouchRegions.end(); )
        {
            if (it->owner == owner)
                it = m_luaTouchRegions.erase(it);
            else
                ++it;
        }
        notifyLuaTouchRegionsChanged();
        return;
    }
    for (auto& entry : m_luaTouchRegions)
    {
        if (entry.owner == owner)
        {
            entry.regions = std::move(regions);
            notifyLuaTouchRegionsChanged();
            return;
        }
    }
    m_luaTouchRegions.push_back({ owner, std::move(regions) });
    notifyLuaTouchRegionsChanged();
}

void CelestiaCore::clearLuaTouchRegions()
{
    m_luaTouchRegions.clear();
    m_activeLuaTouches.clear();
    notifyLuaTouchRegionsChanged();
}

bool CelestiaCore::hasLuaTouchRegionAt(float x, float y) const
{
    if (m_scriptHook == nullptr)
        return false;
    for (const auto& entry : m_luaTouchRegions)
    {
        for (const auto& r : entry.regions)
        {
            if (r.contains(x, y))
                return true;
        }
    }
    return false;
}

void CelestiaCore::mouseWheel(float motion, int modifiers)
{
    dragInertia.reset();
    if (is_set(interactionFlags, InteractionFlags::ReverseWheel))
        motion = -motion;

    if (motion != 0.0)
    {
        if ((modifiers & ShiftKey) != 0)
        {
            zoomTime = timeInfo.currentTime;
            zoomMotion = 0.25f * motion;
        }
        else
        {
            dollyTime = timeInfo.currentTime;
            dollyMotion = 0.25f * motion;
        }
    }
}

/// Handles cursor shape changes on view borders if the cursorHandler is defined.
/// This must be called on mouse move events on the OpenGL Widget.
/// x and y are the pixel coordinates relative to the widget.
void CelestiaCore::mouseMove(float x, float y)
{
    if (m_scriptHook != nullptr && m_scriptHook->call("mousemove", x, y))
        return;

    if (viewManager->views().size() < 2 || cursorHandler == nullptr)
        return;

    switch (viewManager->checkViewBorder(metrics, x, y))
    {
    case ViewBorderType::SizeHorizontal:
        cursorHandler->setCursorShape(CelestiaCore::SizeHorCursor);
        break;
    case ViewBorderType::SizeVertical:
        cursorHandler->setCursorShape(CelestiaCore::SizeVerCursor);
        break;
    default:
        cursorHandler->setCursorShape(defaultCursorShape);
        break;
    }
}

void CelestiaCore::mouseMove(float dx, float dy, int modifiers)
{
    auto oldLocation = dragLocation;
    auto proposedLocation = oldLocation;

    if (proposedLocation.has_value())
    {
        proposedLocation.value().x() += dx;
        proposedLocation.value().y() += dy;

        // Only a warped pointer returns to the same anchor after each move.
        if ((modifiers & Touch) != 0 || (cursorHandler != nullptr && !cursorHandler->warpsCursor()))
            dragLocation = proposedLocation;
    }

    if (viewManager->resizeViews(metrics, dx, dy))
    {
        dragInertia.reset();
        setFOVFromZoom();
        return;
    }

    if (m_scriptHook != nullptr && m_scriptHook->call("mousebuttonmove", dx, dy, modifiers))
    {
       dragInertia.reset();
       return;
    }


    if ((modifiers & (LeftButton | RightButton)) != 0)
    {
        if (editMode && checkMask(modifiers, LeftButton | ShiftKey | ControlKey))
        {
            dragInertia.reset();
            // Rotate the selected object
            Selection sel = sim->getSelection();
            Quaternionf q = Quaternionf::Identity();
            if (sel.getType() == SelectionType::DeepSky)
                q = sel.deepsky()->getOrientation();
            else if (sel.getType() == SelectionType::Body)
                q = sel.body()->getGeometryOrientation();

            q = math::XRotation(dy / static_cast<float>(metrics.height)) *
                math::YRotation(dx / static_cast<float>(metrics.width)) * q;

            if (sel.getType() == SelectionType::DeepSky)
                sel.deepsky()->setOrientation(q);
            else if (sel.getType() == SelectionType::Body)
                sel.body()->setGeometryOrientation(q);
        }
        else if (editMode && checkMask(modifiers, RightButton | ShiftKey | ControlKey))
        {
            dragInertia.reset();
            // Rotate the selected object about an axis from its center to the
            // viewer.
            Selection sel = sim->getSelection();
            if (sel.deepsky() != nullptr)
            {
                double t = sim->getTime();
                Vector3d v = sel.getPosition(t).offsetFromKm(sim->getObserver().getPosition());
                Vector3f axis = v.cast<float>().normalized();

                Quaternionf r(AngleAxisf(dx / static_cast<float>(metrics.width), axis));

                Quaternionf q = sel.deepsky()->getOrientation();
                sel.deepsky()->setOrientation(r * q);
            }
        }
        else if (checkMask(modifiers, LeftButton | RightButton) ||
                 checkMask(modifiers, LeftButton | ControlKey))
        {
            dragInertia.reset();
            // Y-axis controls distance (exponentially), and x-axis motion
            // rotates the camera about the view normal.
            float amount = dy / static_cast<float>(metrics.height);
            sim->changeOrbitDistance(amount * 5);
            if (dx * dx > dy * dy)
            {
                Observer& observer = sim->getObserver();
                Vector3d v(0, 0, dx * -MouseRotationSensitivity);
                v *= 0.5;

                Quaterniond obsOrientation = observer.getOrientation();
                Quaterniond dr = Quaterniond(0.0, v.x(), v.y(), v.z()) * obsOrientation;
                obsOrientation = Quaterniond(dr.coeffs() + obsOrientation.coeffs());
                obsOrientation.normalize();
                observer.setOrientation(obsOrientation);
            }
        }
        else if (checkMask(modifiers, LeftButton | ShiftKey))
        {
            dragInertia.reset();
            // Mouse zoom control
            float amount = dy / static_cast<float>(metrics.height);
            float minFOV = renderer->getProjectionMode()->getMinimumFOV();
            const View *view = viewManager->activeView();
            float fov = view->getObserver()->getFOV();

            // In order for the zoom to have the right feel, it should be
            // exponential.
            float newFOV = minFOV + (float) exp(log(fov - minFOV) + amount * 4);

            updateFOV(newFOV, is_set(interactionFlags, InteractionFlags::FocusZooming) ? dragStart : std::nullopt, view);
        }
        else
        {
            dragUpdate(Eigen::Vector2f(dx, dy), oldLocation, (modifiers & RightButton) != 0, mouseDrag);
        }

        mouseMotion += abs(dy) + abs(dx);
    }
}

void CelestiaCore::dragUpdate(const Eigen::Vector2f& delta, const std::optional<Eigen::Vector2f>& from,
                             bool orbit, SurfaceDrag& drag)
{
    const auto* view = viewManager->activeView();
    if (drag.view != view || drag.observer != sim->getActiveObserver() || !orbit)
    {
        drag = {};
        drag.view = view;
        drag.observer = sim->getActiveObserver();
    }
    if (dragInertia && (!dragInertia->motion.isDragging() ||
                       !dragInertia->matches(*sim, view)))
        dragInertia.reset();
    const Quaterniond before = dragInertia ? sim->getObserver().getOrientation() : Quaterniond::Identity();
    auto record = [&]()
    {
        if (!dragInertia)
            return;
        // Measure only this synchronous drag, not tracking or simulation updates.
        dragInertia->motion.record(sim->getObserver().getOrientation() * before.conjugate(),
                                  delta.cast<double>() / static_cast<double>(metrics.height), orbit);
        dragInertia->frame = sim->getFrame();
    };

    if (is_set(interactionFlags, InteractionFlags::RayBasedDragging) && from.has_value())
    {
        Eigen::Vector2f to = from.value() + delta;
        auto oldRay = getPickRay(from.value().x(), from.value().y(), view);
        auto newRay = getPickRay(to.x(), to.y(), view);
        if (!orbit)
        {
            sim->rotate(Quaternionf::FromTwoVectors(oldRay, newRay));
            record();
            return;
        }

        if (drag.started.value_or(true))
        {
            // Picking uses fractional view bounds, not the rounded render viewport.
            float w = static_cast<float>(metrics.width);
            float h = static_cast<float>(metrics.height);
            Eigen::Vector4f viewport(view->x * w, view->y * h, view->width * w, view->height * h);
            if (drag.held && drag.viewport != viewport)
                drag.held.reset();
            auto result = sim->getObserver().dragSurface(sim->getSelection(), oldRay, newRay, drag.held);
            if (result == Observer::DragResult::Blocked)
            {
                // Reassess ground versus sky when the held grab is released.
                drag.started.reset();
                drag.viewport = viewport;
                if (dragInertia)
                    dragInertia->motion.resetSamples();
                return;
            }
            if (!drag.started)
                drag.started = result == Observer::DragResult::Moved;
            if (result == Observer::DragResult::Moved)
            {
                record();
                return;
            }
        }
    }

    float coarseness = orbit ? sim->getObserver().getOrbitCoarseness(sim->getSelection())
                            : math::radToDeg(sim->getActiveObserver()->getFOV()) / 30.0f;
    Quaternionf q = math::XRotation(delta.y() / static_cast<float>(metrics.height) * coarseness) *
                    math::YRotation(delta.x() / static_cast<float>(metrics.width) * coarseness);
    if (orbit)
        sim->orbit(q);
    else
        sim->rotate(q.conjugate());
    record();
}

void CelestiaCore::interactionUpdate(InteractionPhase phase, double timestamp, double inputAge)
{
    if (phase == InteractionPhase::Cancel || !is_set(interactionFlags, InteractionFlags::InteractionInertia))
    {
        dragInertia.reset();
        return;
    }
    if (!std::isfinite(timestamp) || !std::isfinite(inputAge) || inputAge < 0.0 ||
        phase < InteractionPhase::Begin || phase > InteractionPhase::Cancel)
    {
        GetLogger()->warn("Invalid interaction phase or timestamp\n");
        dragInertia.reset();
        return;
    }

    if (phase == InteractionPhase::Begin)
        dragInertia = std::make_unique<DragInertia>(timestamp, *sim, viewManager->activeView());
    else if (dragInertia)
    {
        if (!dragInertia->matches(*sim, viewManager->activeView()))
            dragInertia.reset();
        else if (phase == InteractionPhase::Update)
            dragInertia->motion.update(timestamp);
        else if (phase == InteractionPhase::End && dragInertia->motion.isDragging())
        {
            dragInertia->motion.release(timestamp, inputAge);
            dragInertia->lastTick = DragInertia::Clock::now();
            if (!dragInertia->motion.coasting())
                dragInertia.reset();
        }
    }
}

static const char* joyAxisName(CelestiaCore::JoyAxis axis)
{
    switch (axis)
    {
    case CelestiaCore::JoyAxis::X:
        return "x";
    case CelestiaCore::JoyAxis::Y:
        return "y";
    case CelestiaCore::JoyAxis::Z:
        return "z";
    case CelestiaCore::JoyAxis::RX:
        return "rx";
    case CelestiaCore::JoyAxis::RY:
        return "ry";
    case CelestiaCore::JoyAxis::RZ:
        return "rz";
    default:
        return nullptr;
    }
}

std::string CelestiaCore::messageText() const
{
    return hud->messageText();
}

void CelestiaCore::enableHudMessages(bool enabled)
{
    hud->hudSettings().showMessage = enabled;
}

void CelestiaCore::enableHudOverlayImage(bool enabled)
{
    hud->hudSettings().showOverlayImage = enabled;
}


Eigen::Vector3f CelestiaCore::pickView(const Eigen::Vector3f ray)
{
    float windowWidth = static_cast<float>(metrics.width);
    float windowHeight = static_cast<float>(metrics.height);
    float aspectRatio = windowWidth / windowHeight;

    auto projectionMode = renderer->getProjectionMode();
    projectionMode->setSize(windowWidth, windowHeight);
    auto coordinate = projectionMode->getRayIntersection(ray, 1.0f);
    float x = (coordinate.x() / aspectRatio + 1.0f) * 0.5f * windowWidth;
    float y = (1.0f - coordinate.y()) * 0.5f * windowHeight;
    viewManager->pickView(sim.get(), metrics, x, y);
    return getPickRay(x, y, viewManager->activeView());
}

void CelestiaCore::joystickAxis(JoyAxis axis, float amount)
{
    if (m_scriptHook != nullptr)
    {
        if (const char* axisName = joyAxisName(axis);
            axisName != nullptr && m_scriptHook->call("joystickaxis", axisName, amount))
            amount = 0.0f;
    }

    float deadZone = 0.25f;

    if (abs(amount) < deadZone)
        amount = 0.0f;
    else
        amount = (amount - deadZone) * (1.0f / (1.0f - deadZone));

    amount = math::sign(amount) * math::square(amount);
    if (amount != 0.0f)
        dragInertia.reset();

    switch (axis)
    {
    case CelestiaCore::JoyAxis::X:
        joystickRotation.y() = amount;
        break;
    case JoyAxis::Y:
        joystickRotation.x() = -amount;
        break;
    case JoyAxis::RX:
        joystickRightRotation.y() = amount;
        break;
    case JoyAxis::RY:
        joystickRightRotation.x() = -amount;
        break;
    default:
        break;
    }
}


void CelestiaCore::joystickButton(int button, bool down)
{
    if (button >= 0 && button < JoyButtonCount &&
        m_scriptHook != nullptr &&
        m_scriptHook->call(down ? "joystickbuttondown" : "joystickbuttonup", button + 1))
    {
        if (!down)
            joyButtonsPressed[button] = false;
        return;
    }

    if (down)
        dragInertia.reset();
    if (button >= 0 && button < JoyButtonCount)
        joyButtonsPressed[button] = down;
}

void CelestiaCore::touchDown(const Eigen::Vector3f& focus)
{
    dragInertia.reset();
    if (viewManager->views().size() > 1)
        pickView(focus);

    touchMotion = 0.0f;
}

void CelestiaCore::touchMove(const Eigen::Vector3f& focus, const Eigen::Vector3f& from, const Eigen::Vector3f& to)
{
    sim->getActiveObserver()->rotate(Eigen::Quaternionf::FromTwoVectors(from, to));

    float angularChange = std::atan2(from.cross(to).norm(), from.dot(to));
    touchMotion += angularChange;
}

void CelestiaCore::touchUp(const Eigen::Vector3f& focus)
{
    if (touchMotion < dragAngleThreshold)
    {
        auto pickRay = focus;
        if (viewManager->views().size() > 1)
            pickRay = pickView(focus);

        float obsPickTolerance = sim->getActiveObserver()->getFOV() / static_cast<float>(metrics.height) * pickTolerance;
        Selection oldSel = sim->getSelection();
        Selection newSel = sim->pickObject(pickRay, renderer->getRenderFlags(), obsPickTolerance,
                                           renderer->usesVolumetricGalaxies(), renderer->showTerrainMesh());
        sim->setSelection(newSel);
        if (!oldSel.empty() && oldSel == newSel)
            sim->centerSelection();
    }

    touchMotion = 0.0f;
}

void CelestiaCore::pinchUpdate(float focusX, float focusY, float scale, bool zoomFOV)
{
    dragInertia.reset();
    viewManager->pickView(sim.get(), metrics, focusX, focusY);
    const View *view = viewManager->activeView();
    bool focusZoomingEnabled = is_set(interactionFlags, InteractionFlags::FocusZooming);

    if (zoomFOV)
    {
        auto focus = focusZoomingEnabled ? std::make_optional(Eigen::Vector2f(focusX, focusY)) : std::nullopt;
        float fov = view->getObserver()->getFOV();
        updateFOV(fov / scale, focus, view);
    }
    else
    {
        auto focusRay = focusZoomingEnabled ? std::make_optional(getPickRay(focusX, focusY, view)) : std::nullopt;
        sim->scaleOrbitDistance(scale, focusRay);
    }
}

void CelestiaCore::rotateUpdate(float focusX, float focusY, float rotation, bool orbit)
{
    dragInertia.reset();
    viewManager->pickView(sim.get(), metrics, focusX, focusY);
    const View* view = viewManager->activeView();
    auto focusRay = getPickRay(focusX, focusY, view);
    auto& observer = sim->getObserver();
    if (orbit && observer.orbitSurface(sim->getSelection(), focusRay, rotation,
                                      is_set(interactionFlags, InteractionFlags::RayBasedDragging)))
        return;

    Quaternionf q(AngleAxisf(rotation, focusRay.normalized()));
    if (orbit && (!observer.getFrame()->getRefObject().empty() || !sim->getSelection().empty()))
        sim->orbit(q);
    else
        sim->rotate(q);
}

void CelestiaCore::panUpdate(float focusX, float focusY, float dx, float dy, bool orbit, bool begin)
{
    if (begin)
        panDrag = {};
    Eigen::Vector2f from(focusX - dx, focusY - dy);
    viewManager->pickView(sim.get(), metrics, from.x(), from.y());
    dragUpdate(Eigen::Vector2f(dx, dy), from, orbit, panDrag);
}

void CelestiaCore::pinchUpdate(const Eigen::Vector3f& focus, float scale)
{
    dragInertia.reset();
    auto pickRay = focus;
    if (viewManager->views().size() > 1)
        pickRay = pickView(focus);

    auto focusRay = is_set(interactionFlags, InteractionFlags::FocusZooming)
        ? std::make_optional(pickRay) : std::nullopt;
    sim->scaleOrbitDistance(scale, focusRay);
}


void CelestiaCore::keyDown(int key, int modifiers)
{
    dragInertia.reset();
    if (m_scriptHook != nullptr && m_scriptHook->call("keydown", float(key), float(modifiers)))
        return;

    switch (key)
    {
    case Key_F1:
        sim->setTargetSpeed(0);
        break;
    case Key_F2:
        sim->setTargetSpeed(1.0f);
        break;
    case Key_F3:
        sim->setTargetSpeed(1000.0f);
        break;
    case Key_F4:
        sim->setTargetSpeed(1.0_c);
        break;
    case Key_F5:
        sim->setTargetSpeed(10.0_c);
        break;
    case Key_F6:
        sim->setTargetSpeed(1.0_au);
        break;
    case Key_F7:
        sim->setTargetSpeed(1.0_ly);
        break;
    case Key_F11:
        if (movieCapture != nullptr)
        {
            if (isRecording())
                recordPause();
            else
                recordBegin();
        }
        break;
    case Key_F12:
        if (movieCapture != nullptr)
            recordEnd();
        break;
    case Key_NumPad2:
    case Key_NumPad4:
    case Key_NumPad6:
    case Key_NumPad7:
    case Key_NumPad8:
    case Key_NumPad9:
        sim->setTargetSpeed(sim->getTargetSpeed());
        break;

    case Key_Down:
        if (showConsole)
            console->scroll(1);
        break;

    case Key_Up:
        if (showConsole)
            console->scroll(-1);
        break;

    case Key_PageDown:
        if (showConsole)
            console->scroll(Console::PageRows);
        break;

    case Key_PageUp:
        if (showConsole)
            console->scroll(-Console::PageRows);
        break;
    }

    if (KeyAccel < fMaxKeyAccel)
        KeyAccel *= 1.1;

    // Only process alphanumeric keys if we're not in text enter mode
    if (std::islower(key))
        key = std::toupper(key);
    if (!(key >= 'A' && key <= 'Z' && (hud->textEnterMode() != Hud::TextEnterMode::Normal) ))
    {
        if (modifiers & ShiftKey)
            shiftKeysPressed[key] = true;
        else
            keysPressed[key] = true;
    }
}

void CelestiaCore::keyUp(int key, int)
{
    KeyAccel = 1.0;
    if (std::islower(static_cast<unsigned char>(key)))
        key = std::toupper(static_cast<unsigned char>(key));
    keysPressed[key] = false;
    shiftKeysPressed[key] = false;
}

static string getKeyName(const char* c, int modifiers)
{
    unsigned int length = strlen(c);

    // Translate control characters
    if (length == 1 && c[0] >= '\001' && c[0] <= '\032')
    {
        return fmt::format("C-{:c}", static_cast<char>('\140' + c[0]));
    }

    if (modifiers & CelestiaCore::ControlKey)
    {
        return fmt::format("C-{}", c);
    }

    return string(c);
}

void CelestiaCore::charEntered(char c, int modifiers)
{
    char C[2];
    C[0] = c;
    C[1] = '\0';
    charEntered(C, modifiers);
}

void CelestiaCore::charEntered(const char *c_p, int modifiers)
{
    dragInertia.reset();
    Observer* observer = sim->getActiveObserver();

    char c = *c_p;


#ifdef CELX
    if (c != '\033' && is_set(hud->textEnterMode(), Hud::TextEnterMode::PassToScript))
    {
        bool handled = m_scripts.charEntered(c_p);
        updateScriptKeyboardInput();
        if (handled)
            return;
    }

#endif

    if (is_set(hud->textEnterMode(), Hud::TextEnterMode::AutoComplete))
    {
        charEnteredAutoComplete(c_p);
        return;
    }

#ifdef CELX
    if (!m_scripts.empty())
    {
        if (c != '\033')
        {
            string keyName = getKeyName(c_p, modifiers);
            bool handled = m_scripts.handleKeyEvent(keyName.c_str());
            updateScriptKeyboardInput();
            if (handled)
                return;
        }
    }
#endif
    if (m_scriptHook != nullptr && m_scriptHook->call("charentered", getKeyName(c_p, modifiers).c_str()))
        return;

    char C = std::toupper(static_cast<unsigned char>(c));
    switch (C)
    {
    case '\001': // Ctrl+A
        renderer->setRenderFlags(renderer->getRenderFlags() ^ RenderFlags::ShowAtmospheres);
        break;

    case '\002': // Ctrl+B
        renderer->setRenderFlags(renderer->getRenderFlags() ^ RenderFlags::ShowBoundaries);
        break;

    case '\n':
    case '\r':
        setTextEnterMode(hud->textEnterMode() | Hud::TextEnterMode::AutoComplete);
        break;

    case '\b':
        sim->setSelection(sim->getSelection().nameParent());
        break;

    case '\014': // Ctrl+L
        renderer->setRenderFlags(renderer->getRenderFlags() ^ RenderFlags::ShowNightMaps);
        break;

    case '\013': // Ctrl+K
        renderer->setRenderFlags(renderer->getRenderFlags() ^ RenderFlags::ShowMarkers);
        if (util::is_set(renderer->getRenderFlags(), RenderFlags::ShowMarkers))
        {
            flash(_("Markers enabled"));
        }
        else
            flash(_("Markers disabled"));
        break;

    case '\005':  // Ctrl+E
        renderer->setRenderFlags(renderer->getRenderFlags() ^ RenderFlags::ShowEclipseShadows);
        break;

    case '\007':  // Ctrl+G
        flash(_("Goto surface"));
        sim->geosynchronousFollow();
        sim->gotoSurface(5.0);
        break;

    case '\006': // Ctrl+F
        altAzimuthMode = !altAzimuthMode;
        if (altAzimuthMode)
        {
            flash(_("Alt-azimuth mode enabled"));
        }
        else
            flash(_("Alt-azimuth mode disabled"));
        break;

    case 127: // Delete
        deleteView();
        break;

    case '\011': // TAB
        viewManager->nextView(sim.get());
        break;

    case '\020':  // Ctrl+P
        if (!sim->getSelection().empty())
        {
            Selection sel = sim->getSelection();
            if (sim->getUniverse()->isMarked(sel, 1))
            {
                sim->getUniverse()->unmarkObject(sel, 1);
            }
            else
            {
                celestia::engine::MarkerRepresentation markerRep(celestia::engine::MarkerSymbol::Diamond);
                markerRep.setSize(10.0f);
                markerRep.setColor({0.0f, 1.0f, 0.0f, 0.9f});

                sim->getUniverse()->markObject(sel, markerRep, 1);
            }
        }
        break;

    case '\025': // Ctrl+U
        splitView(View::VerticalSplit);
        break;

    case '\022': // Ctrl+R
        splitView(View::HorizontalSplit);
        break;

    case '\004': // Ctrl+D
        singleView();
        break;

    case '\023':  // Ctrl+S
        renderer->setStarStyle(static_cast<StarStyle>((static_cast<int>(renderer->getStarStyle()) + 1)
                                                      % static_cast<int>(StarStyle::StarStyleCount)));
        switch (renderer->getStarStyle())
        {
        case StarStyle::FuzzyPointStars:
            flash(_("Star style: fuzzy points"));
            break;
        case StarStyle::PointStars:
            flash(_("Star style: points"));
            break;
        case StarStyle::ScaledDiscStars:
            flash(_("Star style: scaled discs"));
            break;
        case StarStyle::PointSpreadFunction:
            flash(_("Star style: point spread function"));
            break;
        default:
            break;
        }

        break;

    case '\024':  // Ctrl+T
        renderer->setRenderFlags(renderer->getRenderFlags() ^ RenderFlags::ShowCometTails);
        if (util::is_set(renderer->getRenderFlags(), RenderFlags::ShowCometTails))
            flash(_("Comet tails enabled"));
        else
            flash(_("Comet tails disabled"));
        break;

    case '\027':  // Ctrl+W
        if (!renderer->supportsWireframe())
            break;
        wireframe = !wireframe;
        renderer->setRenderMode(wireframe ? RenderMode::Line : RenderMode::Fill);
        break;

    case '\030':  // Ctrl+X
        renderer->setRenderFlags(renderer->getRenderFlags() ^ RenderFlags::ShowSmoothLines);
        if (util::is_set(renderer->getRenderFlags(), RenderFlags::ShowSmoothLines))
            flash(_("Anti-aliasing enabled"));
        else
            flash(_("Anti-aliasing disabled"));
        break;

    case '\031':  // Ctrl+Y
        renderer->setRenderFlags(renderer->getRenderFlags() ^ RenderFlags::ShowAutoMag);
        if (util::is_set(renderer->getRenderFlags(), RenderFlags::ShowAutoMag))
        {
            flash(_("Auto-magnitude enabled"));
            setFaintestAutoMag();
        }
        else
        {
            flash(_("Auto-magnitude disabled"));
        }
        break;


    case '\033': // Escape
    {
        cancelScript();
        if (hud->textEnterMode() != Hud::TextEnterMode::Normal)
        {
            setTextEnterMode(Hud::TextEnterMode::Normal);
        }
        else
        {
            if (sim->getObserverMode() == Observer::ObserverMode::Travelling)
                sim->setObserverMode(Observer::ObserverMode::Free);
            else
                sim->setFrame(ObserverFrame::CoordinateSystem::Universal, Selection());
            if (!sim->getTrackedObject().empty())
                sim->setTrackedObject(Selection());
        }
        flash(_("Cancel"));
        break;
    }

    case ' ':
        if (sim->getPauseState() == true)
        {
#ifdef USE_MINIAUDIO
            resumeAudioIfNeeded();
#endif

            m_scripts.setPaused(false);
            sim->setPauseState(false);
        }
        else
        {
#ifdef USE_MINIAUDIO
            pauseAudioIfNeeded();
#endif

            sim->setPauseState(true);

            // If there's a script running then pause it.  This has the
            // potentially confusing side effect of rendering nonfunctional
            // goto, center, and other movement commands.
            m_scripts.setPaused(true);
        }

        if (sim->getPauseState() == true)
        {
            if (m_scripts.allPaused())
                flash(_("Time and script are paused"));
            else
                flash(_("Time is paused"));
        }
        else
        {
            flash(_("Resume"));
        }
        break;

    case '!':
        if (editMode)
        {
            showSelectionInfo(sim->getSelection());
        }
        else
        {
            sim->setTime(astro::UTCtoTDB(astro::Date::systemDate()));
        }
        break;

    case '%':
        switch (renderer->getStarColorTable())
        {
        case ColorTableType::Enhanced:
            renderer->setStarColorTable(ColorTableType::Illuminant_E);
            flash(_("Star color: Blackbody Illuminant E"));
            break;

        case ColorTableType::Illuminant_E:
            renderer->setStarColorTable(ColorTableType::Blackbody_D65);
            flash(_("Star color: Blackbody D65"));
            break;

        case ColorTableType::Blackbody_D65:
            renderer->setStarColorTable(ColorTableType::SunWhite);
            flash(_("Star color: Blackbody (Solar Whitepoint)"));
            break;

        case ColorTableType::SunWhite:
            renderer->setStarColorTable(ColorTableType::VegaWhite);
            flash(_("Star color: Blackbody (Vega Whitepoint)"));
            break;

        case ColorTableType::VegaWhite:
            renderer->setStarColorTable(ColorTableType::Enhanced);
            flash(_("Star color: Classic"));
            break;
        }
        break;

    case '^':
        renderer->setRenderFlags(renderer->getRenderFlags() ^ RenderFlags::ShowNebulae);
        break;


    case '&':
        renderer->setLabelMode(renderer->getLabelMode() ^ RenderLabels::LocationLabels);
        break;

    case '*':
        sim->reverseObserverOrientation();
        break;

    case '?':
        if (!sim->getSelection().empty())
        {
            Vector3d v = sim->getSelection().getPosition(sim->getTime()).offsetFromKm(sim->getObserver().getPosition());
            int hours, mins;
            float secs;
            std::string buf;
            if (v.norm() >= 86400.0_c)
            {
                // Light travel time in years, if >= 1day
                buf = fmt::format(loc, fmt::runtime(_("Light travel time:  {:.4f} yr")),
                                  astro::kilometersToLightYears(v.norm()));
            }
            else
            {
                // If Light travel delay < 1 day, display in [ hr : min : sec ]
                getLightTravelDelay(v.norm(), hours, mins, secs);
                if (hours == 0)
                {
                    buf = fmt::format(loc, fmt::runtime(_("Light travel time:  {} min  {:.1f} s")),
                                      mins, secs);
                }
                else
                {
                    buf = fmt::format(loc, fmt::runtime(_("Light travel time:  {} h  {} min  {:.1f} s")),
                                      hours, mins, secs);
                }
            }
            flash(buf, 2.0);
        }
        break;

    case '-':
        if (sim->getSelection().body() &&
            (sim->getTargetSpeed() < 0.99_c))
        {
            Vector3d v = sim->getSelection().getPosition(sim->getTime()).offsetFromKm(sim->getObserver().getPosition());
            timeInfo.lightTravelFlag = !timeInfo.lightTravelFlag;
            if (timeInfo.lightTravelFlag)
            {
                flash(_("Light travel delay included"), 2.0);
                setLightTravelDelay(v.norm());
            }
            else
            {
                flash(_("Light travel delay switched off"), 2.0);
                setLightTravelDelay(-v.norm());
            }
        }
        else
        {
            flash(_("Light travel delay ignored"));
        }
        break;

    case ',':
        if (observer->getFOV() > renderer->getProjectionMode()->getMinimumFOV())
            updateFOV(observer->getFOV() / 1.05f, std::nullopt, viewManager->activeView());
        break;

    case '.':
        if (observer->getFOV() < renderer->getProjectionMode()->getMaximumFOV())
            updateFOV(observer->getFOV() * 1.05f, std::nullopt, viewManager->activeView());
        break;

    case '+':
        if (observer->getDisplayedSurface() != "")
        {
            observer->setDisplayedSurface("");
            flash(_("Using normal surface textures."));
        }
        else
        {
            observer->setDisplayedSurface("limit of knowledge");
            flash(_("Using limit of knowledge surface textures."));
        }
        break;

    case '/':
        renderer->setRenderFlags(renderer->getRenderFlags() ^ RenderFlags::ShowDiagrams);
        break;

    case '0':
        sim->selectPlanet(-1);
        break;

    case '1':
    case '2':
    case '3':
    case '4':
    case '5':
    case '6':
    case '7':
    case '8':
    case '9':
        if (!(modifiers & ControlKey))
            sim->selectPlanet(c - '1');
        break;

    case ';':
        renderer->setRenderFlags(renderer->getRenderFlags() ^ RenderFlags::ShowCelestialSphere);
        break;

    case '=':
        renderer->setLabelMode(renderer->getLabelMode() ^ RenderLabels::ConstellationLabels);
        break;

    case 'B':
        renderer->setLabelMode(renderer->getLabelMode() ^ RenderLabels::StarLabels);
        break;

    case 'C':
        if (c == 'c')
            sim->centerSelection();
        else
            sim->centerSelectionCO();
        break;

    case 'E':
        if (c == 'e')
            renderer->setLabelMode(renderer->getLabelMode() ^ RenderLabels::GalaxyLabels);
        else
            renderer->setLabelMode(renderer->getLabelMode() ^ RenderLabels::GlobularLabels);
        break;

    case 'F':
        flash(_("Follow"));
        sim->follow();
        break;

    case 'G':
        if (sim->getFrame()->getCoordinateSystem() == ObserverFrame::CoordinateSystem::Universal)
            sim->follow();
        sim->gotoSelection(5.0, Vector3f::UnitY(), ObserverFrame::CoordinateSystem::ObserverLocal);
        if (!sim->getSelection().empty())
            sim->getObserver().setLandmarkView();
        break;

    case 'H':
        sim->setSelection(sim->getUniverse()->findPath(config->homeObject, {}));
        break;

    case 'I':
        renderer->setRenderFlags(renderer->getRenderFlags() ^ RenderFlags::ShowCloudMaps);
        break;

    case 'J':
        sim->setTimeScale(-sim->getTimeScale());
        if (sim->getTimeScale() >= 0)
            flash(_("Time: Forward"));
        else
            flash(_("Time: Backward"));
        break;

    case 'K':
        if (abs(sim->getTimeScale()) > TimeInfo::MinimumTimeRate)
        {
            if (c == 'k')
                sim->setTimeScale(sim->getTimeScale() / CoarseTimeScaleFactor);
            else
                sim->setTimeScale(sim->getTimeScale() / FineTimeScaleFactor);
            auto buf = fmt::format(loc, fmt::runtime(_("Time rate: {:.6g}")), sim->getTimeScale()); // XXX %'.12g
            flash(buf);
        }
        break;

    case 'L':
        if (abs(sim->getTimeScale()) < MaximumTimeRate)
        {
            if (c == 'l')
                sim->setTimeScale(sim->getTimeScale() * CoarseTimeScaleFactor);
            else
                sim->setTimeScale(sim->getTimeScale() * FineTimeScaleFactor);
            auto buf = fmt::format(loc, fmt::runtime(_("Time rate: {:.6g}")), sim->getTimeScale());
            flash(buf);
        }
        break;

    case 'M':
        if (c == 'm')
            renderer->setLabelMode(renderer->getLabelMode() ^ RenderLabels::MoonLabels);
        else
            renderer->setLabelMode(renderer->getLabelMode() ^ RenderLabels::MinorMoonLabels);
        break;

    case 'N':
        renderer->setLabelMode(renderer->getLabelMode() ^ RenderLabels::SpacecraftLabels);
        break;

    case 'O':
        renderer->setRenderFlags(renderer->getRenderFlags() ^ RenderFlags::ShowOrbits);
        break;

    case 'P':
        if (c == 'p')
            renderer->setLabelMode(renderer->getLabelMode() ^ RenderLabels::PlanetLabels);
        else
            renderer->setLabelMode(renderer->getLabelMode() ^ RenderLabels::DwarfPlanetLabels);
        break;

    case 'R':
        if (c == 'r')
        {
            if (auto current = renderer->getResolution(); current != TextureResolution::lores)
                renderer->setResolution(static_cast<TextureResolution>(static_cast<int>(current) - 1));
        }
        else
        {
            if (auto current = renderer->getResolution(); current != TextureResolution::hires)
                renderer->setResolution(static_cast<TextureResolution>(static_cast<int>(current) + 1));
        }
        switch (renderer->getResolution())
        {
        case TextureResolution::lores:
            flash(_("Low res textures"));
            break;
        case TextureResolution::medres:
            flash(_("Medium res textures"));
            break;
        case TextureResolution::hires:
            flash(_("High res textures"));
            break;
        }
        break;

    case 'Q':
        sim->setTargetSpeed(-sim->getTargetSpeed());
        break;

    case 'S':
        sim->setTargetSpeed(0);
        break;

    case 'T':
        if (sim->getTrackedObject().empty())
            sim->setTrackedObject(sim->getSelection());
        else
            sim->setTrackedObject(Selection());
        break;

    case 'U':
        if (c == 'u')
            renderer->setRenderFlags(renderer->getRenderFlags() ^ RenderFlags::ShowGalaxies);
        else
            renderer->setRenderFlags(renderer->getRenderFlags() ^ RenderFlags::ShowGlobulars);
        break;

    case 'V':
        setHudDetail((getHudDetail() + 1) % 3);
        break;

    case 'W':
        if (c == 'w')
            renderer->setLabelMode(renderer->getLabelMode() ^ RenderLabels::AsteroidLabels);
        else
            renderer->setLabelMode(renderer->getLabelMode() ^ RenderLabels::CometLabels);
        break;

    case 'X':
        sim->setTargetSpeed(sim->getTargetSpeed());
        break;

    case 'Y':
        flash(_("Sync Orbit"));
        sim->geosynchronousFollow();
        break;

    case ':':
        flash(_("Lock"));
        sim->phaseLock();
        break;

    case '"':
        flash(_("Chase"));
        sim->chase();
        break;

    case '[':
        if (renderer->getExposureMode() == ExposureMode::Auto)
        {
            renderer->setAutoExposureCompensation(renderer->getAutoExposureCompensation() - 0.25f);
            auto buf = fmt::format(loc, fmt::runtime(_("Exposure compensation: {:+.2f} EV")), renderer->getAutoExposureCompensation());
            flash(buf);
        }
        else if (renderer->getExposureMode() == ExposureMode::Manual)
        {
            renderer->setCameraExposure(renderer->getCameraExposure() / 1.1f);
            auto buf = fmt::format(loc, fmt::runtime(_("Camera exposure: {:.3g}")), renderer->getCameraExposure());
            flash(buf);
        }
        else if (renderer->getStarStyle() == StarStyle::PointSpreadFunction)
        {
            renderer->setStarExposure(renderer->getStarExposure() / 1.1f);
            auto buf = fmt::format(loc, fmt::runtime(_("Star exposure: {:.3f}")), renderer->getStarExposure());
            flash(buf);
        }
        else if (!util::is_set(renderer->getRenderFlags(), RenderFlags::ShowAutoMag))
        {
            if (sim->getFaintestVisible() > 1.0f)
            {
                setFaintest(sim->getFaintestVisible() - 0.2f);
                auto buf = fmt::format(loc, fmt::runtime(_("Magnitude limit: {:.2f}")), sim->getFaintestVisible());
                flash(buf);
            }
        }
        else if (renderer->getFaintestAM45deg() > 6.0f)
        {
            renderer->setFaintestAM45deg(renderer->getFaintestAM45deg() - 0.1f);
            setFaintestAutoMag();
            auto buf = fmt::format(loc, fmt::runtime(_("Auto magnitude limit at 45 degrees:  {:.2f}")), renderer->getFaintestAM45deg());
            flash(buf);
        }
        break;

    case '\\':
        sim->setTimeScale(1.0f);
        break;

    case ']':
        if (renderer->getExposureMode() == ExposureMode::Auto)
        {
            renderer->setAutoExposureCompensation(renderer->getAutoExposureCompensation() + 0.25f);
            auto buf = fmt::format(loc, fmt::runtime(_("Exposure compensation: {:+.2f} EV")), renderer->getAutoExposureCompensation());
            flash(buf);
        }
        else if (renderer->getExposureMode() == ExposureMode::Manual)
        {
            renderer->setCameraExposure(renderer->getCameraExposure() * 1.1f);
            auto buf = fmt::format(loc, fmt::runtime(_("Camera exposure: {:.3g}")), renderer->getCameraExposure());
            flash(buf);
        }
        else if (renderer->getStarStyle() == StarStyle::PointSpreadFunction)
        {
            renderer->setStarExposure(renderer->getStarExposure() * 1.1f);
            auto buf = fmt::format(loc, fmt::runtime(_("Star exposure: {:.3f}")), renderer->getStarExposure());
            flash(buf);
        }
        else if (!util::is_set(renderer->getRenderFlags(), RenderFlags::ShowAutoMag))
        {
            if (sim->getFaintestVisible() < 15.0f)
            {
                setFaintest(sim->getFaintestVisible() + 0.2f);
                auto buf = fmt::format(loc, fmt::runtime(_("Magnitude limit: {:.2f}")), sim->getFaintestVisible());
                flash(buf);
            }
        }
        else if (renderer->getFaintestAM45deg() < 12.0f)
        {
            renderer->setFaintestAM45deg(renderer->getFaintestAM45deg() + 0.1f);
            setFaintestAutoMag();
            auto buf = fmt::format(loc, fmt::runtime(_("Auto magnitude limit at 45 degrees:  {:.2f}")), renderer->getFaintestAM45deg());
            flash(buf);
        }
        break;

    case '`':
        hud->hudSettings().showFPSCounter = !hud->hudSettings().showFPSCounter;
        break;

    case '{':
        {
            if (renderer->getAmbientLightLevel() > 0.05f)
                renderer->setAmbientLightLevel(renderer->getAmbientLightLevel() - 0.05f);
            else
                renderer->setAmbientLightLevel(0.0f);
            auto buf = fmt::format(loc, fmt::runtime(_("Ambient light level:  {:.2f}")), renderer->getAmbientLightLevel());
            flash(buf);
        }
        break;

    case '}':
        {
            if (renderer->getAmbientLightLevel() < 0.95f)
                renderer->setAmbientLightLevel(renderer->getAmbientLightLevel() + 0.05f);
            else
                renderer->setAmbientLightLevel(1.0f);
            auto buf = fmt::format(loc, fmt::runtime(_("Ambient light level:  {:.2f}")), renderer->getAmbientLightLevel());
            flash(buf);
        }
        break;

    case '(':
    case ')':
        if (!renderer->usesCalibratedLighting())
        {
            if (C == '(')
                Galaxy::decreaseLightGain();
            else
                Galaxy::increaseLightGain();
            auto buf = fmt::format(loc, fmt::runtime(_("Light gain: {:3.0f} %")), Galaxy::getLightGain() * 100.0f);
            flash(buf);
        }
        break;

    case '~':
        showConsole = !showConsole;
        break;

    case '@':
        // TODO: 'Edit mode' should be eliminated; it can be done better
        // with a Lua script.
        editMode = !editMode;
        break;
    }
}


void CelestiaCore::charEnteredAutoComplete(const char* c_p)
{
    switch (hud->textInput().charEntered(sim.get(), c_p, util::is_set(renderer->getLabelMode(), RenderLabels::LocationLabels)))
    {
    case CharEnteredResult::Finished:
        updateSelectionFromInput();
        [[fallthrough]];

    case CharEnteredResult::Cancelled:
        setTextEnterMode(hud->textEnterMode() & ~Hud::TextEnterMode::AutoComplete);
        [[fallthrough]];

    default: // CharEnteredResult::Normal
        return;
    }
}


void CelestiaCore::updateSelectionFromInput()
{
    auto textInput = hud->textInput();

    Selection sel;
    // Prefer selected completion, then search with typed text
    if (auto selectedCompletion = textInput.getSelectedCompletion(); selectedCompletion.has_value())
        sel = selectedCompletion.value();
    else if (auto typedText = textInput.getTypedText(); !typedText.empty())
        sel = sim->findObjectFromPath(typedText, true);

    if (!sel.empty())
        sim->setSelection(sel);
}


void CelestiaCore::getLightTravelDelay(double distanceKm, int& hours, int& mins, float& secs)
{
    // light travel time in hours
    double lt = distanceKm / (3600.0_c);
    hours = (int) lt;
    double mm = (lt - hours) * 60;
    mins = (int) mm;
    secs = (float) ((mm  - mins) * 60);
}


void CelestiaCore::setLightTravelDelay(double distanceKm)
{
    // light travel time in days
    double lt = distanceKm / (86400.0_c);
    sim->setTime(sim->getTime() - lt);
}


bool CelestiaCore::getAltAzimuthMode() const
{
    return altAzimuthMode;
}

void CelestiaCore::setAltAzimuthMode(bool enable)
{
    dragInertia.reset();
    altAzimuthMode = enable;
}

void CelestiaCore::start()
{
    time_t curtime = time(nullptr);
    start(astro::UTCtoTDB((double) curtime / 86400.0 + (double) astro::Date(1970, 1, 1)));
}

void CelestiaCore::start(double t)
{
    if (!config->paths.initScriptFile.empty())
    {
        // using the KdeAlerter in runScript would create an infinite loop,
        // break it here by resetting config->initScriptFile:
        std::filesystem::path filename(config->paths.initScriptFile);
        // Don't use {} as it will throw error C2593 on MSVC
        config->paths.initScriptFile = std::filesystem::path();
        runScript(filename);
    }

    // Set the simulation starting time to the current system time
    sim->setTime(t);
    sim->update(0.0);

    sysTime = timer->getTime();

    if (!startURL.empty())
        goToUrl(startURL);
}

void CelestiaCore::setStartURL(const string &url)
{
    if (!url.substr(0, 4).compare("cel:"))
    {
        startURL = url;
        // Don't use {} as it will throw error C2593 on MSVC
        config->paths.initScriptFile = std::filesystem::path();
    }
    else
    {
        config->paths.initScriptFile = url;
    }
}

void CelestiaCore::tick()
{
    tick(timer->getTime() - sysTime);
}

void CelestiaCore::tick(double dt)
{
    sysTime += dt;

    // The time step is normally driven by the system clock; however, when
    // recording a movie, we fix the time step the frame rate of the movie.
    if (movieCapture != nullptr && recording)
        dt = 1.0 / static_cast<double>(movieCapture->getFrameRate());

    // Preserve the single-script pause behavior when every script is paused.
    if (m_scripts.allPaused())
        dt = 0.0;

    timeInfo.currentTime += dt;

    // Mouse wheel zoom
    if (zoomMotion != 0.0f)
    {
        double span = 0.1;
#if 0
        double fraction;

        if (currentTime - zoomTime >= span)
            fraction = (zoomTime + span) - (currentTime - dt);
        else
            fraction = dt / span;
#endif

        // sim->changeOrbitDistance(zoomMotion * (float) fraction);
        if (timeInfo.currentTime - zoomTime >= span)
            zoomMotion = 0.0f;
    }

    // Mouse wheel dolly
    if (dollyMotion != 0.0)
    {
        double span = 0.1;
        double fraction;

        if (timeInfo.currentTime - dollyTime >= span)
            fraction = (dollyTime + span) - (timeInfo.currentTime - dt);
        else
            fraction = dt / span;

        sim->changeOrbitDistance((float) (dollyMotion * fraction));
        if (timeInfo.currentTime - dollyTime >= span)
            dollyMotion = 0.0f;
    }

    // Keyboard dolly
    if (keysPressed[Key_Home])
        sim->changeOrbitDistance((float) (-dt * 2));
    if (keysPressed[Key_End])
        sim->changeOrbitDistance((float) (dt * 2));

    // Keyboard rotate
    Vector3d av = sim->getObserver().getAngularVelocity();
    Vector3d inputAV = sim->getObserver().getInputAngularVelocity();

    double decayFactor = std::exp(-dt * static_cast<double>(RotationDecay));
    av = av * decayFactor;
    inputAV = inputAV * decayFactor;

    float fov = sim->getActiveObserver()->getFOV() / stdFOV;
    Selection refObject = sim->getObserver().getOrbitCenter({});

    // Handle arrow keys; disable them when the log console is displayed,
    // because then they're used to scroll up and down.
    if (!showConsole)
    {
        if (!altAzimuthMode)
        {
            if (keysPressed[Key_Left])
                av += Vector3d::UnitZ() * (dt * -KeyRotationAccel);
            if (keysPressed[Key_Right])
                av += Vector3d::UnitZ() * (dt * KeyRotationAccel);
            if (keysPressed[Key_Down])
                av += Vector3d::UnitX() * (dt * fov * -KeyRotationAccel);
            if (keysPressed[Key_Up])
                av += Vector3d::UnitX() * (dt * fov * KeyRotationAccel);
        }
        else
        {
            if (!refObject.empty())
            {
                Quaterniond orientation = sim->getObserver().getOrientation();
                Vector3d up = sim->getObserver().getPosition().offsetFromKm(refObject.getPosition(sim->getTime()));
                up.normalize();

                Vector3d v = up * (KeyRotationAccel * dt);
                v = orientation * v;

                if (keysPressed[Key_Left])
                    av -= v;
                if (keysPressed[Key_Right])
                    av += v;
                if (keysPressed[Key_Down])
                    av += Vector3d::UnitX() * (dt * fov * -KeyRotationAccel);
                if (keysPressed[Key_Up])
                    av += Vector3d::UnitX() * (dt * fov * KeyRotationAccel);
            }
        }
    }

    if (keysPressed[Key_NumPad4])
        av += Vector3d(0.0, dt * fov * -KeyRotationAccel, 0.0);
    if (keysPressed[Key_NumPad6])
        av += Vector3d(0.0, dt * fov * KeyRotationAccel, 0.0);
    if (keysPressed[Key_NumPad2])
        av += Vector3d(dt * fov * -KeyRotationAccel, 0.0, 0.0);
    if (keysPressed[Key_NumPad8])
        av += Vector3d(dt * fov * KeyRotationAccel, 0.0, 0.0);
    if (keysPressed[Key_NumPad7] || joyButtonsPressed[JoyButton7])
        av += Vector3d(0.0, 0.0, dt * -KeyRotationAccel);
    if (keysPressed[Key_NumPad9] || joyButtonsPressed[JoyButton8])
        av += Vector3d(0.0, 0.0, dt * KeyRotationAccel);

    //Use Boolean to indicate if sim->setTargetSpeed() is called
    bool bSetTargetSpeed = false;
    if (joystickRotation != Vector3f::Zero())
    {
        bSetTargetSpeed = true;

        av += (dt * KeyRotationAccel) * joystickRotation.cast<double>();
        sim->setTargetSpeed(sim->getTargetSpeed());
    }

    if (keysPressed[Key_NumPad5])
        av = av * exp(-dt * RotationBraking);

    sim->getObserver().setAngularVelocity(av);

    if (joystickRightRotation != Vector3f::Zero())
        inputAV += (dt * KeyRotationAccel) * joystickRightRotation.cast<double>();

    sim->getObserver().setInputAngularVelocity(inputAV);

    if (keysPressed[static_cast<int>('A')] || joyButtonsPressed[JoyButton2])
    {
        bSetTargetSpeed = true;

        if (float currentSpeed = sim->getTargetSpeed(); currentSpeed != 0.0f)
            sim->setTargetSpeed(currentSpeed * std::exp(static_cast<float>(dt) * 3.0f * accelerationCoefficient));
        else
            sim->setTargetSpeed(0.1f);
    }
    if (keysPressed[static_cast<int>('Z')] || joyButtonsPressed[JoyButton1])
    {
        if (float currentSpeed = sim->getTargetSpeed(); currentSpeed != 0.0f)
        {
            bSetTargetSpeed = true;
            if (std::abs(currentSpeed) < 0.1f)
                sim->setTargetSpeed(0.0f);
            else
                sim->setTargetSpeed(currentSpeed / std::exp(static_cast<float>(dt) * 3.0f * decelerationCoefficient));
        }
    }
    if (!bSetTargetSpeed && av.norm() > MIN_SIG_ANGULAR_SPEED)
    {
        // Force observer velocity vector to align with observer direction if an observer
        // angular velocity still exists.
        sim->setTargetSpeed(sim->getTargetSpeed());
    }

    if (!refObject.empty() && (shiftKeysPressed[Key_Left] || shiftKeysPressed[Key_Right] ||
                               shiftKeysPressed[Key_Up] || shiftKeysPressed[Key_Down]))
    {
        Quaternionf q = Quaternionf::Identity();
        float coarseness = sim->getObserver().getOrbitCoarseness(sim->getSelection());

        if (shiftKeysPressed[Key_Left])
            q = q * math::YRotation((float) (dt * -KeyRotationAccel * coarseness));
        if (shiftKeysPressed[Key_Right])
            q = q * math::YRotation((float) (dt *  KeyRotationAccel * coarseness));
        if (shiftKeysPressed[Key_Up])
            q = q * math::XRotation((float) (dt * -KeyRotationAccel * coarseness));
        if (shiftKeysPressed[Key_Down])
            q = q * math::XRotation((float) (dt *  KeyRotationAccel * coarseness));
        sim->orbit(q);
    }

    std::optional<UniversalCoord> positionBeforeScripts;
    Quaterniond orientationBeforeScripts;
    if (dragInertia && (!m_scripts.empty() || m_scriptHook != nullptr))
    {
        positionBeforeScripts = sim->getObserver().getPosition();
        orientationBeforeScripts = sim->getObserver().getOrientation();
    }

    if (!m_scripts.empty())
    {
        m_scripts.tick(dt);
        updateScriptKeyboardInput();
    }
    if (m_scriptHook != nullptr)
        m_scriptHook->call("tick", dt);

    if (dragInertia && positionBeforeScripts.has_value() &&
        (!positionBeforeScripts->offsetFromKm(sim->getObserver().getPosition()).isZero(0.0) ||
         orientationBeforeScripts.coeffs() != sim->getObserver().getOrientation().coeffs()))
        dragInertia.reset();

    auto altAzActive = altAzimuthMode && !refObject.empty();
    std::optional<Quaterniond> beforePitch;
    auto savePitch = [&]()
    {
        const auto& eye = sim->getObserver();
        if (altAzActive && eye.getMode() == Observer::ObserverMode::Free && eye.getTrackedObject().empty())
            beforePitch = eye.getFrame()->convertFromUniversal(eye.getOrientation(), eye.getTime());
    };

    if (dragInertia && dragInertia->motion.coasting())
    {
        if (!dragInertia->matches(*sim, viewManager->activeView()) ||
            keysPressed.any() ||
            shiftKeysPressed.any() ||
            joyButtonsPressed.any() ||
            joystickRotation != Vector3f::Zero() || joystickRightRotation != Vector3f::Zero())
            dragInertia.reset();
        else
        {
            auto now = DragInertia::Clock::now();
            auto q = dragInertia->motion.advance(std::chrono::duration<double>(now - dragInertia->lastTick).count());
            dragInertia->lastTick = now;
            if (q.vec().squaredNorm() > 0.0f)
            {
                if (dragInertia->motion.isOrbit())
                {
                    sim->orbit(q);
                }
                else
                {
                    savePitch();
                    sim->rotate(q);
                }
            }
            if (!dragInertia->motion.coasting())
                dragInertia.reset();
        }
    }

    // Orbit motion moves the eye and camera together. Only undo manual pitch,
    // in the observer frame so a rotating reference continues to advance.
    if (altAzActive && !beforePitch && (!av.isZero() || !inputAV.isZero()))
        savePitch();
    bool travelling = altAzActive && sim->getObserverMode() == Observer::ObserverMode::Travelling;
    sim->update(dt);

    if (altAzActive)
    {
        Observer& observer = sim->getObserver();
        Vector3d upWorld = observer.getPosition().offsetFromKm(
            refObject.getPosition(sim->getTime()));
        if (double upN = upWorld.norm(); upN > 0.0)
        {
            upWorld /= upN;
            Quaterniond q = observer.getOrientation();
            Vector3d up = q * upWorld;

            // A journey can finish at a pole. Only allow pitch back toward
            // the horizon, not through the pole onto the inverted side.
            constexpr double kZenithLimit = 0.05; // sin(~3 deg)
            if (beforePitch)
            {
                auto previous = observer.getFrame()->convertToUniversal(*beforePitch, observer.getTime());
                Vector3d previousUp = previous * upWorld;
                // Use elevation, not a particular input axis: a rolled camera
                // can approach the pole using either joystick axis.
                double from = previousUp.head<2>().norm();
                double to = up.head<2>().norm();
                bool approaching = to <= kZenithLimit && to + 1.0e-12 < from;
                // Opposite horizontal headings catch a step across the entire cone.
                Vector3d oldAxis = previous.conjugate() * Vector3d::UnitZ();
                Vector3d newAxis = q.conjugate() * Vector3d::UnitZ();
                bool crossing = from < 1.0e-12 ? up.y() < -1.0e-12
                    : !up.isApprox(previousUp) && oldAxis.cross(upWorld).dot(newAxis.cross(upWorld)) < -1.0e-12;
                if (approaching || crossing)
                {
                    observer.setOrientation(previous);
                    observer.setAngularVelocity(Vector3d::Zero());
                    dragInertia.reset();
                    up = previousUp;
                    q = previous;
                }
            }
            if (up.head<2>().norm() > kZenithLimit)
            {
                double roll = std::atan2(up.x(), up.y());
                // Journeys replace the orientation each tick. Fade out their
                // leveling as the horizon disappears instead of cutting it off.
                if (travelling)
                {
                    roll *= std::min(1.0, (up.head<2>().norm() - kZenithLimit) / 0.15);
                }
                else
                {
                    double maxRoll = 2.0 * std::max(0.0, dt);
                    roll = std::clamp(roll, -maxRoll, maxRoll);
                }
                observer.setOrientation(Eigen::AngleAxisd(roll, Vector3d::UnitZ()) * q);
            }
        }
    }

    if (m_scriptHook != nullptr)
    {
        std::optional<UniversalCoord> positionBeforePostTick;
        Quaterniond orientationBeforePostTick;
        if (dragInertia)
        {
            positionBeforePostTick = sim->getObserver().getPosition();
            orientationBeforePostTick = sim->getObserver().getOrientation();
        }
        m_scriptHook->call("posttick", dt);
        if (dragInertia && positionBeforePostTick.has_value() &&
            (!positionBeforePostTick->offsetFromKm(sim->getObserver().getPosition()).isZero(0.0) ||
             orientationBeforePostTick.coeffs() != sim->getObserver().getOrientation().coeffs()))
            dragInertia.reset();
    }
}


void CelestiaCore::setPhysicalSize(int w, int h)
{
    metrics.physicalWidth = w;
    metrics.physicalHeight = h;
}

void CelestiaCore::setSceneDepthRequired(bool required)
{
    sceneDepthRequired = required;
}

void CelestiaCore::draw()
{
    if (viewUpdateRequired())
    {
        auto output = currentFrameTarget();
        if (output.binding.belongsTo(renderer->device().targets()))
            drawFrame(output);
        else if (recording)
            recordPause();
    }
}

void CelestiaCore::draw(const gpu::FrameTarget& output)
{
    if (!viewUpdateRequired())
        return;
    if (prepareFrameTarget(output))
        drawFrame(output);
    else if (recording)
        recordPause();
}

void CelestiaCore::drawFrame(const gpu::FrameTarget& output)
{
    // Keep the drawable free until every split view has finished its offscreen passes.
    const bool split = viewManager->views().size() > 1;
    const bool defer = split && metrics.physicalWidth == 0 && (output.source ||
        (!sceneDepthRequired && renderer->device().targets().deferPresentation(output.binding)));
    bool complete = true;
    resourceSystem->beginViewGroup();
    for (const auto view : viewManager->views())
        complete &= drawView(view, output, defer ? ViewOutput::Defer : ViewOutput::Direct);
    resourceSystem->endViewGroup();

    if (renderer->getExposureMode() == ExposureMode::Auto && viewManager->activeView()->autoExposure != nullptr)
        renderer->setAutoCameraExposure(viewManager->activeView()->autoExposure->exposure());

    if (defer && complete)
        complete = presentViews(output);

    // Reset to render to the main window
    if (split)
        renderer->setRenderRegion(0, 0, metrics.width, metrics.height, false);

    if (!complete && (output.source || defer))
    {
        if (output.source)
            output.source->discard();
        else
            output.binding.bind();
        if (recording)
            recordPause();
        return;
    }

    const bool explicitPasses = renderer->device().requiresExplicitPasses();
    const bool toggleAA = !explicitPasses && renderer->isMSAAEnabled();
    if (toggleAA && util::is_set(renderer->getRenderFlags(), RenderFlags::ShowCloudMaps))
        renderer->disableMSAA();

    if (explicitPasses)
        renderer->beginOverlay(*output.binding.renderTarget());
    renderOverlay();
    if (showConsole)
    {
        console->setFont(hud->font());
        console->setColor(1.0f, 1.0f, 1.0f, 1.0f);
        console->begin();
        console->moveBy(static_cast<float>(metrics.insetLeft), static_cast<float>(metrics.screenDpi) / 25.4f * 53.0f);
        console->render(Console::PageRows);
        console->end();
    }
    if (explicitPasses)
        complete &= renderer->endOverlay();
    if (toggleAA)
        renderer->enableMSAA();

    if (movieCapture != nullptr && recording)
    {
        bool captured = false;
        if (complete && output.width >= movieCapture->getWidth() && output.height >= movieCapture->getHeight())
        {
            if (explicitPasses)
            {
                renderer->setCaptureTarget(output.binding.renderTarget());
                captured = movieCapture->captureFrame();
                renderer->setCaptureTarget(nullptr);
            }
            else if (output.binding.supportsDirectReadbackWhileBound())
            {
                // Only errors from read-buffer selection or capture should pause recording.
                gpu::clearErrors();
                gpu::FrameReadBuffer readBuffer(gpu::FrameReadBuffer::Source::Draw);
                captured = movieCapture->captureFrame();
            }
        }
        if (!captured)
        {
            recordPause();
            GetLogger()->error("Movie capture paused: unable to capture the requested frame from this output.\n");
        }
    }

    // Frame rate counter
    nFrames++;
    if (nFrames == 100 || sysTime - fpsCounterStartTime > 10.0)
    {
        timeInfo.fps = static_cast<float>(nFrames / (sysTime - fpsCounterStartTime));
        nFrames = 0;
        fpsCounterStartTime = sysTime;
    }
}


void CelestiaCore::resize(int w, int h)
{
    dragInertia.reset();
    if (h == 0)
        h = 1;

    if (renderer != nullptr)
    {
        renderer->setViewport(0, 0, w, h);
        renderer->resize(w, h);
    }
    hud->setWindowSize(w, h);
    console->setScale(w, h);
    metrics.width = w;
    metrics.height = h;

    setFOVFromZoom();
    if (m_scriptHook != nullptr && m_scriptHook->call("resize", static_cast<float>(w), static_cast<float>(h)))
        return;
}

gpu::FrameTarget CelestiaCore::currentFrameTarget()
{
    auto& targets = renderer->device().targets();
    auto framebuffer = targets.current();
    // A frontend can replace the depth attachment without changing the FBO name.
    return { framebuffer, metrics.width, metrics.height, framebuffer.depthBitsWhileBound(), targets.currentSamples() };
}

bool CelestiaCore::prepareFrameTarget(const gpu::FrameTarget& output, const View* view)
{
    auto& device = renderer->device();
    if (output.width <= 0 || output.height <= 0 || output.samples < 1 ||
        !output.binding.belongsTo(device.targets()) || (!device.requiresExplicitPasses() && !output.binding.bind()))
        return false;
    if (device.requiresExplicitPasses())
    {
        auto* target = output.binding.renderTarget();
        if (!target || target->width() != static_cast<unsigned int>(output.width) ||
            target->height() != static_cast<unsigned int>(output.height) || target->samples() != output.samples)
            return false;
    }
    if (output.width != metrics.width || output.height != metrics.height)
    {
        // A resize hook can close the view that owns a standalone view's camera.
        const auto* observer = view != nullptr ? view->observer : nullptr;
        const auto* owner = observer != nullptr ? getViewByObserver(observer) : nullptr;
        resize(output.width, output.height);
        if (owner != nullptr && getViewByObserver(observer) != owner)
            return false;
    }
    return true;
}

void CelestiaCore::draw(View* view)
{
    if (view->type == View::ViewWindow)
    {
        auto output = currentFrameTarget();
        if (output.binding.belongsTo(renderer->device().targets()))
            drawView(view, output);
    }
}

void CelestiaCore::draw(View* view, const gpu::FrameTarget& output)
{
    if (view->type == View::ViewWindow && prepareFrameTarget(output, view))
    {
        if (!drawView(view, output, output.samples > 1 ? ViewOutput::Resolve : ViewOutput::Direct) && output.source)
            output.source->discard();
    }
}

bool CelestiaCore::presentViews(const gpu::FrameTarget& output)
{
    std::unique_ptr<gpu::CommandEncoder> encoder;
    gpu::RenderPassEncoder* pass = nullptr;
    if (output.source)
    {
        encoder = renderer->createCommandEncoder();
        if (!encoder || !output.source->acquireDrawable())
            return false;
        gpu::PassLoad load{ .clear = gpu::Attachment::Color };
        load.color[3] = renderer->getTransparentBackground() ? 0.0f : 1.0f;
        pass = encoder->beginRenderPass({ *output.binding.renderTarget(), load });
        if (!pass)
            return false;
    }
    else
    {
        renderer->setRenderRegion(0, 0, output.width, output.height, false);
        if (!presentationEffect->beginPass(renderer, output.binding))
            return false;
    }

    for (const auto view : viewManager->views())
    {
        if (view->type != View::ViewWindow)
            continue;
        auto [x, y, width, height] = view->pixelViewport(output.width, output.height);
        if (width <= 0 || height <= 0)
            continue;
        auto* source = view->getFBO(static_cast<int>(viewportEffects.size()));
        if (pass)
        {
            if (!pass->setRenderRegion(x, y, width, height) ||
                !presentationEffect->encode(*renderer, *pass, *source, *output.binding.renderTarget()))
                return false;
        }
        else
        {
            renderer->setRenderRegion(x, y, width, height);
            if (!presentationEffect->render(renderer, source, width, height))
                return false;
        }
    }
    return !pass || (pass->end() && renderer->device().submit(encoder->finish()));
}

bool CelestiaCore::drawView(View* view, const gpu::FrameTarget& output, ViewOutput mode)
{
    if (view->type != View::ViewWindow)
        return true;

    if (needsUpdateFonts)
    {
        needsUpdateFonts = false;
        renderer->updateFonts();
        hud->updateFonts();
    }

    int nEffects = static_cast<int>(viewportEffects.size());
    if (presentationEffect == nullptr || sceneDisplayEffect == nullptr)
    {
        GetLogger()->error("No viewport presentation pass configured.\n");
        return false;
    }

    const auto viewport = view->pixelViewport(output.width, output.height);
    const auto [x, y, viewWidth, viewHeight] = viewport;
    const bool foveated = metrics.physicalWidth > 0 && metrics.physicalHeight > 0;
    const auto [px, py, pw, ph] = foveated ? view->pixelViewport(metrics.physicalWidth, metrics.physicalHeight)
                                           : viewport;
    if (viewWidth <= 0 || viewHeight <= 0 || pw <= 0 || ph <= 0)
        return true;

    auto screenFbo = output.binding;
    const bool explicitPasses = renderer->device().requiresExplicitPasses();
    bool autoExposure = renderer->getExposureMode() == ExposureMode::Auto;
    const bool useOutputDepth = sceneDepthRequired && output.depthBits > 0;
    bool needsComposition = mode == ViewOutput::Defer || (!explicitPasses && output.depthBits < 24);
    auto disableMeter = [&]()
    {
        renderer->setExposureMode(ExposureMode::Legacy);
        view->autoExposure.reset();
        autoExposure = false;
    };
    if (autoExposure)
    {
        if (view->autoExposure == nullptr)
            view->autoExposure = std::make_unique<AutoExposure>(renderer->getCameraExposure());
        if (!renderer->device().targets().supportsMetering() || !view->autoExposure->advance(timer->getTime()))
            disableMeter();
    }
    else
    {
        view->autoExposure.reset();
    }
    auto updateFBOs = [&]()
    {
        sceneDisplayEffect->setMetering(autoExposure);
        return view->updateFBOs(renderer->device(), viewportEffects, pw, ph,
                               needsComposition, sceneSamples, output.samples);
    };
    if (!updateFBOs())
    {
        if (!autoExposure)
            return false;
        disableMeter();
        if (!updateFBOs())
            return false;
    }

    renderer->setRenderRegion(0, 0, viewWidth, viewHeight, false);

    if (autoExposure)
        renderer->setAutoCameraExposure(view->autoExposure->exposure());

    const bool meterScene = view->autoExposure != nullptr && view->autoExposure->needsMetering(*renderer);
    const float lightScale = meterScene ? view->autoExposure->meterExposure() / renderer->getEffectiveCameraExposure() : 1.0f;
    auto* sceneFbo = view->getFBO(0);
    using gpu::Attachment;
    std::unique_ptr<gpu::CommandEncoder> encoder;
    gpu::RenderPassEncoder* pass = nullptr;
    if (explicitPasses)
    {
        encoder = renderer->createCommandEncoder();
        if (encoder)
        {
            auto load = renderer->scenePassLoad(meterScene);
            load.physicalLightScale = lightScale;
            pass = encoder->beginRenderPass({
                .target = *sceneFbo,
                .load = load,
                .store = {
                    .resolve = sceneFbo->isMultisample() ? load.clear & (Attachment::Color | Attachment::Meter)
                                                         : Attachment::None,
                    .discard = Attachment::Stencil,
                },
            });
        }
        if (!pass)
        {
            GetLogger()->error("Unable to begin scene render pass.\n");
            return false;
        }
    }
    // Immediate draws defer the clear until after any auxiliary galaxy pass.
    else if (!sceneFbo->binding().beginPass({}))
    {
        GetLogger()->error("Unable to prepare scene framebuffer.\n");
        screenFbo.bind();
        return false;
    }
    // Keep the allocation stable, but write and resolve physical light only at the meter's cadence.
    renderer->device().targets().setMetering(explicitPasses ? autoExposure : meterScene);
    sceneDisplayEffect->setMetering(meterScene);
    renderer->getShaderManager().setPhysicalLightScale(lightScale);

    renderer->setRingStencilEnabled(true);
    renderer->setMeteringScene(meterScene);
    auto* observer = view->observer;
    if (observer == nullptr || (view->isRootView() && view == viewManager->activeView()))
        observer = &sim->getObserver();
    sim->renderScene(*renderer, *observer, pass);
    renderer->setMeteringScene(false);
    renderer->setRingStencilEnabled(false);
    renderer->getShaderManager().setPhysicalLightScale(1.0f);

    bool ok;
    bool sampleDepth = false;
    bool restoreDepth = false;
    if (pass)
    {
        ok = pass->end() && (!autoExposure || renderer->device().targets().supportsMetering());
    }
    else
    {
        const bool annotationDepth = renderer->annotationsRequireDepth();
        const bool preserveDepth = useOutputDepth || annotationDepth;
        const bool msDepth = sceneFbo->hasMultisampleDepth();
        if (mode != ViewOutput::Defer && !annotationDepth)
            needsComposition = false;
        restoreDepth = useOutputDepth && (needsComposition || renderer->annotationsWriteDepth());
        sampleDepth = annotationDepth && (!useOutputDepth || restoreDepth) && msDepth &&
                      renderer->canSampleAnnotationDepth();
        sceneDisplayEffect->setPreserveDepth(preserveDepth && !sampleDepth, msDepth);

        // Direct multisample depth reads need the original samples, not a resolve.
        ok = sceneFbo->endPass({
            .resolve = sceneDisplayEffect->sourceAttachments(),
            .discard = preserveDepth ? Attachment::Stencil : Attachment::Stencil | Attachment::Depth,
        });
    }
    // Post-processing copies already rasterized pixels. Only geometry and annotations use the rate map.
#if defined(GL_ES) && defined(__APPLE__)
    std::optional<gl::ScopedPhysicalRasterization> physicalRasterization;
    if (foveated)
        physicalRasterization.emplace();
#endif
    sceneDisplayEffect->setBloomSource(nullptr);
    if (ok && meterScene)
    {
        if (encoder)
        {
            if (!view->autoExposure->meter(*renderer, *sceneFbo, *encoder))
                disableMeter();
        }
        else
        {
            auto immediate = renderer->createCommandEncoder();
            if (!immediate || !view->autoExposure->meter(*renderer, *sceneFbo, *immediate)
                || !renderer->device().submit(immediate->finish()) || !view->autoExposure->startReadback())
                disableMeter();
        }
    }
    const bool bloom = renderer->getBloomStrength() > 0.0f;
    if (!bloom)
    {
        view->bloom.reset();
    }
    else if (ok)
    {
        if (view->bloom == nullptr)
            view->bloom = std::make_unique<Bloom>();
        if (encoder ? view->bloom->encode(*renderer, *encoder, *sceneFbo)
                    : view->bloom->render(*renderer, *sceneFbo))
        {
            sceneDisplayEffect->setBloomSource(view->bloom->output());
        }
        else
        {
            renderer->setBloomStrength(0.0f);
            view->bloom.reset();
        }
    }

    if (encoder)
    {
        auto* target = screenFbo.renderTarget();
        auto* composition = needsComposition ? view->getFBO(nEffects) : target;
        sceneDisplayEffect->setPreserveDepth(sceneDepthRequired && !needsComposition &&
                                             target->layout().depth != gpu::RenderTarget::DepthFormat::None,
                                             sceneFbo->hasMultisampleDepth());
        gpu::PassStore outputStore;
        if (mode == ViewOutput::Resolve)
            outputStore = { .resolve = Attachment::Color, .preserveResolvedColor = true };
        gpu::PassStore compositionStore;
        if (needsComposition && composition->isMultisample())
            compositionStore.resolve = Attachment::Color;
        if (ok && !needsComposition && output.source && !output.source->acquireDrawable())
        {
            renderer->discardAnnotations();
            return false;
        }
        auto* display = ok ? encoder->beginRenderPass({
            .target = *composition,
            .load = { .discard = needsComposition ? Attachment::Color : Attachment::None },
            .store = needsComposition ? compositionStore : outputStore,
        }) : nullptr;
        ok = display && (needsComposition || display->setRenderRegion(x, y, viewWidth, viewHeight)) &&
             sceneDisplayEffect->encode(*renderer, *display, *sceneFbo, *composition);
        if (!ok && sceneFbo->hasMeter())
        {
            // Discard the incomplete recording and free the meter before drawing without it.
            encoder.reset();
            renderer->discardAnnotations();
            disableMeter();
            return drawView(view, output, mode);
        }
        if (ok)
        {
            renderer->renderAnnotations(sceneFbo, display, needsComposition ? 0 : x,
                                        needsComposition ? 0 : output.height - y - viewHeight);
            ok = display->end();
        }
        if (ok && needsComposition && mode != ViewOutput::Defer)
        {
            gpu::PassLoad load;
            if (viewWidth == output.width && viewHeight == output.height)
            {
                load.clear = Attachment::Color;
                load.color[3] = renderer->getTransparentBackground() ? 0.0f : 1.0f;
            }
            if (output.source && !output.source->acquireDrawable())
                return false;
            auto* present = encoder->beginRenderPass({ *target, load, outputStore });
            ok = present && present->setRenderRegion(x, y, viewWidth, viewHeight) &&
                 presentationEffect->encode(*renderer, *present, *composition, *target) && present->end();
        }
        ok = ok && renderer->device().submit(encoder->finish());
        if (!ok)
        {
            GetLogger()->error("Unable to present scene render pass.\n");
        }
        else if (meterScene && view->autoExposure && !view->autoExposure->startReadback())
        {
            disableMeter();
        }
        return ok;
    }

    if (foveated)
        renderer->setRenderRegion(0, 0, pw, ph, false);
    for (int i = 0; ok && i < nEffects; i++)
    {
        auto* src = view->getFBO(i);
        auto& effect = *viewportEffects[i];
        if (i != 0)
        {
            auto inputs = effect.sourceAttachments();
            if (!src->endPass({ .resolve = inputs, .discard = Attachment::Depth & ~inputs }))
            {
                ok = false;
                break;
            }
        }
        bool toScreen = !needsComposition && i == nEffects - 1;
        if (toScreen)
            renderer->setRenderRegion(px, py, pw, ph);
        else if (i == 0 && (meterScene || bloom))
            renderer->setViewport(0, 0, pw, ph);
        auto dst = toScreen ? screenFbo : view->getFBO(i + 1)->binding();
        ok = effect.beginPass(renderer, dst) && effect.render(renderer, src, pw, ph);
    }
    if (!ok)
    {
        GetLogger()->error("Unable to render viewport effect.\n");
        renderer->discardAnnotations();
        screenFbo.bind();
        return false;
    }

#if defined(GL_ES) && defined(__APPLE__)
    physicalRasterization.reset();
#endif
    if (foveated)
        renderer->setRenderRegion(needsComposition ? 0 : x, needsComposition ? 0 : y, viewWidth, viewHeight);
    renderer->renderAnnotations(sampleDepth ? sceneFbo : nullptr);
#if defined(GL_ES) && defined(__APPLE__)
    if (foveated && (needsComposition || restoreDepth))
        physicalRasterization.emplace();
#endif
    if (foveated && !needsComposition && restoreDepth)
        renderer->setRenderRegion(px, py, pw, ph);
    if (needsComposition)
    {
        auto* composition = view->getFBO(nEffects);
        auto inputs = presentationEffect->sourceAttachments();
        ok = composition->endPass({ .resolve = inputs, .discard = Attachment::Depth & ~inputs });
        if (mode == ViewOutput::Defer)
            return ok;
        renderer->setRenderRegion(px, py, pw, ph);
        ok = ok && presentationEffect->beginPass(renderer, screenFbo) &&
             presentationEffect->render(renderer, composition, pw, ph);
        if (!ok)
            GetLogger()->error("Unable to present annotated view.\n");
    }
    if (ok && restoreDepth)
        ok = sceneDisplayEffect->restoreDepth(*renderer, *sceneFbo);
#if defined(GL_ES) && defined(__APPLE__)
    physicalRasterization.reset();
#endif
    if (foveated && (needsComposition || restoreDepth))
        renderer->setRenderRegion(x, y, viewWidth, viewHeight);
    screenFbo.bind();
    return ok;
}

void CelestiaCore::setSafeAreaInsets(int left, int top, int right, int bottom)
{
    metrics.insetLeft = left;
    metrics.insetTop = top;
    metrics.insetRight = right;
    metrics.insetBottom = bottom;
}

std::tuple<int, int, int, int> CelestiaCore::getSafeAreaInsets() const
{
    return std::make_tuple(metrics.insetLeft, metrics.insetTop, metrics.insetRight, metrics.insetBottom);
}

std::tuple<int, int> CelestiaCore::getWindowDimension() const
{
    return std::make_tuple(metrics.width, metrics.height);
}

void CelestiaCore::setAccelerationCoefficient(float coefficient)
{
    accelerationCoefficient = coefficient;
}

void CelestiaCore::setDecelerationCoefficient(float coefficient)
{
    decelerationCoefficient = coefficient;
}

CelestiaCore::InteractionFlags CelestiaCore::getInteractionFlags() const
{
    return interactionFlags;
}

void CelestiaCore::setInteractionFlags(InteractionFlags flags)
{
    if (interactionFlags != flags)
        dragInertia.reset();
    interactionFlags = flags;
}

celestia::engine::ObserverFlags CelestiaCore::getObserverFlags() const
{
    return observerSettings->flags;
}

// Set method makes changes even though could technically be const
void CelestiaCore::setObserverFlags(celestia::engine::ObserverFlags flags) //NOSONAR
{
    observerSettings->flags = flags;
}

// Return true if anything changed that requires re-rendering. Otherwise, we
// can skip rendering, keep the GPU idle, and save power.
bool CelestiaCore::viewUpdateRequired() const
{
#if 1
    // Enable after 1.5.0
    return true;
#else
    bool isPaused = sim->getPauseState() || sim->getTimeScale() == 0.0;

    // See if the camera in any of the views is moving
    bool observersMoving = false;
    for (const auto v : views)
    {
        if (v->observer->getAngularVelocity().length() > 1.0e-10 ||
            v->observer->getVelocity().length() > 1.0e-12)
        {
            observersMoving = true;
            break;
        }
    }

    if (viewChanged ||
        !isPaused ||
        observersMoving ||
        dollyMotion != 0.0 ||
        zoomMotion != 0.0 ||
        (!m_scripts.empty() && !m_scripts.allPaused()) ||
        renderer->settingsHaveChanged())
    {
        return true;
    }
    else
    {
        return false;
    }
#endif
}


void CelestiaCore::splitView(View::Type type, View* av, float splitPos)
{
    dragInertia.reset();
    switch (viewManager->splitView(sim.get(), type, av, splitPos))
    {
    case ViewSplitResult::Ignored:
        return;
    case ViewSplitResult::NotSplittable:
        flash(_("View too small to be split"));
        return;
    default: // ViewSplitResult::SplitOk
        setFOVFromZoom();
        flash(_("Added view"));
        break;
    }
}


void CelestiaCore::setFOVFromZoom()
{
    auto projectionMode = renderer->getProjectionMode();
    for (const auto v : viewManager->views())
    {
        if (v->type != View::ViewWindow)
            continue;

        projectionMode->setSize(v->width * static_cast<float>(metrics.width), v->height * static_cast<float>(metrics.height));
        v->observer->setFOV(projectionMode->getFOV(v->observer->getZoom()));
    }
}

void CelestiaCore::setZoomFromFOV()
{
    auto projectionMode = renderer->getProjectionMode();
    for (auto v : viewManager->views())
    {
        if (v-> type != View::ViewWindow)
            continue;

        projectionMode->setSize(v->width * static_cast<float>(metrics.width), v->height * static_cast<float>(metrics.height));
        v->observer->setZoom(projectionMode->getZoom(v->observer->getFOV()));
    }
}

void CelestiaCore::singleView(const View* av)
{
    dragInertia.reset();
    viewManager->singleView(sim.get(), av);
    setFOVFromZoom();
}

void CelestiaCore::setActiveView(const View* v)
{
    dragInertia.reset();
    viewManager->setActiveView(sim.get(), v);
}

void CelestiaCore::deleteView(View* v)
{
    dragInertia.reset();
    if (viewManager->deleteView(sim.get(), v))
        setFOVFromZoom();
}

bool CelestiaCore::getFramesVisible() const
{
    return viewManager->showViewFrames();
}

void CelestiaCore::setFramesVisible(bool visible)
{
    viewManager->showViewFrames(visible);
}

bool CelestiaCore::getActiveFrameVisible() const
{
    return viewManager->showActiveViewFrame();
}

void CelestiaCore::setActiveFrameVisible(bool visible)
{
    viewManager->showActiveViewFrame(visible);
}


Renderer* CelestiaCore::getRenderer() const
{
    return renderer;
}

Simulation* CelestiaCore::getSimulation() const
{
    return sim.get();
}

void CelestiaCore::showText(std::string_view s,
                            int horig, int vorig,
                            int hoff, int voff,
                            double duration)
{
    auto [emWidth, height] = hud->titleMetrics();
    hud->showText(TextPrintPosition::relative(horig, vorig, hoff, voff, emWidth, height),
                  s, duration, timeInfo.currentTime);
}

void CelestiaCore::showTextAtPixel(std::string_view s, int x, int y, double duration)
{
    hud->showText(TextPrintPosition::absolute(x, y), s, duration, timeInfo.currentTime);
}


int CelestiaCore::getTextWidth(std::string_view s) const
{
    return hud->getTextWidth(s);
}


ImageOverlay::Id CelestiaCore::addScriptImage(std::unique_ptr<ImageOverlay>&& _image)
{
    return hud->overlayManager().addImage(std::move(_image), timeInfo.currentTime);
}

bool CelestiaCore::removeScriptImage(ImageOverlay::Id id)
{
    return hud->overlayManager().removeImage(id);
}

bool CelestiaCore::setImageOverlaySize(ImageOverlay::Id id, float width, float height) const
{
    return hud->overlayManager().setImageSize(id, width, height);
}

bool CelestiaCore::setImageOverlayOffset(ImageOverlay::Id id, float x, float y) const
{
    return hud->overlayManager().setImageOffset(id, x, y);
}

void CelestiaCore::clearScriptImages()
{
    hud->overlayManager().clearImages();
}

#ifdef USE_FFMPEG
VideoOverlay::Id CelestiaCore::addVideoOverlay(std::unique_ptr<VideoOverlay>&& overlay)
{
    return hud->overlayManager().addVideo(std::move(overlay));
}

bool CelestiaCore::removeVideoOverlay(VideoOverlay::Id id)
{
    return hud->overlayManager().removeVideo(id);
}

bool CelestiaCore::seekVideoOverlay(VideoOverlay::Id id, double seconds) const
{
    return hud->overlayManager().seekVideo(id, seconds);
}

bool CelestiaCore::pauseVideoOverlay(VideoOverlay::Id id) const
{
    return hud->overlayManager().pauseVideo(id, timeInfo.currentTime);
}

bool CelestiaCore::resumeVideoOverlay(VideoOverlay::Id id) const
{
    return hud->overlayManager().resumeVideo(id, timeInfo.currentTime);
}

bool CelestiaCore::setVideoOverlaySize(VideoOverlay::Id id, float width, float height) const
{
    return hud->overlayManager().setVideoSize(id, width, height);
}

bool CelestiaCore::setVideoOverlayOffset(VideoOverlay::Id id, float x, float y) const
{
    return hud->overlayManager().setVideoOffset(id, x, y);
}

void CelestiaCore::clearVideoOverlays()
{
    hud->overlayManager().clearVideos();
}
#endif


void CelestiaCore::renderOverlay()
{
    if (m_scriptHook != nullptr)
        m_scriptHook->call("renderoverlay");

    hud->renderOverlay(metrics, sim.get(), *viewManager, movieCapture, timeInfo, !m_scripts.empty(), editMode);
}


Eigen::Vector3f CelestiaCore::getPickRay(float x, float y, const celestia::View *view) const
{
    float pickX;
    float pickY;
    float windowWidth = static_cast<float>(metrics.width);
    float windowHeight = static_cast<float>(metrics.height);

    float aspectRatio = windowWidth / windowHeight;
    view->mapWindowToView(x / windowWidth,
                          y / windowHeight,
                          pickX, pickY);
    pickX *= aspectRatio;

    // Pick ray depends on view size, setting the size from the view
    // and then restore to the size of the window
    auto projectionMode = renderer->getProjectionMode();
    projectionMode->setSize(view->width * windowWidth, view->height * windowHeight);

    Eigen::Vector3f pickRay = projectionMode->getPickRay(pickX, pickY, view->getObserver()->getZoom());

    projectionMode->setSize(windowWidth, windowHeight);
    return pickRay;
}

void CelestiaCore::updateFOV(float newFOV, const std::optional<Eigen::Vector2f> &focus, const celestia::View *view)
{
    float minFOV = renderer->getProjectionMode()->getMinimumFOV();
    float maxFOV = renderer->getProjectionMode()->getMaximumFOV();
    newFOV = std::clamp(newFOV, minFOV, maxFOV);

    // Calculate the rays at the position where the
    // dragging starts, and rotate the observer so
    // that the original position's ray stays there
    std::optional<Eigen::Vector3f> oldPickRay = std::nullopt;
    if (focus.has_value())
        oldPickRay = getPickRay(focus.value().x(), focus.value().y(), view);

    Observer *observer = view->getObserver();
    observer->setFOV(newFOV);
    setZoomFromFOV();

    if (oldPickRay.has_value())
    {
        Eigen::Vector3f newPickRay = getPickRay(focus.value().x(), focus.value().y(), view);
        observer->rotate(Eigen::Quaternionf::FromTwoVectors(oldPickRay.value(), newPickRay));
    }

    if (util::is_set(renderer->getRenderFlags(), RenderFlags::ShowAutoMag))
    {
        setFaintestAutoMag();
        auto buf = fmt::format(loc, fmt::runtime(_("Magnitude limit: {:.2f}")), sim->getFaintestVisible());
        flash(buf);
    }
}

void CelestiaCore::initLocale()
{
    /* try to set locale, fallback to "classic" */
    if (setlocale(LC_ALL, ""))
        loc = std::locale("");
    else
        fmt::print("Could not find locale, falling back to classic.\n");

    /* Force number displays into C locale. */
    setlocale(LC_NUMERIC, "C");
}

bool CelestiaCore::initSimulation(const std::filesystem::path& configFileName,
                                  const vector<std::filesystem::path>& extrasDirs,
                                  [[maybe_unused]] const vector<std::filesystem::path>& luaHooks,
                                  ProgressNotifier* progressNotifier,
                                  bool meshLod,
                                  std::shared_ptr<gpu::Device> device)
{
    if (device)
    {
        if (!renderer->setDevice(device))
            return false;
        m_device = std::move(device);
    }

    config = std::make_unique<CelestiaConfig>();
    bool hasConfig = false;
    texturePaths = std::make_shared<engine::TexturePaths>();
    if (!configFileName.empty())
    {
        hasConfig = ReadCelestiaConfig(configFileName, *config, *texturePaths);
    }
    else
    {
        hasConfig = ReadCelestiaConfig("celestia.cfg", *config, *texturePaths);

        std::filesystem::path localConfigFile = PathExp("~/.celestia.cfg");
        if (!localConfigFile.empty())
            hasConfig |= ReadCelestiaConfig(localConfigFile, *config, *texturePaths);

        localConfigFile = PathExp("~/.celestia-1.7.cfg");
        if (!localConfigFile.empty())
            hasConfig |= ReadCelestiaConfig(localConfigFile, *config, *texturePaths);

        localConfigFile = PathExp("~/.celestia/celestia.cfg");
        if (!localConfigFile.empty())
            hasConfig |= ReadCelestiaConfig(localConfigFile, *config, *texturePaths);
    }

    if (!hasConfig)
    {
        fatalError(_("Error reading configuration file."), false);
        return false;
    }

    // Set the console log size; ignore any request to use less than 100 lines
    if (config->consoleLogRows > 100)
        console->setRowCount(config->consoleLogRows);

    if (!config->paths.leapSecondsFile.empty())
        ReadLeapSecondsFile(config->paths.leapSecondsFile, leapSeconds);

#ifdef USE_SPICE
    if (!celestia::ephem::InitializeSpice())
    {
        fatalError(_("Initialization of SPICE library failed."), false);
        return false;
    }
#endif

    // Append new paths in command-line order after the configured paths.
    auto& configuredExtras = config->paths.extrasDirs;
    for (const auto& path : extrasDirs)
    {
        if (std::ranges::find(configuredExtras, path) == configuredExtras.end())
            configuredExtras.push_back(path);
    }
#ifdef CELX
    auto& configuredHooks = config->paths.luaHooks;
    for (const auto& path : luaHooks)
    {
        auto samePath = [&path](const auto& other)
        {
            std::error_code ec;
            return path == other || std::filesystem::equivalent(path, other, ec);
        };
        if (std::ranges::none_of(configuredHooks, samePath))
            configuredHooks.push_back(path);
    }
#endif

    hud = std::make_unique<Hud>(loc);

    if (!config->scriptSystemAccessPolicy.empty())
    {
        m_policyBeforeCatalogLoad = scriptSystemAccessPolicy;
        if (compareIgnoringCase(config->scriptSystemAccessPolicy, "ask") == 0)
            scriptSystemAccessPolicy = ScriptSystemAccessPolicy::Ask;
        else if (compareIgnoringCase(config->scriptSystemAccessPolicy, "allow") == 0)
            scriptSystemAccessPolicy = ScriptSystemAccessPolicy::Allow;
        else if (compareIgnoringCase(config->scriptSystemAccessPolicy, "deny") == 0)
            scriptSystemAccessPolicy = ScriptSystemAccessPolicy::Deny;
        else
            GetLogger()->warn("Unknown script system access policy {}\n", config->scriptSystemAccessPolicy);
    }

    struct PendingResources
    {
        std::shared_ptr<engine::ResourceSystem> system{ std::make_shared<engine::ResourceSystem>() };
        std::shared_ptr<engine::GeometryPaths> geometryPaths{ std::make_shared<engine::GeometryPaths>() };
        std::shared_ptr<engine::GeometryManager> geometry;
        std::unique_ptr<Universe> universe;
    };

    PendingResources pendingResources;
    auto& geometryPaths = pendingResources.geometryPaths;
    pendingResources.geometry = std::make_shared<engine::GeometryManager>(
        geometryPaths, texturePaths, *pendingResources.system, meshLod);
    pendingResources.universe = std::make_unique<Universe>(
        pendingResources.geometry, std::make_unique<engine::UrlManager>());
    auto& universe = pendingResources.universe;

    auto previousGeometryPaths = m_geometryPaths;
    if (renderer != nullptr)
        renderer->clearDynamicModels();
    m_geometryPaths = geometryPaths;

#ifdef CELX
    initLuaHook(progressNotifier);
#endif

    auto failCatalogLoad = [&](const char* message)
    {
        if (auto previous = std::exchange(m_policyBeforeCatalogLoad, std::nullopt))
            scriptSystemAccessPolicy = *previous;
#ifdef CELX
        m_scriptHook.reset();
#endif
        if (renderer != nullptr)
            renderer->clearDynamicModels();
        m_geometryPaths = std::move(previousGeometryPaths);
        fatalError(message, false);
        return false;
    };

    KeyRotationAccel = math::degToRad(config->mouse.rotateAcceleration);
    MouseRotationSensitivity = math::degToRad(config->mouse.rotationSensitivity);

    readFavoritesFile();

    // If we couldn't read the favorites list from a file, allocate
    // an empty list.
    if (favorites == nullptr)
        favorites = std::make_unique<FavoritesList>();

    /***** Load star catalogs *****/

    StarDetails::SetStarTextures(config->starTextures);

    std::unique_ptr<StarDatabase> starCatalog = loadStars(*config, progressNotifier, *geometryPaths, *texturePaths, *universe->getUrlManager());
    if (starCatalog == nullptr)
        return failCatalogLoad(_("Cannot read star database."));
    universe->setStarCatalog(std::move(starCatalog));

    /***** Load the deep sky catalogs *****/

    std::unique_ptr<DSODatabase> dsoCatalog = loadDSO(*config, progressNotifier, *geometryPaths, *universe->getUrlManager());
    if (dsoCatalog == nullptr)
        return failCatalogLoad(_("Cannot read DSO database."));
    if (renderer->usesVolumetricGalaxies())
    {
        // Preload volumes containing the catalog origin while other catalogs load.
        for (std::uint32_t i = 0; i < dsoCatalog->size(); ++i)
        {
            const auto* dso = dsoCatalog->getDSO(i);
            if (dso->getObjType() != DeepSkyObjectType::Galaxy)
                continue;
            const auto& galaxy = static_cast<const Galaxy&>(*dso);
            if (galaxy.getPosition().norm() < galaxy.getRadius())
                renderer->preloadGalaxy(galaxy, *pendingResources.system);
        }
    }
    universe->setDSOCatalog(std::move(dsoCatalog));
    m_policyBeforeCatalogLoad.reset();

    /***** Load the solar system catalogs *****/

    loadSSO(*config, progressNotifier, *universe, *geometryPaths, *texturePaths, *universe->getUrlManager());

    if (!config->paths.boundariesFile.empty())
    {
        std::ifstream boundariesFile(config->paths.boundariesFile, ios::in);
        if (!boundariesFile.good())
        {
            GetLogger()->error(_("Error opening constellation boundaries file {}.\n"),
                               config->paths.boundariesFile);
        }
        else
        {
            universe->setBoundaries(ReadBoundaries(boundariesFile));
        }
    }

    // Load destinations list
    if (!config->paths.destinationsFile.empty())
    {
        std::filesystem::path localeDestinationsFile = LocaleFilename(config->paths.destinationsFile);
        ifstream destfile(localeDestinationsFile, ios::in);
        if (destfile.good())
        {
            destinations = ReadDestinationList(destfile);
        }
    }

    renderer->setProjectionMode(std::make_shared<PerspectiveProjectionMode>(
        static_cast<float>(metrics.width), static_cast<float>(metrics.height), distanceToScreen, metrics.screenDpi));

    if (!config->measurementSystem.empty())
    {
        if (compareIgnoringCase(config->measurementSystem, "imperial") == 0)
            hud->hudSettings().measurementSystem = MeasurementSystem::Imperial;
        else if (compareIgnoringCase(config->measurementSystem, "metric") == 0)
            hud->hudSettings().measurementSystem = MeasurementSystem::Metric;
        else if (compareIgnoringCase(config->measurementSystem, "system") == 0)
            hud->hudSettings().measurementSystem = MeasurementSystem::System;
        else
            GetLogger()->warn("Unknown measurement system {}\n", config->measurementSystem);
    }

    if (!config->temperatureScale.empty())
    {
        if (compareIgnoringCase(config->temperatureScale, "kelvin") == 0)
            hud->hudSettings().temperatureScale = TemperatureScale::Kelvin;
        else if (compareIgnoringCase(config->temperatureScale, "celsius") == 0)
            hud->hudSettings().temperatureScale = TemperatureScale::Celsius;
        else if (compareIgnoringCase(config->temperatureScale, "fahrenheit") == 0)
            hud->hudSettings().temperatureScale = TemperatureScale::Fahrenheit;
        else
            GetLogger()->warn("Unknown temperature scale {}\n", config->temperatureScale);
    }

    if (!config->scriptRunMode.empty())
    {
        if (compareIgnoringCase(config->scriptRunMode, "replace") == 0)
            setScriptRunMode(ScriptRunMode::Replace);
        else if (compareIgnoringCase(config->scriptRunMode, "concurrent") == 0)
            setScriptRunMode(ScriptRunMode::Concurrent);
        else
            GetLogger()->warn("Unknown script run mode {}\n", config->scriptRunMode);
    }

    if (!config->layoutDirection.empty())
    {
        if (compareIgnoringCase(config->layoutDirection, "ltr") == 0)
            metrics.layoutDirection = LayoutDirection::LeftToRight;
        else if (compareIgnoringCase(config->layoutDirection, "rtl") == 0)
            metrics.layoutDirection = LayoutDirection::RightToLeft;
        else
            GetLogger()->warn("Unknown layout direction {}\n", config->layoutDirection);
    }

    set_or_unset(interactionFlags, InteractionFlags::ReverseWheel, config->mouse.reverseWheel);
    set_or_unset(interactionFlags, InteractionFlags::RayBasedDragging, config->mouse.rayBasedDragging);
    set_or_unset(interactionFlags, InteractionFlags::FocusZooming, config->mouse.focusZooming);

    set_or_unset(observerSettings->flags, celestia::engine::ObserverFlags::AlignCameraToSurfaceOnLand, config->observer.alignCameraToSurfaceOnLand);

    sim = std::make_unique<Simulation>(std::move(universe), observerSettings);
    geometryManager = std::move(pendingResources.geometry);
    resourceSystem = std::move(pendingResources.system);

    // Load asterisms:
    if (!config->paths.asterismsFile.empty())
        loadAsterismsFile(config->paths.asterismsFile);

    if (!util::is_set(renderer->getRenderFlags(), RenderFlags::ShowAutoMag))
    {
        sim->setFaintestVisible(config->renderDetails.faintestVisible);
    }

    viewManager = std::make_unique<ViewManager>(new View(View::ViewWindow, sim->getActiveObserver(), 0.0f, 0.0f, 1.0f, 1.0f));

    if (!compareIgnoringCase(getConfig()->mouse.cursor, "inverting crosshair"))
    {
        defaultCursorShape = CelestiaCore::InvertedCrossCursor;
    }

    if (!compareIgnoringCase(getConfig()->mouse.cursor, "arrow"))
    {
        defaultCursorShape = CelestiaCore::ArrowCursor;
    }

    if (cursorHandler != nullptr)
    {
        cursorHandler->setCursorShape(defaultCursorShape);
    }

    return true;
}

void CelestiaCore::setFontProvider(std::shared_ptr<celestia::font::Provider> provider)
{
    renderer->setFontProvider(std::move(provider));
}

static std::shared_ptr<ttf::TextureFont>
LoadFontHelper(const Renderer* renderer,
               const std::filesystem::path& configPath,
               const char* defaultKey,
               const std::filesystem::path& defaultPath,
               bool bold = false)
{
    auto fontCache = renderer->getFontCache();
    std::shared_ptr<ttf::TextureFont> font;
    if (!configPath.empty())
        font = fontCache->loadFont(configPath.is_absolute() ? configPath : "fonts" / configPath);

    if (!font && renderer->getFontProvider())
        return fontCache->loadSystemFont(defaultPath, bold);

    if (!font)
    {
        const char* translated = _(defaultKey);
        if (std::strcmp(translated, defaultKey) == 0)
        {
            font = fontCache->loadFont(defaultPath.is_absolute() ? defaultPath : "fonts" / defaultPath);
        }
        else
        {
            auto translatedPath = util::U8Path(translated);
            font = fontCache->loadFont(translatedPath.is_absolute() ? translatedPath : "fonts" / translatedPath);
        }
    }

    return font;
}

unsigned int CelestiaCore::getSceneMSAASamples() const
{
    return static_cast<unsigned int>(sceneSamples);
}

unsigned int CelestiaCore::getMaxSceneMSAASamples() const
{
    return maxSceneSamples;
}

void CelestiaCore::setSceneMSAASamples(unsigned int samples)
{
    int clampedSamples = static_cast<int>(std::clamp(samples, 1u, maxSceneSamples));
    // WebGPU exposes only one multisampled count (4x).
    if (clampedSamples > 1 && renderer->device().requiresExplicitPasses())
        clampedSamples = static_cast<int>(maxSceneSamples);
    if (sceneSamples == clampedSamples)
        return;

    sceneSamples = clampedSamples;
    renderer->markSettingsChanged();
}

bool CelestiaCore::initRenderer(engine::TextureResolution resolution,
                                std::optional<unsigned int> aaSamples,
                                bool useMesaPackInvert)
{
    maxSceneSamples = renderer->device().maxSamples();
    setSceneMSAASamples(aaSamples.value_or(config->renderDetails.getSceneAASamples()));
    celestia::engine::SetTextureAnisotropy(config->renderDetails.textures.anisotropy);

    const bool useFloatScene = renderer->device().colorBufferHalfFloat();
    if (!useFloatScene)
        GetLogger()->warn("Half-float color buffers are unavailable; using RGBA8 scene rendering "
                         "with reduced precision and clipped HDR highlights.\n");

    auto sceneEffect = std::make_unique<ViewportEffect>(useFloatScene, true, true);
    sceneDisplayEffect = sceneEffect.get();
    viewportEffects.push_back(std::move(sceneEffect));
    renderer->setRenderFlags(RenderFlags::ShowStars |
                             RenderFlags::ShowPlanets |
                             RenderFlags::ShowAtmospheres |
                             RenderFlags::ShowAutoMag);

    Renderer::DetailOptions detailOptions;
    detailOptions.orbitPathSamplePoints = config->renderDetails.orbitPathSamplePoints;
    detailOptions.atmosphereSegmentCount = config->renderDetails.atmosphere.segmentCount;
    detailOptions.cloudSegmentCount = config->renderDetails.atmosphere.cloudSegmentCount;
    detailOptions.atmosphereExtinctionThreshold = config->renderDetails.atmosphere.extinctionThreshold;
    detailOptions.shadowTextureSize = config->renderDetails.textures.shadowSize;
    detailOptions.eclipseTextureSize = config->renderDetails.textures.eclipseSize;
    detailOptions.orbitWindowEnd = config->renderDetails.orbitWindowEnd;
    detailOptions.orbitPeriodsShown = config->renderDetails.orbitPeriodsShown;
    detailOptions.linearFadeFraction = config->renderDetails.linearFadeFraction;

    detailOptions.renderAsterismsFadeStartDist = config->renderDetails.renderAsterismsFadeStartDist;
    detailOptions.renderAsterismsFadeEndDist = config->renderDetails.renderAsterismsFadeEndDist;
    detailOptions.renderBoundariesFadeStartDist = config->renderDetails.renderBoundariesFadeStartDist;
    detailOptions.renderBoundariesFadeEndDist = config->renderDetails.renderBoundariesFadeEndDist;
    detailOptions.labelConstellationsFadeStartDist = config->renderDetails.labelConstellationsFadeStartDist;
    detailOptions.labelConstellationsFadeEndDist = config->renderDetails.labelConstellationsFadeEndDist;
    detailOptions.useMesaPackInvert = useMesaPackInvert;

    // Prepare the scene for rendering.
    if (!renderer->init(metrics.width, metrics.height, detailOptions, resolution, geometryManager, texturePaths, resourceSystem))
    {
        fatalError(_("Failed to initialize renderer"), false);
        return false;
    }

    presentationEffect = std::make_unique<ViewportEffect>();

    renderer->colors = renderer->colors.linearizeSceneColors();
    m_scriptMaps.initColorMaps(renderer->colors);
    renderer->setToneMappingMode(config->renderDetails.output.toneMapping);
    renderer->setCameraExposure(config->renderDetails.output.cameraExposure);
    renderer->setAutoExposureCompensation(config->renderDetails.output.autoExposureCompensation);
    renderer->setAutoExposureMeteringRate(config->renderDetails.output.autoExposureMeteringRate);
    renderer->setExposureMode(config->renderDetails.output.exposureMode);
    renderer->setBloomStrength(config->renderDetails.output.bloomStrength);

    if (util::is_set(renderer->getRenderFlags(), RenderFlags::ShowAutoMag))
    {
        renderer->setFaintestAM45deg(renderer->getFaintestAM45deg());
        setFaintestAutoMag();
    }

    auto mainFont = LoadFontHelper(renderer, config->fonts.mainFont, N_("DEFAULT_MAIN_FONT"), "NotoSans-Regular.ttf,9");
    if (mainFont != nullptr)
        hud->font(mainFont);
    else
        std::cout << _("Error loading font; text will not be visible.\n");

    if (auto titleFont = LoadFontHelper(renderer, config->fonts.titleFont, N_("DEFAULT_TITLE_FONT"), "NotoSans-Bold.ttf,15", true);
        titleFont != nullptr)
    {
        hud->titleFont(titleFont);
    }
    else if (mainFont != nullptr)
    {
        hud->titleFont(mainFont);
    }

    // Set up the overlay
    {
    auto overlay = std::make_unique<Overlay>(*renderer);
    overlay->setTextAlignment(metrics.layoutDirection == LayoutDirection::RightToLeft
                                  ? TextLayout::HorizontalAlignment::Right
                                  : TextLayout::HorizontalAlignment::Left);
    overlay->setWindowSize(metrics.width, metrics.height);
    hud->setOverlay(std::move(overlay));
    }

    if (config->fonts.labelFont.empty())
    {
        renderer->setFont(Renderer::FontStyle::Normal, hud->font());
    }
    else
    {
        auto labelFont = LoadFontHelper(renderer, config->fonts.labelFont, N_("DEFAULT_LABEL_FONT"), "NotoSans-Regular.ttf,9");
        renderer->setFont(Renderer::FontStyle::Normal, labelFont == nullptr ? hud->font() : labelFont);
    }

    renderer->setFont(Renderer::FontStyle::Large, hud->titleFont());
    renderer->setRTL(metrics.layoutDirection == LayoutDirection::RightToLeft);
    return true;
}

/// Set the faintest visible star magnitude; adjust the renderer's
/// brightness parameters appropriately.
void CelestiaCore::setFaintest(float magnitude)
{
    sim->setFaintestVisible(magnitude);
}

/// Set faintest visible star magnitude and saturation magnitude
/// for a given field of view;
/// adjust the renderer's brightness parameters appropriately.
void CelestiaCore::setFaintestAutoMag()
{
    float faintestMag;
    renderer->autoMag(faintestMag, sim->getActiveObserver()->getZoom());
    sim->setFaintestVisible(faintestMag);
}

void CelestiaCore::fatalError(const string& msg, bool visual)
{
    if (alerter == nullptr)
    {
        if (visual)
            flash(msg);
        else
            GetLogger()->error(msg);
    }
    else
    {
        alerter->fatalError(msg);
    }
}

void CelestiaCore::setAlerter(Alerter* a)
{
    alerter = a;
}

CelestiaCore::Alerter* CelestiaCore::getAlerter() const
{
    return alerter;
}

/// Sets the cursor handler object.
/// This must be set before calling initSimulation
/// or the default cursor will not be used.
void CelestiaCore::setCursorHandler(CursorHandler* handler)
{
    cursorHandler = handler;
}

CelestiaCore::CursorHandler* CelestiaCore::getCursorHandler() const
{
    return cursorHandler;
}

void CelestiaCore::setContextMenuHandler(ContextMenuHandler* handler)
{
    contextMenuHandler = handler;
}

CelestiaCore::ContextMenuHandler* CelestiaCore::getContextMenuHandler() const
{
    return contextMenuHandler;
}

bool CelestiaCore::setHudFont(const std::filesystem::path& fontPath, unsigned int collectionIndex, float fontSize)
{
    if (auto f = renderer->getFontCache()->loadFont(fontPath, collectionIndex, fontSize); f)
    {
        hud->font(f);
        return true;
    }
    return false;
}

bool CelestiaCore::setHudTitleFont(const std::filesystem::path& fontPath, unsigned int collectionIndex, float fontSize)
{
    if (auto f = renderer->getFontCache()->loadFont(fontPath, collectionIndex, fontSize); f)
    {
        hud->titleFont(f);
        return true;
    }
    return false;
}

bool CelestiaCore::setRendererFont(const std::filesystem::path& fontPath, unsigned int collectionIndex, float fontSize, Renderer::FontStyle fontStyle)
{
    if (auto f = renderer->getFontCache()->loadFont(fontPath, collectionIndex, fontSize); f)
    {
        renderer->setFont(fontStyle, f);
        return true;
    }
    return false;
}

int CelestiaCore::getTimeZoneBias() const
{
    return timeInfo.timeZoneBias;
}

bool CelestiaCore::getLightDelayActive() const
{
    return timeInfo.lightTravelFlag;
}

void CelestiaCore::setLightDelayActive(bool lightDelayActive)
{
    timeInfo.lightTravelFlag = lightDelayActive;
}

void CelestiaCore::setTextEnterMode(Hud::TextEnterMode mode)
{
    if (mode != hud->textEnterMode())
        hud->textEnterMode(mode);
}

Hud::TextEnterMode CelestiaCore::getTextEnterMode() const
{
    return hud->textEnterMode();
}

void CelestiaCore::setScreenDpi(int dpi)
{
    if (metrics.screenDpi == dpi)
        return;

    metrics.screenDpi = dpi;
    renderer->setScreenDpi(dpi);
    setFOVFromZoom();
    needsUpdateFonts = true;
}

int CelestiaCore::getScreenDpi() const
{
    return metrics.screenDpi;
}

float CelestiaCore::getTextScaleFactor() const
{
    return metrics.textScaleFactor;
}

void CelestiaCore::setTextScaleFactor(float scale)
{
    if (metrics.textScaleFactor == scale)
        return;

    metrics.textScaleFactor = scale;
    renderer->setTextScaleFactor(scale);
    needsUpdateFonts = true;
}

void CelestiaCore::setDistanceToScreen(int dts)
{
    distanceToScreen = dts;
    renderer->getProjectionMode()->setDistanceToScreen(dts);
    setFOVFromZoom();
}

void CelestiaCore::setPickTolerance(float value)
{
    pickTolerance = value;
}

int CelestiaCore::getDistanceToScreen() const
{
    return distanceToScreen;
}

void CelestiaCore::setTimeZoneBias(int bias)
{
    timeInfo.timeZoneBias = bias;
}


string CelestiaCore::getTimeZoneName() const
{
    return timeZoneName;
}


void CelestiaCore::setTimeZoneName(const string& zone)
{
    timeZoneName = zone;
}


int CelestiaCore::getHudDetail()
{
    return hud->detail();
}

void CelestiaCore::setHudDetail(int newHudDetail)
{
    hud->detail(newHudDetail);
}


const Color& CelestiaCore::getTextColor() const
{
    return hud->hudSettings().textColor;
}

void CelestiaCore::setTextColor(const Color& newTextColor)
{
    hud->hudSettings().textColor = newTextColor;
}


astro::Date::Format CelestiaCore::getDateFormat() const
{
    return hud->dateFormat();
}

void CelestiaCore::setDateFormat(astro::Date::Format format)
{
    hud->dateFormat(format);
}

HudElements CelestiaCore::getOverlayElements() const
{
    return hud->hudSettings().overlayElements;
}

void CelestiaCore::setOverlayElements(HudElements _overlayElements)
{
    hud->hudSettings().overlayElements = _overlayElements;
}

void CelestiaCore::initMovieCapture(MovieCapture* mc)
{
    if (movieCapture == nullptr)
        movieCapture = mc;
}

void CelestiaCore::recordBegin()
{
    if (movieCapture != nullptr)
    {
        recording = true;
        movieCapture->recordingStatus(recording);
    }
}

void CelestiaCore::recordPause()
{
    recording = false;
    if (movieCapture != nullptr) movieCapture->recordingStatus(false);
}

void CelestiaCore::recordEnd()
{
    if (movieCapture != nullptr)
    {
        recordPause();
        movieCapture->end();
        renderer->device().releaseFrameReadback();
        delete movieCapture;
        movieCapture = nullptr;
    }
}

bool CelestiaCore::isCaptureActive()
{
    return movieCapture != nullptr;
}

bool CelestiaCore::isRecording()
{
    return recording;
}

void CelestiaCore::flash(const string& s, double duration)
{
    if (hud->detail() > 0)
        showText(s, -1, -1, 0, 5, duration);
}


const CelestiaConfig* CelestiaCore::getConfig() const
{
    return config.get();
}


bool CelestiaCore::goToUrl(std::string_view urlStr)
{
    dragInertia.reset();
    auto state = celestia::CelestiaState::parseURL(*this, urlStr);
    if (!state.has_value())
    {
        fatalError(_("Invalid URL"));
        return false;
    }

    state->apply();
    return true;
}

/*! Toggle the specified reference mark for a selection.
 *  a selection. The default value for the selection argument is
 *  the current simulation selection. This method does nothing
 *  if the selection isn't a solar system body.
 */
void CelestiaCore::toggleReferenceMark(const string& refMark, Selection sel)
{
    Body* body = nullptr;

    if (sel.empty())
        body = getSimulation()->getSelection().body();
    else
        body = sel.body();

    // Reference marks can only be set for solar system bodies.
    if (body == nullptr)
        return;

    auto bodyFeaturesManager = GetBodyFeaturesManager();
    if (bodyFeaturesManager->removeReferenceMark(body, refMark))
        return;

    if (refMark == "body axes")
    {
        bodyFeaturesManager->addReferenceMark(body, std::make_unique<BodyAxisArrows>(*body));
    }
    else if (refMark == "frame axes")
    {
        bodyFeaturesManager->addReferenceMark(body, std::make_unique<FrameAxisArrows>(*body));
    }
    else if (refMark == "sun direction")
    {
        bodyFeaturesManager->addReferenceMark(body, std::make_unique<SunDirectionArrow>(*body));
    }
    else if (refMark == "velocity vector")
    {
        bodyFeaturesManager->addReferenceMark(body, std::make_unique<VelocityVectorArrow>(*body));
    }
    else if (refMark == "spin vector")
    {
        bodyFeaturesManager->addReferenceMark(body, std::make_unique<SpinVectorArrow>(*body));
    }
    else if (refMark == "frame center direction")
    {
        double now = getSimulation()->getTime();
        auto arrow = std::make_unique<BodyToBodyDirectionArrow>(*body, body->getTimeline()->findPhase(now).getFrameTree()->getOwner());
        arrow->setTag(refMark);
        bodyFeaturesManager->addReferenceMark(body, std::move(arrow));
    }
    else if (refMark == "planetographic grid")
    {
        bodyFeaturesManager->addReferenceMark(body, std::make_unique<PlanetographicGrid>(*body));
    }
    else if (refMark == "terminator")
    {
        double now = getSimulation()->getTime();
        Star* sun = nullptr;
        Body* b = body;
        while (b != nullptr)
        {
            Selection center = b->getTimeline()->findPhase(now).getFrameTree()->getOwner();
            if (center.star() != nullptr)
                sun = center.star();
            b = center.body();
        }

        if (sun != nullptr)
        {
            auto visibleRegion = std::make_unique<VisibleRegion>(*body, Selection(sun));
            visibleRegion->setTag("terminator");
            bodyFeaturesManager->addReferenceMark(body, std::move(visibleRegion));
        }
    }
}


/*! Return whether the specified reference mark is enabled for a
 *  a selection. The default value for the selection argument is
 *  the current simulation selection.
 */
bool CelestiaCore::referenceMarkEnabled(const string& refMark, Selection sel) const
{
    Body* body = nullptr;

    if (sel.empty())
        body = getSimulation()->getSelection().body();
    else
        body = sel.body();

    // Reference marks can only be set for solar system bodies.
    if (body == nullptr)
        return false;

    const BodyFeaturesManager* bodyFeaturesManager = GetBodyFeaturesManager();
    return bodyFeaturesManager->findReferenceMark(body, refMark) != nullptr;
}


#ifdef CELX
bool CelestiaCore::initLuaHook(ProgressNotifier* progressNotifier)
{
    return CreateLuaEnvironment(this, config.get(), progressNotifier);
}
#endif

std::string_view CelestiaCore::getTypedText() const
{
    return hud->textInput().getTypedText();
}

void CelestiaCore::setTypedText(const char *c_p)
{
    hud->textInput().appendText(sim.get(), c_p, util::is_set(renderer->getLabelMode(), RenderLabels::LocationLabels));
}

vector<Observer*> CelestiaCore::getObservers() const
{
    vector<Observer*> observerList;
    for (const auto view : viewManager->views())
        if (view->type == View::ViewWindow)
            observerList.push_back(view->observer);
    return observerList;
}

View* CelestiaCore::getViewByObserver(const Observer *obs) const
{
    auto end = viewManager->views().end();
    auto it = std::find_if(viewManager->views().begin(), end,
                           [obs](const View* view) { return view->observer == obs; });
    return it == end ? nullptr : *it;
}

void CelestiaCore::getCaptureInfo(std::span<int, 4> viewport, celestia::engine::PixelFormat& format) const
{
    renderer->getViewport(viewport);
    format = renderer->getPreferredCaptureFormat();
}

bool CelestiaCore::captureImage(std::byte* buffer,
                                std::span<const int, 4> viewport,
                                celestia::engine::PixelFormat format) const
{
    if (renderer->captureFrame(viewport[0], viewport[1],
                               viewport[2], viewport[3],
                               format, buffer))
    {
        return true;
    }

    GetLogger()->error(_("Unable to capture a frame!\n"));
    return false;
}

bool CelestiaCore::saveScreenShot(const std::filesystem::path& filename, ContentType type) const
{
    if (type == ContentType::Unknown)
        type = DetermineFileType(filename);

    if (!Image::canSave(type))
    {
        GetLogger()->error(_("Unsupported image type: {}!\n"), filename);
        return false;
    }

    std::array<int, 4> viewport;
    PixelFormat format;
    getCaptureInfo(viewport, format);
    const bool transparent = renderer->getTransparentBackground();
    if (transparent)
        format = PixelFormat::RGBA;
    Image image(format, viewport[2], viewport[3]);
    if (!captureImage(image.getPixels(), viewport, format))
        return false;

    if (transparent)
    {
        unpremultiplyRGBA(image);
        if (type == ContentType::PNG)
            return SavePNGImage(filename, image, true);
    }
    return image.save(filename, type);
}

#ifdef USE_MINIAUDIO
std::shared_ptr<celestia::AudioSession> CelestiaCore::getAudioSession(int channel) const
{
    auto it = audioSessions.find(channel);
    return it == audioSessions.end() ? nullptr : it->second;
}

bool CelestiaCore::isPlayingAudio(int channel) const
{
    auto audioSession = getAudioSession(channel);
    return audioSession && audioSession->isPlaying();
}

bool CelestiaCore::playAudio(int channel, const std::filesystem::path &path, double startTime, float volume, float pan, bool loop, bool nopause)
{
    stopAudio(channel);
    auto audioSession = make_shared<MiniAudioSession>(path, volume, pan, loop, nopause);
    audioSessions[channel] = audioSession;
    return audioSession->play(startTime);
}

bool CelestiaCore::resumeAudio(int channel)
{
    auto audioSession = getAudioSession(channel);
    return audioSession ? audioSession->play() : false;
}

void CelestiaCore::pauseAudio(int channel)
{
    auto audioSession = getAudioSession(channel);
    if (audioSession)
        audioSession->stop();
}

void CelestiaCore::stopAudio(int channel)
{
    auto audioSession = getAudioSession(channel);
    if (audioSession)
    {
        audioSession->stop();
        audioSessions.erase(channel);
    }
}

bool CelestiaCore::seekAudio(int channel, double seconds)
{
    auto audioSession = getAudioSession(channel);
    return audioSession ? audioSession->seek(seconds) : false;
}

void CelestiaCore::setAudioVolume(int channel, float volume)
{
    auto audioSession = getAudioSession(channel);
    if (audioSession)
        audioSession->setVolume(volume);
}

void CelestiaCore::setAudioPan(int channel, float pan)
{
    auto audioSession = getAudioSession(channel);
    if (audioSession)
        audioSession->setPan(pan);
}

void CelestiaCore::setAudioLoop(int channel, bool loop)
{
    auto audioSession = getAudioSession(channel);
    if (audioSession)
        audioSession->setLoop(loop);
}

void CelestiaCore::setAudioNoPause(int channel, bool nopause)
{
    auto audioSession = getAudioSession(channel);
    if (audioSession)
        audioSession->setNoPause(nopause);
}

void CelestiaCore::pauseAudioIfNeeded()
{
    for (auto const &[_, value] : audioSessions)
        if (!value->nopause())
            value->stop();
}

void CelestiaCore::resumeAudioIfNeeded()
{
    for (auto const &[_, value] : audioSessions)
        if (!value->nopause())
            value->play();
}
#endif

void CelestiaCore::setMeasurementSystem(MeasurementSystem newMeasurement)
{
    if (hud->hudSettings().measurementSystem != newMeasurement)
        hud->hudSettings().measurementSystem = newMeasurement;
}

MeasurementSystem CelestiaCore::getMeasurementSystem() const
{
    return hud->hudSettings().measurementSystem;
}

void CelestiaCore::setTemperatureScale(TemperatureScale newScale)
{
    if (hud->hudSettings().temperatureScale != newScale)
        hud->hudSettings().temperatureScale = newScale;
}

TemperatureScale CelestiaCore::getTemperatureScale() const
{
    return hud->hudSettings().temperatureScale;
}

void CelestiaCore::setScriptSystemAccessPolicy(ScriptSystemAccessPolicy newPolicy)
{
    m_policyBeforeCatalogLoad.reset();
    scriptSystemAccessPolicy = newPolicy;
    if (!sim && m_scriptHook && newPolicy != ScriptSystemAccessPolicy::Allow)
        m_scriptHook->restrictCatalogContext();
}

CelestiaCore::ScriptSystemAccessPolicy CelestiaCore::getScriptSystemAccessPolicy() const
{
    return scriptSystemAccessPolicy;
}

CelestiaCore::ScriptRunMode CelestiaCore::getScriptRunMode() const
{
    return scriptRunMode;
}

void CelestiaCore::setScriptRunMode(ScriptRunMode mode)
{
    if (mode != ScriptRunMode::Replace && mode != ScriptRunMode::Concurrent)
    {
        GetLogger()->warn("Script run mode setting must be replace or concurrent\n");
        return;
    }
    scriptRunMode = mode;
}

CelestiaCore::ScriptSystemAccessPolicy CelestiaCore::requestScriptSystemAccessPolicy(const std::string& scriptPath)
{
    if (scriptSystemAccessPolicy != ScriptSystemAccessPolicy::Ask)
        return scriptSystemAccessPolicy;
    if (scriptSystemAccessHandler && *scriptSystemAccessHandler &&
        (*scriptSystemAccessHandler)(scriptPath) == ScriptSystemAccessPolicy::Allow)
        return ScriptSystemAccessPolicy::Allow;
    return ScriptSystemAccessPolicy::Deny;
}

void CelestiaCore::setScriptSystemAccessHandler(const std::optional<ScriptSystemAccessHandler>& newScriptSystemAccessHandler)
{
    scriptSystemAccessHandler = newScriptSystemAccessHandler;
}

std::optional<CelestiaCore::ScriptSystemAccessHandler> CelestiaCore::getScriptSystemAccessHandler() const
{
    return scriptSystemAccessHandler;
}

void
CelestiaCore::setHttpRequestHandler(celestia::scripts::HttpRequestHandler handler)
{
    m_httpRequestHandler
        = handler ? std::make_shared<celestia::scripts::HttpRequestHandler>(std::move(handler)) :
                    nullptr;
}

std::unique_ptr<celestia::scripts::HttpRequest>
CelestiaCore::createHttpRequest(const celestia::scripts::HttpRequestOptions &options) const
{
    auto handler = m_httpRequestHandler;
    return handler ? (*handler)(options) : nullptr;
}

void
CelestiaCore::setTextRequestHandler(celestia::scripts::TextRequestHandler handler)
{
    m_textRequestHandler = std::move(handler);
}

std::shared_ptr<celestia::scripts::TextRequest>
CelestiaCore::createTextRequest(const celestia::scripts::TextRequestOptions& options, const char*& error)
{
    if (!m_textRequest.expired())
        error = "busy";
    else if (!m_textRequestHandler)
        error = "unsupported";
    else
    {
        std::shared_ptr<celestia::scripts::TextRequest> request = m_textRequestHandler(options);
        m_textRequest = request;
        error = request ? nullptr : "failed";
        return request;
    }
    return nullptr;
}

celestia::LayoutDirection CelestiaCore::getLayoutDirection() const
{
    return metrics.layoutDirection;
}

void CelestiaCore::setLayoutDirection(celestia::LayoutDirection value)
{
    metrics.layoutDirection = value;
    hud->setTextAlignment(metrics.layoutDirection);
    renderer->setRTL(metrics.layoutDirection == LayoutDirection::RightToLeft);
}

void CelestiaCore::setLogFile(const std::filesystem::path &fn)
{
    m_logfile = std::ofstream(fn);
    if (m_logfile.good())
    {
        m_tee = teestream(m_logfile, *console);
        clog.rdbuf(m_tee.rdbuf());
        cerr.rdbuf(m_tee.rdbuf());
    }
    else
    {
        GetLogger()->error("Unable to open log file {}\n", fn);
    }
}

// We don't want this to be a non-const function as it is actually modifying stuff
void CelestiaCore::loadAsterismsFile(const std::filesystem::path &path) //NOSONAR
{
    std::ifstream asterismsFile(path, std::ios::in);
    if (!asterismsFile)
    {
        GetLogger()->error(_("Error opening asterisms file {}.\n"), path);
        return;
    }

    Universe* universe = sim->getUniverse();
    std::unique_ptr<AsterismList> asterisms = ReadAsterismList(asterismsFile, *universe->getStarCatalog());
    universe->setAsterisms(std::move(asterisms));
}

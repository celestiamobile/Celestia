// celx_concurrency_test.cpp
//
// Copyright (C) 2026-present, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <celastro/date.h>
#include <celestia/celestiacore.h>
#include <celestia/configfile.h>
#include <celengine/geometrytraits.h>
#include <celengine/meshmanager.h>
#include <celengine/texmanager.h>
#include <celmodel/model.h>
#include <celephem/scriptobject.h>
#include <celscript/common/httpdownload.h>
#include <celutil/flag.h>
#include <celutil/fsutils.h>
#include <celutil/logger.h>
#include <chrono>
#include <doctest.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace
{

class RestoreLogger
{
public:
    ~RestoreLogger()
    {
        // CelestiaCore destroys the logger; restore it after the fixture's members.
        celestia::util::CreateLogger();
    }
};

std::filesystem::path testDirectoryPath()
{
    std::random_device random;
    return std::filesystem::temp_directory_path()
           / ("celestia-concurrent-scripts-" + std::to_string(random()) + "-" + std::to_string(random()));
}

class ScriptFixture : private RestoreLogger, public CelestiaCore::Alerter
{
public:
    using HookFiles = std::vector<std::pair<std::string_view, std::string_view>>;

    explicit ScriptFixture(std::string_view configuration = "Configuration {}",
                           const HookFiles& hooks = {},
                           bool singleHook = false,
                           const HookFiles& additionalHooks = {},
                           celestia::scripts::HttpRequestHandler http = {}) :
        directory(testDirectoryPath())
    {
        REQUIRE(std::filesystem::create_directory(directory));
        core.setAlerter(this);
        std::string source(configuration);
        if (!hooks.empty())
        {
            REQUIRE((!singleHook || hooks.size() == 1));
            std::string hookConfig = singleHook ? " LuaHook " : " LuaHook [ ";
            for (const auto& [name, text] : hooks)
            {
                auto path = std::filesystem::proximate(write(name, text)).generic_u8string();
                hookConfig += '"';
                hookConfig.append(path.begin(), path.end());
                hookConfig += "\" ";
            }
            if (!singleHook)
                hookConfig += "] ";
            auto end = source.rfind('}');
            REQUIRE(end != std::string::npos);
            source.insert(end, hookConfig);
        }
        auto config = write("test.cfg", source);
        std::vector<std::filesystem::path> luaHooks;
        for (const auto& [name, text] : additionalHooks)
            luaHooks.push_back(write(name, text));
        if (http)
            core.setHttpRequestHandler(std::move(http));
        REQUIRE(core.initSimulation(config, {}, luaHooks));
    }

    ~ScriptFixture() override
    {
        core.cancelScript();
        std::error_code ec;
        std::filesystem::remove_all(directory, ec);
    }

    void fatalError(const std::string &error) override
    {
        errors.push_back(error);
    }

    std::filesystem::path write(std::string_view name, std::string_view text)
    {
        auto path = directory / name;
        std::ofstream out(path);
        out << text;
        REQUIRE(out.good());
        return path;
    }

    void tick()
    {
        core.tick(0.1);
    }
    double value() const
    {
        return core.getSimulation()->getTimeScale();
    }

    std::filesystem::path directory;
    std::vector<std::string> errors;
    CelestiaCore core;
};

struct FakeHttpState
{
    std::optional<celestia::scripts::HttpResponse> response;
    std::function<void()> onPoll;
    int polls{ 0 };
    int cancellations{ 0 };
    bool destroyed{ false };
};

class FakeHttpRequest : public celestia::scripts::HttpRequest
{
public:
    explicit FakeHttpRequest(std::shared_ptr<FakeHttpState> value) : m_state(std::move(value))
    {
    }
    ~FakeHttpRequest() override
    {
        m_state->destroyed = true;
    }
    std::optional<celestia::scripts::HttpResponse> takeResponse() override
    {
        ++m_state->polls;
        auto response = std::exchange(m_state->response, std::nullopt);
        if (m_state->onPoll)
            m_state->onPoll();
        return response;
    }
    void cancel() override
    {
        ++m_state->cancellations;
        m_state->response.reset();
    }

private:
    std::shared_ptr<FakeHttpState> m_state;
};

class FakeHttpBackend
{
public:
    celestia::scripts::HttpRequestHandler handler()
    {
        return [this](const celestia::scripts::HttpRequestOptions &value)
        {
            options.push_back(value);
            auto state = std::make_shared<FakeHttpState>();
            state->response = response;
            requests.push_back(state);
            return std::make_unique<FakeHttpRequest>(std::move(state));
        };
    }
    std::optional<celestia::scripts::HttpResponse> response;
    std::vector<celestia::scripts::HttpRequestOptions> options;
    std::vector<std::shared_ptr<FakeHttpState>> requests;
};

struct LuaAllocationFailure
{
    lua_State *state;
    lua_Alloc allocate;
    void *context;
    std::size_t minimumSize;
    bool enabled{ false };
    bool rejected{ false };

    explicit LuaAllocationFailure(lua_State *l, std::size_t minimum = 1) :
        state(l), minimumSize(minimum)
    {
        allocate = lua_getallocf(state, &context);
        lua_setallocf(
            state,
            +[](void *data, void *pointer, std::size_t oldSize, std::size_t newSize) -> void *
            {
                auto *self = static_cast<LuaAllocationFailure *>(data);
                if (self->enabled && newSize >= self->minimumSize && newSize > oldSize)
                {
                    self->rejected = true;
                    return nullptr;
                }
                return self->allocate(self->context, pointer, oldSize, newSize);
            },
            this);
    }

    ~LuaAllocationFailure()
    {
        lua_setallocf(state, allocate, context);
    }
};

} // namespace

// Tests build without exceptions, so a failed REQUIRE does not stop before indexing.
#define REQUIRE_SIZE(container, expected)          \
    do                                             \
    {                                              \
        REQUIRE((container).size() == (expected)); \
        if ((container).size() != (expected))      \
            return;                                \
    } while (false)

TEST_SUITE_BEGIN("Concurrent CELX scripts");

TEST_CASE("Renderer notifications during script execution")
{
    ScriptFixture fixture;
    struct Watcher : RendererWatcher
    {
        void notifyRenderSettingsChanged(const Renderer*) override
        {
            if (!std::exchange(called, true))
                callback();
        }
        std::function<void()> callback;
        bool called{ false };
    } watcher;
    watcher.callback = [&] { fixture.core.cancelScript(); };
    auto* renderer = fixture.core.getRenderer();
    SUBCASE("An unhandled key during a legacy tick reaches object-name entry")
    {
        fixture.core.runScript(fixture.write("flags.cel", R"({ renderflags { clear "stars" } })"));
        fixture.tick();
        watcher.callback = [&] { fixture.core.charEntered('\r'); };
        renderer->addWatcher(&watcher);
        fixture.tick();
        renderer->removeWatcher(&watcher);
        CHECK(fixture.core.getTextEnterMode() == celestia::Hud::TextEnterMode::AutoComplete);
    }
    SUBCASE("A legacy script stops before its next command")
    {
        fixture.core.runScript(fixture.write("commands.cel", R"({
            renderflags { clear "stars" }
            timerate { rate 999 }
        })"));
        fixture.tick();
        auto original = fixture.value();
        renderer->addWatcher(&watcher);
        fixture.tick();
        renderer->removeWatcher(&watcher);
        CHECK(fixture.value() == original);
    }
    SUBCASE("A captured key during a CELX tick reaches its keyboard callback")
    {
        fixture.core.runScript(fixture.write("capture.celx", R"(
            function celestia_keyboard_callback(key)
                celestia:settimescale(42)
                return true
            end
            celestia:requestkeyboard(true)
            celestia:hide("stars")
            wait(1000)
        )"));
        watcher.callback = [&] { fixture.core.charEntered('\r'); };
        renderer->addWatcher(&watcher);
        fixture.tick();
        renderer->removeWatcher(&watcher);
        CHECK(fixture.value() == 42);
        CHECK(fixture.core.getTextEnterMode() == celestia::Hud::TextEnterMode::PassToScript);
    }
}

TEST_CASE("CELX can format an explicit date before the simulation starts")
{
    ScriptFixture fixture("Configuration {}", {{"date.lua", R"(
        assert(not pcall(celestia.formatdate, celestia))
        assert(#celestia:formatdate(2451545) > 0)
        celestia:setluahook({tick = function() celestia:settimescale(42) end})
    )"}});
    fixture.tick();
    CHECK(fixture.value() == 42);
}

TEST_CASE("CELX exposes the HUD date format and observer zoom")
{
    ScriptFixture fixture;
    fixture.core.setTimeZoneBias(0);
    fixture.core.setDateFormat(celestia::astro::Date::ISO8601);
    fixture.core.getSimulation()->getActiveObserver()->setZoom(2.5f);
    auto expected = fixture.core.getHud().formatDate(2451545, false);
    REQUIRE_FALSE(expected.empty());
    fixture.core.runScript(fixture.write("hud.celx", "local expected = [[" + expected + "]]\n" + R"(
        assert(celestia:formatdate(2451545) == expected)
        assert(celestia:formatdate() == celestia:formatdate(celestia:gettime()))
        assert(not pcall(celestia.formatdate, celestia, 0/0))
        assert(celestia:getobserver():getzoom() == 2.5)
        celestia:settimescale(42)
    )"));
    fixture.tick();
    CHECK(fixture.value() == 42);
}

TEST_CASE("CELX drawable video handles own independent playback")
{
    ScriptFixture fixture;
#ifdef USE_FFMPEG
    REQUIRE(std::filesystem::copy_file("video-fixture.webm", fixture.directory / "frame.webm"));
    const char* script = R"(
        assert(not celestia:loadvideo("missing.mkv"))
        assert(not pcall(celestia.loadvideo, celestia, "frame.webm\0ignored"))
        local a = assert(celestia:loadvideo("frame.webm"))
        local b = assert(celestia:loadvideo("frame.webm"))
        local supportsCEntry, co = pcall(coroutine.create, celestia.loadvideo)
        if supportsCEntry then
            local resumed, missing = coroutine.resume(co, celestia, "missing.mkv")
            assert(resumed and missing == nil)
        end
        assert(a:getwidth() == 16 and a:getheight() == 16)
        a:pause()
        assert(a:ispaused() and not b:ispaused())
        assert(not pcall(a.seek, a, 1e300))
        a:seek(0)
        a:setloop(true)
        a:play()
        assert(not a:ispaused())
        assert(not pcall(a.bind, a))
        a:close()
        a:close()
        assert(not pcall(a.play, a) and not b:isfinished())
    )";
#else
    const char* script = "assert(celestia.loadvideo == nil)";
#endif
    fixture.core.runScript(fixture.write("video.celx", std::string(script) + "\ncelestia:settimescale(42)"));
    fixture.tick();
    CHECK(fixture.value() == 42);
}

TEST_CASE("CELX exposes current observer speed, travel time remaining and catalog semiaxes")
{
    ScriptFixture fixture(R"(Configuration { StarCatalogs [ "hud.stc" ] SolarSystemCatalogs [ "hud.ssc" ] })");
    fixture.core.getSimulation()->getActiveObserver()->setVelocity(Eigen::Vector3d(3, 4, 0));
    fixture.core.runScript(fixture.write("telemetry.celx", R"(
        local obs = celestia:getobserver()
        assert(obs:getspeed() == 0 and obs:getcurrentspeed() == 5)
        obs:setspeed(0.25)
        assert(math.abs(obs:getspeed()-0.25) < 1e-6 and obs:getcurrentspeed() == 5)
        assert(not obs:travelling() and obs:gettraveltimeremaining() == 0)
        obs:gotolocation(celestia:newposition(1, 2, 3), 10)
        assert(obs:travelling() and obs:gettraveltimeremaining() == 10)
        obs:cancelgoto()
        assert(obs:gettraveltimeremaining() == 0)
        local info = celestia:find("HUD Star/Triaxial"):getinfo()
        assert(info.isEllipsoid == true)
        local mesh = celestia:find("HUD Star/Mesh"):getinfo()
        assert(mesh.isEllipsoid == false and mesh.semiaxes.z == 3)
        assert(info.radius == 7 and math.abs(info.oblateness - 4/7) < 1e-6)
        local axes = info.semiaxes
        assert(axes.x == 7 and axes.y == 5 and axes.z == 3)
        celestia:settimescale(42)
    )"));
    fixture.tick();
    CHECK(fixture.value() == 42);
}

TEST_CASE("CELX exposes independent object selection, click and visibility flags")
{
    ScriptFixture fixture(R"(Configuration {
        StarCatalogs [ "hud.stc" ] SolarSystemCatalogs [ "hud.ssc" ] DeepSkyCatalogs [ "hud.dsc" ]
    })");
    fixture.core.runScript(fixture.write("flags.celx", R"(
        local function check(obj, selectable, clickable, visible)
            local info = obj:getinfo()
            assert(obj:selectable() == selectable and info.selectable == selectable)
            assert(obj:clickable() == clickable and info.clickable == clickable)
            assert(obj:visible() == visible and info.visible == visible)
        end
        check(celestia:find("HUD Star"), true, true, true)
        check(celestia:find("HUD Galaxy"), false, false, true)
        check(celestia:find("HUD Star/Decoration"), false, true, true)
        local body = celestia:find("HUD Star/NoPick")
        check(body, true, false, true)
        body:setvisible(false)
        check(body, true, false, false)
        check(celestia:find("HUD Star/Planet/Site"), true, false, false)
        check(celestia:find("Missing"), false, false, false)
        celestia:settimescale(42)
    )"));
    fixture.tick();
    CHECK(fixture.value() == 42);
}

TEST_CASE("CELX formats cockpit quantities with the selected measurement system")
{
    ScriptFixture fixture;
    std::string checks;
    SUBCASE("Metric")
    {
        fixture.core.setMeasurementSystem(celestia::MeasurementSystem::Metric);
        checks = R"(
            assert(celestia:formatdistance(-2):match("^%-2.* km$"))
            assert(celestia:formatspeed(0.5):match("^500 m/s$"))
        )";
    }
    SUBCASE("Imperial")
    {
        fixture.core.setMeasurementSystem(celestia::MeasurementSystem::Imperial);
        checks = R"(
            assert(celestia:formatdistance(3.218688):match("^2.* mi$"))
            assert(celestia:formatspeed(0.0003048):match("^1.* ft/s$"))
        )";
    }
    fixture.core.runScript(fixture.write("quantities.celx", checks + R"(
        assert(celestia:formatangle(0.5):match("^30′"))
        assert(not pcall(celestia.formatangle, celestia, 0/0))
        assert(not pcall(celestia.formatspeed, celestia, -1))
        assert(not pcall(celestia.formatdistance, celestia, math.huge))
        celestia:settimescale(42)
    )"));
    fixture.tick();
    CHECK(fixture.value() == 42);
}

TEST_CASE("Loading a Lua hook distinguishes a failed read from an empty script")
{
    LuaState state;
    std::istringstream empty;
    CHECK(state.loadScript(empty, "empty.lua") == 0);
    std::istringstream failed;
    failed.setstate(std::ios::badbit);
    CHECK(state.loadScript(failed, "failed.lua") != 0);
}

TEST_CASE("Lua hook initialization discards unused return values")
{
    ScriptFixture fixture;
    LuaState state;
    REQUIRE(state.init(&fixture.core));
    REQUIRE(state.loadScript("return (table.unpack or unpack)({}, 1, 128)") == 0);
    REQUIRE(state.createThread());
    const int top = lua_gettop(state.getState());
    REQUIRE(state.runHookInitialization());
    CHECK(lua_gettop(state.getState()) == top);
}

TEST_CASE("Scripted-object contexts outlive hook finalizers and close before simulation teardown")
{
    std::string policy;
    SUBCASE("Shared context") { policy = "allow"; }
    SUBCASE("Private context") { policy = "ask"; }
    double finalScale = 0;
    celestia::ephem::ScriptedObjectContext handle;
    {
        ScriptFixture fixture("Configuration { ScriptSystemAccessPolicy \"" + policy + "\" }", {
            { "first.lua", "" },
            { "second.lua", R"(
                local mt = { __gc = function() celestia:settimescale(42) end }
                if newproxy then
                    marker = newproxy(true)
                    getmetatable(marker).__gc = mt.__gc
                else
                    marker = setmetatable({}, mt)
                end
            )" }
        });
        auto* context = celestia::ephem::GetScriptedObjectContext();
        REQUIRE(context != nullptr);
        handle = celestia::ephem::GetScriptedObjectContextHandle();
        REQUIRE(handle != nullptr);
        REQUIRE(handle->state == context);
        lua_newuserdata(context, 1);
        lua_newtable(context);
        lua_pushlightuserdata(context, &fixture.core);
        lua_pushlightuserdata(context, &finalScale);
        lua_pushlightuserdata(context, &handle);
        lua_pushcclosure(context, [](lua_State* l)
        {
            auto* core = static_cast<CelestiaCore*>(lua_touserdata(l, lua_upvalueindex(1)));
            auto* result = static_cast<double*>(lua_touserdata(l, lua_upvalueindex(2)));
            auto* saved = static_cast<celestia::ephem::ScriptedObjectContext*>(lua_touserdata(l, lua_upvalueindex(3)));
            CHECK((*saved)->state == nullptr);
            if (auto* sim = core->getSimulation())
                *result = sim->getTimeScale();
            return 0;
        }, 3);
        lua_setfield(context, -2, "__gc");
        lua_setmetatable(context, -2);
        lua_setglobal(context, "finalizer");
    }
    CHECK(finalScale == 42);
    CHECK(handle->state == nullptr);
}

TEST_CASE("Configured Lua hooks accept a single file or isolated files and broadcast ticks")
{
    for (bool singleHook : { true, false })
    {
        for (std::string_view policy : { "allow", "ask", "deny" })
        {
            CAPTURE(singleHook);
            CAPTURE(policy);
            std::vector<std::pair<std::string_view, std::string_view>> hooks = {
                { "first.lua", R"(
                    marker = 1
                    celestia:setluahook({
                        tick = function(self, dt)
                            assert(dt >= 0)
                            celestia:settimescale(celestia:gettimescale() * 10 + 1)
                            return true
                        end
                    })
                )" }
            };
            if (!singleHook)
            {
                hooks.emplace_back("second.lua", R"(
                    assert(marker == nil, "Hooks share Lua globals")
                    marker = 2
                    celestia:setluahook({
                        tick = function(self, dt)
                            assert(dt >= 0)
                            celestia:settimescale(celestia:gettimescale() * 10 + 2)
                        end
                    })
                )");
            }
            ScriptFixture fixture("Configuration { ScriptSystemAccessPolicy \"" + std::string(policy) + "\" }",
                                  hooks, singleHook);
            fixture.core.getSimulation()->setTimeScale(1);
            fixture.tick();
            CHECK(fixture.value() == (singleHook ? 11 : 112));
            auto* context = celestia::ephem::GetScriptedObjectContext();
            REQUIRE(context != nullptr);
            lua_getglobal(context, "marker");
            if (policy == "allow")
                CHECK(lua_tonumber(context, -1) == 1);
            else
                CHECK(lua_isnil(context, -1));
            lua_pop(context, 1);
            CHECK(fixture.errors.empty());
        }
    }
}

TEST_CASE("Additional Lua hooks run after configured hooks without loading duplicates")
{
    constexpr std::string_view first =
        "celestia:setluahook({tick = function() celestia:settimescale(celestia:gettimescale() + 4) end})";
    constexpr std::string_view next =
        "celestia:setluahook({tick = function() celestia:settimescale(celestia:gettimescale() * 2) end})";
    ScriptFixture fixture("Configuration {}", { { "first.lua", first } }, false,
                          { { "next.lua", next }, { "first.lua", first }, { "next.lua", next } });
    fixture.core.getSimulation()->setTimeScale(0);
    fixture.tick();
    CHECK(fixture.value() == 8);
    CHECK(fixture.errors.empty());
}

TEST_CASE("A single-string LuaHook setting still replaces the previous configuration value")
{
    ScriptFixture fixture;
    CelestiaConfig config;
    celestia::engine::TexturePaths textures;
    auto first = fixture.write("first.cfg", "Configuration { LuaHook \"first.lua\" }");
    auto second = fixture.write("second.cfg", "Configuration { LuaHook \"second.lua\" }");
    REQUIRE(ReadCelestiaConfig(first, config, textures));
    REQUIRE(ReadCelestiaConfig(second, config, textures));
    REQUIRE(config.paths.luaHooks.size() == 1);
    CHECK(config.paths.luaHooks.front() == "second.lua");
    auto empty = fixture.write("empty.cfg", R"(Configuration { LuaHook "" })");
    REQUIRE(ReadCelestiaConfig(empty, config, textures));
    CHECK(config.paths.luaHooks.empty());
}

TEST_CASE("A hook must be a regular file to supply the scripted-object context")
{
    ScriptFixture fixture(R"(Configuration { LuaHook "." ScriptSystemAccessPolicy "allow" })", {}, false,
                          { { "valid.lua", "marker = 42" } });
    REQUIRE(fixture.errors.size() == 1);
    auto* context = celestia::ephem::GetScriptedObjectContext();
    REQUIRE(context != nullptr);
    lua_getglobal(context, "marker");
    CHECK(lua_tonumber(context, -1) == 42);
    lua_pop(context, 1);
}

TEST_CASE("An empty configured hook leaves the shared context to the additional hook")
{
    ScriptFixture fixture(R"(Configuration { LuaHook "" ScriptSystemAccessPolicy "allow" })", {}, false,
                          { { "additional.lua", "marker = 42" } });
    auto* context = celestia::ephem::GetScriptedObjectContext();
    REQUIRE(context != nullptr);
    lua_getglobal(context, "marker");
    CHECK(lua_tonumber(context, -1) == 42);
    lua_pop(context, 1);
    CHECK(fixture.errors.empty());
}

TEST_CASE("Configured Lua hooks dispatch input front to back until consumed and isolate callback errors")
{
    ScriptFixture fixture("Configuration {}", {
        { "first.lua", R"(
            celestia:setluahook({
                charentered = function(self, key)
                    celestia:settimescale(celestia:gettimescale() * 10 + 1)
                    return true
                end
            })
        )" },
        { "second.lua", R"(
            celestia:setluahook({
                charentered = function(self, key)
                    celestia:settimescale(celestia:gettimescale() * 10 + 2)
                    return key ~= "x"
                end
            })
        )" },
        { "third.lua", R"(
            celestia:setluahook({
                charentered = function(self, key)
                    if key == "e" then error({reason = "expected hook callback failure"}) end
                    celestia:settimescale(celestia:gettimescale() * 10 + 3)
                    return key == "s"
                end
            })
        )" }
    });
    for (char key : { 'x', 'y', 'e', 's' })
    {
        fixture.core.getSimulation()->setTimeScale(0);
        fixture.core.charEntered(key);
        CHECK(fixture.value() == (key == 'x' ? 321 : key == 'y' ? 32 : key == 'e' ? 2 : 3));
    }
    CHECK(fixture.errors.empty());
}

TEST_CASE("Overlapping hook buttons deliver the tap to the front button only")
{
    ScriptFixture fixture("Configuration {}", {
        { "back.lua", R"(
            celestia:setluahook({
                mousebuttondown = function() celestia:settimescale(celestia:gettimescale()+1); return true end,
                mousebuttonup = function() celestia:settimescale(celestia:gettimescale()+10); return true end
            })
        )" },
        { "front.lua", R"(
            local pressed = false
            celestia:setluahook({
                mousebuttondown = function(self, x)
                    pressed = x < 50
                    return pressed
                end,
                mousebuttonup = function()
                    if not pressed then return false end
                    pressed = false
                    celestia:settimescale(celestia:gettimescale()+100)
                    return true
                end
            })
        )" }
    });

    fixture.core.getSimulation()->setTimeScale(0);
    auto tap = [&](float x)
    {
        fixture.core.mouseButtonDown(x, 10, CelestiaCore::LeftButton);
        fixture.core.mouseButtonUp(x, 10, CelestiaCore::LeftButton);
    };
    tap(10);
    CHECK(fixture.value() == 100);
    tap(60);
    CHECK(fixture.value() == 111);
}

TEST_CASE("Cancelled mouse releases keep legacy dispatch and flag only the cancelled release")
{
    ScriptFixture fixture("Configuration {}", {
        { "legacy.lua", R"(
            celestia:setluahook({mousebuttonup = function(self, x, y, button)
                celestia:settimescale(celestia:gettimescale() * 10 + 3)
                return true
            end})
        )" },
        { "aware.lua", R"(
            celestia:setluahook({mousebuttonup = function(self, x, y, button, ...)
                local digit = select("#", ...) == 0 and 1 or
                              (select("#", ...) == 1 and (...) == true and 2 or 9)
                celestia:settimescale(celestia:gettimescale() * 10 + digit)
                return false
            end})
        )" }
    });
    fixture.core.runScript(fixture.write("release.celx", R"(
        celestia:registereventhandler("mouseup", function(e)
            local digit = e.cancelled == nil and 4 or (e.cancelled == true and 5 or 9)
            celestia:settimescale(celestia:gettimescale() * 10 + digit)
            return false
        end)
        wait(1000)
    )"));
    fixture.tick();
    fixture.core.getSimulation()->setTimeScale(0);
    fixture.core.mouseButtonDown(20, 10, CelestiaCore::LeftButton);
    fixture.core.mouseButtonCancel(20, 10, CelestiaCore::LeftButton);
    CHECK(fixture.value() == 523);
    fixture.core.mouseButtonDown(20, 10, CelestiaCore::LeftButton);
    fixture.core.mouseButtonUp(20, 10, CelestiaCore::LeftButton);
    CHECK(fixture.value() == 523413);
}

TEST_CASE("A failed configured Lua hook load does not prevent later hooks from running")
{
    ScriptFixture fixture("Configuration {}", {
        { "broken.lua", "this is not valid Lua" },
        { "partial.lua", R"(
            function celestia_keyboard_callback() return true end
            local mt = { __gc = function() celestia:requestkeyboard(true) end }
            if newproxy then
                finalizer = newproxy(true)
                getmetatable(finalizer).__gc = mt.__gc
            else
                finalizer = setmetatable({}, mt)
            end
            celestia:requestkeyboard(true)
            celestia:setluahook({charentered = function() return true end})
            wait(0)
            error("hook initialization failed")
        )" },
        { "working.lua", R"(
            celestia:setluahook({
                charentered = function() celestia:settimescale(42); return true end
            })
        )" }
    });
    REQUIRE(fixture.errors.size() == 2);
    CHECK_FALSE(celestia::util::is_set(fixture.core.getTextEnterMode(), celestia::Hud::TextEnterMode::PassToScript));
    fixture.core.charEntered('x');
    CHECK(fixture.value() == 42);
}

TEST_CASE("Scripted objects keep a private context when all configured hooks fail")
{
    ScriptFixture fixture(R"(Configuration { ScriptSystemAccessPolicy "allow" })", {
        { "broken.lua", "marker = 42; error('hook initialization failed')" }
    });
    REQUIRE(fixture.errors.size() == 1);
    auto* context = celestia::ephem::GetScriptedObjectContext();
    REQUIRE(context != nullptr);
    lua_getglobal(context, "marker");
    CHECK(lua_isnil(context, -1));
    lua_getglobal(context, "require");
    CHECK(lua_isfunction(context, -1));
    lua_pop(context, 2);
    REQUIRE(luaL_dostring(context, "celestia:requestsystemaccess(); return type(io) == 'table'") == 0);
    CHECK(lua_toboolean(context, -1));
    lua_pop(context, 1);
}

TEST_CASE("System access requested by a child coroutine is available to the parent script")
{
    ScriptFixture fixture(R"(Configuration { ScriptSystemAccessPolicy "allow" })");
    auto script = fixture.write("access.celx", R"(
        local app = celestia
        local child = coroutine.create(function()
            if setfenv then setfenv(0, {}) end
            app:requestsystemaccess()
        end)
        assert(coroutine.resume(child))
        app:requestsystemaccess()
        assert(io and os)
        app:settimescale(42)
    )");
    fixture.core.runScript(script);
    fixture.tick();
    CHECK(fixture.value() == 42);
    CHECK(fixture.errors.empty());
}

TEST_CASE("Private catalog system access requires a global allow policy")
{
    using Policy = CelestiaCore::ScriptSystemAccessPolicy;
    ScriptFixture fixture(R"(Configuration { ScriptSystemAccessPolicy "ask" })");
    bool prompted = false;
    fixture.core.setScriptSystemAccessHandler([&prompted](const std::string&)
    {
        prompted = true;
        return Policy::Allow;
    });
    auto* context = celestia::ephem::GetScriptedObjectContext();
    REQUIRE(context != nullptr);
    auto modulePath = fixture.write("aftergrant.lua", "return 42").parent_path() / "?.lua";
    auto path = modulePath.generic_u8string();
    lua_pushlstring(context, reinterpret_cast<const char*>(path.data()), path.size());
    lua_setglobal(context, "modulePath");
    REQUIRE(luaL_dostring(context, "package.path = modulePath") == 0);
    REQUIRE(luaL_dostring(context, "celestia:requestsystemaccess(); assert(not io and not os)") == 0);
    CHECK_FALSE(prompted);
    fixture.core.setScriptSystemAccessPolicy(Policy::Allow);
    REQUIRE(luaL_dostring(context, "celestia:requestsystemaccess(); assert(io and os and require('aftergrant') == 42)") == 0);
}

TEST_CASE("Ask resolves synchronously and only an explicit approval grants system access")
{
    using Policy = CelestiaCore::ScriptSystemAccessPolicy;
    ScriptFixture fixture(R"(Configuration { ScriptSystemAccessPolicy "ask" })");
    auto checkAccess = [&](int expectedScale)
    {
        fixture.core.runScript(fixture.write("access.celx", R"(
            celestia:requestsystemaccess()
            celestia:settimescale(io and os and 42 or 2)
        )"));
        fixture.tick();
        CHECK(fixture.value() == expectedScale);
        CHECK(fixture.errors.empty());
    };
    SUBCASE("No frontend handler") { checkAccess(2); }
    SUBCASE("The frontend declines")
    {
        fixture.core.setScriptSystemAccessHandler([](const std::string&) { return Policy::Deny; });
        checkAccess(2);
    }
    SUBCASE("The frontend returns no decision")
    {
        fixture.core.setScriptSystemAccessHandler([](const std::string&) { return Policy::Ask; });
        checkAccess(2);
    }
    SUBCASE("The frontend approves")
    {
        fixture.core.setScriptSystemAccessHandler([&fixture](const std::string& scriptPath)
        {
            CHECK(scriptPath == celestia::util::PathToString(fixture.directory / "access.celx"));
            return Policy::Allow;
        });
        checkAccess(42);
    }
}

TEST_CASE("A waiting script does not stall another script or share its Lua globals")
{
    ScriptFixture fixture;
    fixture.write("child.celx", R"(
        assert(marker == nil)
        celestia:settimescale(10)
        wait(0)
        celestia:settimescale(20)
    )");
    auto parent = fixture.write("parent.celx", R"(
        marker = 17
        celestia_cleanup_callback = function() celestia:settimescale(77) end
        celestia:settimescale(2)
        celestia:runscript("child.celx", "concurrent")
        wait(1000)
        error("long wait resumed too soon")
    )");
    fixture.core.runScript(parent);
    fixture.tick();
    CHECK(fixture.value() == 2);
    fixture.tick();
    CHECK(fixture.value() == 10);
    fixture.tick();
    CHECK(fixture.value() == 20);
    fixture.tick();
    CHECK(fixture.value() == 20);
    fixture.core.charEntered('\033');
    CHECK(fixture.value() == 77);
    CHECK(fixture.errors.empty());
}

TEST_CASE("CELX script launches follow the configured mode unless explicitly overridden")
{
    for (std::string_view setting : { "replace", "concurrent" })
    {
        for (std::string_view argument : { "", ", \"default\"", ", \"replace\"", ", \"concurrent\"" })
        {
            CAPTURE(setting);
            CAPTURE(argument);
            ScriptFixture fixture("Configuration { ScriptRunMode \"" + std::string(setting) + "\" }");
            fixture.write("child.celx", R"(
                celestia:settimescale(celestia:gettimescale() + 10)
                wait(1000)
            )");
            std::string source = R"(
                celestia:settimescale(2)
                celestia_cleanup_callback = function()
                    celestia:settimescale(celestia:gettimescale() + 100)
                end
            )";
            source += "celestia:runscript(\"child.celx\"" + std::string(argument) + R"()
                while true do
                    wait(0)
                    celestia:settimescale(celestia:gettimescale() + 1)
                end
            )";
            auto parent = fixture.write("parent.celx", source);
            fixture.core.runScript(parent);
            fixture.tick();
            bool concurrent = argument == ", \"concurrent\""
                              || (argument != ", \"replace\"" && setting == "concurrent");
            CHECK(fixture.value() == (concurrent ? 2 : 102));
            fixture.tick();
            CHECK(fixture.value() == (concurrent ? 13 : 112));
            fixture.tick();
            CHECK(fixture.value() == (concurrent ? 14 : 112));
            CHECK(fixture.errors.empty());
        }
    }
}

TEST_CASE("Changing the script run mode setting affects subsequent default launches")
{
    ScriptFixture fixture;
    auto parent = fixture.write("parent.celx", R"(
        celestia:settimescale(2)
        celestia_cleanup_callback = function()
            celestia:settimescale(celestia:gettimescale() + 100)
        end
        while true do
            wait(0)
            celestia:settimescale(celestia:gettimescale() + 1)
        end
    )");
    auto child = fixture.write("child.celx", R"(
        celestia:settimescale(celestia:gettimescale() + 10)
        wait(1000)
    )");
    fixture.core.runScript(parent);
    fixture.tick();
    REQUIRE(fixture.value() == 2);
    fixture.core.setScriptRunMode(CelestiaCore::ScriptRunMode::Concurrent);
    fixture.core.runScript(child);
    fixture.tick();
    CHECK(fixture.value() == 13);
    fixture.core.setScriptRunMode(CelestiaCore::ScriptRunMode::Replace);
    fixture.core.runScript(child);
    fixture.tick();
    CHECK(fixture.value() == 123);
    fixture.tick();
    CHECK(fixture.value() == 123);
    CHECK(fixture.errors.empty());
}

TEST_CASE("A canceled callback cannot replace a script launched by the frontend")
{
    ScriptFixture fixture;
    auto replacement = fixture.write("replacement.celx", "celestia:settimescale(42)");
    fixture.write("stale.celx", "celestia:settimescale(99)");
    int requests = 0;
    fixture.core.setScriptSystemAccessHandler([&](const std::string&)
    {
        ++requests;
        fixture.core.runScript(replacement);
        return CelestiaCore::ScriptSystemAccessPolicy::Allow;
    });
    fixture.core.runScript(fixture.write("original.celx", R"(
        celestia:requestsystemaccess()
        assert(io == nil)
        celestia:requestsystemaccess()
        celestia:runscript("stale.celx")
    )"));
    fixture.tick();
    fixture.tick();
    CHECK(fixture.value() == 42);
    CHECK(requests == 1);
    CHECK(fixture.errors.empty());
}

TEST_CASE("Canceled cleanup callbacks cannot launch scripts alongside or instead of a replacement")
{
    for (std::string_view trigger : { "external", "tick", "keyboard" })
    {
        for (std::string_view mode : { "replace", "concurrent" })
        {
            CAPTURE(trigger);
            CAPTURE(mode);
            ScriptFixture fixture;
            fixture.write("cleanup-child.celx", "celestia:settimescale(celestia:gettimescale() + 100)");
            auto replacement = fixture.write("replacement.celx", R"(
                celestia:settimescale(celestia:gettimescale() + 1)
                wait(1000)
            )");
            std::string source = R"(
                celestia_cleanup_callback = function()
                    celestia:runscript("cleanup-child.celx", ")";
            source += mode;
            source += "\")\nend\n";
            if (trigger == "tick")
            {
                source += "celestia:runscript(\"replacement.celx\")\n";
            }
            else if (trigger == "keyboard")
            {
                source += R"(
                    celestia_keyboard_callback = function(key)
                        celestia:runscript("replacement.celx")
                        return true
                    end
                    celestia:requestkeyboard(true)
                )";
            }
            source += "wait(1000)";
            auto old = fixture.write("old.celx", source);
            fixture.core.runScript(old);
            fixture.tick();
            if (trigger == "external")
            {
                fixture.core.runScript(replacement);
            }
            else if (trigger == "keyboard")
            {
                fixture.core.charEntered('a');
            }
            fixture.tick();
            fixture.tick();
            CHECK(fixture.value() == 2);
            CHECK(fixture.errors.empty());
        }
    }
}

TEST_CASE("Concurrent children start paused without pausing their parent")
{
    for (std::string_view child : { "child.celx", "child.cel" })
    {
        CAPTURE(child);
        ScriptFixture fixture;
        fixture.write("child.celx", "celestia:settimescale(999)\nwait(1000)");
        fixture.write("child.cel", R"({
            timerate { rate 999 }
            wait { duration 1000 }
        })");
        std::string source = "celestia:pause(true)\ncelestia:runscript(\"";
        source += child;
        source += R"(", "concurrent")
            wait(0)
            celestia:settimescale(77)
            wait(0)
            celestia:settimescale(78)
            celestia:pause(false)
            wait(1000)
        )";
        auto parent = fixture.write("parent.celx", source);
        fixture.core.runScript(parent);
        fixture.tick();
        REQUIRE(fixture.core.getSimulation()->getPauseState());
        fixture.tick();
        CHECK(fixture.value() == 77);
        fixture.tick();
        CHECK(fixture.value() == 78);
        CHECK_FALSE(fixture.core.getSimulation()->getPauseState());
        fixture.tick();
        CHECK(fixture.value() == 78);
        fixture.core.charEntered(' ');
        fixture.tick();
        CHECK(fixture.value() == 78);
        fixture.core.charEntered(' ');
        fixture.tick();
        fixture.tick();
        CHECK(fixture.value() == 999);
        CHECK(fixture.errors.empty());
    }
}

TEST_CASE("Concurrent launches cannot resume an existing paused script")
{
    ScriptFixture fixture;
    fixture.write("child.celx", "wait(0)\ncelestia:settimescale(77)");
    auto parent = fixture.write("parent.celx", R"(
        local launched = false
        celestia:registereventhandler("tick", function(event)
            if celestia:ispaused() and not launched then
                launched = true
                celestia:pause(false)
                celestia:runscript("child.celx", "concurrent")
            end
        end)
        wait(0)
        celestia:settimescale(999)
    )");
    fixture.core.runScript(parent);
    fixture.tick();
    fixture.core.charEntered(' ');
    fixture.tick();
    CHECK_FALSE(fixture.core.getSimulation()->getPauseState());
    fixture.tick();
    CHECK(fixture.value() == 1);
    fixture.tick();
    fixture.tick();
    CHECK(fixture.value() == 77);
    fixture.core.charEntered(' ');
    fixture.core.charEntered(' ');
    fixture.tick();
    CHECK(fixture.value() == 999);
    CHECK(fixture.errors.empty());
}

TEST_CASE("A completed script cannot release another script's keyboard capture")
{
    ScriptFixture fixture;
    auto parent = fixture.write("keyboard.celx", R"(
        celestia_keyboard_callback = function(key)
            celestia:settimescale(celestia:gettimescale() + 1)
            return true
        end
        celestia:requestkeyboard(true)
        wait(1000)
    )");
    auto child = fixture.write("child.celx", "celestia:requestkeyboard(false)");
    fixture.core.runScript(parent);
    fixture.tick();
    fixture.core.runScript(child, CelestiaCore::ScriptRunMode::Concurrent);
    fixture.tick();
    CHECK(
        celestia::util::is_set(
            fixture.core.getTextEnterMode(),
            celestia::Hud::TextEnterMode::PassToScript));
    fixture.core.charEntered('a');
    CHECK(fixture.value() == 2);
    fixture.core.charEntered('\033');
    CHECK_FALSE(
        celestia::util::is_set(
            fixture.core.getTextEnterMode(),
            celestia::Hud::TextEnterMode::PassToScript));
    CHECK(fixture.errors.empty());
}

TEST_CASE("A hook retains keyboard capture until it releases its request")
{
    ScriptFixture fixture("Configuration {}", { { "keyboard.lua", R"(
        function celestia_keyboard_callback() return false end
        celestia:setluahook({
            mousebuttondown = function() celestia:requestkeyboard(true); return true end,
            charentered = function(self, key)
                if key == "[" then celestia:settimescale(celestia:gettimescale() + 1) end
                if key == "r" then celestia:requestkeyboard(false) end
                return true
            end
        })
    )" } });
    auto captured = [&] {
        return celestia::util::is_set(fixture.core.getTextEnterMode(), celestia::Hud::TextEnterMode::PassToScript);
    };
    fixture.core.mouseButtonDown(1, 1, CelestiaCore::LeftButton);
    REQUIRE(captured());
    fixture.core.charEntered('[');
    REQUIRE(captured());
    fixture.core.runScript(fixture.write("waiting.celx", "wait(1000)"));
    fixture.tick();
    fixture.core.cancelScript();
    REQUIRE(captured());
    fixture.core.charEntered('[');
    CHECK(fixture.value() == 3);
    fixture.core.charEntered('r');
    CHECK_FALSE(captured());
}

TEST_CASE("A frontend can release a script's keyboard capture to enter an object name")
{
    ScriptFixture fixture;
    fixture.core.runScript(fixture.write("keyboard.celx", R"(
        celestia_keyboard_callback = function() celestia:settimescale(99); return true end
        celestia:requestkeyboard(true)
        wait(1000)
    )"));
    fixture.tick();
    fixture.core.setTextEnterMode(celestia::Hud::TextEnterMode::Normal);
    fixture.core.charEntered('\r');
    fixture.tick();
    fixture.core.charEntered('a');
    CHECK(fixture.core.getTypedText() == "a");
    CHECK(fixture.value() != 99);
}

TEST_CASE("Temporary script capture does not wake a frontend-released keyboard callback")
{
    ScriptFixture fixture;
    fixture.core.runScript(fixture.write("first.celx", R"(
        function celestia_keyboard_callback() celestia:settimescale(99); return true end
        celestia:requestkeyboard(true)
        wait(1000)
    )"));
    fixture.tick();
    fixture.core.setTextEnterMode(celestia::Hud::TextEnterMode::Normal);
    fixture.core.charEntered('\r');
    fixture.core.runScript(fixture.write("second.celx", R"(
        function celestia_keyboard_callback() return false end
        celestia:requestkeyboard(true)
        wait(0)
    )"), CelestiaCore::ScriptRunMode::Concurrent);
    fixture.tick();
    fixture.core.charEntered('a');
    CHECK(fixture.value() != 99);
    fixture.tick();
    CHECK_FALSE(celestia::util::is_set(fixture.core.getTextEnterMode(), celestia::Hud::TextEnterMode::PassToScript));
}

TEST_CASE("A failed script or failed concurrent load leaves other scripts running")
{
    ScriptFixture fixture;
    auto running = fixture.write("running.celx", R"(
        while true do
            celestia:settimescale(celestia:gettimescale() + 1)
            wait(0)
        end
    )");
    auto failed = fixture.write("failed.celx", R"(error("expected failure"))");
    fixture.core.runScript(running);
    fixture.core.runScript(failed, CelestiaCore::ScriptRunMode::Concurrent);
    fixture.tick();
    CHECK(fixture.value() == 2);
    REQUIRE(fixture.errors.size() == 1);
    fixture.core.runScript(fixture.directory / "missing.celx", CelestiaCore::ScriptRunMode::Concurrent);
    fixture.tick();
    CHECK(fixture.value() == 3);
    CHECK(fixture.errors.size() == 2);
}

struct FakeTextRequest : celestia::scripts::TextRequest
{
    std::optional<celestia::scripts::TextResponse> response;

    std::optional<celestia::scripts::TextResponse> takeResponse() override
    {
        return std::exchange(response, std::nullopt);
    }
};

TEST_CASE("CELX text requests defer delivery and allow chaining without system access")
{
    using namespace celestia::scripts;
    ScriptFixture fixture;
    int count = 0;
    fixture.core.setTextRequestHandler([&](const TextRequestOptions& options)
    {
        auto request = std::make_unique<FakeTextRequest>();
        if (++count == 1)
        {
            CHECK(options.scriptPath.ends_with("input.celx"));
            CHECK(options.title == "Name");
            CHECK(options.message == "Enter a name");
            CHECK(options.placeholder == "Object");
            CHECK(options.initial == "Bételgeuse");
            request->response = std::string("");
        }
        else
        {
            request->response = TextRequestError::Cancelled;
        }
        return request;
    });
    fixture.core.runScript(fixture.write("input.celx", R"(
        local done = false
        local options = { title="Name", message="Enter a name", placeholder="Object", initial="Bételgeuse" }
        assert(celestia:requesttext(options, function(text, reason)
            assert(text == "" and reason == nil)
            assert(celestia:requesttext({}, function(value, err)
                assert(value == nil and err == "cancelled")
                done = true
            end))
            celestia:settimescale(2)
        end))
        local ok, why = celestia:requesttext({}, function() error("unexpected callback") end)
        assert(not ok and why == "busy")
        while not done do wait(0) end
        celestia:settimescale(42)
    )"));
    fixture.tick();
    CHECK(fixture.value() == 1);
    fixture.tick();
    CHECK(fixture.value() == 2);
    fixture.tick();
    CHECK(fixture.value() == 42);
    CHECK(count == 2);
    CHECK(fixture.errors.empty());
}

TEST_CASE("CELX text requests validate options and distinguish unavailable frontends")
{
    ScriptFixture fixture;
    fixture.core.runScript(fixture.write("input.celx", R"(
        local callback = function() error("unexpected callback") end
        for _, options in ipairs({{unknown=""}, {title=1}, {initial="\255"}, {message="a\0b"}}) do
            assert(not pcall(celestia.requesttext, celestia, options, callback))
        end
        local ok, why = celestia:requesttext({}, callback)
        assert(ok == false and why == "unsupported")
        celestia:settimescale(42)
    )"));
    fixture.tick();
    CHECK(fixture.value() == 42);
    CHECK(fixture.errors.empty());
}

TEST_CASE("CELX text requests are refused only during synchronous hook initialization")
{
    ScriptFixture fixture;
    int prompts = 0;
    fixture.core.setTextRequestHandler([&](const celestia::scripts::TextRequestOptions&)
    {
        ++prompts;
        return std::make_unique<FakeTextRequest>();
    });
    LuaState state;
    REQUIRE(state.init(&fixture.core));
    REQUIRE(state.loadScript(R"(
        wait(0)
        local ok, reason = celestia:requesttext({}, function() end)
        assert(ok == false and reason == "failed")
    )") == 0);
    REQUIRE(state.createThread());
    REQUIRE(state.runHookInitialization());
    CHECK(prompts == 0);
    REQUIRE(luaL_dostring(state.getState(), "assert(celestia:requesttext({}, function() end))") == 0);
    CHECK(prompts == 1);
}

TEST_CASE("CELX text requests share a slot across scripts and dismiss on replacement")
{
    using namespace celestia::scripts;
    ScriptFixture fixture;
    int count = 0;
    fixture.core.setTextRequestHandler([&](const TextRequestOptions&)
    {
        auto request = std::make_unique<FakeTextRequest>();
        if (++count == 2)
            request->response = TextRequestError::Failed;
        return request;
    });
    fixture.core.runScript(fixture.write("owner.celx", R"(
        assert(celestia:requesttext({}, function() celestia:settimescale(99) end))
        wait(1000)
    )"));
    fixture.tick();
    fixture.core.runScript(fixture.write("busy.celx", R"(
        local ok, reason = celestia:requesttext({}, function() end)
        assert(not ok and reason == "busy")
        celestia:settimescale(2)
    )"), CelestiaCore::ScriptRunMode::Concurrent);
    fixture.tick();
    CHECK(fixture.value() == 2);
    CHECK(count == 1);
    fixture.core.runScript(fixture.write("replacement.celx", R"(
        assert(celestia:requesttext({}, function(value, reason)
            assert(value == nil and reason == "failed")
            celestia:settimescale(42)
        end))
        wait(1000)
    )"), CelestiaCore::ScriptRunMode::Replace);
    fixture.tick();
    fixture.tick();
    CHECK(count == 2);
    CHECK(fixture.value() == 42);
    CHECK(fixture.errors.empty());
}

TEST_CASE("HTTP requires system access and a host-provided transport")
{
    FakeHttpBackend backend;
    ScriptFixture fixture;
    std::string prelude;
    std::string expected = "requestsystemaccess";
    SUBCASE("Permission has not been requested")
    {
        fixture.core.setHttpRequestHandler(backend.handler());
    }
    SUBCASE("Permission is denied")
    {
        fixture.core.setHttpRequestHandler(backend.handler());
        fixture.core.setScriptSystemAccessPolicy(CelestiaCore::ScriptSystemAccessPolicy::Deny);
        prelude = "celestia:requestsystemaccess()\n";
    }
    SUBCASE("No host transport is installed")
    {
        fixture.core.setScriptSystemAccessPolicy(CelestiaCore::ScriptSystemAccessPolicy::Allow);
        prelude = "celestia:requestsystemaccess()\n";
        expected = "could not start HTTP request";
    }
    prelude += "local expected='" + expected + "'\n";
    fixture.core.runScript(fixture.write("http.celx", prelude + R"(
        local ok,err=pcall(function()
            celestia:httprequest({url="https://example.com/"},function() error("unexpected callback") end)
        end)
        assert(not ok and type(err)=="string" and string.find(err,expected,1,true))
        if expected=="requestsystemaccess" then
            ok,err=pcall(celestia.httprequest,celestia,{url=false},function() end)
            assert(not ok and string.find(err,expected,1,true))
        end
        celestia:settimescale(42)
    )"));
    fixture.tick();
    CHECK(fixture.errors.empty());
    CHECK(fixture.value() == 42);
    CHECK(backend.requests.empty());
}

TEST_CASE("HTTP GET delivery is deferred, binary safe, and runs while scripts sleep")
{
    FakeHttpBackend backend;
    backend.response
        = celestia::scripts::HttpResponse{ 503,
                                           { { "X-Value", "first" }, { "X-Value", "second" } },
                                           std::string("A\0B", 3),
                                           "" };
    ScriptFixture fixture("Configuration { ScriptSystemAccessPolicy \"allow\" }");
    fixture.core.setHttpRequestHandler(backend.handler());
    fixture.core.runScript(fixture.write("http.celx", R"(
        celestia:requestsystemaccess()
        local scriptThread=coroutine.running()
        celestia:httprequest({url="https://example.com/"},function(response)
            assert(coroutine.running()~=scriptThread and coroutine.status(scriptThread)=="suspended")
            assert(response.status==503 and response.error==nil)
            assert(response.body=="A\0B" and #response.body==3)
            assert(#response.headers==2)
            assert(response.headers[1].name=="X-Value" and response.headers[1].value=="first")
            assert(response.headers[2].name=="X-Value" and response.headers[2].value=="second")
            celestia:settimescale(42)
        end)
        assert(celestia:gettimescale()==1)
        wait(1000)
        error("sleeping script resumed early")
    )"));
    fixture.tick();
    REQUIRE_SIZE(backend.options, 1);
    CHECK(backend.options[0].method == "GET");
    CHECK(backend.options[0].url == "https://example.com/");
    CHECK(backend.options[0].body.empty());
    CHECK(backend.options[0].headers.empty());
    CHECK(backend.options[0].timeout == std::chrono::seconds(15));
    CHECK(backend.options[0].maxResponseBytes == 1024 * 1024);
    CHECK(backend.options[0].maxRedirects == 5);
    CHECK(fixture.value() == 1);
    fixture.tick();
    CHECK(fixture.value() == 42);
    fixture.tick();
    REQUIRE_SIZE(backend.requests, 1);
    CHECK(backend.requests[0]->polls == 1);
    CHECK(backend.requests[0]->destroyed);
    CHECK(fixture.errors.empty());
}

TEST_CASE("HTTP request tables carry POST bodies and headers to the host")
{
    FakeHttpBackend backend;
    backend.response = celestia::scripts::HttpResponse{ 201, {}, "created", "" };
    ScriptFixture fixture("Configuration { ScriptSystemAccessPolicy \"allow\" }");
    fixture.core.setHttpRequestHandler(backend.handler());
    std::string headers;
    SUBCASE("With headers")
    {
        headers = R"(headers={["Content-Type"]="application/octet-stream"},)";
    }
    SUBCASE("Without headers")
    {
    }
    fixture.core.runScript(fixture.write("post.celx", R"(
        celestia:requestsystemaccess()
        celestia:httprequest({url="https://example.com/upload",method="POST",body="A\0B",timeout=1.2505,
    )" + headers + R"(},function(response)
            assert(response.status==201 and response.body=="created")
            celestia:settimescale(42)
        end)
        wait(1000)
    )"));
    fixture.tick();
    REQUIRE_SIZE(backend.options, 1);
    const auto &request = backend.options[0];
    CHECK(request.url == "https://example.com/upload");
    CHECK(request.method == "POST");
    CHECK(request.body == std::string("A\0B", 3));
    CHECK(request.timeout == std::chrono::milliseconds(1251));
    if (!headers.empty())
    {
        REQUIRE_SIZE(request.headers, 1);
        CHECK(request.headers[0].first == "Content-Type");
        CHECK(request.headers[0].second == "application/octet-stream");
    }
    else
        CHECK(request.headers.empty());
    fixture.tick();
    CHECK(fixture.value() == 42);
    CHECK(fixture.errors.empty());
}

TEST_CASE("HTTP file downloads publish only on successful delivery")
{
    FakeHttpBackend backend;
    ScriptFixture fixture("Configuration { ScriptSystemAccessPolicy \"allow\" }");
    const auto path = fixture.write("clouds.png", "old").generic_string();
    const auto read = [&]() {
        std::ifstream input(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input), {});
    };
    const std::string payload(2 * 1024 * 1024, '\0');
    bool success = false, cancel = false;
    celestia::scripts::HttpResponse response{ 200, {}, {}, {} };
    SUBCASE("Streamed binary body replaces the destination") { success = true; }
    SUBCASE("Cancel after completion but before delivery") { cancel = true; }
    SUBCASE("HTTP error discards the staged file") { response.status = 404; }
    SUBCASE("Unsupported transport cannot report a successful download") { response.body = "not streamed"; }
    if (response.body.empty())
    {
        response.download = celestia::scripts::HttpDownload::create(path);
        REQUIRE(response.download);
        REQUIRE(response.download->write(payload.data(), payload.size()));
        REQUIRE(response.download->finish());
    }
    backend.response = std::move(response);
    fixture.core.setHttpRequestHandler(backend.handler());
    fixture.core.runScript(fixture.write("large.celx", "local path=[[" + path + "]]\n" + R"(
        celestia:requestsystemaccess()
        celestia:httprequest({url="https://example.com/",saveTo=path},function(response)
            if response.path then
                assert(response.path==path and response.bytes==2*1024*1024 and response.body==nil)
                assert(response.status==200 and not response.error)
            else
                assert(response.body=="" and response.bytes==nil)
                assert((response.status==404 and not response.error) or (response.status==0 and response.error))
            end
            celestia:settimescale(3)
        end)
        wait(1000)
    )"));
    fixture.tick();
    REQUIRE_SIZE(backend.options, 1);
    CHECK(backend.options[0].saveTo == path);
    CHECK(read() == "old");
    if (cancel)
        fixture.core.cancelScript();
    fixture.tick();
    CHECK(fixture.errors.empty());
    CHECK(fixture.value() == (cancel ? 1 : 3));
    CHECK(read() == (success ? payload : "old"));
}

TEST_CASE("HTTP rejects malformed requests before invoking the transport")
{
    FakeHttpBackend backend;
    ScriptFixture fixture("Configuration { ScriptSystemAccessPolicy \"allow\" }");
    fixture.core.setHttpRequestHandler(backend.handler());
    fixture.core.runScript(fixture.write("invalid.celx", R"(
        celestia:requestsystemaccess()
        local callback=function() error("unexpected callback") end
        local urls={"file:///tmp/test","/relative",
                    "https://example.com/\n","https://example.com/\0",
                    "https://example.com\\path","http://host/a%zz",
                    "http://host/?x=%","http://bad%xy/",""}
        for _,url in ipairs(urls) do
            assert(not pcall(celestia.httprequest,celestia,{url=url},callback))
        end
        local options={{url=false},{url="https://example.com/",body=false},
            {url="https://example.com/",body=string.rep("x",1024*1024)},
            {url="https://example.com/",method="PO ST"},
            {url="https://example.com/",method=""},
            {url="https://example.com/",method=1},
            {url="https://example.com/",boddy="bad"},
            {url="https://example.com/",["method\0ignored"]="POST"},
            {url="https://example.com/",timeout=0/0},
            {url="https://example.com/",timeout=601},
            {url="https://example.com/",timeout="1"},
            {url="https://example.com/",headers={["Bad\r\nHeader"]="value"}},
            {url="https://example.com/",headers={["Good"]="value\r\nInjected: true"}},
            {url="https://example.com/",headers={["Content-Length"]="10"}},
            {url="https://example.com/",headers={["TRANSFER-ENCODING"]="chunked"}},
            {url="https://example.com/",headers={["Good"]=1}},
            {url="https://example.com/",headers="bad"}}
        for _,request in ipairs(options) do
            assert(not pcall(celestia.httprequest,celestia,request,callback))
        end
        for _,path in ipairs({"","relative/file","/tmp/\0x",false,123}) do
            assert(not pcall(celestia.httprequest,celestia,{url="https://example.com/",saveTo=path},callback))
        end
        assert(not pcall(celestia.httprequest,celestia,{url="https://example.com/"},false))
        assert(not pcall(celestia.httprequest,celestia,false,callback))
        assert(not pcall(celestia.httprequest,nil,{url="https://example.com/"},callback))
        assert(not pcall(celestia.cancelhttprequest,nil,1))
        for _,id in ipairs({0,-1,0.5,math.huge,0/0,"1",false}) do
            assert(not pcall(celestia.cancelhttprequest,celestia,id))
        end
        celestia:settimescale(42)
    )"));
    fixture.tick();
    CHECK(fixture.errors.empty());
    CHECK(fixture.value() == 42);
    CHECK(backend.requests.empty());
}

TEST_CASE("HTTP lets the transport reject an invalid port")
{
    std::string received;
    ScriptFixture fixture("Configuration { ScriptSystemAccessPolicy \"allow\" }");
    fixture.core.setHttpRequestHandler([&](const celestia::scripts::HttpRequestOptions &options)
    {
        received = options.url;
        return std::unique_ptr<celestia::scripts::HttpRequest>{};
    });
    fixture.core.runScript(fixture.write("port.celx", R"(
        celestia:requestsystemaccess()
        local ok, err = pcall(celestia.httprequest, celestia,
                              {url="https://example.com:bad/"}, function() end)
        assert(not ok and string.find(err, "could not start HTTP request", 1, true))
    )"));
    fixture.tick();
    CHECK(received == "https://example.com:bad/");
    CHECK(fixture.errors.empty());
}

TEST_CASE("HTTP cancellation frees bounded slots and script cancellation closes every request")
{
    FakeHttpBackend backend;
    ScriptFixture fixture("Configuration { ScriptSystemAccessPolicy \"allow\" }");
    fixture.core.setHttpRequestHandler(backend.handler());
    fixture.core.runScript(fixture.write("limit.celx", R"(
        celestia:requestsystemaccess()
        local ids={}
        local callback=function() error("canceled request delivered") end
        for i=1,8 do ids[i]=celestia:httprequest({url="https://example.com/"},callback) end
        local ok,err=pcall(celestia.httprequest,celestia,{url=false},callback)
        assert(not ok and string.find(err,"Too many pending",1,true))
        assert(celestia:cancelhttprequest(ids[4]))
        assert(not celestia:cancelhttprequest(ids[4]))
        assert(celestia:httprequest({url="https://example.com/"},callback)>ids[8])
        wait(1000)
    )"));
    fixture.tick();
    REQUIRE_SIZE(backend.requests, 9);
    CHECK(backend.requests[3]->cancellations == 1);
    CHECK(backend.requests[3]->destroyed);
    fixture.core.cancelScript();
    for (const auto &request : backend.requests)
    {
        CHECK(request->cancellations == 1);
        CHECK(request->destroyed);
    }
    CHECK(fixture.errors.empty());
}

TEST_CASE("HTTP bounds the total request header names and values before transport startup")
{
    FakeHttpBackend backend;
    ScriptFixture fixture("Configuration { ScriptSystemAccessPolicy \"allow\" }");
    fixture.core.setHttpRequestHandler(backend.handler());
    fixture.core.runScript(fixture.write("header-limit.celx", R"(
        celestia:requestsystemaccess()
        local headers={A=string.rep("x",32767),B=string.rep("y",32767)}
        local options={url="https://example.com/",headers=headers}
        local function callback() end
        assert(celestia:httprequest(options,callback))
        headers.C=""
        local ok,err=pcall(celestia.httprequest,celestia,options,callback)
        assert(not ok and string.find(err,"headers",1,true))
        celestia:settimescale(42)
    )"));
    fixture.tick();
    CHECK(fixture.value() == 42);
    CHECK(fixture.errors.empty());
    CHECK(backend.requests.size() == 1);
}

TEST_CASE("HTTP callbacks may start a request while seven others are pending")
{
    FakeHttpBackend backend;
    ScriptFixture fixture("Configuration { ScriptSystemAccessPolicy \"allow\" }");
    fixture.core.setHttpRequestHandler(
        [&](const auto &options) -> std::unique_ptr<celestia::scripts::HttpRequest>
        {
            if (std::ranges::count_if(backend.requests, [](const auto &r) { return !r->destroyed; })
                >= 8)
                return nullptr;
            return backend.handler()(options);
        });
    fixture.core.runScript(fixture.write("refill.celx", R"(
        celestia:requestsystemaccess()
        local callback=function()
            assert(celestia:httprequest({url="https://example.com/refill"},function() end))
            celestia:settimescale(42)
        end
        for i=1,8 do celestia:httprequest({url="https://example.com/"},callback) end
        wait(1000)
    )"));
    fixture.tick();
    REQUIRE_SIZE(backend.requests, 8);
    backend.requests[0]->response = celestia::scripts::HttpResponse{ 200, {}, "", "" };
    fixture.tick();
    REQUIRE_SIZE(backend.requests, 9);
    CHECK(fixture.value() == 42);
    fixture.core.cancelScript();
    for (std::size_t i = 1; i < backend.requests.size(); ++i)
        CHECK(backend.requests[i]->cancellations == 1);
    CHECK(fixture.errors.empty());
}

TEST_CASE("A finalizer can reuse the callback slot of a refused HTTP request")
{
    for (const bool finalizerErrors : { false, true })
    {
        INFO("Finalizer raises an error: ", finalizerErrors);
        ScriptFixture fixture;
        FakeHttpBackend backend;
        LuaState state;
        REQUIRE(state.init(&fixture.core));
        state.allowSystemAccess();
        fixture.core.setHttpRequestHandler(
            [&, handler = backend.handler()](const celestia::scripts::HttpRequestOptions &options)
                -> std::unique_ptr<celestia::scripts::HttpRequest>
            {
                if (options.url != "https://example.com/refused")
                    return handler(options);
                // Let the failure path's next GC check run the pending finalizer.
                lua_gc(state.getState(), LUA_GCRESTART, 0);
                return nullptr;
            });
        lua_pushboolean(state.getState(), finalizerErrors);
        lua_setglobal(state.getState(), "finalizerErrors");
        REQUIRE(state.loadScript(R"(
            local started
            local function noop() end
            local function finalized() celestia:settimescale(99) end
            local refused={url="https://example.com/refused"}
            local function deliver()
                collectgarbage("setstepmul",1000000)
                collectgarbage("collect")
                collectgarbage("stop")
                local mt={__gc=function()
                    started=celestia:httprequest({url="https://example.com/finalizer"},finalized)
                    if finalizerErrors then error("finalizer") end
                end}
                local marker
                if newproxy then
                    marker=newproxy(true)
                    getmetatable(marker).__gc=mt.__gc
                else
                    marker=setmetatable({},mt)
                end
                marker=nil
                local ok=xpcall(function()
                    celestia:httprequest(refused,noop)
                end,function(err)
                    collectgarbage("restart")
                    pcall(collectgarbage,"collect")
                    return err
                end)
                collectgarbage("setstepmul",200)
                assert(not ok)
                celestia:settimescale(started and 42 or 7)
            end
            for i=1,8 do celestia:httprequest({url="https://example.com/"},deliver) end
            wait(1000)
        )") == 0);
        REQUIRE(state.createThread());
        state.resume();
        REQUIRE_SIZE(backend.requests, 8);
        backend.requests[0]->response = celestia::scripts::HttpResponse{ 200, {}, "", "" };
        state.processAsyncCallbacks();
        CHECK(fixture.value() == 42);
        REQUIRE_SIZE(backend.requests, 9);
        backend.requests[8]->response = celestia::scripts::HttpResponse{ 200, {}, "", "" };
        state.processAsyncCallbacks();
        CHECK(fixture.value() == 99);
        state.markCanceled();
        fixture.core.setHttpRequestHandler({});
        CHECK(fixture.errors.empty());
    }
}

TEST_CASE("HTTP callbacks may cancel queued responses and defer new requests to the next tick")
{
    FakeHttpBackend backend;
    backend.response = celestia::scripts::HttpResponse{ 200, {}, "", "" };
    ScriptFixture fixture("Configuration { ScriptSystemAccessPolicy \"allow\" }");
    fixture.core.setHttpRequestHandler(backend.handler());
    fixture.core.runScript(fixture.write("callbacks.celx", R"(
        celestia:requestsystemaccess()
        local second
        celestia:httprequest({url="https://example.com/first"},function()
            assert(celestia:cancelhttprequest(second))
            celestia:httprequest({url="https://example.com/third"},function() celestia:settimescale(42) end)
        end)
        second=celestia:httprequest({url="https://example.com/second"},function() error("canceled callback") end)
        wait(1000)
    )"));
    fixture.tick();
    fixture.tick();
    REQUIRE_SIZE(backend.requests, 3);
    CHECK(backend.requests[1]->cancellations == 1);
    CHECK(backend.requests[1]->polls == 0);
    CHECK(backend.requests[2]->polls == 0);
    CHECK(fixture.value() == 1);
    fixture.tick();
    CHECK(fixture.value() == 42);
    CHECK(fixture.errors.empty());
}

TEST_CASE("HTTP requests started by a CELX text callback wait until the next tick")
{
    FakeHttpBackend backend;
    backend.response = celestia::scripts::HttpResponse{ 200, {}, "", "" };
    ScriptFixture fixture("Configuration { ScriptSystemAccessPolicy \"allow\" }");
    fixture.core.setHttpRequestHandler(backend.handler());
    fixture.core.setTextRequestHandler([](const celestia::scripts::TextRequestOptions&)
    {
        auto request = std::make_unique<FakeTextRequest>();
        request->response = std::string("ready");
        return request;
    });
    fixture.core.runScript(fixture.write("prompt.celx", R"(
        celestia:requestsystemaccess()
        assert(celestia:requesttext({}, function()
            celestia:httprequest({url="https://example.com/"}, function()
                celestia:settimescale(42)
            end)
        end))
        wait(1000)
    )"));
    fixture.tick();
    fixture.tick();
    REQUIRE_SIZE(backend.requests, 1);
    CHECK(backend.requests[0]->polls == 0);
    fixture.tick();
    CHECK(fixture.value() == 42);
    CHECK(fixture.errors.empty());
}

TEST_CASE("A slow CELX text callback defers ready HTTP responses to the next tick")
{
    FakeHttpBackend backend;
    backend.response = celestia::scripts::HttpResponse{ 200, {}, "", "" };
    ScriptFixture fixture;
    fixture.core.setHttpRequestHandler(backend.handler());
    fixture.core.setTextRequestHandler([](const celestia::scripts::TextRequestOptions&)
    {
        auto request = std::make_unique<FakeTextRequest>();
        request->response = std::string("ready");
        return request;
    });
    LuaState state;
    REQUIRE(state.init(&fixture.core));
    state.allowSystemAccess();
    lua_pushcfunction(state.getState(), [](lua_State*)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        return 0;
    });
    lua_setglobal(state.getState(), "slowCallback");
    REQUIRE(state.loadScript(R"(
        assert(celestia:requesttext({}, slowCallback))
        celestia:httprequest({url="https://example.com/"}, function()
            celestia:settimescale(42)
        end)
        wait(1000)
    )") == 0);
    REQUIRE(state.createThread());
    REQUIRE_FALSE(state.tick(0.1));
    REQUIRE_SIZE(backend.requests, 1);
    state.processAsyncCallbacks();
    CHECK(backend.requests[0]->polls == 0);
    state.processAsyncCallbacks();
    CHECK(fixture.value() == 42);
}

TEST_CASE("HTTP callback errors and timeouts do not prevent other responses")
{
    FakeHttpBackend backend;
    backend.response = celestia::scripts::HttpResponse{ 200, {}, "", "" };
    ScriptFixture fixture("Configuration { ScriptSystemAccessPolicy \"allow\" }");
    fixture.core.setHttpRequestHandler(backend.handler());
    std::string callback;
    bool slow = false;
    SUBCASE("Lua error")
    {
        callback = "error({})";
    }
    SUBCASE("Native binding error")
    {
        callback = "celestia:newvector(1,2,3):length(false)";
    }
    SUBCASE("Execution timeout")
    {
        slow = true;
        callback = "originalCount=select(3,debug.gethook()); celestia:settimeslice(0.05); while "
                   "true do end";
    }
    fixture.core.runScript(fixture.write("errors.celx", R"(
        local originalCount
        celestia:requestsystemaccess()
        celestia:httprequest({url="https://example.com/first"},function()
    )" + callback + R"(
        end)
        celestia:httprequest({url="https://example.com/second"},function()
            local _,_,count=debug.gethook()
            assert(not originalCount or count==originalCount)
            celestia:settimescale(42)
        end)
        wait(1000)
    )"));
    fixture.tick();
    fixture.tick();
    if (slow)
        CHECK(backend.requests.at(1)->polls == 0);
    fixture.tick();
    CHECK(fixture.value() == 42);
    CHECK(fixture.errors.empty());
}

TEST_CASE("HTTP cancellation during a callback suppresses later responses")
{
    FakeHttpBackend backend;
    backend.response = celestia::scripts::HttpResponse{ 200, {}, "", "" };
    ScriptFixture fixture("Configuration { ScriptSystemAccessPolicy \"allow\" }");
    fixture.core.setHttpRequestHandler(backend.handler());
    struct Watcher : RendererWatcher
    {
        void notifyRenderSettingsChanged(const Renderer *) override
        {
            core->cancelScript();
        }
        CelestiaCore *core;
    } watcher;
    watcher.core = &fixture.core;
    fixture.core.runScript(fixture.write("cancel.celx", R"(
        celestia:requestsystemaccess()
        celestia:httprequest({url="https://example.com/first"},function()
            celestia:hide("stars")
            assert(not pcall(celestia.httprequest,celestia,{url="https://example.com/third"},function() end))
        end)
        celestia:httprequest({url="https://example.com/second"},function() celestia:settimescale(99) end)
        wait(1000)
    )"));
    fixture.tick();
    fixture.core.getRenderer()->addWatcher(&watcher);
    fixture.tick();
    fixture.core.getRenderer()->removeWatcher(&watcher);
    REQUIRE_SIZE(backend.requests, 2);
    CHECK(backend.requests[1]->cancellations == 1);
    CHECK(backend.requests[0]->destroyed);
    CHECK(backend.requests[1]->destroyed);
    CHECK(fixture.value() == 1);
    CHECK(fixture.errors.empty());
}

TEST_CASE("Pausing during HTTP polling does not resume a waiting script")
{
    FakeHttpBackend backend;
    ScriptFixture fixture("Configuration { ScriptSystemAccessPolicy \"allow\" }");
    fixture.core.setHttpRequestHandler(backend.handler());
    fixture.core.runScript(fixture.write("pause.celx", R"(
        celestia:requestsystemaccess()
        celestia:httprequest({url="https://example.com/"},function()
            delivered=true
            celestia:settimescale(7)
            debug.sethook()
        end)
        wait(0)
        assert(delivered and debug.gethook() ~= nil)
        celestia:settimescale(42)
    )"));
    fixture.tick();
    REQUIRE_SIZE(backend.requests, 1);
    auto &request = *backend.requests.front();
    request.response = celestia::scripts::HttpResponse{};
    request.onPoll = [&] { fixture.core.charEntered(' '); };
    fixture.tick();
    CHECK(fixture.value() == 1);
    fixture.core.charEntered(' ');
    fixture.tick();
    CHECK(fixture.value() == 42);
}

TEST_CASE("HTTP completion, failure, and cleanup release pending requests")
{
    FakeHttpBackend backend;
    ScriptFixture fixture("Configuration { ScriptSystemAccessPolicy \"allow\" }");
    fixture.core.setHttpRequestHandler(backend.handler());
    SUBCASE("Normal script completion cancels pending requests before cleanup")
    {
        fixture.core.runScript(fixture.write("complete.celx", R"(
            celestia:requestsystemaccess()
            celestia_cleanup_callback=function()
                assert(not pcall(celestia.httprequest,celestia,{url="https://example.com/"},function() end))
            end
            celestia:httprequest({url="https://example.com/"},function() error("late callback") end)
        )"));
    }
    SUBCASE("A failed script cancels pending requests")
    {
        fixture.core.runScript(fixture.write("failed.celx", R"(
            celestia:requestsystemaccess()
            celestia:httprequest({url="https://example.com/"},function() error("late callback") end)
            error("expected failure")
        )"));
    }
    fixture.tick();
    REQUIRE_SIZE(backend.requests, 1);
    CHECK(backend.requests[0]->cancellations == 1);
    CHECK(backend.requests[0]->destroyed);
}

TEST_CASE("HTTP response size and request deadlines yield explicit errors")
{
    FakeHttpBackend backend;
    ScriptFixture fixture("Configuration { ScriptSystemAccessPolicy \"allow\" }");
    fixture.core.setHttpRequestHandler(backend.handler());
    std::string expected;
    SUBCASE("Body limit")
    {
        backend.response
            = celestia::scripts::HttpResponse{ 200, {}, std::string(1024 * 1024 + 1, 'x'), "" };
        expected = "HTTP response body exceeds size limit";
    }
    SUBCASE("Transport error text counts toward the response limit")
    {
        backend.response
            = celestia::scripts::HttpResponse{ 0, {}, "x", std::string(1024 * 1024, 'y') };
        expected = "HTTP transport error exceeds size limit";
    }
    SUBCASE("Response header count limit")
    {
        backend.response.emplace();
        backend.response->headers.resize(257, { "X", "" });
        expected = "HTTP response headers exceed size limit";
    }
    SUBCASE("Response header byte limit")
    {
        backend.response.emplace();
        backend.response->headers.resize(2, { "X", std::string(32768, 'y') });
        expected = "HTTP response headers exceed size limit";
    }
    SUBCASE("Transport failure")
    {
        backend.response = celestia::scripts::HttpResponse{ 200, {{"X-Test", "partial"}}, "partial", "connection failed" };
        expected = "connection failed";
    }
    SUBCASE("Deadline expires while awaiting the transport")
    {
        expected = "HTTP request timed out";
    }
    const std::string timeout = backend.response ? "600" : "0.001";
    fixture.core.runScript(fixture.write(
        "bounds.celx",
        "local expected='" + expected + "'\nlocal timeout=" + timeout + R"(
        celestia:requestsystemaccess()
        celestia:httprequest({url="https://example.com/",timeout=timeout},function(response)
            assert(response.status==0 and response.body=="" and response.error==expected)
            assert(type(response.headers)=="table" and next(response.headers)==nil)
            celestia:settimescale(42)
        end)
        wait(1000)
    )"));
    fixture.tick();
    if (!backend.response)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    fixture.tick();
    CHECK(fixture.value() == 42);
    CHECK(fixture.errors.empty());
    REQUIRE_SIZE(backend.requests, 1);
    CHECK(backend.requests[0]->destroyed);
    CHECK(backend.requests[0]->cancellations == (backend.response ? 0 : 1));
}

TEST_CASE("HTTP hook delivery survives initialization without an event handler and isolates VMs")
{
    FakeHttpBackend backend;
    backend.response = celestia::scripts::HttpResponse{ 200, {}, "", "" };
    ScriptFixture fixture;
    fixture.core.setHttpRequestHandler(backend.handler());
    LuaState first;
    LuaState second;
    for (auto *state : { &first, &second })
    {
        REQUIRE(state->init(&fixture.core));
        state->allowSystemAccess();
        REQUIRE(state->loadScript(R"(
            id=celestia:httprequest({url="https://example.com/"},function()
                celestia:settimescale(celestia:gettimescale()+10)
            end)
            wait(0)
        )") == 0);
        REQUIRE(state->createThread());
        REQUIRE(state->runHookInitialization());
    }
    REQUIRE_SIZE(backend.requests, 2);
    CHECK(fixture.value() == 1);
    first.markCanceled();
    first.callLuaHook(&fixture.core, "tick", 0.1);
    second.callLuaHook(&fixture.core, "tick", 0.1);
    second.callLuaHook(&fixture.core, "tick", 0.1);
    CHECK(fixture.value() == 11);
    CHECK(backend.requests[0]->cancellations == 1);
    CHECK(backend.requests[1]->polls == 1);
}

TEST_CASE("Configured hook HTTP requests are delivered on core ticks and canceled at shutdown")
{
    FakeHttpBackend backend;
    {
        ScriptFixture fixture("Configuration {}", {{"hook.lua", R"(
            celestia:httprequest({url="https://example.com/ready"},function() celestia:settimescale(42) end)
            celestia:httprequest({url="https://example.com/pending"},function() error("unexpected") end)
        )"}}, false, {}, backend.handler());
        REQUIRE_SIZE(backend.requests, 2);
        backend.requests.front()->response = celestia::scripts::HttpResponse{};
        fixture.tick();
        CHECK(fixture.value() == 42);
    }
    CHECK(backend.requests.back()->cancellations == 1);
    CHECK(backend.requests.back()->destroyed);
}

TEST_CASE("HTTP request creation handles synchronous frontend cancellation")
{
    FakeHttpBackend backend;
    ScriptFixture fixture("Configuration { ScriptSystemAccessPolicy \"allow\" }");
    fixture.core.setHttpRequestHandler(
        [&](const celestia::scripts::HttpRequestOptions &options)
        {
            auto request = backend.handler()(options);
            fixture.core.cancelScript();
            return request;
        });
    fixture.core.runScript(fixture.write("start.celx", R"(
        celestia:requestsystemaccess()
        assert(not pcall(celestia.httprequest,celestia,{url="https://example.com/"},function() error("late callback") end))
    )"));
    fixture.tick();
    REQUIRE_SIZE(backend.requests, 1);
    CHECK(backend.requests[0]->cancellations == 1);
    CHECK(backend.requests[0]->destroyed);
    CHECK(fixture.errors.empty());
}

TEST_CASE("HTTP polling and timeouts handle synchronous frontend cancellation")
{
    class CancelingRequest : public celestia::scripts::HttpRequest
    {
    public:
        CancelingRequest(CelestiaCore &core, std::shared_ptr<FakeHttpState> value, bool onPoll) :
            m_core(core), m_state(std::move(value)), m_onPoll(onPoll)
        {
        }
        ~CancelingRequest() override
        {
            m_state->destroyed = true;
        }
        std::optional<celestia::scripts::HttpResponse> takeResponse() override
        {
            ++m_state->polls;
            if (m_onPoll)
                m_core.cancelScript();
            return std::nullopt;
        }
        void cancel() override
        {
            if (++m_state->cancellations == 1 && !m_onPoll)
                m_core.cancelScript();
        }

    private:
        CelestiaCore &m_core;
        std::shared_ptr<FakeHttpState> m_state;
        bool m_onPoll;
    };

    bool onPoll = true;
    SUBCASE("Polling cancels the script")
    {
    }
    SUBCASE("Timeout cancellation cancels the script")
    {
        onPoll = false;
    }
    std::vector<std::shared_ptr<FakeHttpState>> requests;
    ScriptFixture fixture("Configuration { ScriptSystemAccessPolicy \"allow\" }");
    fixture.core.setHttpRequestHandler(
        [&](const celestia::scripts::HttpRequestOptions &)
        {
            requests.push_back(std::make_shared<FakeHttpState>());
            return std::make_unique<CancelingRequest>(fixture.core, requests.back(), onPoll);
        });
    fixture.core.runScript(fixture.write("cancel.celx", R"(
        celestia:requestsystemaccess()
        for i=1,2 do
            celestia:httprequest({url="https://example.com/",timeout=0.001},function()
                celestia:settimescale(99)
            end)
        end
        wait(1000)
    )"));
    fixture.tick();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    fixture.tick();
    REQUIRE_SIZE(requests, 2);
    for (const auto &request : requests)
    {
        CHECK(request->destroyed);
        CHECK(request->cancellations >= 1);
    }
    CHECK(requests[0]->polls == 1);
    CHECK(requests[1]->polls == 0);
    CHECK(fixture.value() == 1);
    CHECK(fixture.errors.empty());
}

TEST_CASE("Canceling the HTTP request being polled discards its result without closing the VM")
{
    FakeHttpBackend backend;
    ScriptFixture fixture;
    fixture.core.setHttpRequestHandler(backend.handler());
    LuaState state;
    REQUIRE(state.init(&fixture.core));
    state.allowSystemAccess();
    REQUIRE(state.loadScript(R"(
        canceledCalls=0
        currentId=celestia:httprequest({url="https://example.com/current"},function()
            canceledCalls=canceledCalls+1
        end)
        celestia:httprequest({url="https://example.com/next"},function()
            celestia:settimescale(42)
        end)
    )") == 0);
    REQUIRE(state.createThread());
    REQUIRE(state.runHookInitialization());
    REQUIRE_SIZE(backend.requests, 2);
    lua_getglobal(state.getState(), "currentId");
    const int id = static_cast<int>(lua_tointeger(state.getState(), -1));
    lua_pop(state.getState(), 1);
    REQUIRE(id > 0);

    auto &current = *backend.requests[0];
    SUBCASE("The poll has a response ready")
    {
        current.response = celestia::scripts::HttpResponse{ 200, {}, "discard", "" };
    }
    SUBCASE("The poll is still pending")
    {
    }
    current.onPoll = [&]
    {
        CHECK(state.cancelHttpRequest(id));
        CHECK_FALSE(state.cancelHttpRequest(id));
        CHECK_FALSE(current.destroyed);
    };
    backend.requests[1]->response = celestia::scripts::HttpResponse{ 200, {}, "ok", "" };
    state.callLuaHook(&fixture.core, "tick", 0.1);
    CHECK(current.destroyed);
    CHECK(current.cancellations == 1);
    CHECK_FALSE(state.cancelHttpRequest(id));
    state.callLuaHook(&fixture.core, "tick", 0.1);
    CHECK(current.polls == 1);
    lua_getglobal(state.getState(), "canceledCalls");
    CHECK(lua_tointeger(state.getState(), -1) == 0);
    lua_pop(state.getState(), 1);
    CHECK(fixture.value() == 42);
    CHECK(fixture.errors.empty());
}

TEST_CASE("HTTP hook teardown cancels requests and canceled initialization terminates")
{
    FakeHttpBackend backend;
    ScriptFixture fixture;
    {
        LuaState state;
        REQUIRE(state.init(&fixture.core));
        state.allowSystemAccess();
        bool cancelDuringStart = false;
        SUBCASE("Pending requests are canceled when the hook VM closes")
        {
        }
        SUBCASE("Hook initialization stops when request creation cancels the VM")
        {
            cancelDuringStart = true;
        }
        fixture.core.setHttpRequestHandler(
            [&](const celestia::scripts::HttpRequestOptions &options)
            {
                auto request = backend.handler()(options);
                if (cancelDuringStart)
                    state.markCanceled();
                return request;
            });
        REQUIRE(state.loadScript(R"(
            pcall(celestia.httprequest,celestia,{url="https://example.com/"},function() error("late callback") end)
            wait(0)
        )") == 0);
        REQUIRE(state.createThread());
        CHECK(state.runHookInitialization() == !cancelDuringStart);
        fixture.core.setHttpRequestHandler({});
    }
    REQUIRE_SIZE(backend.requests, 1);
    CHECK(backend.requests[0]->cancellations == 1);
    CHECK(backend.requests[0]->destroyed);
}

TEST_CASE("HTTP transport handlers retain mutable state across requests and survive replacement")
{
    FakeHttpBackend backend;
    ScriptFixture fixture;
    std::vector<int> sequence;
    fixture.core.setHttpRequestHandler(
        [count = 0, &sequence, &fixture, handler = backend.handler()](
            const celestia::scripts::HttpRequestOptions &options) mutable
        {
            sequence.push_back(++count);
            if (count == 2)
            {
                fixture.core.setHttpRequestHandler({});
                sequence.push_back(++count);
            }
            return handler(options);
        });
    celestia::scripts::HttpRequestOptions options;
    options.url = "https://example.com/";
    auto first = fixture.core.createHttpRequest(options);
    auto second = fixture.core.createHttpRequest(options);
    CHECK(first != nullptr);
    CHECK(second != nullptr);
    REQUIRE_SIZE(sequence, 3);
    CHECK(sequence[0] == 1);
    CHECK(sequence[1] == 2);
    CHECK(sequence[2] == 3);
    CHECK(fixture.core.createHttpRequest(options) == nullptr);
}

TEST_CASE("HTTP custom methods preserve their case-sensitive spelling")
{
    FakeHttpBackend backend;
    ScriptFixture fixture("Configuration { ScriptSystemAccessPolicy \"allow\" }");
    fixture.core.setHttpRequestHandler(backend.handler());
    fixture.core.runScript(fixture.write("method.celx", R"(
        celestia:requestsystemaccess()
        celestia:httprequest({url="https://[::1]:/",method="MyMethod"},function() end)
        wait(1000)
    )"));
    fixture.tick();
    REQUIRE_SIZE(backend.options, 1);
    CHECK(backend.options[0].method == "MyMethod");
    CHECK(fixture.errors.empty());
}

TEST_CASE("HTTP response allocation failures deliver a terminal error and do not block later responses")
{
    FakeHttpBackend backend;
    ScriptFixture fixture;
    fixture.core.setHttpRequestHandler(backend.handler());
    LuaState state;
    REQUIRE(state.init(&fixture.core));
    state.allowSystemAccess();
    REQUIRE(state.loadScript(R"(
        largeCallbackRan=false
        celestia:httprequest({url="https://example.com/large"},function(response)
            assert(response.status==0 and response.body=="" and next(response.headers)==nil)
            assert(response.error=="Could not construct HTTP response")
            largeCallbackRan=true
        end)
        celestia:httprequest({url="https://example.com/small"},function(response)
            assert(response.body=="ok")
            celestia:settimescale(42)
        end)
    )") == 0);
    REQUIRE(state.createThread());
    REQUIRE(state.runHookInitialization());
    REQUIRE_SIZE(backend.requests, 2);
    backend.requests[0]->response
        = celestia::scripts::HttpResponse{ 200, {}, std::string(8192, 'x'), "" };
    backend.requests[1]->response = celestia::scripts::HttpResponse{ 200, {}, "ok", "" };
    {
        LuaAllocationFailure failure(state.getState(), 8192);
        failure.enabled = true;
        state.callLuaHook(&fixture.core, "tick", 0.1);
        CHECK(failure.rejected);
    }
    lua_getglobal(state.getState(), "largeCallbackRan");
    CHECK(lua_toboolean(state.getState(), -1));
    lua_pop(state.getState(), 1);
    state.processAsyncCallbacks();
    CHECK(fixture.value() == 42);
    CHECK(backend.requests[0]->destroyed);
    CHECK(backend.requests[1]->destroyed);
    CHECK(fixture.errors.empty());
}

#if LUA_VERSION_NUM == 503
TEST_CASE("HTTP response construction survives a throwing Lua 5.3 finalizer")
{
    FakeHttpBackend backend;
    backend.response = celestia::scripts::HttpResponse{ 200, {}, std::string(8192, 'x'), "" };
    backend.response->headers.resize(256, { "X-Test", "value" });
    ScriptFixture fixture;
    fixture.core.setHttpRequestHandler(backend.handler());
    LuaState state;
    REQUIRE(state.init(&fixture.core));
    state.allowSystemAccess();
    REQUIRE(state.loadScript(R"(
        collectgarbage("stop")
        celestia:httprequest({url="https://example.com/"},function(response)
            assert(response.status==0 and response.error=="Could not construct HTTP response")
            completions=completions+1
        end)
        completions=0
        local victim=setmetatable({},{__gc=function() error("finalizer") end})
        victim=nil
        collectgarbage("setpause",0)
        collectgarbage("setstepmul",1000000)
        collectgarbage("restart")
    )") == 0);
    REQUIRE(state.createThread());
    REQUIRE(state.runHookInitialization());
    state.processAsyncCallbacks();
    state.processAsyncCallbacks();
    lua_getglobal(state.getState(), "completions");
    CHECK(lua_tointeger(state.getState(), -1) == 1);
    lua_pop(state.getState(), 1);
}
#endif

TEST_CASE("HTTP delivery stops if response allocation runs a finalizer that cancels the VM")
{
    FakeHttpBackend backend;
    backend.response = celestia::scripts::HttpResponse{ 200, {}, std::string(8192, 'x'), "" };
    backend.response->headers.resize(256, { "X-Test", "value" });
    ScriptFixture fixture;
    fixture.core.setHttpRequestHandler(backend.handler());
    LuaState state;
    REQUIRE(state.init(&fixture.core));
    state.allowSystemAccess();
    REQUIRE(state.loadScript(R"(
        collectgarbage("stop")
        local mt={__gc=function() celestia:hide("stars") end}
        local victim
        if newproxy then
            victim=newproxy(true)
            getmetatable(victim).__gc=mt.__gc
        else
            victim=setmetatable({},mt)
        end
        victim=nil
        celestia:httprequest({url="https://example.com/"},function()
            celestia:settimescale(99)
        end)
        collectgarbage("setpause",0)
        collectgarbage("setstepmul",1000000)
        collectgarbage("restart")
    )") == 0);
    REQUIRE(state.createThread());
    REQUIRE(state.runHookInitialization());
    struct Watcher : RendererWatcher
    {
        LuaState *state;
        bool canceled{ false };
        void notifyRenderSettingsChanged(const Renderer *) override
        {
            canceled = true;
            state->markCanceled();
        }
    } watcher;
    watcher.state = &state;
    fixture.core.getRenderer()->addWatcher(&watcher);
    state.callLuaHook(&fixture.core, "tick", 0.1);
    fixture.core.getRenderer()->removeWatcher(&watcher);
    CHECK(watcher.canceled);
    CHECK(fixture.value() == 1);
    CHECK(fixture.errors.empty());
}

TEST_CASE("HTTP request startup keeps transport ownership across Lua allocation failures")
{
    ScriptFixture fixture;
    for (int references = 0; references < 64; ++references)
    {
        INFO("Existing registry references: ", references);
        FakeHttpBackend backend;
        LuaState state;
        REQUIRE(state.init(&fixture.core));
        state.allowSystemAccess();
        for (int i = 0; i < references; ++i)
        {
            lua_pushboolean(state.getState(), 1);
            luaL_ref(state.getState(), LUA_REGISTRYINDEX);
        }
        REQUIRE(state.loadScript(R"(
            local ok,id=pcall(celestia.httprequest, celestia,
                {url="https://example.com/"}, function() end)
            assert(ok and id > 0 and celestia:cancelhttprequest(id))
        )") == 0);
        REQUIRE(state.createThread());
        LuaAllocationFailure failure(state.getState());
        fixture.core.setHttpRequestHandler(
            [&, handler = backend.handler()](const celestia::scripts::HttpRequestOptions &options)
            {
                auto request = handler(options);
                failure.enabled = true;
                return request;
            });
        const bool initialized = state.runHookInitialization();
        failure.enabled = false;
        REQUIRE(initialized);
        REQUIRE_SIZE(backend.requests, 1);
        CHECK(backend.requests[0]->cancellations == 1);
        CHECK(backend.requests[0]->destroyed);
        fixture.core.setHttpRequestHandler({});
    }
    CHECK(fixture.errors.empty());
}

TEST_CASE("HTTP cancellation keeps transport ownership across Lua allocation failures")
{
    ScriptFixture fixture;
    for (int references = 0; references < 64; ++references)
    {
        INFO("Existing registry references: ", references);
        FakeHttpBackend backend;
        fixture.core.setHttpRequestHandler(backend.handler());
        LuaState state;
        REQUIRE(state.init(&fixture.core));
        state.allowSystemAccess();
        for (int i = 0; i < references; ++i)
        {
            lua_pushboolean(state.getState(), 1);
            luaL_ref(state.getState(), LUA_REGISTRYINDEX);
        }
        LuaAllocationFailure failure(state.getState());
        lua_pushlightuserdata(state.getState(), &failure);
        lua_pushcclosure(
            state.getState(),
            +[](lua_State *l)
            {
                static_cast<LuaAllocationFailure *>(lua_touserdata(l, lua_upvalueindex(1)))->enabled
                    = lua_toboolean(l, 1) != 0;
                return 0;
            },
            1);
        lua_setglobal(state.getState(), "failAllocations");
        REQUIRE(state.loadScript(R"(
            local id=celestia:httprequest({url="https://example.com/"},function() end)
            failAllocations(true)
            local ok,canceled=pcall(celestia.cancelhttprequest,celestia,id)
            failAllocations(false)
            assert(ok and canceled)
            assert(not celestia:cancelhttprequest(id))
        )") == 0);
        REQUIRE(state.createThread());
        REQUIRE(state.runHookInitialization());
        REQUIRE_SIZE(backend.requests, 1);
        CHECK(backend.requests[0]->cancellations == 1);
        CHECK(backend.requests[0]->destroyed);
        state.markCanceled();
        fixture.core.setHttpRequestHandler({});
    }
    CHECK(fixture.errors.empty());
}

TEST_CASE("HTTP numeric callback errors cannot panic during allocation failure")
{
    FakeHttpBackend backend;
    ScriptFixture fixture;
    fixture.core.setHttpRequestHandler(backend.handler());
    LuaState state;
    REQUIRE(state.init(&fixture.core));
    state.allowSystemAccess();
    LuaAllocationFailure failure(state.getState());
    lua_pushlightuserdata(state.getState(), &failure);
    lua_pushcclosure(
        state.getState(),
        +[](lua_State *l)
        {
            static_cast<LuaAllocationFailure *>(lua_touserdata(l, lua_upvalueindex(1)))->enabled
                = true;
            return 0;
        },
        1);
    lua_setglobal(state.getState(), "failAllocations");
    REQUIRE(state.loadScript(R"(
        celestia:httprequest({url="https://example.com/first"},function()
            failAllocations()
            error(314159.26535,0)
        end)
        celestia:httprequest({url="https://example.com/next"},function()
            celestia:settimescale(42)
        end)
    )") == 0);
    REQUIRE(state.createThread());
    REQUIRE(state.runHookInitialization());
    REQUIRE_SIZE(backend.requests, 2);
    backend.requests[0]->response = celestia::scripts::HttpResponse{ 200, {}, "ok", "" };
    state.callLuaHook(&fixture.core, "tick", 0.1);
    failure.enabled = false;
    CHECK(backend.requests[0]->destroyed);
    backend.requests[1]->response = celestia::scripts::HttpResponse{ 200, {}, "next", "" };
    state.callLuaHook(&fixture.core, "tick", 0.1);
    CHECK(backend.requests[1]->destroyed);
    CHECK(fixture.value() == 42);
    CHECK(fixture.errors.empty());
}

TEST_CASE("Dynamic model parent lookup during hook initialization and scripted orbit callbacks")
{
    ScriptFixture fixture(R"(Configuration {
        ScriptSystemAccessPolicy "allow"
        StarCatalogs [ "hud.stc" ] SolarSystemCatalogs [ "model-parent.ssc" ]
    })", { { "orbit.lua", R"(
        model = assert(celestia:loadmodel("parent-probe.cmod"))
        assert(model:getparent() == nil)
        function modelOrbit()
            return { boundingRadius = 1, position = function()
                if model then model:setposition(celestia:newposition(0, 0, 0)) end
                return 0, 0, 0
            end }
        end
    )" } });
    auto* state = celestia::ephem::GetScriptedObjectContext();
    REQUIRE(state != nullptr);
    REQUIRE(luaL_dostring(state, R"(
        model:setposition(celestia:find("HUD Star"):getposition())
        local parent = model:getparent()
        return model:getposition():distanceto(celestia:newposition(0, 0, 0)), parent and parent:name() == "Scripted"
    )") == 0);
    CHECK(lua_tonumber(state, -2) == 0);
    CHECK(lua_toboolean(state, -1));
}

TEST_CASE("Dynamic 3D models can be loaded, transformed, and destroyed from CELX")
{
    ScriptFixture fixture(R"(Configuration { StarCatalogs [ "hud.stc" ] SolarSystemCatalogs [ "hud.ssc" ] })");
    const auto modelsDir = fixture.directory / "models";
    REQUIRE(std::filesystem::create_directories(modelsDir));
    const auto cmodPath = modelsDir / "ship.cmod";
    {
        std::ofstream out(cmodPath);
        REQUIRE(out.good());
        out << "#celmodel__ascii\n"
               "material\n"
               "diffuse 1 1 1\n"
               "end_material\n"
               "mesh\n"
               "vertexdesc\n"
               "position f3\n"
               "end_vertexdesc\n"
               "vertices 3\n"
               "0 0 0\n"
               "1 0 0\n"
               "0 1 0\n"
               "trilist 0 3\n"
               "0 1 2\n"
               "end_mesh\n";
    }

    const auto dirU8 = fixture.directory.generic_u8string();
    const std::string dir(reinterpret_cast<const char*>(dirU8.data()), dirU8.size());
    fixture.core.runScript(fixture.write("model.celx", "local dir=[[" + dir + "]]\n" + R"(
        assert(celestia:loadmodel("missing.cmod", dir) == nil)
        assert(celestia:loadmodel("missing.cmod", { radius = 2.0 }, nil) == nil)
        assert(celestia:loadmodel("../ship.cmod", dir) == nil)
        assert(not pcall(celestia.loadmodel, celestia, ""))
        assert(not pcall(celestia.loadmodel, celestia, "ship.cmod", dir, { radius = -1 }))
        assert(not pcall(celestia.loadmodel, celestia, "ship.cmod", dir, { visible = "yes" }))

        local m = celestia:loadmodel("ship.cmod", dir, { radius = 2.5, visible = false })
        assert(m ~= nil)
        assert(m:getradius() == 2.5)
        assert(m:visible() == false)

        celestia:settime(2451545)
        local planet = celestia:find("HUD Star/Planet")
        local moon = celestia:find("HUD Star/Planet/Moon")
        local ship = celestia:find("HUD Star/Planet/Ship")
        -- The moon's center is nearer, but the planet's surface is closer.
        m:setposition(ship:getposition())
        assert(m:getparent():name() == "Planet")
        assert(m:getposition():distanceto(ship:getposition()) < 1e-6)
        m:setposition(moon:getposition())
        assert(m:getparent():name() == "Moon")
        celestia:settime(2451546)
        assert(m:getparent():name() == "Planet")
        m:setposition(planet:getposition() + celestia:newvector(1, 0, 0))
        assert(m:getparent() == nil)
        m:setposition(celestia:newposition(0, 0, 5e6))
        assert(m:getparent() == nil)

        -- At 75.7 km from the center only the long axis is within 70 km of the surface.
        celestia:settime(2451546.25)
        local frame = celestia:find("HUD Star/Triaxial"):bodyfixedframe()
        m:setposition(frame:from(celestia:newposition(8e-6, 0, 0)))
        assert(m:getparent():name() == "Triaxial")
        m:setposition(frame:from(celestia:newposition(0, 8e-6, 0)))
        assert(m:getparent() == nil)

        local obs = celestia:getobserver()
        local pos = obs:getposition() + celestia:newvector(0.01, -0.02, 0.03)
        local rot = celestia:newrotation(celestia:newvector(0, 1, 0), math.pi / 2)
        m:setposition(pos)
        m:setorientation(rot)
        m:setradius(4.0)
        m:setvisible(true)

        assert(m:getposition():distanceto(pos) < 1e-6)
        local gotRot = m:getorientation()
        assert(math.abs(gotRot.w - rot.w) < 1e-6 and math.abs(gotRot.y - rot.y) < 1e-6)
        assert(m:getradius() == 4.0)
        assert(m:visible() == true)

        assert(not pcall(m.setradius, m, 0))
        assert(not pcall(m.setposition, m, 123))
        assert(not pcall(m.setorientation, m, 123))
        assert(not pcall(m.setorientation, m, celestia:newrotation(0, 0, 0, 0)))

        -- Verify explicit destroy is idempotent and clears accessors
        m:destroy()
        m:destroy()
        assert(m:visible() == false)
        assert(m:getposition() == nil and m:getorientation() == nil and m:getradius() == nil)
        assert(m:getparent() == nil)

        -- Second model left for __gc on script completion (resolved relative to script directory)
        local m2 = celestia:loadmodel("ship.cmod")
        assert(m2 ~= nil and m2:visible() == true and m2:getradius() == 1.0)
        celestia:settimescale(42)
    )"));
    fixture.tick();
    CHECK(fixture.errors.empty());
    CHECK(fixture.value() == 42);
    CHECK(fixture.core.getRenderer()->getDynamicModel(1) == nullptr);
    CHECK(fixture.core.getRenderer()->getDynamicModel(2) == nullptr);

    // Verify Lua allocation failure inside loadmodel does not leak a Renderer::DynamicModel
    LuaState oomState;
    REQUIRE(oomState.init(&fixture.core));
    LuaAllocationFailure failure(oomState.getState());
    lua_pushlightuserdata(oomState.getState(), &failure);
    lua_pushcclosure(
        oomState.getState(),
        +[](lua_State* l)
        {
            static_cast<LuaAllocationFailure*>(lua_touserdata(l, lua_upvalueindex(1)))->enabled
                = lua_toboolean(l, 1) != 0;
            return 0;
        },
        1);
    lua_setglobal(oomState.getState(), "failAllocations");
    REQUIRE(oomState.loadScript("local dir=[[" + dir + "]]\n" + R"(
        failAllocations(true)
        local ok = pcall(celestia.loadmodel, celestia, "ship.cmod", dir)
        failAllocations(false)
        assert(not ok)
    )") == 0);
    REQUIRE(oomState.createThread());
    REQUIRE(oomState.runHookInitialization());
    CHECK(fixture.core.getRenderer()->getDynamicModel(3) == nullptr);
}

TEST_CASE("CELX loadmodel selects glTF playback independently of the static model")
{
    ScriptFixture fixture;
    auto models = fixture.directory / "models";
    REQUIRE(std::filesystem::create_directories(models));
    std::filesystem::copy_file("gltf/cubesat.gltf", models / "cubesat.gltf");
    std::filesystem::copy_file("gltf/cubesat.bin", models / "cubesat.bin");
    const double now = celestia::astro::daysToSecs(fixture.core.getSimulation()->getTime() - celestia::astro::J2000);
    fixture.core.runScript(fixture.write("animate.celx", R"(
        local function load(animation)
            return celestia:loadmodel("cubesat.gltf", { animation = animation })
        end
        assert(not pcall(load, true))
        assert(not pcall(load, { rate = 0 }))
        assert(not pcall(load, { loop = 1 }))
        assert(not pcall(load, { clip = false }))
        assert(not pcall(load, { clip = "deploy\0other" }))
        assert(not pcall(load, { epoch = math.huge }))
        local still = assert(load(nil))
        local moving = assert(load({ clip = "deploy", epoch = 2451545.5, rate = 2, loop = true }))
        local other = assert(load({ clip = "deploy", epoch = 2451545.5, loop = true }))
        local replay = assert(load({ clip = "deploy", epoch = 2451545.5, loop = false }))
        assert(not pcall(moving.setexposuremetering, moving, 0))
        moving:setexposuremetering(false)
        still:setexposuremetering(false)
        still:setexposuremetering(true)
        assert(not pcall(still.setanimationtime, still, 1))
        assert(not pcall(moving.setanimationtime, moving, -1))
        assert(not pcall(moving.setanimationtime, moving, math.huge))
        moving:setanimationtime(3.5)
        replay:setanimationtime(5)
        replay:setanimationtime(0)
        assert(moving:getanimationduration() == nil)
        assert(moving:getanimationtime() == nil)
        assert(not pcall(moving.setanimationrate, moving, 0))
        assert(not pcall(moving.setanimationrate, moving, -math.huge))
        assert(not pcall(moving.setanimationpaused, moving, 1))
        assert(not pcall(moving.setanimationloop, moving, "yes"))
        wait(0)
        assert(moving:getanimationduration() == 10)
        moving:setanimationtime(12)
        assert(moving:getanimationtime() == 2)
        moving:setanimationloop(false)
        assert(moving:getanimationtime() == 2)
        moving:setanimationpaused(true)
        moving:setanimationrate(-2)
        wait(0)
        assert(moving:getanimationtime() == 2)
        moving:setanimationpaused(false)
        wait(0)
        assert(math.abs(moving:getanimationtime() - 1.8) < 0.001)
        moving:setanimationtime(12)
        assert(moving:getanimationtime() == 10)
        moving:setanimationrate(-1)
        moving:setanimationloop(true)
        moving:setanimationtime(0)
        wait(0)
        assert(math.abs(moving:getanimationtime() - 9.9) < 0.001)
        moving:setanimationpaused(true)
        moving:setanimationtime(4)
        moving:setanimationpaused(true)
        wait(0)
        assert(moving:getanimationtime() == 4)
        moving:destroy()
        assert(not pcall(moving.getanimationduration, moving))
        assert(not pcall(moving.setanimationloop, moving, true))
        celestia:settimescale(77)
        wait(1000)
    )"));
    fixture.tick();
    REQUIRE(fixture.errors.empty());
    auto* still = fixture.core.getRenderer()->getDynamicModel(1);
    auto* moving = fixture.core.getRenderer()->getDynamicModel(2);
    auto* other = fixture.core.getRenderer()->getDynamicModel(3);
    auto* replay = fixture.core.getRenderer()->getDynamicModel(4);
    REQUIRE(still);
    REQUIRE(moving);
    REQUIRE(other);
    REQUIRE(replay);
    CHECK(still->geometry != moving->geometry);
    CHECK(other->geometry == moving->geometry);
    CHECK(other->exposureMetering);
    CHECK_FALSE(moving->exposureMetering);
    CHECK(still->exposureMetering);
    CHECK(replay->geometry == moving->geometry);
    REQUIRE(moving->playback);
    REQUIRE(other->playback);
    REQUIRE(replay->playback);
    celestia::engine::GeometryInfo info;
    REQUIRE(fixture.core.getGeometryPaths()->getInfo(moving->geometry, info));
    using namespace celestia::engine;
    auto paths = std::make_shared<GeometryPaths>();
    auto valid = paths->getHandle("cubesat.gltf", fixture.directory, info.center, true, info.animation);
    auto invalid = paths->getHandle("cubesat.gltf", fixture.directory, info.center, true, MeshAnimation{ "missing" });
    ResourceSystem resources(1);
    GeometryManager manager(paths, std::make_shared<TexturePaths>(), resources);
    resources.beginFrame();
    Renderer::DynamicModel::Playback failed{ now, 1.0, false };
    failed.change(Renderer::DynamicModel::Playback::Control::Seek, now, 1.0);
    CHECK(failed.resolve(manager, invalid));
    CHECK(moving->playback->resolve(manager, valid));
    resources.shutdown();
    resources.drainCaches();
    CHECK_FALSE(failed.resolve(manager, invalid));
    CHECK(failed.pending.empty());
    REQUIRE(moving->playback->resolve(manager, valid));
    REQUIRE(other->playback->resolve(manager, valid));
    REQUIRE(replay->playback->resolve(manager, valid));
    CHECK(moving->playback->time(now) == doctest::Approx(3.5));
    CHECK(moving->playback->time(now + 1.0) == doctest::Approx(5.5));
    CHECK(other->playback->time(43202.0) == 2.0);
    CHECK(replay->playback->time(now) == doctest::Approx(0.0));
    CHECK(replay->playback->time(now + 1.0) == doctest::Approx(1.0));
    REQUIRE(info.animation);
    CHECK(info.animation->clip == "deploy");
    CHECK(info.animation->epoch == 0.0);
    CHECK(info.animation->rate == 1.0);
    CHECK_FALSE(info.animation->loop);
    for (int i = 0; i < 5; ++i)
        fixture.tick();
    REQUIRE(fixture.errors.empty());
    CHECK(fixture.value() == 77);
    REQUIRE(fixture.core.getGeometryPaths()->getInfo(still->geometry, info));
    CHECK_FALSE(info.animation);
}

TEST_CASE("CELX loadmodel handles reverse playback, future epochs and zero-length clips")
{
    using Playback = Renderer::DynamicModel::Playback;
    using Control = Playback::Control;
    Playback clock{ 100.0, -2.0, false };
    clock.setDuration(10.0);
    CHECK(clock.time(99.0) == 10.0);
    CHECK(clock.time(101.0) == 8.0);
    CHECK(clock.time(106.0) == 0.0);
    clock.change(Control::Seek, 106.0, 12.0);
    CHECK(clock.time(107.0) == 8.0);
    clock.change(Control::Loop, 107.0, true);
    CHECK(clock.time(112.0) == 8.0);
    clock.duration = 0.0;
    CHECK(clock.time(112.0) == 0.0);

    Playback scheduled{ 100.0, 1.0, false };
    scheduled.change(Control::Rate, 95.0, 2.0);
    scheduled.change(Control::Pause, 96.0, true);
    scheduled.setDuration(10.0);
    scheduled.change(Control::Loop, 97.0, true);
    scheduled.change(Control::Pause, 98.0, false);
    CHECK(scheduled.time(99.0) == 0.0);
    CHECK(scheduled.time(110.0) == 0.0);
    CHECK(scheduled.time(111.0) == 2.0);

    Playback held{ 100.0, 1.0, true };
    held.setDuration(10.0);
    held.change(Control::Pause, 95.0, true);
    held.change(Control::Rate, 96.0, -1.0);
    CHECK(held.time(97.0) == 0.0);
    held.change(Control::Pause, 98.0, false);
    CHECK(held.time(99.0) == 0.0);
    CHECK(held.time(101.0) == 9.0);

    Playback reverse{ 100.0, -1.0, false };
    reverse.change(Control::Pause, 100.0, true);
    reverse.setDuration(10.0);
    CHECK(reverse.time(105.0) == 10.0);
    reverse.change(Control::Pause, 105.0, false);
    CHECK(reverse.time(106.0) == 9.0);

    Playback backwardsLoop{ 100.0, -1.0, true };
    backwardsLoop.setDuration(10.0);
    CHECK(backwardsLoop.time(99.0) == 10.0);
    CHECK(backwardsLoop.time(100.0) == 10.0);
    backwardsLoop.change(Control::Pause, 100.0, true);
    CHECK(backwardsLoop.time(102.0) == 10.0);
    backwardsLoop.change(Control::Pause, 102.0, false);
    CHECK(backwardsLoop.time(102.5) == 9.5);
    CHECK(backwardsLoop.time(112.5) == 9.5);
}

TEST_CASE("glTF catalog animation bounds follow physical and raw mesh scale changes")
{
    Body body(nullptr, "Panel");
    body.setGeometry(static_cast<celestia::engine::GeometryHandle>(0));
    body.setSemiAxes(Eigen::Vector3f::Ones());
    body.setAnimationRadius(5.0f, true);
    body.setSemiAxes(Eigen::Vector3f::Constant(2.0f));
    CHECK(body.getCullingRadius() == 10.0f);
    body.setAnimationRadius(5.0f, false);
    body.setGeometryScale(3.0f);
    CHECK(body.getCullingRadius() == 15.0f);
    CHECK(body.getRestBoundingRadius() < 4.0f);
    body.setGeometry(celestia::engine::GeometryHandle::Invalid);
    CHECK(body.getCullingRadius() == 2.0f);
}

TEST_CASE("glTF models hidden at rest normalize around the unscaled panel")
{
    ScriptFixture fixture;
    std::ifstream source("gltf/flat.gltf");
    std::string json(std::istreambuf_iterator<char>{source}, {});
    const std::string roots = "[0, 1, 2, 4, 5, 6]";
    auto scene = json.find(roots);
    REQUIRE(scene != std::string::npos);
    json.replace(scene, roots.size(), "[0]");
    const std::string hidden = R"({ "mesh": 0, "scale": [0, 0, 0] })";
    auto parent = json.find(hidden);
    REQUIRE(parent != std::string::npos);
    json.replace(parent, hidden.size(), R"({ "children": [4, 8], "scale": [0.01, 0.01, 0.01] })");
    auto end = json.find("],\n  \"animations\"");
    REQUIRE(end != std::string::npos);
    json.insert(end, R"(, { "mesh": 0, "scale": [0, 0, 0], "translation": [10000, 0, 0] })");
    celestia::engine::GeometryInfo info;
    info.path = fixture.write("hidden.gltf", json);
    info.isNormalized = true;
    info.animation = celestia::engine::MeshAnimation{ "show" };
    celestia::engine::GeometryTraits geometry({}, std::make_shared<celestia::engine::TexturePaths>());
    auto decoded = geometry.decode(info);
    REQUIRE(decoded);
    auto cpu = geometry.upload(std::move(*decoded));
    CHECK(cpu->isNormalized());
    Eigen::ParametrizedLine<double, 3> ray({ 0.95, 0.0, 3.0 }, -Eigen::Vector3d::UnitZ());
    double distance = 0.0;
    CHECK_FALSE(cpu->pick(ray, distance, 0.0));
    CHECK(cpu->pick(ray, distance, 2.0));
}

TEST_CASE("glTF animated flat panels remain pickable with escaped Unicode clip names")
{
    ScriptFixture fixture;
    std::ifstream source("gltf/cubesat.gltf");
    std::string json(std::istreambuf_iterator<char>{source}, {});
    auto name = json.find("deploy");
    REQUIRE(name != std::string::npos);
    json.replace(name, 6, R"(deploy \uD83D\uDE80)");
    auto bus = json.find("\"mesh\": 0");
    REQUIRE(bus != std::string::npos);
    json.insert(bus, R"("scale": [1,1,0], )");
    std::filesystem::copy_file("gltf/cubesat.bin", fixture.directory / "cubesat.bin");
    celestia::engine::GeometryInfo info;
    info.path = fixture.write("flat.gltf", json);
    info.isNormalized = false;
    info.animation = celestia::engine::MeshAnimation{ "deploy \xf0\x9f\x9a\x80" };
    celestia::engine::GeometryTraits geometry({}, std::make_shared<celestia::engine::TexturePaths>());
    auto decoded = geometry.decode(info);
    REQUIRE(decoded);
    auto cpu = geometry.upload(std::move(*decoded));
    Eigen::ParametrizedLine<double, 3> ray({ 1.5, 0.0, 3.0 }, -Eigen::Vector3d::UnitZ());
    double distance = 0.0;
    CHECK_FALSE(cpu->pick(ray, distance, 0.0));
    REQUIRE(cpu->pick(ray, distance, 10.0));
    CHECK(distance == doctest::Approx(3.0));
}

TEST_CASE("Lua posttick hook runs after simulation update")
{
    ScriptFixture fixture("Configuration {}", {{
        "hook.lua",
        R"(
            local ok, message = pcall(celestia.loadmodel, celestia, "ship.gltf", { animation = {} })
            assert(not ok and message:find("initialized simulation"))
            local tickTime
            local tickDt
            celestia:setluahook({
                tick = function(self, dt)
                    tickTime = celestia:gettime()
                    tickDt = dt
                end,
                posttick = function(self, dt)
                    assert(tickTime ~= nil and dt == tickDt)
                    assert(celestia:gettime() > tickTime)
                    celestia:settimescale(42)
                end,
            })
        )"
    }});
    fixture.core.tick(1.0);
    CHECK(fixture.errors.empty());
    CHECK(fixture.value() == 42);
}

TEST_CASE("Lua joystick axis and button hooks")
{
    ScriptFixture fixture("Configuration {}", {{
        "hook.lua",
        R"(
            local consume = true
            local events = 0
            celestia:setluahook({
                joystickaxis = function(self, axis, amount)
                    if axis == "x" and math.abs(amount - 0.1) < 1e-4 then
                        events = events + 1
                        return consume
                    end
                    if axis == "rx" and math.abs(amount - 0.8) < 1e-4 then
                        events = events + 10
                        return consume
                    end
                    if axis == "z" and math.abs(amount + 0.5) < 1e-4 then
                        events = events + 100
                        return true
                    end
                    return false
                end,
                joystickbuttondown = function(self, button)
                    if button == 3 then
                        events = events + 1000
                        return true
                    end
                    if button == 9 or button == 10 then
                        events = events + 1000000
                        return true
                    end
                    if button == 7 then
                        events = events + 10000
                        return consume
                    end
                    return false
                end,
                joystickbuttonup = function(self, button)
                    if button == 3 then
                        events = events + 100000
                        return true
                    end
                    if button == 7 then
                        consume = false
                        celestia:settimescale(events)
                        return true
                    end
                    return false
                end,
            })
        )"
    }});

    const auto initialOrientation = fixture.core.getSimulation()->getObserver().getOrientation();

    // Raw sub-deadzone value (0.1) and Z axis reach Lua; consumed RX/Button7 do not rotate observer.
    fixture.core.joystickAxis(CelestiaCore::JoyAxis::X, 0.1f);
    fixture.core.joystickAxis(CelestiaCore::JoyAxis::RX, 0.8f);
    fixture.core.joystickAxis(CelestiaCore::JoyAxis::Z, -0.5f);
    fixture.core.joystickButton(CelestiaCore::JoyButton3, true);
    fixture.core.joystickButton(CelestiaCore::JoyButton3, false);
    fixture.core.joystickButton(CelestiaCore::JoyButton9, true);
    fixture.core.joystickButton(CelestiaCore::JoyButton10, true);
    fixture.core.joystickButton(CelestiaCore::JoyButton7, true);
    fixture.core.joystickButton(-1, true);
    fixture.core.joystickButton(CelestiaCore::JoyButtonCount, true);
    fixture.core.tick(0.5);

    CHECK(fixture.errors.empty());
    CHECK(fixture.core.getSimulation()->getObserver().getOrientation().coeffs() == initialOrientation.coeffs());

    // Releasing Button7 sets timescale=events and disables consume so subsequent input rotates observer.
    fixture.core.joystickButton(CelestiaCore::JoyButton7, false);
    CHECK(fixture.value() == 2111111);

    fixture.core.joystickAxis(CelestiaCore::JoyAxis::RX, 0.8f);
    fixture.core.tick(0.5);
    CHECK(fixture.core.getSimulation()->getObserver().getOrientation().coeffs() != initialOrientation.coeffs());
}

TEST_SUITE_END();

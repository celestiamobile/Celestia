// luatouchregion_test.cpp
//
// Copyright (C) 2026-present, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <cmath>
#include <limits>

#include <doctest.h>

#include <celestia/celestiacore.h>
#include <celestia/luatouchregion.h>

#ifdef CELX
#include <memory>

#include <celscript/lua/celx.h>
#include <celscript/lua/luascript.h>

namespace
{

struct LuaTouchRegionFixture
{
    CelestiaCore core;
    LuaState state;

    LuaTouchRegionFixture()
    {
        core.setScriptHook(std::make_unique<celestia::scripts::LuaHook>(&core));
        REQUIRE(state.init(&core));
    }

    void run(const char* script)
    {
        const int loadStatus = state.loadScript(script);
        REQUIRE_MESSAGE(loadStatus == 0, state.getErrorMessage());

        const int callStatus = lua_pcall(state.getState(), 0, 0, 0);
        REQUIRE_MESSAGE(callStatus == 0, state.getErrorMessage());
    }
};

} // namespace
#endif

TEST_SUITE_BEGIN("LuaTouchRegion");

TEST_CASE("Untransformed region hit testing")
{
    CelestiaCore::LuaTouchRegion r{};
    r.x = 10.0;
    r.y = 20.0;
    r.width = 100.0;
    r.height = 50.0;

    CHECK(r.isValid());
    CHECK(r.contains(10.0f, 20.0f));
    CHECK(r.contains(50.0f, 45.0f));
    CHECK_FALSE(r.contains(9.9f, 20.0f));
    CHECK_FALSE(r.contains(110.0f, 20.0f));
    CHECK_FALSE(r.contains(10.0f, 70.0f));
    CHECK_FALSE(r.contains(std::numeric_limits<float>::quiet_NaN(), 25.0f));
}

TEST_CASE("Rotated region rejects AABB empty corners and hits interior")
{
    // Local rect [0, 100) x [0, 100) rotated 45 deg around center (50, 50)
    constexpr double angle = 0.7853981633974483; // pi / 4
    const double c = std::cos(angle);
    const double s = std::sin(angle);
    const double tx = 50.0 - (c * 50.0 - s * 50.0);
    const double ty = 50.0 - (s * 50.0 + c * 50.0);

    CelestiaCore::LuaTouchRegion r{};
    r.x = 0.0;
    r.y = 0.0;
    r.width = 100.0;
    r.height = 100.0;
    r.transform = CelestiaCore::LuaTouchRegion::AffineTransform{ c, s, -s, c, tx, ty };

    CHECK(r.isValid());
    CHECK(r.contains(50.0f, 50.0f));
    CHECK(r.contains(50.0f, -15.0f));
    CHECK_FALSE(r.contains(50.0f, -25.0f));
    // Unrotated corners are inside the AABB but outside the 45-degree diamond
    CHECK_FALSE(r.contains(2.0f, 2.0f));
    CHECK_FALSE(r.contains(98.0f, 98.0f));
}

TEST_CASE("Sheared and reflected regions hit test accurately")
{
    CelestiaCore::LuaTouchRegion r{};
    r.x = 0.0;
    r.y = 0.0;
    r.width = 10.0;
    r.height = 20.0;
    r.transform = CelestiaCore::LuaTouchRegion::AffineTransform{ 2.0, 0.5, -1.0, 1.5, 100.0, 50.0 };

    CHECK(r.isValid());
    // Local (5, 10) -> screen (100 + 10 - 10, 50 + 2.5 + 15) = (100, 67.5)
    CHECK(r.contains(100.0f, 67.5f));
    CHECK_FALSE(r.contains(80.0f, 67.5f));

    // Negative determinant (horizontal reflection)
    CelestiaCore::LuaTouchRegion flipped{};
    flipped.x = 0.0;
    flipped.y = 0.0;
    flipped.width = 40.0;
    flipped.height = 20.0;
    flipped.transform = CelestiaCore::LuaTouchRegion::AffineTransform{ -1.0, 0.0, 0.0, 1.0, 100.0, 10.0 };

    CHECK(flipped.isValid());
    CHECK(flipped.contains(80.0f, 20.0f)); // local (20, 10)
    CHECK_FALSE(flipped.contains(59.0f, 20.0f)); // local (41, 10)
}

TEST_CASE("Projective 3x3 region hit tests trapezoid and rejects behind-camera points")
{
    // Local rect [-50, 50) x [0, 100) tilted away along +y:
    //   sx = lx, sy = ly, sw = 1 + 0.01 * ly
    // At ly = 0:   sw = 1.0 -> screen x in [-50, 50), y = 0
    // At ly = 100: sw = 2.0 -> screen x in [-25, 25), y = 50
    CelestiaCore::LuaTouchRegion r{};
    r.x = -50.0;
    r.y = 0.0;
    r.width = 100.0;
    r.height = 100.0;
    r.transform = CelestiaCore::LuaTouchRegion::ProjectiveTransform{
        1.0, 0.0, 0.0,
        0.0, 1.0, 0.0,
        0.0, 0.01, 1.0,
    };

    CHECK(r.isValid());
    // Bottom center (0, 1) -> local (0, ~1)
    CHECK(r.contains(0.0f, 1.0f));
    // Near top-left inside trapezoid: local (-40, 80) -> sw=1.8 -> screen (-22.22, 44.44)
    CHECK(r.contains(-22.0f, 44.0f));
    // Inside AABB [-50, 50) x [0, 50) but outside the tapered trapezoid at y = 44:
    // screen (-40, 44) -> ly = 44 / (1 - 0.44) = 78.57, lx = -40 * 1.7857 = -71.4 < -50
    CHECK_FALSE(r.contains(-40.0f, 44.0f));
    // Beyond vanishing horizon (y >= 100): sw <= 0 (behind camera), must be rejected!
    CHECK_FALSE(r.contains(0.0f, 100.0f));
    CHECK_FALSE(r.contains(0.0f, 150.0f));
}

TEST_CASE("Invalid, singular, and non-finite regions are rejected")
{
    CelestiaCore::LuaTouchRegion empty{};
    empty.width = 0.0;
    empty.height = 10.0;
    CHECK_FALSE(empty.isValid());
    CHECK_FALSE(empty.contains(0.0f, 5.0f));

    CelestiaCore::LuaTouchRegion nanTransform{};
    nanTransform.width = 10.0;
    nanTransform.height = 10.0;
    nanTransform.transform = CelestiaCore::LuaTouchRegion::AffineTransform{
        std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0, 1.0, 0.0, 0.0
    };
    CHECK_FALSE(nanTransform.isValid());
    CHECK_FALSE(nanTransform.contains(5.0f, 5.0f));

    CelestiaCore::LuaTouchRegion singular{};
    singular.width = 10.0;
    singular.height = 10.0;
    singular.transform = CelestiaCore::LuaTouchRegion::AffineTransform{ 0.1, 0.1, 0.1, 0.1, 0.0, 0.0 };
    CHECK_FALSE(singular.isValid());
    CHECK_FALSE(singular.contains(2.0f, 2.0f));

    CelestiaCore::LuaTouchRegion singularProj{};
    singularProj.width = 10.0;
    singularProj.height = 10.0;
    singularProj.transform = CelestiaCore::LuaTouchRegion::ProjectiveTransform{
        1.0, 2.0, 3.0,
        2.0, 4.0, 6.0,
        0.0, 0.0, 1.0,
    };
    CHECK_FALSE(singularProj.isValid());
    CHECK_FALSE(singularProj.contains(2.0f, 2.0f));

    // Translation-only projective homography preserves exact inclusive/exclusive pixel edges
    CelestiaCore::LuaTouchRegion transProj{};
    transProj.x = 100.0;
    transProj.y = 100.0;
    transProj.width = 200.0;
    transProj.height = 100.0;
    transProj.transform = CelestiaCore::LuaTouchRegion::ProjectiveTransform{
        1.0, 0.0, 12.0,
        0.0, 1.0, 0.0,
        0.0, 0.0, 1.0,
    };
    CHECK(transProj.isValid());
    CHECK(transProj.contains(112.0f, 120.0f));
    CHECK_FALSE(transProj.contains(312.0f, 120.0f));
    transProj.transform = CelestiaCore::LuaTouchRegion::ProjectiveTransform{
        1.0, 0.0, 7.0,
        0.0, 1.0, 0.0,
        0.0, 0.0, 1.0,
    };
    CHECK_FALSE(transProj.contains(307.0f, 120.0f));
}

#ifdef CELX
TEST_CASE_FIXTURE(LuaTouchRegionFixture, "Lua touch regions accept positional and named affine transforms")
{
    run("celestia:setluahook({})");
    SUBCASE("Positional")
    {
        run("celestia:settouchregions({{0, 5, 10, 5, {2, 1, -3, 2, 100, 200}}})");
    }
    SUBCASE("Named")
    {
        run(R"(
            celestia:settouchregions({
                {0, 5, 10, 5, transform = {a = 2, b = 1, c = -3, d = 2, tx = 100, ty = 200}}
            })
        )");
    }
    CHECK(core.hasLuaTouchRegionAt(86, 221)); // Local (5, 8).
    CHECK_FALSE(core.hasLuaTouchRegionAt(118, 201)); // Would hit if b and c were swapped.
}

TEST_CASE_FIXTURE(LuaTouchRegionFixture, "Lua touch regions accept projective 3x3 and column-major 4x4 transforms")
{
    run("celestia:setluahook({})");
    SUBCASE("Positional 3x3")
    {
        run("celestia:settouchregions({{-50, 0, 100, 100, {1, 0, 0, 0, 1, 0, 0, 0.01, 1}}})");
    }
    SUBCASE("Named 3x3")
    {
        run("celestia:settouchregions({{-50, 0, 100, 100, transform = {m32 = 0.01}}})");
    }
    SUBCASE("Column-major 4x4")
    {
        // Col 1: (1,0,0,0), Col 2: (0,1,0,0.01), Col 3: (0,0,1,0), Col 4: (0,0,0,1)
        run("celestia:settouchregions({{-50, 0, 100, 100, {1, 0, 0, 0,  0, 1, 0, 0.01,  0, 0, 1, 0,  0, 0, 0, 1}}})");
    }
    CHECK(core.hasLuaTouchRegionAt(0.0f, 1.0f));
    CHECK(core.hasLuaTouchRegionAt(-22.0f, 44.0f));
    CHECK_FALSE(core.hasLuaTouchRegionAt(-40.0f, 44.0f));
    CHECK_FALSE(core.hasLuaTouchRegionAt(0.0f, 100.0f));

    // Large-coordinate 4K offset panel pivoted at (1900, 1050) with m31 = 0.005 must remain valid.
    run(R"(
        local px, py, m31 = 1900, 1050, 0.005
        local r33 = 1 - m31 * px
        celestia:settouchregions({{1800, 1000, 200, 100, {
            m11 = 1 + px * m31, m12 = 0, m13 = -px + px * r33,
            m21 = py * m31,     m22 = 1, m23 = -py + py * r33,
            m31 = m31,          m32 = 0, m33 = r33,
        }}})
    )");
    CHECK(core.hasLuaTouchRegionAt(1900.0f, 1050.0f));
    CHECK_FALSE(core.hasLuaTouchRegionAt(100.0f, 100.0f));

    // Back-facing projective region (det < 0 with w > 0, e.g. rotateY = 180 deg) must return false on hit test
    run(R"(
        celestia:settouchregions({{100, 100, 200, 100, {
            m11 = -1, m12 = 0, m13 = 400,
            m21 = 0,  m22 = 1, m23 = 0,
            m31 = 0,  m32 = 0, m33 = 1,
        }}})
    )");
    CHECK_FALSE(core.hasLuaTouchRegionAt(200.0f, 150.0f));
}

TEST_CASE_FIXTURE(LuaTouchRegionFixture, "Lua touch region parsing validates values and preserves transform precedence")
{
    run(R"(
        celestia:setluahook({})
        celestia:settouchregions({
            {0, 0, 10, 10, {a = 2, [1] = 4, [5] = 200}, transform = {tx = 800}},
            {300, 0, math.huge, 10},
            {300, 0, 0/0, 10},
            {300, 0, 10, 10, {a = "1"}},
            {300, 0, 10, 10, {0.1, 0.1, 0.1, 0.1}},
            {"400", "0", "10", "10"}
        })
    )");
    CHECK(core.hasLuaTouchRegionAt(219, 9));
    CHECK_FALSE(core.hasLuaTouchRegionAt(220, 9));
    CHECK_FALSE(core.hasLuaTouchRegionAt(219, 10));
    CHECK_FALSE(core.hasLuaTouchRegionAt(305, 5));
    CHECK(core.hasLuaTouchRegionAt(405, 5));
}

TEST_CASE_FIXTURE(LuaTouchRegionFixture, "Lua rectangles without a transform preserve legacy float edges")
{
    run(R"(
        celestia:setluahook({})
        celestia:settouchregions({{0.7, 0.3, 10, 10}})
    )");
    CHECK(core.hasLuaTouchRegionAt(0.7f, 0.3f));
    CHECK_FALSE(core.hasLuaTouchRegionAt(10.7f, 0.3f));
}

TEST_CASE_FIXTURE(LuaTouchRegionFixture, "Parsing touch regions cannot run a finalizer that switches hooks")
{
    auto* l = state.getState();
    lua_pushvalue(l, LUA_REGISTRYINDEX);
    lua_setglobal(l, "registry");
    run(R"(
        local active, pending = {}, {}
        celestia:setluahook(active)
        celestia:settouchregions({{0, 0, 10, 10}})
        celestia:settouchregions({{200, 0, 10, 10}}, pending)
        local regions = {{100, 0, 10, 10, {}}}

        local function switchHook()
            finalized = true
            celestia:setluahook(pending)
        end
        local key = "celestia-luastate"
        local state = registry[key]
        local trap = {__index = function(t, k)
            assert(k == key)
            rawset(t, k, state)
            collectgarbage("restart")
            return state
        end}

        collectgarbage("collect")
        collectgarbage("stop")
        if not pcall(collectgarbage, "setstepmul", 1000000) then
            pcall(collectgarbage, "param", "stepmul", 1000000)
        end
        if newproxy then
            local proxy = newproxy(true)
            getmetatable(proxy).__gc = switchHook
            proxy = nil
        else
            local proxy = setmetatable({}, {__gc = switchHook})
            proxy = nil
        end
        rawset(registry, key, nil)
        setmetatable(registry, trap)

        celestia:settouchregions(regions)
        collectgarbage("stop")
        setmetatable(registry, nil)
        assert(not finalized, "touch region parsing ran a finalizer")
    )");
    CHECK(core.hasLuaTouchRegionAt(105, 5));
    CHECK_FALSE(core.hasLuaTouchRegionAt(205, 5));

    run("collectgarbage('collect'); assert(finalized)");
    CHECK(core.hasLuaTouchRegionAt(205, 5));
    CHECK_FALSE(core.hasLuaTouchRegionAt(105, 5));
}

TEST_CASE_FIXTURE(LuaTouchRegionFixture, "Activating a Lua hook parses its registered regions without invoking __index")
{
    run(R"(
        active = {}
        pending = {}
        celestia:setluahook(active)
        celestia:settouchregions({{0, 0, 10, 10}})
        local trap = {__index = function() error("unexpected __index") end}
        celestia:settouchregions({
            setmetatable({100, 0, 10, 10}, trap),
            {0, 0, 10, 10, setmetatable({tx = 200}, trap)},
            {300, 0, 10, 10, true},
            {400, 0, 10, 10}
        }, pending)
    )");
    CHECK(core.hasLuaTouchRegionAt(5, 5));
    CHECK_FALSE(core.hasLuaTouchRegionAt(105, 5));
    CHECK_FALSE(core.hasLuaTouchRegionAt(205, 5));

    run("celestia:setluahook(pending)");
    CHECK_FALSE(core.hasLuaTouchRegionAt(5, 5));
    CHECK(core.hasLuaTouchRegionAt(105, 5));
    CHECK(core.hasLuaTouchRegionAt(205, 5));
    CHECK_FALSE(core.hasLuaTouchRegionAt(305, 5));
    CHECK(core.hasLuaTouchRegionAt(405, 5));

    run("celestia:setluahook(active)");
    CHECK(core.hasLuaTouchRegionAt(5, 5));
    CHECK_FALSE(core.hasLuaTouchRegionAt(105, 5));

    run("celestia:setluahook(nil); celestia:setluahook(pending)");
    CHECK(core.hasLuaTouchRegionAt(205, 5));
    CHECK_FALSE(core.hasLuaTouchRegionAt(5, 5));
}
#endif

TEST_SUITE_END();

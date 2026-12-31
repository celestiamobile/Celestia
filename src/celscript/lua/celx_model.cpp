// celx_model.cpp
//
// Copyright (C) 2026, the Celestia Development Team
//
// Lua script extensions for Celestia: dynamic 3D model object
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "celx_model.h"

#include <cmath>
#include <cstring>
#include <limits>
#include <optional>

#include <fmt/format.h>

#include <celastro/date.h>
#include <celengine/meshmanager.h>
#include <celengine/simulation.h>
#include <celengine/universe.h>
#include <celestia/celestiacore.h>
#include <celutil/fsutils.h>
#include "celx.h"
#include "celx_celestia.h"
#include "celx_internal.h"
#include "celx_object.h"
#include "celx_position.h"
#include "celx_rotation.h"

namespace
{

Renderer::DynamicModel* getModel(CelxLua& celx, Renderer::DynamicModelId id)
{
    if (id == 0)
        return nullptr;
    CelestiaCore* appCore = celx.appCore(NoErrors);
    if (appCore == nullptr || appCore->getRenderer() == nullptr)
        return nullptr;
    return appCore->getRenderer()->getDynamicModel(id);
}

int model_setposition(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(2, 2, "One argument expected for model:setposition()");

    auto* id = static_cast<Renderer::DynamicModelId*>(celx.checkUserData(1, Celx_Model));
    if (id == nullptr)
    {
        celx.doError("Internal error: invalid model");
        return 0;
    }

    UniversalCoord* uc = to_position(l, 2);
    if (uc == nullptr)
    {
        celx.doError("Argument to model:setposition() must be a position");
        return 0;
    }

    if (Renderer::DynamicModel* model = getModel(celx, *id); model != nullptr)
        model->position = *uc;

    return 0;
}

int model_getposition(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(1, 1, "No arguments expected for model:getposition()");

    auto* id = static_cast<Renderer::DynamicModelId*>(celx.checkUserData(1, Celx_Model));
    if (id == nullptr)
    {
        celx.doError("Internal error: invalid model");
        return 0;
    }

    if (const Renderer::DynamicModel* model = getModel(celx, *id); model != nullptr)
    {
        UniversalCoord pos = model->position;
        return position_new(l, pos);
    }

    lua_pushnil(l);
    return 1;
}

int model_getparent(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(1, 1, "No arguments expected for model:getparent()");
    auto* id = static_cast<Renderer::DynamicModelId*>(celx.checkUserData(1, Celx_Model));
    const auto* model = id ? getModel(celx, *id) : nullptr;
    const auto* simulation = celx.appCore(AllErrors)->getSimulation();
    if (model && simulation)
    {
        // Scripted orbits can move or destroy the model during the lookup.
        const auto position = model->position;
        if (auto* parent = simulation->getUniverse()->getModelParent(position, simulation->getTime()))
            return object_new(l, Selection(parent));
    }
    lua_pushnil(l);
    return 1;
}

int model_setorientation(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(2, 2, "One argument expected for model:setorientation()");

    auto* id = static_cast<Renderer::DynamicModelId*>(celx.checkUserData(1, Celx_Model));
    if (id == nullptr)
    {
        celx.doError("Internal error: invalid model");
        return 0;
    }

    Eigen::Quaterniond* q = to_rotation(l, 2);
    if (q == nullptr)
    {
        celx.doError("Argument to model:setorientation() must be a rotation");
        return 0;
    }

    double norm = q->norm();
    if (!(norm > 0.0) || !std::isfinite(norm))
    {
        celx.doError("Orientation passed to model:setorientation() must be a non-zero finite rotation");
        return 0;
    }

    if (Renderer::DynamicModel* model = getModel(celx, *id); model != nullptr)
        model->orientation = q->normalized();

    return 0;
}

int model_getorientation(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(1, 1, "No arguments expected for model:getorientation()");

    auto* id = static_cast<Renderer::DynamicModelId*>(celx.checkUserData(1, Celx_Model));
    if (id == nullptr)
    {
        celx.doError("Internal error: invalid model");
        return 0;
    }

    if (const Renderer::DynamicModel* model = getModel(celx, *id); model != nullptr)
    {
        Eigen::Quaterniond orientation = model->orientation;
        return rotation_new(l, orientation);
    }

    lua_pushnil(l);
    return 1;
}

int model_setradius(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(2, 2, "One argument expected for model:setradius()");

    auto* id = static_cast<Renderer::DynamicModelId*>(celx.checkUserData(1, Celx_Model));
    if (id == nullptr)
    {
        celx.doError("Internal error: invalid model");
        return 0;
    }

    double radius = celx.safeGetNumber(2, AllErrors, "Argument to model:setradius() must be a number");
    if (!(radius > 0.0) || !std::isfinite(radius) || radius > static_cast<double>(std::numeric_limits<float>::max()))
    {
        celx.doError("Radius passed to model:setradius() must be a positive number");
        return 0;
    }

    if (Renderer::DynamicModel* model = getModel(celx, *id); model != nullptr)
        model->radius = static_cast<float>(radius);

    return 0;
}

int model_getradius(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(1, 1, "No arguments expected for model:getradius()");

    auto* id = static_cast<Renderer::DynamicModelId*>(celx.checkUserData(1, Celx_Model));
    if (id == nullptr)
    {
        celx.doError("Internal error: invalid model");
        return 0;
    }

    if (const Renderer::DynamicModel* model = getModel(celx, *id); model != nullptr)
        return celx.push(static_cast<double>(model->radius));

    lua_pushnil(l);
    return 1;
}

double animationClock(CelxLua& celx)
{
    auto* simulation = celx.appCore(AllErrors)->getSimulation();
    if (!simulation)
        celx.doError("Model playback requires an initialized simulation");
    return celestia::astro::daysToSecs(simulation->getTime() - celestia::astro::J2000);
}

using Playback = Renderer::DynamicModel::Playback;

Playback& getPlayback(CelxLua& celx)
{
    auto* id = static_cast<Renderer::DynamicModelId*>(celx.checkUserData(1, Celx_Model));
    auto* model = id ? getModel(celx, *id) : nullptr;
    if (!model || !model->playback)
        celx.doError("Expected a live model loaded with animation");
    auto& playback = *model->playback;
    if (!playback.duration)
    {
        auto* manager = celx.appCore(AllErrors)->getRenderer()->getGeometryManager();
        if (manager && !playback.resolve(*manager->geometryManager(), model->geometry))
            celx.doError("Could not load model animation");
    }
    return playback;
}

int model_getanimationtime(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(1, 1, "No arguments expected for model:getanimationtime()");
    auto& playback = getPlayback(celx);
    if (!playback.duration)
    {
        lua_pushnil(l);
        return 1;
    }
    return celx.push(playback.time(animationClock(celx)));
}

int model_getanimationduration(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(1, 1, "No arguments expected for model:getanimationduration()");
    const auto& playback = getPlayback(celx);
    if (playback.duration)
        return celx.push(*playback.duration);
    lua_pushnil(l);
    return 1;
}

int model_setanimationtime(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(2, 2, "Expected seconds for model:setanimationtime()");
    const double seconds = celx.safeGetNumber(2, AllErrors, "Expected animation time in seconds");
    if (!std::isfinite(seconds) || seconds < 0.0)
        return luaL_error(l, "Animation time must be finite and nonnegative");
    getPlayback(celx).change(Playback::Control::Seek, animationClock(celx), seconds);
    return 0;
}

int model_setanimationpaused(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(2, 2, "Expected a boolean for model:setanimationpaused()");
    bool paused = celx.safeGetBoolean(2, AllErrors, "Expected a boolean pause state");
    getPlayback(celx).change(Playback::Control::Pause, animationClock(celx), paused);
    return 0;
}

int model_setanimationrate(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(2, 2, "Expected a number for model:setanimationrate()");
    double rate = celx.safeGetNumber(2, AllErrors, "Expected a numeric animation rate");
    if (!std::isfinite(rate) || rate == 0.0)
        return luaL_error(l, "Animation rate must be finite and nonzero");
    getPlayback(celx).change(Playback::Control::Rate, animationClock(celx), rate);
    return 0;
}

int model_setanimationloop(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(2, 2, "Expected a boolean for model:setanimationloop()");
    bool loop = celx.safeGetBoolean(2, AllErrors, "Expected a boolean loop state");
    getPlayback(celx).change(Playback::Control::Loop, animationClock(celx), loop);
    return 0;
}

int model_setexposuremetering(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(2, 2, "One argument expected for model:setexposuremetering()");
    auto* id = static_cast<Renderer::DynamicModelId*>(celx.checkUserData(1, Celx_Model));
    if (id == nullptr)
    {
        celx.doError("Internal error: invalid model");
        return 0;
    }

    bool enabled = celx.safeGetBoolean(2, AllErrors, "Argument to model:setexposuremetering() must be a boolean");
    if (auto* model = getModel(celx, *id))
        model->exposureMetering = enabled;
    return 0;
}

int model_setvisible(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(2, 2, "One argument expected for model:setvisible()");

    auto* id = static_cast<Renderer::DynamicModelId*>(celx.checkUserData(1, Celx_Model));
    if (id == nullptr)
    {
        celx.doError("Internal error: invalid model");
        return 0;
    }

    bool visible = celx.safeGetBoolean(2, AllErrors, "Argument to model:setvisible() must be a boolean");
    if (Renderer::DynamicModel* model = getModel(celx, *id); model != nullptr)
        model->visible = visible;

    return 0;
}

int model_visible(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(1, 1, "No arguments expected for model:visible()");

    auto* id = static_cast<Renderer::DynamicModelId*>(celx.checkUserData(1, Celx_Model));
    if (id == nullptr)
    {
        celx.doError("Internal error: invalid model");
        return 0;
    }

    if (const Renderer::DynamicModel* model = getModel(celx, *id); model != nullptr)
        return celx.push(model->visible);

    return celx.push(false);
}

int model_destroy(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(1, 1, "No arguments expected for model:destroy()");

    auto* id = static_cast<Renderer::DynamicModelId*>(celx.checkUserData(1, Celx_Model));
    if (id == nullptr)
    {
        celx.doError("Internal error: invalid model");
        return 0;
    }

    if (*id != 0)
    {
        CelestiaCore* appCore = celx.appCore(NoErrors);
        if (appCore != nullptr && appCore->getRenderer() != nullptr)
            appCore->getRenderer()->removeDynamicModel(*id);
        *id = 0;
    }

    return 0;
}

int model_gc(lua_State* l)
{
    CelxLua celx(l);
    auto* id = static_cast<Renderer::DynamicModelId*>(celx.checkUserData(1, Celx_Model));
    if (id != nullptr && *id != 0)
    {
        CelestiaCore* appCore = celx.appCore(NoErrors);
        if (appCore != nullptr && appCore->getRenderer() != nullptr)
            appCore->getRenderer()->removeDynamicModel(*id);
        *id = 0;
    }
    return 0;
}

int model_tostring(lua_State* l)
{
    CelxLua celx(l);
    auto* id = static_cast<Renderer::DynamicModelId*>(celx.checkUserData(1, Celx_Model));
    if (id == nullptr || *id == 0)
        return celx.push("[Model:destroyed]");
    char buf[48];
    auto [end, size] = fmt::format_to_n(buf, sizeof(buf), "[Model:{}]", *id);
    lua_pushlstring(l, buf, static_cast<std::size_t>(end - buf));
    return 1;
}

} // namespace

int model_new(lua_State* l, Renderer& renderer, const Renderer::DynamicModel& model)
{
    CelxLua celx(l);
    auto* slot = static_cast<Renderer::DynamicModelId*>(lua_newuserdata(l, sizeof(Renderer::DynamicModelId)));
    *slot = 0;
    celx.setClass(Celx_Model);
    *slot = renderer.addDynamicModel(model);
    return 1;
}

int celestia_loadmodel(lua_State* l)
{
    CelxLua celx(l);
    celx.checkArgs(2, 4, "Need one to three arguments for celestia:loadmodel()");

    CelestiaCore* appCore = to_celestia(l, 1);
    if (appCore == nullptr)
    {
        celx.doError("Bad celestia object!");
        return 0;
    }
    if (appCore->getGeometryPaths() == nullptr || appCore->getRenderer() == nullptr)
    {
        lua_pushnil(l);
        return 1;
    }

    const char* filename = celx.safeGetString(2, AllErrors, "First argument to celestia:loadmodel() must be a string");
    if (*filename == '\0')
    {
        celx.doError("Empty model filename passed to celestia:loadmodel()");
        return 0;
    }

    const char* directory = "";
    int optionsIndex = 0;

    if (lua_gettop(l) >= 3)
    {
        if (lua_istable(l, 3))
        {
            if (!lua_isnoneornil(l, 4))
            {
                celx.doError("Unexpected argument after options table in celestia:loadmodel()");
                return 0;
            }
            optionsIndex = 3;
        }
        else if (!lua_isnil(l, 3))
        {
            directory = celx.safeGetString(3, AllErrors, "Second argument to celestia:loadmodel() must be a string, table, or nil");
        }
    }

    if (lua_gettop(l) == 4 && !lua_isnil(l, 4))
    {
        if (!lua_istable(l, 4))
        {
            celx.doError("Third argument to celestia:loadmodel() must be a table or nil");
            return 0;
        }
        optionsIndex = 4;
    }

    float radius = 1.0f;
    bool normalized = true;
    bool visible = true;
    const char* clip = nullptr;
    double epoch = 0.0;
    double rate = 1.0;
    bool loop = false;

    if (optionsIndex != 0)
    {
        lua_getfield(l, optionsIndex, "radius");
        if (!lua_isnil(l, -1))
        {
            if (!lua_isnumber(l, -1))
            {
                lua_pop(l, 1);
                celx.doError("options.radius in celestia:loadmodel() must be a number");
                return 0;
            }
            double r = lua_tonumber(l, -1);
            if (!(r > 0.0) || !std::isfinite(r) || r > static_cast<double>(std::numeric_limits<float>::max()))
            {
                lua_pop(l, 1);
                celx.doError("options.radius in celestia:loadmodel() must be a positive number");
                return 0;
            }
            radius = static_cast<float>(r);
        }
        lua_pop(l, 1);

        lua_getfield(l, optionsIndex, "normalized");
        if (!lua_isnil(l, -1))
        {
            if (!lua_isboolean(l, -1))
            {
                lua_pop(l, 1);
                celx.doError("options.normalized in celestia:loadmodel() must be a boolean");
                return 0;
            }
            normalized = lua_toboolean(l, -1) != 0;
        }
        lua_pop(l, 1);

        lua_getfield(l, optionsIndex, "visible");
        if (!lua_isnil(l, -1))
        {
            if (!lua_isboolean(l, -1))
            {
                lua_pop(l, 1);
                celx.doError("options.visible in celestia:loadmodel() must be a boolean");
                return 0;
            }
            visible = lua_toboolean(l, -1) != 0;
        }
        lua_pop(l, 1);

        lua_getfield(l, optionsIndex, "animation");
        if (!lua_isnil(l, -1))
        {
            if (!lua_istable(l, -1))
                return luaL_error(l, "options.animation must be a table");
            lua_getfield(l, -1, "epoch");
            if (!lua_isnil(l, -1) && !lua_isnumber(l, -1))
                return luaL_error(l, "animation.epoch must be a Julian date");
            epoch = lua_isnil(l, -1) ? animationClock(celx)
                                     : celestia::astro::daysToSecs(lua_tonumber(l, -1) - celestia::astro::J2000);
            if (!std::isfinite(epoch))
                return luaL_error(l, "animation.epoch must be finite");
            lua_pop(l, 1);
            lua_getfield(l, -1, "rate");
            if (!lua_isnil(l, -1))
                rate = lua_tonumber(l, -1);
            if (rate == 0.0 || !std::isfinite(rate))
                return luaL_error(l, "animation.rate must be a nonzero finite number");
            lua_pop(l, 1);
            lua_getfield(l, -1, "loop");
            if (!lua_isnil(l, -1) && !lua_isboolean(l, -1))
                return luaL_error(l, "animation.loop must be a boolean");
            loop = lua_toboolean(l, -1) != 0;
            lua_pop(l, 1);
            lua_getfield(l, -1, "clip");
            if (!lua_isnil(l, -1) && lua_type(l, -1) != LUA_TSTRING)
                return luaL_error(l, "animation.clip must be a string");
            std::size_t length = 0;
            clip = lua_isnil(l, -1) ? "" : lua_tolstring(l, -1, &length);
            if (std::memchr(clip, '\0', length))
                return luaL_error(l, "animation.clip cannot contain a null character");
        }
    }

    celestia::engine::GeometryHandle handle = celestia::engine::GeometryHandle::Invalid;
    {
        auto filePath = celestia::util::U8FileName(filename);
        if (!filePath.has_value())
        {
            lua_pushnil(l);
            return 1;
        }

        auto dirPath = celestia::util::U8Path(directory);
        if (dirPath.empty() || dirPath.is_relative())
        {
            lua_Debug ar;
            if (lua_getstack(l, 1, &ar) != 0)
            {
                auto scriptDir = GetScriptPath(l);
                dirPath = dirPath.empty() ? std::move(scriptDir) : (scriptDir / dirPath);
            }
        }
        std::optional<celestia::engine::MeshAnimation> animation;
        if (clip)
            animation.emplace(clip, 0.0, 1.0, false);
        handle = appCore->getGeometryPaths()->getHandle(*filePath, dirPath, Eigen::Vector3f::Zero(), normalized, animation);
    }
    if (handle == celestia::engine::GeometryHandle::Invalid || handle == celestia::engine::GeometryHandle::Empty)
    {
        lua_pushnil(l);
        return 1;
    }

    Renderer::DynamicModel model;
    model.geometry = handle;
    model.radius = radius;
    model.visible = visible;
    if (clip)
        model.playback.emplace(epoch, rate, loop);

    return model_new(l, *appCore->getRenderer(), model);
}

void CreateModelMetaTable(lua_State* l)
{
    CelxLua celx(l);

    celx.createClassMetatable(Celx_Model);

    celx.registerMethod("__tostring", model_tostring);
    celx.registerMethod("__gc", model_gc);
    celx.registerMethod("setposition", model_setposition);
    celx.registerMethod("getposition", model_getposition);
    celx.registerMethod("getparent", model_getparent);
    celx.registerMethod("setorientation", model_setorientation);
    celx.registerMethod("getorientation", model_getorientation);
    celx.registerMethod("setradius", model_setradius);
    celx.registerMethod("getradius", model_getradius);
    celx.registerMethod("setanimationtime", model_setanimationtime);
    celx.registerMethod("getanimationtime", model_getanimationtime);
    celx.registerMethod("getanimationduration", model_getanimationduration);
    celx.registerMethod("setanimationpaused", model_setanimationpaused);
    celx.registerMethod("setanimationrate", model_setanimationrate);
    celx.registerMethod("setanimationloop", model_setanimationloop);
    celx.registerMethod("setexposuremetering", model_setexposuremetering);
    celx.registerMethod("setvisible", model_setvisible);
    celx.registerMethod("visible", model_visible);
    celx.registerMethod("destroy", model_destroy);

    celx.pop(1); // remove metatable from stack
}

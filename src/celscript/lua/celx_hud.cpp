// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "celx_hud.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <celestia/celestiacore.h>
#include "celx.h"
#include "celx_celestia.h"
#include "celx_internal.h"
#include "celx_observer.h"

namespace
{

int formatDate(lua_State* l)
{
    Celx_CheckArgs(l, 1, 2, "Expected zero or one argument to celestia:formatdate()");
    auto* core = this_celestia(l);
    double tdb;
    if (lua_gettop(l) == 2)
    {
        tdb = luaL_checknumber(l, 2);
    }
    else
    {
        const auto* sim = core->getSimulation();
        if (sim == nullptr)
            return luaL_error(l, "Simulation time is not available");
        tdb = sim->getTime();
    }
    if (!(tdb >= Observer::MinimumSimTime && tdb <= Observer::MaximumSimTime))
        return luaL_error(l, "Date outside the simulation time range");

    auto text = core->getHud().formatDate(tdb, core->getTimeZoneBias() != 0);
    if (text.empty())
        return luaL_error(l, "Unable to format date");
    lua_pushlstring(l, text.data(), text.size());
    return 1;
}

int formatDistance(lua_State* l)
{
    Celx_CheckArgs(l, 2, 2, "Expected a distance in kilometers");
    auto* core = this_celestia(l);
    double km = luaL_checknumber(l, 2);
    if (!std::isfinite(km))
        return luaL_error(l, "Distance must be finite");
    auto text = core->getHud().formatDistance(km);
    lua_pushlstring(l, text.data(), text.size());
    return 1;
}

int formatSpeed(lua_State* l)
{
    Celx_CheckArgs(l, 2, 2, "Expected a speed in kilometers per second");
    auto* core = this_celestia(l);
    double speed = luaL_checknumber(l, 2);
    if (!(speed >= 0.0 && speed <= std::numeric_limits<float>::max()))
        return luaL_error(l, "Speed outside the supported range");
    auto text = core->getHud().formatSpeed(static_cast<float>(speed));
    lua_pushlstring(l, text.data(), text.size());
    return 1;
}

int formatAngle(lua_State* l)
{
    Celx_CheckArgs(l, 2, 2, "Expected an angle in degrees");
    auto* core = this_celestia(l);
    double degrees = luaL_checknumber(l, 2);
    if (!(degrees >= 0.0 && degrees <= 360.0))
        return luaL_error(l, "Angle must be between 0 and 360 degrees");
    auto text = core->getHud().formatAngle(degrees);
    lua_pushlstring(l, text.data(), text.size());
    return 1;
}

Observer* hudObserver(lua_State* l)
{
    Celx_CheckArgs(l, 1, 1, "No arguments expected");
    auto* observer = Celx_CheckUserData(l, 1, Celx_Observer) ? to_observer(l, 1) : nullptr;
    if (observer == nullptr)
        luaL_error(l, "Expected a valid observer");
    return observer;
}

int getZoom(lua_State* l)
{
    lua_pushnumber(l, hudObserver(l)->getZoom());
    return 1;
}

int getCurrentSpeed(lua_State* l)
{
    lua_pushnumber(l, hudObserver(l)->getVelocity().norm());
    return 1;
}

int getTravelTimeRemaining(lua_State* l)
{
    const auto* observer = hudObserver(l);
    lua_pushnumber(l, std::max(0.0, observer->getArrivalTime() - observer->getRealTime()));
    return 1;
}

} // namespace

void RegisterCelestiaHudMethods(lua_State* l)
{
    Celx_RegisterMethod(l, "formatdate", formatDate);
    Celx_RegisterMethod(l, "formatdistance", formatDistance);
    Celx_RegisterMethod(l, "formatspeed", formatSpeed);
    Celx_RegisterMethod(l, "formatangle", formatAngle);
}

void RegisterObserverHudMethods(lua_State* l)
{
    Celx_RegisterMethod(l, "getzoom", getZoom);
    Celx_RegisterMethod(l, "getcurrentspeed", getCurrentSpeed);
    Celx_RegisterMethod(l, "gettraveltimeremaining", getTravelTimeRemaining);
}

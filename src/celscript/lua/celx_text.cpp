// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "celx.h"
#include "celx_celestia.h"
#include "celx_internal.h"

#include <utility>

#include <celestia/celestiacore.h>
#include <celutil/logger.h>
#include <celutil/utf8.h>

using celestia::scripts::TextRequestError;
using celestia::scripts::TextRequestOptions;

namespace
{

char TextResponseBuilder;
char TextFailure;

std::string_view
readString(lua_State* l, int index)
{
    if (lua_type(l, index) != LUA_TSTRING)
        luaL_error(l, "Text request option names and values must be strings");

    std::size_t size;
    const char* data = lua_tolstring(l, index, &size);
    std::string_view value(data, size);
    UTF8Validator validator;
    for (char c : value)
    {
        if (c == '\0' || validator.check(c) < UTF8Validator::PartialSequence)
            luaL_error(l, "Invalid text request string");
    }
    if (!validator.isInitial())
        luaL_error(l, "Incomplete UTF-8 in text request");
    return value;
}

} // namespace

void
LuaState::registerTextRequest(lua_State* l)
{
    CelxLua(l).registerMethod("requesttext", requestText);
    // Preallocate the dispatcher and fallback so delivery can handle allocation failure.
    lua_pushlightuserdata(l, &TextFailure);
    lua_pushliteral(l, "failed");
    lua_rawset(l, LUA_REGISTRYINDEX);
    lua_pushlightuserdata(l, &TextResponseBuilder);
    lua_pushcfunction(l, [](lua_State* thread)
    {
        const auto& response = CelxLua(thread).getLuaStateObject()->m_textResponse;
        if (!response)
            return luaL_error(thread, "No pending text response");
        if (auto* text = std::get_if<std::string>(&*response))
        {
            lua_pushlstring(thread, text->data(), text->size());
            lua_pushnil(thread);
        }
        else
        {
            lua_pushnil(thread);
            lua_pushstring(thread, std::get<TextRequestError>(*response) == TextRequestError::Cancelled
                                       ? "cancelled" : "failed");
        }
        return 2;
    });
    lua_rawset(l, LUA_REGISTRYINDEX);
}

int
LuaState::requestText(lua_State* l)
{
    Celx_CheckArgs(l, 3, 3, "Two arguments required for celestia:requesttext()");
    auto* core = this_celestia(l);
    auto* vm = CelxLua(l).getLuaStateObject();
    if (!lua_istable(l, 2) || !lua_isfunction(l, 3))
        return luaL_error(l, "celestia:requesttext() requires an options table and callback");

    TextRequestOptions options{};
    options.scriptPath = vm->m_scriptPath;
    lua_pushnil(l);
    while (lua_next(l, 2))
    {
        const auto key = readString(l, -2);
        const auto value = readString(l, -1);
        if (key == "title")
            options.title = value;
        else if (key == "message")
            options.message = value;
        else if (key == "placeholder")
            options.placeholder = value;
        else if (key == "initial")
            options.initial = value;
        else
            return luaL_error(l, "Unknown text request option: %s", key.data());
        lua_insert(l, -2); // Keep the borrowed string rooted below the iteration key.
    }

    lua_pushvalue(l, 3);
    const int callback = luaL_ref(l, LUA_REGISTRYINDEX);
    const char* error = nullptr;
    // Synchronous hook initialization cannot pump the UI or deliver responses.
    if (!vm->costate || vm->m_requestsClosed || vm->m_initializingHook)
        error = "failed";
    else if (vm->m_textRequest)
        error = "busy";
    else
    {
        auto request = core->createTextRequest(options, error);
        if (vm->m_requestsClosed)
            error = "failed";
        else if (request)
        {
            vm->m_textRequest = std::move(request);
            vm->m_textCallback = callback;
        }
    }
    lua_pushboolean(l, error == nullptr);
    if (!error)
        return 1;
    luaL_unref(l, LUA_REGISTRYINDEX, callback);
    lua_pushstring(l, error);
    return 2;
}

void
LuaState::processTextResponse(const std::function<bool()>& running)
{
    if (!m_textRequest || (running && !running()) || !lua_checkstack(state, 4))
        return;

    if (!m_textResponse)
    {
        auto request = m_textRequest;
        m_textResponse = request->takeResponse();
    }
    if (!m_textResponse || m_requestsClosed || (running && !running()))
        return;

    const int top = lua_gettop(state);
    lua_rawgeti(state, LUA_REGISTRYINDEX, m_textCallback);
    // Construct the Lua string under protection, before releasing the prompt slot.
    lua_pushlightuserdata(state, &TextResponseBuilder);
    lua_rawget(state, LUA_REGISTRYINDEX);
    if (callAsyncWithTimeslice(0, 2) != 0)
    {
        lua_pop(state, 1);
        lua_pushnil(state);
        lua_pushlightuserdata(state, &TextFailure);
        lua_rawget(state, LUA_REGISTRYINDEX);
    }
    if (!m_requestsClosed && (!running || running()))
    {
        m_textResponse.reset();
        luaL_unref(state, LUA_REGISTRYINDEX, std::exchange(m_textCallback, LUA_NOREF));
        m_textRequest.reset();
        if (!m_requestsClosed && callAsyncWithTimeslice(2) != 0)
            celestia::util::GetLogger()->error("Text request callback failed: {}\n",
                lua_type(state, -1) == LUA_TSTRING ? lua_tostring(state, -1) : luaL_typename(state, -1));
    }
    lua_settop(state, top);
}

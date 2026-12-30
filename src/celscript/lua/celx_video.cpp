// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "celx_video.h"

#include <cmath>
#include <celengine/texture.h>
#include <celrender/device.h>
#include <celestia/celestiacore.h>
#include <celutil/fsutils.h>
#include "celx.h"
#include "celx_celestia.h"
#include "glcompat.h"
#include "celx_internal.h"

namespace
{
struct VideoHandle
{
    std::shared_ptr<VideoOverlay> player;
    std::shared_ptr<celestia::gpu::Sampler> sampler;
    bool retained{ false };
};
constexpr const char* VideoMetatable = "celestia.video";

VideoHandle& videoHandle(lua_State* l)
{
    return *static_cast<VideoHandle*>(luaL_checkudata(l, 1, VideoMetatable));
}

VideoOverlay& checkVideo(lua_State* l)
{
    auto& player = videoHandle(l).player;
    if (!player)
        luaL_error(l, "video is closed");
    return *player;
}

int videoBind(lua_State* l)
{
    auto& handle = videoHandle(l);
    auto* state = CelxLua(l).getLuaStateObject();
    if (!state->inOverlayCallback())
        return luaL_error(l, "video:bind() requires a renderoverlay callback");
    auto* frame = handle.player ? handle.player->updateFrame(state->getTime()) : nullptr;
    if (frame != nullptr)
    {
        if (!handle.retained)
        {
            getAppCore(l, AllErrors)->retainVideoTexture(handle.player);
            handle.retained = true;
        }
        auto& core = *getAppCore(l, AllErrors);
        if (!handle.sampler && core.getRenderer()->device().requiresExplicitPasses())
        {
            handle.sampler = std::make_shared<celestia::gpu::Sampler>();
            handle.sampler->wrapS = handle.sampler->wrapT = Texture::EdgeClamp;
            handle.sampler->mipFilter = celestia::gpu::Sampler::MipFilter::None;
        }
        fpcBindTexture(core, *frame, handle.sampler);
    }
    lua_pushboolean(l, frame != nullptr);
    return 1;
}

} // namespace

int LoadVideo(lua_State* l)
{
    Celx_CheckArgs(l, 2, 2, "Expected a path for celestia:loadvideo()");
    this_celestia(l);
    size_t size;
    const char* name = luaL_checklstring(l, 2, &size);
    const std::string_view filename(name, size);
    luaL_argcheck(l, !filename.empty() && filename.find('\0') == filename.npos, 2, "invalid video path");
    if (luaL_newmetatable(l, VideoMetatable))
    {
        lua_pushvalue(l, -1);
        lua_setfield(l, -2, "__index");
        Celx_RegisterMethod(l, "bind", videoBind);
        Celx_RegisterMethod(l, "getwidth", [](lua_State* s) { lua_pushinteger(s, checkVideo(s).width()); return 1; });
        Celx_RegisterMethod(l, "getheight", [](lua_State* s) { lua_pushinteger(s, checkVideo(s).height()); return 1; });
        Celx_RegisterMethod(l, "pause", [](lua_State* s)
        {
            checkVideo(s).pause(CelxLua(s).getLuaStateObject()->getTime());
            return 0;
        });
        Celx_RegisterMethod(l, "play", [](lua_State* s)
        {
            checkVideo(s).resume(CelxLua(s).getLuaStateObject()->getTime());
            return 0;
        });
        Celx_RegisterMethod(l, "ispaused", [](lua_State* s) { lua_pushboolean(s, checkVideo(s).isPaused()); return 1; });
        Celx_RegisterMethod(l, "isfinished", [](lua_State* s) { lua_pushboolean(s, checkVideo(s).isFinished()); return 1; });
        Celx_RegisterMethod(l, "seek", [](lua_State* s)
        {
            double seconds = luaL_checknumber(s, 2);
            luaL_argcheck(s, std::isfinite(seconds) && seconds >= 0, 2, "expected nonnegative finite seconds");
            luaL_argcheck(s, checkVideo(s).seek(seconds), 2, "seek target outside stream timestamp range");
            return 0;
        });
        Celx_RegisterMethod(l, "setloop", [](lua_State* s)
        {
            luaL_checktype(s, 2, LUA_TBOOLEAN);
            checkVideo(s).setLoop(lua_toboolean(s, 2) != 0);
            return 0;
        });
        Celx_RegisterMethod(l, "close", [](lua_State* s) { videoHandle(s).player.reset(); return 0; });
        Celx_RegisterMethod(l, "__gc", [](lua_State* s)
        {
            auto& handle = videoHandle(s);
            lua_pushnil(s);
            lua_setmetatable(s, 1);
            handle.~VideoHandle();
            return 0;
        });
    }
    auto* handle = new (lua_newuserdata(l, sizeof(VideoHandle))) VideoHandle();
    lua_pushvalue(l, -2);
    lua_setmetatable(l, -2);
    // Unlike ordinary Lua calls, a coroutine entry point can have no caller.
    lua_Debug caller;
    const auto base_dir = lua_getstack(l, 1, &caller) ? GetScriptPath(l) : std::filesystem::path{};
    handle->player = std::make_shared<VideoOverlay>(base_dir / celestia::util::U8Path(filename),
                                                   *getAppCore(l, AllErrors)->getRenderer());
    if (!handle->player->isValid())
    {
        handle->player.reset();
        lua_pushnil(l);
    }
    return 1;
}

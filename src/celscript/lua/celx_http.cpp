// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "celx_http.h"

#include "celx.h"
#include "celx_celestia.h"
#include "celx_internal.h"

#include <algorithm>
#include <array>
#include <celestia/celestiacore.h>
#include <celscript/common/httpdownload.h>
#include <celutil/logger.h>
#include <celutil/utf8.h>
#include <chrono>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

using celestia::scripts::HttpRequestOptions;
using celestia::scripts::HttpResponse;
using celestia::util::GetLogger;
using namespace std::string_view_literals;

namespace
{

char HttpRequestDispatcher;
char HttpResponseDispatcher;
char HttpCallbacks;

// Eight pending requests plus the callback being delivered. The second half of
// the preallocated array holds their per-request fallback responses.
constexpr int MaxHttpRequests = 8;
constexpr int HttpCallbackSlots = MaxHttpRequests + 1;

bool
consumeHeaderBytes(std::size_t &remaining, std::size_t name, std::size_t value)
{
    if (name > remaining || value > remaining - name)
        return false;
    remaining -= name + value;
    return true;
}

bool
responseHeadersFit(const celestia::scripts::HttpHeaders &headers)
{
    if (headers.size() > celestia::scripts::MaxHttpResponseHeaders)
        return false;
    auto remaining = celestia::scripts::MaxHttpHeaderBytes;
    for (const auto &[name, value] : headers)
    {
        if (!consumeHeaderBytes(remaining, name.size(), value.size()))
            return false;
    }
    return true;
}

void
normalizeHttpResponse(HttpResponse &response, std::size_t maxBytes, const std::string &saveTo)
{
    if (response.body.size() > maxBytes)
        response = { 0, {}, {}, "HTTP response body exceeds size limit" };
    else if (response.error.size() > maxBytes - response.body.size())
        response = { 0, {}, {}, "HTTP transport error exceeds size limit" };
    else if (!responseHeadersFit(response.headers))
        response = { 0, {}, {}, "HTTP response headers exceed size limit" };
    else if (!response.error.empty())
        response = { 0, {}, {}, std::move(response.error) };
    else if (!saveTo.empty() && response.status >= 200 && response.status < 300)
    {
        if (!response.body.empty() || !response.download || !response.download->ready()
            || response.download->destination() != saveTo)
            response = { 0, {}, {}, "HTTP transport did not stage the requested download" };
    }
    else
    {
        response.download.reset();
        if (!saveTo.empty())
            response.body.clear();
    }
}

bool
equalHttpToken(std::string_view a, std::string_view b)
{
    auto lower = [](unsigned char ch) { return ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch; };
    return std::ranges::equal(a, b, {}, lower, lower);
}

bool
validHttpToken(std::string_view token)
{
    return !token.empty() && std::ranges::all_of(token, [](unsigned char ch)
    {
        return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')
               || "!#$%&'*+-.^_`|~"sv.find(ch) != std::string_view::npos;
    });
}

void
pushHttpCallbacks(lua_State *l)
{
    lua_pushlightuserdata(l, &HttpCallbacks);
    lua_rawget(l, LUA_REGISTRYINDEX);
}

void
releaseHttpCallback(lua_State *l, int slot)
{
    if (slot < 1 || slot > HttpCallbackSlots)
        return;
    pushHttpCallbacks(l);
    if (!lua_istable(l, -1))
    {
        lua_pop(l, 1);
        GetLogger()->error("Invalid HTTP callback table during release\n");
        return;
    }
    lua_pushnil(l);
    lua_rawseti(l, -2, slot);
    lua_pushnil(l);
    lua_rawseti(l, -2, HttpCallbackSlots + slot);
    lua_pop(l, 1);
}

struct HttpRequestStart
{
    HttpRequestOptions options;
    int callback{ LUA_NOREF };
};

// Registry functions are visible to debug.getregistry(). Only their native
// caller may supply a context, and only the intended dispatch may consume it.
template<typename T>
struct HttpDispatch
{
    inline static thread_local HttpDispatch *active{};
    lua_State *state;
    T *context;
    HttpDispatch *previous;

    HttpDispatch(lua_State *l, T &value) :
        state(l), context(&value), previous(std::exchange(active, this))
    {
    }
    ~HttpDispatch()
    {
        active = previous;
    }

    static T *take(lua_State *l, int index)
    {
        if (active == nullptr || active->state != l || active->context == nullptr
            || lua_type(l, index) != LUA_TLIGHTUSERDATA
            || active->context != lua_touserdata(l, index))
            luaL_error(l, "Invalid native HTTP dispatch");
        return std::exchange(active->context, nullptr);
    }
};

void
pushHttpResponse(lua_State *l, const HttpResponse &response)
{
    lua_createtable(l, 0, 4);
    lua_pushinteger(l, response.status);
    lua_setfield(l, -2, "status");
    if (response.download)
    {
        const auto &path = response.download->destination();
        lua_pushlstring(l, path.data(), path.size());
        lua_setfield(l, -2, "path");
        lua_pushinteger(l, static_cast<lua_Integer>(response.download->size()));
        lua_setfield(l, -2, "bytes");
    }
    else
    {
        lua_pushlstring(l, response.body.data(), response.body.size());
        lua_setfield(l, -2, "body");
    }
    lua_newtable(l);
    for (std::size_t i = 0; i < response.headers.size(); ++i)
    {
        const auto &[name, value] = response.headers[i];
        lua_newtable(l);
        lua_pushlstring(l, name.data(), name.size());
        lua_setfield(l, -2, "name");
        lua_pushlstring(l, value.data(), value.size());
        lua_setfield(l, -2, "value");
        lua_rawseti(l, -2, static_cast<int>(i + 1));
    }
    lua_setfield(l, -2, "headers");
    if (!response.error.empty())
    {
        lua_pushlstring(l, response.error.data(), response.error.size());
        lua_setfield(l, -2, "error");
    }
}

int
dispatchHttpResponse(lua_State *l)
{
    auto *response = HttpDispatch<HttpResponse>::take(l, 1);
    pushHttpResponse(l, *response);
    if (response->download)
    {
        static const HttpResponse failure{ 0, {}, {}, "Could not publish HTTP download" };
        pushHttpResponse(l, failure);
        return 2;
    }
    return 1;
}

const char *
validateHttpRequest(const HttpRequestOptions &options)
{
    std::string_view url(options.url);
    auto separator = url.find("://");
    if (separator == std::string_view::npos
        || (!equalHttpToken(url.substr(0, separator), "http")
            && !equalHttpToken(url.substr(0, separator), "https"))
        || std::ranges::any_of(url, [](unsigned char ch) { return ch <= 32 || ch == 127 || ch == '\\'; }))
        return "HTTP requests require an absolute HTTP(S) URL";
    constexpr auto hex = "0123456789abcdefABCDEF"sv;
    for (auto pos = url.find('%'); pos != url.npos; pos = url.find('%', pos + 3))
    {
        if (url.size() - pos < 3 || hex.find(url[pos + 1]) == hex.npos
            || hex.find(url[pos + 2]) == hex.npos)
            return "Invalid percent escape in HTTP URL";
    }

    if (!validHttpToken(options.method))
        return "HTTP method must be a nonempty HTTP token";
    for (const auto &[name, value] : options.headers)
    {
        if (!validHttpToken(name)
            || std::ranges::any_of(value, [](unsigned char ch) { return (ch < 32 && ch != '\t') || ch == 127; }))
            return "Invalid HTTP header name or value";
        if (equalHttpToken(name, "Content-Length") || equalHttpToken(name, "Transfer-Encoding"))
            return "HTTP framing headers are managed by the transport";
    }
    return nullptr;
}

} // namespace

const char *
LuaState::httpRequestAdmissionError() const
{
    if (m_canceled || m_httpRequestsClosed)
        return "HTTP requests are unavailable after script cleanup or cancellation";
    if (!hasSystemAccess())
        return "HTTP requests require celestia:requestsystemaccess()";
    if (costate == nullptr)
        return "HTTP requests require a script or hook coroutine";
    if (m_httpRequests.size() >= MaxHttpRequests)
        return "Too many pending HTTP requests (limit 8)";
    if (m_nextHttpRequestId == std::numeric_limits<int>::max())
        return "HTTP request ID limit reached";
    return nullptr;
}

int
LuaState::startHttpRequest(
    CelestiaCore &appCore,
    const HttpRequestOptions &options,
    int callback,
    const char *&error)
{
    error = httpRequestAdmissionError();
    if (!error)
        error = validateHttpRequest(options);
    if (error)
        return 0;

    auto request = appCore.createHttpRequest(options);
    if (!request)
    {
        error = "Frontend could not start HTTP request (HTTP support may be unavailable)";
        return 0;
    }
    // The factory can reenter the VM's native lifecycle methods.
    error = httpRequestAdmissionError();
    if (error)
    {
        request->cancel();
        return 0;
    }

    const int id = m_nextHttpRequestId++;
    const auto deadline = std::chrono::steady_clock::now() + options.timeout;
    m_httpRequests.push_back(
        { id, callback, options.maxResponseBytes, options.saveTo, deadline, std::move(request), {} });
    return id;
}

bool
LuaState::cancelHttpRequest(int id)
{
    auto it = std::ranges::find(m_httpRequests, id, &PendingHttpRequest::id);
    if (it == m_httpRequests.end())
        return false;
    auto pending = std::move(*it);
    m_httpRequests.erase(it);
    if (pending.request)
        pending.request->cancel();
    releaseHttpCallback(state, pending.callback);
    return true;
}

void
LuaState::closeHttpRequests()
{
    m_httpRequestsClosed = true;
    auto pending = std::exchange(m_httpRequests, {});
    for (auto &item : pending)
    {
        if (item.request)
            item.request->cancel();
        releaseHttpCallback(state, item.callback);
    }
}

void
LuaState::processHttpResponses(const std::function<bool()> &running)
{
    if (costate == nullptr || m_canceled || m_httpRequestsClosed || m_processingHttpResponses
        || m_timesliceActive)
        return;

    if (m_httpRequests.empty() || !lua_checkstack(state, 4))
        return;
    m_processingHttpResponses = true;
    // A slow callback may use its own timeslice; don't compound that stall
    // by starting more callbacks on this VM in the same frame.
    const auto batchDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(16);
    std::array<int, MaxHttpRequests> ids;
    const auto count = m_httpRequests.size();
    for (std::size_t i = 0; i < count; ++i) ids[i] = m_httpRequests[i].id;
    for (std::size_t i = 0; i < count && !m_httpRequestsClosed; ++i)
    {
        if (running && !running())
            break;
        auto findPending = [this, id = ids[i]]
        { return std::ranges::find(m_httpRequests, id, &PendingHttpRequest::id); };
        auto it = findPending();
        if (it == m_httpRequests.end())
            continue;
        // Keep the ID and callback slot pending during native reentry, but keep
        // the transport alive locally until its own method has returned.
        auto request = std::move(it->request);
        auto response = request ? request->takeResponse() : std::move(it->deferred);
        it = findPending();
        if (it == m_httpRequests.end())
        {
            if (request)
                request->cancel();
            continue;
        }
        if (!response && std::chrono::steady_clock::now() >= it->deadline)
        {
            request->cancel();
            it = findPending();
            if (it == m_httpRequests.end())
                continue;
            response.emplace();
            response->error = "HTTP request timed out";
        }
        if (!response)
        {
            it->request = std::move(request);
            continue;
        }
        normalizeHttpResponse(*response, it->maxResponseBytes, it->saveTo);
        request.reset();
        it = findPending();
        if (it == m_httpRequests.end())
            continue;
        if (running && !running())
        {
            it->deferred = std::move(response);
            break;
        }
        const int top = lua_gettop(state);
        lua_pushlightuserdata(state, &HttpResponseDispatcher);
        lua_rawget(state, LUA_REGISTRYINDEX);
        lua_pushlightuserdata(state, &*response);
        HttpDispatch dispatch(state, *response);
        int status = callHttpResponseWithTimeslice(response->download ? 2 : 1);
        // Response allocation can run finalizers. Commit to delivery only after
        // checking whether the request was canceled or the script was paused.
        it = findPending();
        if (it == m_httpRequests.end())
        {
            lua_settop(state, top);
            continue;
        }
        if (running && !running())
        {
            it->deferred = std::move(response);
            lua_settop(state, top);
            break;
        }
        const int callback = it->callback;
        if (status == 0 && response->download)
        {
            // Both result tables already exist; do not allocate or run Lua between
            // the last cancellation check and choosing the result of the rename.
            if (response->download->commit())
                lua_pop(state, 1);
            else
                lua_replace(state, top + 1);
        }
        m_httpRequests.erase(it);
        pushHttpCallbacks(state);
        if (!lua_istable(state, -1))
        {
            GetLogger()->error("Invalid HTTP callback table\n");
            lua_settop(state, top);
            continue;
        }
        if (status != 0)
        {
            lua_rawgeti(state, -1, HttpCallbackSlots + callback);
            lua_replace(state, top + 1);
        }
        lua_rawgeti(state, -1, callback);
        lua_remove(state, -2);
        lua_insert(state, -2);
        status = callHttpResponseWithTimeslice();
        if (status != 0)
        {
            if (lua_type(state, -1) == LUA_TNUMBER)
                GetLogger()->error(
                    "Error while executing HTTP callback: {}\n",
                    lua_tonumber(state, -1));
            else
                GetLogger()->error(
                    "Error while executing HTTP callback: {}\n",
                    lua_type(state, -1) == LUA_TSTRING ? lua_tostring(state, -1) :
                                                         luaL_typename(state, -1));
        }
        releaseHttpCallback(state, callback);
        lua_settop(state, top);
        if (std::chrono::steady_clock::now() >= batchDeadline)
            break;
    }
    m_processingHttpResponses = false;
}

namespace
{

const char *
readHttpRequestOptions(lua_State *l, HttpRequestOptions &options)
{
    lua_pushnil(l);
    while (lua_next(l, 2) != 0)
    {
        if (lua_type(l, -2) != LUA_TSTRING)
            return "HTTP request option names must be strings";
        std::size_t length;
        const char *key = lua_tolstring(l, -2, &length);
        const std::string_view name(key, length);
        if (name != "url" && name != "method" && name != "headers" && name != "body"
            && name != "timeout" && name != "saveTo")
            return "Unknown HTTP request option";
        lua_pop(l, 1);
    }
    std::size_t remaining = 1024 * 1024;
    for (const auto &[name, target] : { std::pair{ "url", &options.url },
                                        std::pair{ "method", &options.method },
                                        std::pair{ "body", &options.body } })
    {
        lua_pushstring(l, name);
        lua_rawget(l, 2);
        const bool useDefault = lua_isnil(l, -1) && std::string_view(name) != "url";
        if (!useDefault && lua_type(l, -1) != LUA_TSTRING)
            return "HTTP url, method, and body must be strings";
        std::size_t length = target->size();
        const char *value = useDefault ? nullptr : lua_tolstring(l, -1, &length);
        if (length > remaining)
            return "HTTP url, method, and body exceed 1 MiB";
        remaining -= length;
        if (!useDefault)
            target->assign(value, length);
        lua_pop(l, 1);
    }
    lua_pushliteral(l, "timeout");
    lua_rawget(l, 2);
    if (!lua_isnil(l, -1))
    {
        if (lua_type(l, -1) != LUA_TNUMBER)
            return "HTTP timeout must be a number of seconds";
        const auto seconds = lua_tonumber(l, -1);
        if (!(seconds >= 0.001 && seconds <= 600.0))
            return "HTTP timeout must be between 0.001 and 600 seconds";
        options.timeout
            = std::chrono::ceil<std::chrono::milliseconds>(std::chrono::duration<double>(seconds));
    }
    lua_pop(l, 1);
    lua_pushliteral(l, "saveTo");
    lua_rawget(l, 2);
    if (!lua_isnil(l, -1))
    {
        if (lua_type(l, -1) != LUA_TSTRING)
            return "HTTP saveTo must be an absolute file path";
        std::size_t length;
        const char *path = lua_tolstring(l, -1, &length);
        if (length > 32 * 1024)
            return "HTTP saveTo path too long";
        options.saveTo.assign(path, length);
        UTF8Validator validator;
        for (char c : options.saveTo)
            if (validator.check(c) < UTF8Validator::PartialSequence)
                return "HTTP saveTo must be UTF-8";
        if (!validator.isInitial())
            return "HTTP saveTo must be UTF-8";
        if (!celestia::scripts::HttpDownload::validDestination(options.saveTo))
            return "HTTP saveTo must be an absolute file path";
    }
    lua_pop(l, 1);
    lua_pushliteral(l, "headers");
    lua_rawget(l, 2);
    if (lua_isnil(l, -1))
    {
        lua_pop(l, 1);
        return nullptr;
    }
    if (!lua_istable(l, -1))
        return "HTTP headers must be a table of string pairs";
    auto remainingHeaderBytes = celestia::scripts::MaxHttpHeaderBytes;
    lua_pushnil(l);
    while (lua_next(l, -2) != 0)
    {
        if (lua_type(l, -2) != LUA_TSTRING || lua_type(l, -1) != LUA_TSTRING)
            return "HTTP headers must map string names to string values";
        std::size_t nameLength, valueLength;
        const char *name = lua_tolstring(l, -2, &nameLength);
        const char *value = lua_tolstring(l, -1, &valueLength);
        if (!consumeHeaderBytes(remainingHeaderBytes, nameLength, valueLength))
            return "HTTP request headers exceed 64 KiB";
        options.headers.emplace_back(
            std::string(name, nameLength),
            std::string(value, valueLength));
        lua_pop(l, 1);
    }
    lua_pop(l, 1);
    return nullptr;
}

int
dispatchHttpRequest(lua_State *l)
{
    auto &start = *HttpDispatch<HttpRequestStart>::take(l, 4);
    if (!lua_istable(l, 2) || !lua_isfunction(l, 3))
        return luaL_error(l, "Invalid HTTP request arguments");
    const char *error = readHttpRequestOptions(l, start.options);
    lua_settop(l, 3);
    if (error != nullptr)
        return luaL_error(l, "%s", error);
    pushHttpCallbacks(l);
    if (!lua_istable(l, 4))
        return luaL_error(l, "Invalid HTTP callback table");
    // Prepare the terminal error before claiming a slot or starting the transport.
    static const HttpResponse fallback{ 0, {}, {}, "Could not construct HTTP response" };
    pushHttpResponse(l, fallback);
    for (int slot = 1; slot <= HttpCallbackSlots; ++slot)
    {
        lua_rawgeti(l, 4, slot);
        if (lua_isnil(l, -1))
        {
            lua_pushvalue(l, 3);
            lua_rawseti(l, 4, slot);
            lua_pushvalue(l, 5);
            lua_rawseti(l, 4, HttpCallbackSlots + slot);
            start.callback = slot;
            return 0;
        }
        lua_pop(l, 1);
    }
    return luaL_error(l, "Too many pending HTTP requests (limit 8)");
}

int
celestia_httprequest(lua_State *l)
{
    Celx_CheckArgs(l, 3, 3, "Two arguments required for celestia:httprequest()");
    auto *appCore = this_celestia(l);
    if (!lua_istable(l, 2) || !lua_isfunction(l, 3))
        return luaL_error(
            l,
            "celestia:httprequest() requires a request table and callback function");
    auto *luaState = CelxLua(l).getLuaStateObject();
    int id = 0;
    const char *error = luaState->httpRequestAdmissionError();
    if (error != nullptr)
        return luaL_error(l, "%s", error);
    {
        // Keep owning C++ state outside Lua's error-unwound frames.
        HttpRequestStart start;
        lua_pushlightuserdata(l, &HttpRequestDispatcher);
        lua_rawget(l, LUA_REGISTRYINDEX);
        for (int i = 1; i <= 3; ++i) lua_pushvalue(l, i);
        lua_pushlightuserdata(l, &start);
        HttpDispatch dispatch(l, start);
        if (lua_pcall(l, 4, 0, 0) == 0)
        {
            if (start.callback == LUA_NOREF)
                error = "Invalid native HTTP dispatch";
            else
                id = luaState->startHttpRequest(*appCore, start.options, start.callback, error);
        }
        if (id == 0 && start.callback != LUA_NOREF)
            releaseHttpCallback(l, start.callback);
    }
    if (error != nullptr)
        return luaL_error(l, "%s", error);
    if (id == 0)
        return lua_error(l);
    lua_pushinteger(l, id);
    return 1;
}

int
celestia_cancelhttprequest(lua_State *l)
{
    Celx_CheckArgs(l, 2, 2, "One argument required for celestia:cancelhttprequest()");
    this_celestia(l);
    if (lua_type(l, 2) != LUA_TNUMBER)
        return luaL_error(l, "HTTP request ID must be a positive integer");
    const lua_Number id = lua_tonumber(l, 2);
    if (!(id >= 1 && id <= std::numeric_limits<int>::max()) || id != static_cast<int>(id))
        return luaL_error(l, "HTTP request ID must be a positive integer");
    auto *vm = CelxLua(l).getLuaStateObject();
    lua_pushboolean(l, vm->cancelHttpRequest(static_cast<int>(id)));
    return 1;
}

} // namespace

void
RegisterCelestiaHttpMethods(lua_State *l)
{
    lua_pushlightuserdata(l, &HttpCallbacks);
    lua_createtable(l, 2 * HttpCallbackSlots, 0);
    lua_rawset(l, LUA_REGISTRYINDEX);
    lua_pushlightuserdata(l, &HttpRequestDispatcher);
    lua_pushcfunction(l, dispatchHttpRequest);
    lua_rawset(l, LUA_REGISTRYINDEX);
    lua_pushlightuserdata(l, &HttpResponseDispatcher);
    lua_pushcfunction(l, dispatchHttpResponse);
    lua_rawset(l, LUA_REGISTRYINDEX);
    CelxLua celx(l);
    celx.registerMethod("httprequest", celestia_httprequest);
    celx.registerMethod("cancelhttprequest", celestia_cancelhttprequest);
}

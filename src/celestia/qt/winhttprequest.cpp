// Copyright (C) 2026-present, Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Adapted from CelestiaUWP's CelestiaComponent/ScriptHttpRequest.cpp.

#include "winhttprequest.h"

#include <celscript/common/httpdownload.h>

#include <windows.h>
#include <shlwapi.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <limits>
#include <mutex>
#include <string_view>
#include <vector>

namespace celestia::qt
{
namespace
{
using namespace celestia::scripts;
using Clock = std::chrono::steady_clock;
constexpr DWORD MaxUrl = 2048; // Below UrlCombineW's INTERNET_MAX_URL_LENGTH, including the terminator.
constexpr unsigned MaxWorkers = 32; // Includes cancelled requests still closing.
constexpr unsigned MaxRedirects = 5; // Bounds the number of retained callback contexts.
std::atomic_uint workers{};

struct Failure { std::string_view message; };

void require(bool ok, std::string_view message)
{
    if (!ok)
        throw Failure{ message };
}

using Event = std::unique_ptr<void, decltype(&CloseHandle)>;
using Internet = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;

Event event(bool manual = false)
{
    Event result(CreateEventW(nullptr, manual, FALSE, nullptr), CloseHandle);
    require(result != nullptr, "Could not create HTTP event");
    return result;
}

struct Session
{
    Event idle = event();
    Internet handle{ nullptr, WinHttpCloseHandle };
    bool notify{};

    void open()
    {
        handle.reset(WinHttpOpen(L"Celestia", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, WINHTTP_FLAG_ASYNC));
        require(handle != nullptr, "Could not open HTTP session");
        auto notification = idle.get();
        require(WinHttpSetOption(handle.get(), WINHTTP_OPTION_UNLOAD_NOTIFY_EVENT, &notification, sizeof(notification)),
                "Could not configure HTTP shutdown");
        notify = true;
    }

    ~Session()
    {
        handle.reset();
        // HANDLE_CLOSING releases per-exchange data. Drain callbacks before
        // the last transport owner lets the component unload.
        if (notify)
            WaitForSingleObject(idle.get(), INFINITE);
    }
};

struct State
{
    Event cancelled = event(true);
    std::atomic_bool ready{};
    HttpResponse response;
};

class Request final : public HttpRequest
{
public:
    explicit Request(std::shared_ptr<State> state) : state(std::move(state)) {}
    ~Request() override { cancel(); }
    void cancel() noexcept override
    {
        if (state)
        {
            SetEvent(state->cancelled.get());
            state.reset();
        }
    }
    std::optional<HttpResponse> takeResponse() noexcept override
    {
        if (!state || !state->ready.load(std::memory_order_acquire))
            return {};
        auto completed = std::move(state);
        return std::move(completed->response);
    }
private:
    std::shared_ptr<State> state;
};

// Keep callback context and the asynchronous read buffer alive through HANDLE_CLOSING,
// even if cancellation wins the race with a pending WinHTTP operation.
struct Exchange
{
    Event complete = event(), closed = event();
    Internet handle{ nullptr, WinHttpCloseHandle };
    std::array<char, 8192> buffer;
    std::atomic<DWORD> status{}, bytes{};
    bool listening{};

    void listen()
    {
        auto context = reinterpret_cast<DWORD_PTR>(this);
        require(WinHttpSetOption(handle.get(), WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)),
                "Could not set HTTP callback context");
        auto flags = WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE | WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE
                   | WINHTTP_CALLBACK_STATUS_READ_COMPLETE | WINHTTP_CALLBACK_STATUS_REQUEST_ERROR
                   | WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING;
        require(WinHttpSetStatusCallback(handle.get(), callback, flags, 0) != WINHTTP_INVALID_STATUS_CALLBACK,
                "Could not set HTTP callback");
        listening = true;
    }

    ~Exchange()
    {
        handle.reset();
        if (listening)
            WaitForSingleObject(closed.get(), INFINITE); // Only on the worker.
    }

    static void CALLBACK callback(HINTERNET, DWORD_PTR context, DWORD notification, void*, DWORD length) noexcept
    {
        auto& self = *reinterpret_cast<Exchange*>(context);
        if (notification == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING)
            SetEvent(self.closed.get());
        else
        {
            self.bytes.store(length);
            self.status.store(notification);
            SetEvent(self.complete.get());
        }
    }
};

void option(HINTERNET handle, DWORD key, DWORD value)
{
    require(WinHttpSetOption(handle, key, &value, sizeof(value)), "Could not configure HTTP transport");
}

void isolate(HINTERNET session)
{
    if (WinHttpSetOption(session, WINHTTP_OPTION_DISABLE_GLOBAL_POOLING, nullptr, 0))
        return;
    require(GetLastError() == ERROR_WINHTTP_INVALID_OPTION, "Could not isolate HTTP connections");
    // Use finite per-session limits instead of the legacy global pool defaults.
    // Allow the next connection to open while earlier redirect hops are closing.
    constexpr DWORD connections = MaxWorkers * (1 + MaxRedirects);
    option(session, WINHTTP_OPTION_MAX_CONNS_PER_SERVER, connections);
    option(session, WINHTTP_OPTION_MAX_CONNS_PER_1_0_SERVER, connections);
    // WinHttpOpen isolates cookie/auth state. Each HTTP/1.x hop disables keep-alive
    // as well as automatic cookies and authentication before sending anything.
    option(session, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, 0);
}

std::wstring widen(std::string_view bytes)
{
    std::wstring result;
    result.reserve(bytes.size());
    for (unsigned char ch : bytes)
        result.push_back(ch);
    return result;
}

std::wstring checkedReference(std::wstring url)
{
    require(!url.empty() && url.size() <= MaxUrl, "Invalid or oversized HTTP URL");
    for (std::size_t i = 0; i < url.size(); ++i)
    {
        auto ch = url[i];
        require(ch > 32 && ch < 127 && ch != L'\\', "HTTP URLs must be escaped ASCII");
        if (ch == L'%')
        {
            constexpr std::wstring_view hex = L"0123456789abcdefABCDEF";
            require(i + 2 < url.size() && hex.find(url[i + 1]) != hex.npos && hex.find(url[i + 2]) != hex.npos,
                    "Invalid percent escape in HTTP URL");
        }
    }
    auto separator = url.find_first_of(L":/?#");
    auto authority = url.starts_with(L"//") ? 0 : url.npos;
    if (separator != url.npos && url.substr(separator).starts_with(L"://"))
        authority = separator + 1;
    if (authority != url.npos)
    {
        auto start = authority + 2;
        auto end = url.find_first_of(L"/?#", start);
        auto hostPort = std::wstring_view(url).substr(start, end - start);
        require(!hostPort.empty() && hostPort.find(L'@') == url.npos, "Invalid HTTP authority");
        if (hostPort.front() == L'[')
        {
            auto close = hostPort.find(L']');
            require(close != hostPort.npos && close > 1, "Invalid HTTP host");
            hostPort.remove_prefix(close + 1);
        }
        else
        {
            auto colon = hostPort.find(L':');
            require(colon != 0, "Invalid HTTP host");
            hostPort.remove_prefix(std::min(colon, hostPort.size()));
        }
        if (!hostPort.empty())
        {
            require(hostPort.front() == L':' && hostPort.size() > 1, "Invalid HTTP port");
            unsigned port = 0;
            for (auto digit : hostPort.substr(1))
            {
                require(digit >= L'0' && digit <= L'9', "Invalid HTTP port");
                port = port * 10 + (digit - L'0');
                require(port <= 65535, "Invalid HTTP port");
            }
            require(port != 0, "Invalid HTTP port"); // WinHttpConnect treats zero as a default port.
        }
        // WinHttpCrackUrl can treat a pathless query as part of the authority.
        if (end != url.npos && url[end] == L'?')
        {
            require(url.size() < MaxUrl, "Invalid or oversized HTTP URL");
            url.insert(end, 1, L'/');
        }
    }
    return url;
}

struct Target
{
    std::wstring host, path;
    INTERNET_PORT port;
    bool secure;
};

Target parse(std::wstring url)
{
    auto fragment = url.find(L'#');
    if (fragment != url.npos)
        url.resize(fragment);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUserNameLength = parts.dwPasswordLength =
        parts.dwUrlPathLength = parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    require(WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), ICU_REJECT_USERPWD, &parts)
            && (parts.nScheme == INTERNET_SCHEME_HTTP || parts.nScheme == INTERNET_SCHEME_HTTPS)
            && parts.dwHostNameLength && parts.nPort != 0 && !parts.dwUserNameLength && !parts.dwPasswordLength,
            "Invalid HTTP(S) URL");
    Target result{ { parts.lpszHostName, parts.dwHostNameLength }, L"/", parts.nPort,
                   parts.nScheme == INTERNET_SCHEME_HTTPS };
    if (parts.dwUrlPathLength)
        result.path.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.dwExtraInfoLength)
        result.path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    require(result.path.front() == L'/', "Invalid HTTP request path");
    return result;
}

std::wstring resolve(const std::wstring& base, std::string_view location)
{
    auto reference = checkedReference(widen(location));
    std::wstring result(MaxUrl + 1, L'\0');
    DWORD length = static_cast<DWORD>(result.size());
    require(UrlCombineW(base.c_str(), reference.c_str(), result.data(), &length, 0) == S_OK && length <= MaxUrl,
            "Invalid or oversized HTTP redirect");
    result.resize(length);
    return checkedReference(std::move(result));
}

bool equalAscii(std::string_view a, std::string_view b)
{
    auto lower = [](char ch) { return ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : static_cast<int>(ch); };
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [&](char x, char y) { return lower(x) == lower(y); });
}

std::string_view trimOWS(std::string_view value)
{
    auto first = value.find_first_not_of(" \t");
    return first == value.npos ? std::string_view{} : value.substr(first, value.find_last_not_of(" \t") - first + 1);
}

std::optional<std::uint64_t> decodedLength(const HttpHeaders& headers)
{
    // WinHTTP removes Content-Encoding and Content-Length when decoding. Only
    // the remaining fields describe what WinHttpReadData will actually deliver.
    bool seenCoding = false;
    bool chunked = false;
    for (const auto& [name, value] : headers)
    {
        if (equalAscii(name, "Content-Encoding"))
        {
            require(!seenCoding && equalAscii(trimOWS(value), "identity"), "Unsupported HTTP response content encoding");
            seenCoding = true;
        }
        else if (equalAscii(name, "Transfer-Encoding"))
        {
            require(!chunked && equalAscii(trimOWS(value), "chunked"), "Unsupported HTTP transfer encoding");
            chunked = true;
        }
    }
    if (chunked)
        return {};
    std::optional<std::uint64_t> length;
    for (const auto& [name, value] : headers)
    {
        if (!equalAscii(name, "Content-Length"))
            continue;
        std::string_view list = value;
        for (;;)
        {
            auto comma = list.find(',');
            auto field = trimOWS(list.substr(0, comma));
            require(!field.empty(), "Invalid HTTP Content-Length");
            std::uint64_t n;
            auto end = field.data() + field.size();
            auto [ptr, error] = std::from_chars(field.data(), end, n);
            require(error == std::errc{} && ptr == end && (!length || *length == n), "Invalid HTTP Content-Length");
            length = n;
            if (comma == list.npos)
                break;
            list.remove_prefix(comma + 1);
        }
    }
    return length;
}

bool token(std::string_view value)
{
    constexpr std::string_view extra = "!#$%&'*+-.^_`|~";
    return !value.empty() && std::all_of(value.begin(), value.end(), [extra](unsigned char ch)
    {
        return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')
            || extra.find(static_cast<char>(ch)) != extra.npos;
    });
}

std::wstring requestHeaders(const HttpHeaders& headers)
{
    std::wstring result;
    for (auto& [name, value] : headers)
    {
        // WinHTTP controls routing/framing, and interprets an empty header as removal.
        require(token(name) && !value.empty() && std::none_of(value.begin(), value.end(), [](unsigned char ch)
                { return (ch < 32 && ch != '\t') || ch == 127; }), "Invalid HTTP request header");
        require(!equalAscii(name, "Host") && !equalAscii(name, "Content-Length")
                && !equalAscii(name, "Transfer-Encoding") && !equalAscii(name, "TE") && !equalAscii(name, "Connection")
                && !equalAscii(name, "Proxy-Connection") && !equalAscii(name, "Expect")
                && !equalAscii(name, "Accept-Encoding"),
                "Unsupported HTTP request header");
        result += widen(name) + L": " + widen(value) + L"\r\n";
    }
    return result;
}

HttpHeaders responseHeaders(HINTERNET handle)
{
    DWORD size{};
    require(!WinHttpQueryHeaders(handle, WINHTTP_QUERY_RAW_HEADERS_CRLF, nullptr, nullptr, &size, nullptr)
            && GetLastError() == ERROR_INSUFFICIENT_BUFFER && size <= (MaxHttpHeaderBytes + 1) * sizeof(wchar_t),
            "Invalid or oversized HTTP headers");
    std::wstring raw(size / sizeof(wchar_t), L'\0');
    require(WinHttpQueryHeaders(handle, WINHTTP_QUERY_RAW_HEADERS_CRLF, nullptr, raw.data(), &size, nullptr),
            "Could not read HTTP headers");
    raw.resize(size / sizeof(wchar_t));
    std::wstring_view lines(raw);
    auto pos = lines.find(L"\r\n"); // Skip the status line.
    require(pos != lines.npos, "Invalid HTTP status line");
    lines.remove_prefix(pos + 2);
    HttpHeaders headers;
    std::size_t total{};
    while (!lines.empty() && !lines.starts_with(L"\r\n"))
    {
        pos = lines.find(L"\r\n");
        require(pos != lines.npos && headers.size() < MaxHttpResponseHeaders, "Invalid or excessive HTTP headers");
        auto line = lines.substr(0, pos);
        lines.remove_prefix(pos + 2);
        auto colon = line.find(L':');
        require(colon != line.npos && colon != 0, "Invalid HTTP header");
        auto name = line.substr(0, colon);
        auto value = line.substr(colon + 1);
        while (!value.empty() && (value.front() == L' ' || value.front() == L'\t'))
            value.remove_prefix(1);
        total += name.size() + value.size();
        require(total <= MaxHttpHeaderBytes, "HTTP headers exceed size limit");
        require(std::all_of(line.begin(), line.end(), [](wchar_t ch) { return ch <= 255; }),
                "Unsupported HTTP header encoding");
        headers.emplace_back(std::string(name.begin(), name.end()), std::string(value.begin(), value.end()));
    }
    return headers;
}

struct Hop
{
    Internet connection{ nullptr, WinHttpCloseHandle };
    Exchange exchange;
};

// WinHTTP can retain a WebIO event per session that sends traffic. Reuse one
// private session per core, initialized on a worker and held until all hops close.
struct Transport
{
    HINTERNET session()
    {
        std::call_once(init, [this] {
            auto next = std::make_unique<Session>();
            next->open();
            isolate(next->handle.get());
            option(next->handle.get(), WINHTTP_OPTION_DECOMPRESSION, WINHTTP_DECOMPRESSION_FLAG_GZIP);
            owner = std::move(next);
        });
        return owner->handle.get();
    }

    std::once_flag init;
    std::unique_ptr<Session> owner;
};

struct Network
{
    std::vector<std::unique_ptr<Hop>> hops; // Stable callback addresses; children close before the session.

    ~Network()
    {
        // Cancel pending I/O on every hop before waiting for any one closing callback.
        for (auto& hop : hops)
            hop->exchange.handle.reset();
    }
};

struct Work
{
    std::shared_ptr<State> state;
    std::shared_ptr<Transport> transport;
    HttpRequestOptions options;
    Clock::time_point deadline;
    HMODULE module{};

    DWORD remaining() const
    {
        require(WaitForSingleObject(state->cancelled.get(), 0) == WAIT_TIMEOUT, "HTTP request cancelled");
        auto ms = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
        require(ms > 0, "HTTP request timed out");
        return static_cast<DWORD>(ms);
    }

    void await(Exchange& exchange, BOOL started, DWORD expected)
    {
        require(started, "HTTP operation failed");
        HANDLE events[]{ state->cancelled.get(), exchange.complete.get() };
        auto result = WaitForMultipleObjects(2, events, FALSE, remaining());
        require(result != WAIT_TIMEOUT, "HTTP request timed out");
        require(result == WAIT_OBJECT_0 + 1 && exchange.status.load() == expected, "HTTP transport failed");
    }

    void readBody(Exchange& exchange, HttpResponse& response)
    {
        const bool saving = !options.saveTo.empty();
        const auto limit = saving ? MaxHttpDownloadBytes : options.maxResponseBytes;
        auto expected = decodedLength(response.headers);
        if (response.status == 205)
        {
            // WinHTTP can report EOF without exposing a nonempty chunk on a 205.
            for (const auto& field : response.headers)
                require(!equalAscii(field.first, "Transfer-Encoding"), "Cannot verify HTTP 205 transfer framing");
            require(expected.value_or(0) == 0, "Unexpected HTTP 205 response body");
        }
        require(!expected || *expected <= limit, "HTTP response body exceeds size limit");
        std::size_t total = 0;
        for (;;)
        {
            remaining();
            auto room = limit - total;
            auto count = response.status == 205 ? DWORD{1} : static_cast<DWORD>(std::min(room, exchange.buffer.size() - 1) + 1);
            await(exchange, WinHttpReadData(exchange.handle.get(), exchange.buffer.data(), count, nullptr),
                  WINHTTP_CALLBACK_STATUS_READ_COMPLETE);
            auto received = exchange.bytes.load();
            require(response.status != 205 || !received, "Unexpected HTTP 205 response body");
            require(received <= room && received <= count, "HTTP response body exceeds size limit");
            if (!received)
            {
                require(!expected || *expected == total, "Incomplete HTTP response body");
                return;
            }
            total += received;
            require(!expected || total <= *expected, "HTTP body exceeds Content-Length");
            if (response.download)
                require(response.download->write(exchange.buffer.data(), received), "Could not write HTTP download");
            else if (!saving)
                response.body.append(exchange.buffer.data(), received);
        }
    }

    HttpResponse perform(Network& network)
    {
        remaining();
        auto url = checkedReference(widen(options.url));
        auto target = parse(url);
        require(token(options.method) && std::none_of(options.method.begin(), options.method.end(),
                [](char ch) { return ch >= 'a' && ch <= 'z'; }), "WinHTTP requires an uppercase HTTP method");
        require(options.method != "CONNECT", "HTTP tunnels are not supported");
        auto method = widen(options.method);
        auto headers = requestHeaders(options.headers);
        auto session = transport->session();
        for (unsigned redirects = 0;;)
        {
            remaining();
            auto& [connection, exchange] = *network.hops.emplace_back(std::make_unique<Hop>());
            connection.reset(WinHttpConnect(session, target.host.c_str(), target.port, 0));
            require(connection != nullptr, "Could not open HTTP connection");
            exchange.handle.reset(WinHttpOpenRequest(connection.get(), method.c_str(), target.path.c_str(), nullptr,
                nullptr, nullptr, WINHTTP_FLAG_ESCAPE_DISABLE | (target.secure ? WINHTTP_FLAG_SECURE : 0)));
            auto handle = exchange.handle.get();
            require(handle != nullptr, "Could not open HTTP request");
            option(handle, WINHTTP_OPTION_DISABLE_FEATURE, WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION
                   | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_KEEP_ALIVE);
            option(handle, WINHTTP_OPTION_AUTOLOGON_POLICY, WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH);
            option(handle, WINHTTP_OPTION_MAX_RESPONSE_HEADER_SIZE, MaxHttpHeaderBytes);
            // Do not drain a redirect/error body to recycle the connection.
            option(handle, WINHTTP_OPTION_MAX_RESPONSE_DRAIN_SIZE, 0);
            exchange.listen();
            auto length = static_cast<DWORD>(options.body.size());
            remaining();
            await(exchange, WinHttpSendRequest(handle, headers.empty() ? nullptr : headers.data(),
                static_cast<DWORD>(headers.size()), length ? options.body.data() : nullptr, length, length,
                reinterpret_cast<DWORD_PTR>(&exchange)), WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE);
            await(exchange, WinHttpReceiveResponse(handle, nullptr), WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE);

            DWORD status{}, size = sizeof(status);
            require(WinHttpQueryHeaders(handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr,
                                        &status, &size, nullptr), "Could not read HTTP status");
            HttpResponse response{ static_cast<int>(status), responseHeaders(handle), {}, {}, {} };
            if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)
            {
                const std::string* location = nullptr;
                for (auto& [name, value] : response.headers)
                    if (equalAscii(name, "Location"))
                    {
                        require(!location, "Ambiguous HTTP redirect");
                        location = &value;
                    }
                if (location)
                {
                    require(redirects++ < options.maxRedirects, "HTTP redirect limit exceeded");
                    require(status == 307 || status == 308 || method == L"GET" || method == L"HEAD",
                            "HTTP redirect would change the request method");
                    url = resolve(url, *location);
                    auto next = parse(url);
                    require(target.secure == next.secure && target.port == next.port
                            && CompareStringOrdinal(target.host.c_str(), -1, next.host.c_str(), -1, TRUE) == CSTR_EQUAL,
                            "Cross-origin HTTP redirect refused");
                    target = std::move(next);
                    // Stop the unread redirect body now; network.hops keeps the context
                    // alive through HANDLE_CLOSING without waiting before the next hop.
                    exchange.handle.reset();
                    continue;
                }
            }

            if (!options.saveTo.empty())
            {
                if (status < 200 || status >= 300)
                {
                    remaining();
                    return response;
                }
                remaining();
                response.download = HttpDownload::create(options.saveTo);
                require(response.download != nullptr, "Could not create HTTP download");
            }
            if (method != L"HEAD" && !(status >= 100 && status < 200) && status != 204 && status != 304)
                readBody(exchange, response);
            if (response.download)
            {
                remaining();
                require(response.download->finish(), "Could not finish HTTP download");
            }
            remaining();
            return response;
        }
    }

    static void CALLBACK run(PTP_CALLBACK_INSTANCE instance, void* context) noexcept
    {
        CallbackMayRunLong(instance);
        {
            std::unique_ptr<Work> work(static_cast<Work*>(context));
            FreeLibraryWhenCallbackReturns(instance, work->module);
            Network network;
            try { work->state->response = work->perform(network); }
            catch (Failure e)
            {
                try { work->state->response.error.assign(e.message.substr(0, work->options.maxResponseBytes)); }
                catch (...) {} // Keep the preallocated fallback.
            }
            catch (...) {}
            // Never make delivery (or a redirect) depend on native close notifications.
            work->state->ready.store(true, std::memory_order_release);
        }
        --workers;
    }
};

std::unique_ptr<HttpRequest> start(const std::shared_ptr<Transport>& transport, const HttpRequestOptions& options) noexcept
{
    if (!options.maxResponseBytes || options.maxRedirects > MaxRedirects
        || options.timeout.count() <= 0 || options.timeout.count() >= INFINITE
        || options.body.size() > std::numeric_limits<DWORD>::max())
        return {};
    if (workers.fetch_add(1) < MaxWorkers)
    {
        try
        {
            auto state = std::make_shared<State>();
            state->response.error = std::string_view("HTTP request failed").substr(0, options.maxResponseBytes);
            auto request = std::make_unique<Request>(state);
            auto work = std::make_unique<Work>(Work{ state, transport, options, Clock::now() + options.timeout });
            if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                    reinterpret_cast<LPCWSTR>(&workers), &work->module))
            {
                auto raw = work.release();
                if (TrySubmitThreadpoolCallback(Work::run, raw, nullptr))
                    return request;
                work.reset(raw);
                FreeLibrary(work->module);
            }
        }
        catch (...) {}
    }
    --workers;
    return {};
}
}

HttpRequestHandler CreateScriptHttpRequestHandler()
{
    return [transport = std::make_shared<Transport>()](const HttpRequestOptions& options) {
        return start(transport, options);
    };
}
}

// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace celestia::scripts
{

using HttpHeaders = std::vector<std::pair<std::string, std::string>>;
// Bound each exposed response header block before copying fields into the adapter,
// including duplicates. Apply parser limits where configurable; platform-owned
// parsers may allocate or coalesce fields before exposing them to the backend.
inline constexpr std::size_t MaxHttpHeaderBytes = 64 * 1024;
inline constexpr std::size_t MaxHttpResponseHeaders = 256;
inline constexpr std::size_t MaxHttpDownloadBytes = 64 * 1024 * 1024;
class HttpDownload;

struct HttpRequestOptions
{
    std::string url;
    std::string method{ "GET" };
    HttpHeaders headers;
    std::string body;
    std::chrono::milliseconds timeout{ 15000 };
    std::size_t maxResponseBytes{ 1024 * 1024 }; // Body and error text combined.
    unsigned int maxRedirects{ 5 };
    std::string saveTo; // Absolute UTF-8 destination; empty for an in-memory response.
};

struct HttpResponse
{
    int status{ 0 };
    HttpHeaders headers;
    std::string body;
    // Empty for delivered HTTP responses, including 4xx/5xx. A transport may fail
    // an authentication challenge if delivering it would risk replaying the request.
    std::string error;
    // For saveTo only: a finished but unpublished file on HTTP success.
    // Discard non-2xx bodies in file mode. Only the scripting thread commits.
    std::shared_ptr<HttpDownload> download{};
};

// All methods run on the scripting thread and must not block, throw, or call Lua.
// A response is returned at most once. Cancellation is idempotent and suppresses
// delivery; destruction must release the request without waiting for network I/O.
class HttpRequest
{
public:
    virtual ~HttpRequest() = default;
    virtual std::optional<HttpResponse> takeResponse() = 0;
    virtual void cancel() = 0;
};

// The handler is also nonblocking and must not throw or call Lua. Copy any options
// needed after returning; return nullptr if a request cannot be started. Backends
// must check the transport's parsed URL before sending the initial request or
// following a redirect: require HTTP(S), a nonempty host, and no userinfo.
// On an origin change (scheme, host, or effective port), strip all caller-supplied
// headers before following, or reject the redirect.
// Reject HTTPS downgrades, enforce limits during I/O, verify HTTPS certificates
// and hostnames, and isolate credentials and cookies from other activity. Unsupported
// methods or options must fail explicitly, never silently change the operation.
using HttpRequestHandler = std::function<std::unique_ptr<HttpRequest>(const HttpRequestOptions &)>;

} // namespace celestia::scripts

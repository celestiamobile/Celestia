// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <celscript/common/httprequest.h>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace celestia::engine
{

bool IsHttpTextureSource(std::string_view source);
bool IsValidHttpTextureUrl(std::string_view url);

struct RemoteTextureOptions
{
    std::filesystem::path     cacheDirectory; // Absolute, dedicated to this cache.
    std::size_t               diskBudgetBytes{ 512 * 1024 * 1024 };
    std::size_t               maxDownloadBytes{ 64 * 1024 * 1024 };
    unsigned int              maxConcurrentRequests{ 4 };
    unsigned int              maxRequestsPerHost{ 2 };
    unsigned int              maxPendingRequests{ 256 };
    std::chrono::milliseconds timeout{ 15000 };
    bool                      offline{ false };
    bool                      allowStaleOnError{ true };
};

struct RemoteTextureFile
{
    RemoteTextureFile()                                        = default;
    RemoteTextureFile(const RemoteTextureFile &)               = delete;
    RemoteTextureFile    &operator=(const RemoteTextureFile &) = delete;
    std::filesystem::path path;
    bool                  temporary{ false };
    ~RemoteTextureFile();
};

// request() is safe on render/decode threads. tick(), setHandler(), and
// destruction belong to the HTTP handler's owner (scripting) thread.
// Disk I/O and validation run on a separate worker, never on a decode worker.
class RemoteTextureCache
{
public:
    using File = RemoteTextureFile;

    enum class Kind
    {
        Texture,
        Tile
    };
    enum class Status
    {
        Pending,
        Ready,
        Failed
    };
    struct Result
    {
        Status                      status{ Status::Pending };
        std::shared_ptr<const File> file;
        std::string                 error;
        bool                        retryable{ false };
    };

    explicit RemoteTextureCache(RemoteTextureOptions);
    ~RemoteTextureCache();
    RemoteTextureCache(const RemoteTextureCache &)            = delete;
    RemoteTextureCache &operator=(const RemoteTextureCache &) = delete;

    void setHandler(scripts::HttpRequestHandler);
    // Lower priorities run first; use coarse VT levels before refinements.
    Result request(std::string_view url, unsigned int priority = 0, Kind kind = Kind::Texture);
    // Called on a decode worker after a failed read.
    bool invalidateIfMissing(const std::shared_ptr<const File> &);
    void tick();
    void shutdown(); // Owner-thread cancellation and I/O join; idempotent.
    void trim();     // Schedule disk-budget enforcement; active file leases are pinned.

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace celestia::engine

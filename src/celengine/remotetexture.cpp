// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "remotetexture.h"

#include "resourcesystem.h"
#include "virtualtex.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <boost/uuid/name_generator_sha1.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <cctype>
#include <celimage/image.h>
#include <celscript/common/httpdownload.h>
#include <celutil/filetype.h>
#include <celutil/fsutils.h>
#include <celutil/logger.h>
#include <celutil/stringutils.h>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <fmt/format.h>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <mutex>
#include <optional>
#include <sstream>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace celestia::engine
{
namespace
{
using Clock     = std::chrono::steady_clock;
using WallClock = std::chrono::system_clock;

std::string_view
trim(std::string_view s)
{
    const auto first = s.find_first_not_of(" \t\"");
    return first == s.npos ? std::string_view{} :
                             s.substr(first, s.find_last_not_of(" \t\"") - first + 1);
}

bool
equal(std::string_view a, std::string_view b)
{
    return compareIgnoringCase(a, b) == 0;
}

std::int64_t
secondsNow()
{
    return std::chrono::duration_cast<std::chrono::seconds>(WallClock::now().time_since_epoch())
        .count();
}

struct Metadata
{
    std::string    url, etag, modified, suffix, filename;
    std::uintmax_t size{ 0 };
    std::int64_t   expires{ 0 };
    std::int64_t   maxAge{ -1 };
    std::int64_t   expiresHeader{ 0 };
    bool           revalidate{ false };
    bool           noCache{ false };
    bool           noStore{ false };
};

std::optional<std::int64_t>
httpDate(const std::string &value)
{
    std::tm            time{};
    std::istringstream input(value);
    input.imbue(std::locale::classic());
    input >> std::get_time(&time, "%a, %d %b %Y %H:%M:%S GMT");
    const std::chrono::year_month_day day{
        std::chrono::year{ time.tm_year + 1900 },
        std::chrono::month{ static_cast<unsigned int>(time.tm_mon + 1) },
        std::chrono::day{ static_cast<unsigned int>(time.tm_mday) },
    };
    if (!input || !day.ok() || time.tm_hour > 23 || time.tm_min > 59 || time.tm_sec > 60)
        return std::nullopt;
    return std::chrono::duration_cast<std::chrono::seconds>(
               (std::chrono::sys_days(day) + std::chrono::hours(time.tm_hour)
                + std::chrono::minutes(time.tm_min) + std::chrono::seconds(time.tm_sec))
                   .time_since_epoch())
        .count();
}

Metadata
responseMetadata(const scripts::HttpResponse &response, Metadata old)
{
    std::int64_t                age = 0;
    std::optional<std::int64_t> date;
    if (std::any_of(
            response.headers.begin(),
            response.headers.end(),
            [](const auto &field) { return equal(field.first, "cache-control"); }))
    {
        old.maxAge  = -1;
        old.noCache = old.revalidate = old.noStore = false;
    }
    for (const auto &[name, value] : response.headers)
    {
        if (equal(name, "etag"))
            old.etag = value;
        else if (equal(name, "last-modified"))
            old.modified = value;
        else if (equal(name, "vary") && !trim(value).empty())
            old.noStore = true; // No request-header variants in this cache.
        else if (equal(name, "date"))
            date = httpDate(value);
        else if (equal(name, "expires"))
            old.expiresHeader = httpDate(value).value_or(0);
        else if (equal(name, "age"))
        {
            auto text = trim(value);
            std::from_chars(text.data(), text.data() + text.size(), age);
        }
        else if (equal(name, "cache-control"))
        {
            std::string_view remaining(value);
            while (!remaining.empty())
            {
                auto       comma     = remaining.find(',');
                auto       directive = trim(remaining.substr(0, comma));
                const auto eq        = directive.find('=');
                auto       key       = trim(directive.substr(0, eq));
                if (equal(key, "no-store"))
                    old.noStore = true;
                else if (equal(key, "no-cache"))
                    old.noCache = old.revalidate = true;
                else if (equal(key, "must-revalidate"))
                    old.revalidate = true;
                else if (equal(key, "max-age") && eq != directive.npos)
                {
                    auto         text   = trim(directive.substr(eq + 1));
                    std::int64_t parsed = 0;
                    auto result = std::from_chars(text.data(), text.data() + text.size(), parsed);
                    if (result.ec == std::errc{} && result.ptr == text.data() + text.size())
                        old.maxAge = std::clamp<std::int64_t>(parsed, 0, 31536000);
                }
                if (comma == remaining.npos)
                    break;
                remaining.remove_prefix(comma + 1);
            }
        }
    }
    const auto now = secondsNow();
    const auto freshness
        = old.maxAge >= 0 ?
              old.maxAge :
              std::clamp<std::int64_t>(old.expiresHeader - date.value_or(now), 0, 31536000);
    if (date)
        age = std::max(age, now - *date);
    old.expires = now + std::max<std::int64_t>(0, freshness - std::max<std::int64_t>(0, age));
    if (old.noCache)
        old.expires = 0;
    return old;
}

std::string
cacheKey(const std::string &url)
{
    return boost::uuids::to_string(boost::uuids::name_generator_sha1(boost::uuids::ns::url())(url));
}

std::string
extension(const std::string &url)
{
    const auto end  = url.find_first_of("?#");
    auto       path = util::U8Path(std::string_view(url).substr(0, end));
    const auto type = DetermineFileType(path);
    switch (type)
    {
    case ContentType::PNG:
        return ".png";
    case ContentType::JPEG:
        return ".jpg";
    case ContentType::BMP:
        return ".bmp";
    case ContentType::DDS:
        return ".dds";
    case ContentType::DXT5NormalMap:
        return ".dxt5nm";
    case ContentType::CelestiaTexture:
        return ".ctx";
#ifdef USE_LIBAVIF
    case ContentType::AVIF:
        return ".avif";
#endif
    default:
        return {};
    }
}

std::string
sniffExtension(const std::filesystem::path &path)
{
    std::ifstream        in(path, std::ios::binary);
    std::array<char, 64> bytes{};
    in.read(bytes.data(), bytes.size());
    const std::string_view header(bytes.data(), static_cast<std::size_t>(in.gcount()));
    if (header.starts_with("\x89PNG\r\n\x1a\n"))
        return ".png";
    if (header.starts_with("\xff\xd8\xff"))
        return ".jpg";
    if (header.starts_with("BM"))
        return ".bmp";
    if (header.starts_with("DDS "))
        return ".dds";
#ifdef USE_LIBAVIF
    if (header.size() >= 12 && header.substr(4, 4) == "ftyp"
        && (header.substr(8, 4) == "avif" || header.substr(8, 4) == "avis"))
        return ".avif";
#endif
    if (trim(header).starts_with("VirtualTexture"))
        return ".ctx";
    return {};
}

std::string
hostKey(const std::string &url)
{
    const auto start     = url.find("://") + 3;
    auto       authority = url.substr(start, url.find_first_of("/?#", start) - start);
    auto       port      = authority.starts_with("[") ? authority.find(']') : authority.find(':');
    if (port != std::string::npos)
        authority.resize(port + (authority.starts_with("[") ? 1 : 0));
    std::transform(
        authority.begin(),
        authority.end(),
        authority.begin(),
        [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return authority;
}

bool
readMetadata(const std::filesystem::path &path, Metadata &meta)
{
    std::error_code ec;
    if (std::filesystem::file_size(path, ec) > 32768 || ec)
        return false;
    std::ifstream in(path);
    int           version = 0;
    return static_cast<bool>(
               in >> version >> std::quoted(meta.url) >> std::quoted(meta.etag)
               >> std::quoted(meta.modified) >> meta.expires >> meta.revalidate
               >> std::quoted(meta.suffix) >> std::quoted(meta.filename) >> meta.maxAge
               >> meta.noCache >> meta.expiresHeader >> meta.size)
           && version == 4 && !meta.suffix.empty()
           && extension("file" + meta.suffix) == meta.suffix;
}

bool
writeMetadata(const std::filesystem::path &path, const Metadata &meta)
{
    // HttpDownload also provides exclusive temporary creation and atomic publication.
    auto download = scripts::HttpDownload::create(util::PathToString(path));
    if (!download)
        return false;
    std::ostringstream text;
    text << "4\n"
         << std::quoted(meta.url) << '\n'
         << std::quoted(meta.etag) << '\n'
         << std::quoted(meta.modified) << '\n'
         << meta.expires << ' ' << meta.revalidate << '\n'
         << std::quoted(meta.suffix) << '\n'
         << std::quoted(meta.filename) << '\n'
         << meta.maxAge << ' ' << meta.noCache << ' ' << meta.expiresHeader << ' ' << meta.size
         << '\n';
    const auto data = text.str();
    return download->write(data.data(), data.size()) && download->finish() && download->commit();
}

bool
validateFile(const std::filesystem::path &path, RemoteTextureCache::Kind kind)
{
    if (DetermineFileType(path) == ContentType::CelestiaTexture)
    {
        std::error_code ec;
        if (kind == RemoteTextureCache::Kind::Tile
            || std::filesystem::file_size(path, ec) > 1024 * 1024 || ec)
            return false;
        return ValidateRemoteVirtualTexture(path);
    }
    auto image = Image::load(path);
    if (!image || !image->isValid())
        return false;
    return kind != RemoteTextureCache::Kind::Tile
           || (std::has_single_bit(static_cast<unsigned int>(image->getWidth()))
               && std::has_single_bit(static_cast<unsigned int>(image->getHeight())));
}

void
removeFile(const std::filesystem::path &path)
{
    std::error_code ec;
    std::filesystem::remove(path, ec);
    if (ec)
    {
        if (auto *logger = util::GetLogger())
            logger->warn("Cannot remove texture cache file: {}\n", ec.message());
        else
            std::fprintf(stderr, "Cannot remove texture cache file: %s\n", ec.message().c_str());
    }
}
} // namespace

bool
IsHttpTextureSource(std::string_view source)
{
    return (source.size() >= 7 && equal(source.substr(0, 7), "http://"))
           || (source.size() >= 8 && equal(source.substr(0, 8), "https://"));
}

bool
IsValidHttpTextureUrl(std::string_view url)
{
    if (!IsHttpTextureSource(url) || url.size() > 8192)
        return false;
    const auto start     = url.find("://") + 3;
    const auto authority = url.substr(start, url.find_first_of("/?#", start) - start);
    return !authority.empty() && authority.find('@') == authority.npos
           && std::none_of(
               url.begin(),
               url.end(),
               [](unsigned char ch) { return ch <= 32 || ch == 127 || ch == '\\'; });
}

RemoteTextureFile::~RemoteTextureFile()
{
    if (temporary)
        removeFile(path);
}

class RemoteTextureCache::Impl
{
public:
    enum class Stage
    {
        Checking,
        Waiting,
        Downloading,
        Validating,
        Ready,
        Failed
    };
    struct Entry
    {
        std::string                           url, suffix, key, host;
        std::string                           destination;
        Kind                                  kind;
        Stage                                 stage{ Stage::Checking };
        Metadata                              meta;
        std::shared_ptr<File>                 file;
        std::string                           error;
        bool                                  delivered{ false };
        unsigned int                          priority{ 0 }, failures{ 0 };
        Clock::time_point                     retry{}, touched{ Clock::now() }, deadline{};
        std::unique_ptr<scripts::HttpRequest> request;

        void scheduleRetry()
        {
            retry = Clock::now()
                    + std::chrono::seconds(std::min(300u, 1u << std::min(failures++, 9u)));
        }
    };
    struct Shared
    {
        std::mutex                                              mutex;
        std::unordered_map<std::string, std::shared_ptr<Entry>> entries;
        RemoteTextureOptions                                    options;
        std::string                                             diskError;
        bool                                                    stopped{ false };
    };

    explicit Impl(RemoteTextureOptions options) : shared(std::make_shared<Shared>())
    {
        shared->options = std::move(options);
        io.submit(
            [s = shared]()
            {
                std::error_code ec;
                if (!s->options.cacheDirectory.is_absolute() || s->options.maxDownloadBytes == 0
                    || s->options.maxDownloadBytes > scripts::MaxHttpDownloadBytes
                    || s->options.maxConcurrentRequests == 0 || s->options.maxRequestsPerHost == 0
                    || s->options.maxPendingRequests == 0 || s->options.timeout.count() <= 0)
                    ec = std::make_error_code(std::errc::invalid_argument);
                else
                    std::filesystem::create_directories(s->options.cacheDirectory, ec);
                if (ec)
                {
                    std::scoped_lock lock(s->mutex);
                    s->diskError = "Cannot open remote texture cache: " + ec.message();
                    util::GetLogger()->error("{}\n", s->diskError);
                }
                else
                {
                    for (std::filesystem::directory_iterator it(s->options.cacheDirectory, ec), end;
                         !ec && it != end;
                         it.increment(ec))
                    {
                        const auto name = util::PathToString(it->path().filename());
                        if (name.starts_with("pending-") || name.starts_with(".cel-")
                            || name.starts_with("_cel-"))
                            removeFile(it->path());
                    }
                    if (ec)
                        util::GetLogger()->warn(
                            "Cannot clean texture cache staging files: {}\n",
                            ec.message());
                }
            });
    }

    ~Impl()
    {
        stop();
    }

    void stop()
    {
        std::vector<std::shared_ptr<Entry>> entries;
        {
            std::scoped_lock lock(shared->mutex);
            if (std::exchange(shared->stopped, true))
                return;
            for (const auto &[url, entry] : shared->entries) entries.push_back(entry);
        }
        for (const auto &entry : entries)
        {
            if (entry->request)
            {
                entry->request->cancel();
                entry->request.reset();
            }
        }
        io.shutdown();
        std::scoped_lock lock(shared->mutex);
        shared->entries.clear();
    }

    void fail(const std::shared_ptr<Entry> &e, std::string error)
    {
        e->request.reset();
        e->error = std::move(error);
        e->scheduleRetry();
        e->stage = Stage::Failed;
        util::GetLogger()->warn("Remote texture request failed: {}\n", e->error);
        if (e->file && shared->options.allowStaleOnError && !e->meta.revalidate)
            e->stage = Stage::Ready;
    }

    void check(const std::shared_ptr<Entry> &e)
    {
        io.submit(
            [s = shared, e]()
            {
                // Initialization runs first on this worker, even for early requests.
                if (!s->diskError.empty())
                    return;
                if (s->options.diskBudgetBytes == 0)
                {
                    std::scoped_lock lock(s->mutex);
                    e->stage = Stage::Waiting;
                    return;
                }
                auto            file = std::make_shared<File>();
                Metadata        meta;
                std::error_code ec;
                const bool      metadataValid
                    = readMetadata(s->options.cacheDirectory / (e->key + ".meta"), meta)
                      && meta.url == e->url && (e->suffix.empty() || e->suffix == meta.suffix)
                      && meta.filename.starts_with(e->key + "-")
                      && util::U8FileName(meta.filename).has_value()
                      && util::U8Path(meta.filename).extension() == meta.suffix;
                file->path = s->options.cacheDirectory
                             / util::U8Path(metadataValid ? meta.filename : "invalid");
                // Immutable payloads were decoded before publication. Don't decode them
                // again on the single disk worker before handing them to the decoder.
                const bool exists
                    = metadataValid && meta.size > 0 && meta.size <= s->options.maxDownloadBytes
                      && std::filesystem::is_regular_file(file->path, ec)
                      && std::filesystem::file_size(file->path, ec) == meta.size && !ec;
                if (exists)
                    std::filesystem::last_write_time(
                        file->path,
                        std::filesystem::file_time_type::clock::now(),
                        ec);
                std::scoped_lock lock(s->mutex);
                e->meta     = exists ? std::move(meta) : Metadata{};
                e->meta.url = e->url;
                if (exists)
                {
                    e->file   = std::move(file);
                    e->suffix = e->meta.suffix;
                }
                e->stage = exists && e->meta.expires > secondsNow() ? Stage::Ready : Stage::Waiting;
            });
    }

    void publish(const std::shared_ptr<Entry> &e, scripts::HttpResponse response)
    {
        e->stage = Stage::Validating;
        io.submit(
            [s = shared, e, response = std::move(response)]() mutable
            {
                Metadata initial;
                initial.url     = e->url;
                initial.size    = response.download->size();
                auto meta       = responseMetadata(response, std::move(initial));
                auto file       = std::make_shared<File>();
                file->path      = util::U8Path(response.download->destination());
                file->temporary = true;
                std::string error;
                auto        suffix = extension(e->url);
                if (suffix.empty())
                    suffix = sniffExtension(file->path);
                meta.suffix = suffix;
                if (!suffix.empty() && file->path.extension() != suffix)
                {
                    auto typedPath = file->path;
                    typedPath.replace_extension(suffix);
                    std::error_code ec;
                    std::filesystem::rename(file->path, typedPath, ec);
                    if (ec)
                        error = "Cannot name downloaded texture: " + ec.message();
                    else
                        file->path = std::move(typedPath);
                }
                meta.filename = e->key + "-"
                                + boost::uuids::to_string(boost::uuids::random_generator()())
                                + suffix;
                const auto destination = s->options.cacheDirectory / meta.filename;
                if (error.empty() && (suffix.empty() || !validateFile(file->path, e->kind)))
                    error = "Downloaded texture is invalid";
                if (error.empty() && !meta.noStore && s->options.diskBudgetBytes != 0)
                {
                    std::error_code ec;
                    std::filesystem::rename(file->path, destination, ec);
                    if (ec)
                        error = "Cannot publish cached texture: " + ec.message();
                    else
                    {
                        file->path = destination;
                        if (!writeMetadata(s->options.cacheDirectory / (e->key + ".meta"), meta))
                            error = "Cannot publish texture cache metadata";
                        else
                            file->temporary = false;
                    }
                }
                else if (error.empty())
                    removeFile(s->options.cacheDirectory / (e->key + ".meta"));
                // Only retire the previous generation after the new index is committed.
                if (error.empty() && e->file)
                    removeFile(e->file->path);
                if (!error.empty())
                    file.reset();
                std::scoped_lock lock(s->mutex);
                if (error.empty())
                {
                    e->file     = std::move(file);
                    e->meta     = std::move(meta);
                    e->suffix   = std::move(suffix);
                    e->stage    = Stage::Ready;
                    e->failures = 0;
                    e->error.clear();
                    e->delivered = false;
                }
                else
                {
                    e->error     = error;
                    e->stage     = e->file && s->options.allowStaleOnError && !e->meta.revalidate ?
                                       Stage::Ready :
                                       Stage::Failed;
                    e->delivered = false;
                    e->scheduleRetry();
                    util::GetLogger()->error("{}\n", error);
                }
            });
    }

    void releaseTemporary(Entry &e)
    {
        // Let the I/O worker unlink the file instead of doing it under the cache lock.
        io.submit([file = std::move(e.file)]() mutable { file.reset(); });
    }

    void prune()
    {
        io.submit(
            [s = shared]()
            {
                if (!s->diskError.empty())
                    return;
                struct DiskFile
                {
                    std::filesystem::path           path;
                    std::filesystem::file_time_type time;
                    std::uintmax_t                  size;
                };
                std::vector<DiskFile> files;
                std::uintmax_t        total = 0;
                std::error_code       ec;
                for (std::filesystem::directory_iterator it(s->options.cacheDirectory, ec), end;
                     !ec && it != end;
                     it.increment(ec))
                {
                    auto name = util::PathToString(it->path().filename());
                    if (name.size() < 40 || name[8] != '-' || name[13] != '-' || name[18] != '-'
                        || name[23] != '-' || name[36] != '-' || it->path().extension() == ".meta"
                        || !it->is_regular_file(ec))
                        continue;
                    auto size = it->file_size(ec);
                    auto time = it->last_write_time(ec);
                    if (ec)
                        break;
                    total += size;
                    files.push_back({ it->path(), time, size });
                }
                std::sort(
                    files.begin(),
                    files.end(),
                    [](const auto &a, const auto &b) { return a.time < b.time; });
                for (const auto &f : files)
                {
                    if (total <= s->options.diskBudgetBytes)
                        break;
                    const auto key = util::PathToString(f.path.filename()).substr(0, 36);
                    {
                        // A new lookup queues behind this eviction on the single I/O worker.
                        std::scoped_lock lock(s->mutex);
                        auto             it = std::find_if(
                            s->entries.begin(),
                            s->entries.end(),
                            [&](const auto &pair) { return pair.second->key == key; });
                        if (it != s->entries.end())
                        {
                            const auto &e = it->second;
                            if (e->stage == Stage::Checking)
                                continue;
                            if (e->file && e->file->path == f.path)
                            {
                                if (e->stage != Stage::Ready || !e->delivered
                                    || e->file.use_count() > 1)
                                    continue;
                                s->entries.erase(it);
                            }
                        }
                    }
                    if (std::filesystem::remove(f.path, ec))
                    {
                        total -= f.size;
                        auto     metaPath = s->options.cacheDirectory / (key + ".meta");
                        Metadata meta;
                        if (readMetadata(metaPath, meta)
                            && util::U8Path(meta.filename) == f.path.filename())
                            std::filesystem::remove(metaPath, ec);
                    }
                }
                if (ec)
                    util::GetLogger()->warn("Texture cache eviction failed: {}\n", ec.message());
            });
    }

    std::shared_ptr<Shared>     shared;
    ResourceSystem              io{ 1 };
    scripts::HttpRequestHandler handler;
    Clock::time_point           nextPrune{};
    bool                        ticking{ false };
};

RemoteTextureCache::RemoteTextureCache(RemoteTextureOptions options) :
    m_impl(std::make_unique<Impl>(std::move(options)))
{
}
RemoteTextureCache::~RemoteTextureCache() = default;

void
RemoteTextureCache::setHandler(scripts::HttpRequestHandler handler)
{
    m_impl->handler = std::move(handler);
}

RemoteTextureCache::Result
RemoteTextureCache::request(std::string_view source, unsigned int priority, Kind kind)
{
    auto       &impl = *m_impl;
    std::string url(source.substr(0, source.find('#')));
    if (!IsValidHttpTextureUrl(url))
        return { Status::Failed,
                 {},
                 "Texture URL must be HTTP(S), without credentials or invalid characters" };
    std::scoped_lock lock(impl.shared->mutex);
    auto            &s = *impl.shared;
    if (!s.diskError.empty())
        return { Status::Failed, {}, s.diskError };
    if (s.stopped)
        return { Status::Failed, {}, "Remote texture cache has stopped" };
    auto queueFull = [&]
    {
        return std::count_if(
                   s.entries.begin(),
                   s.entries.end(),
                   [](const auto &pair)
                   {
                       return pair.second->stage != Impl::Stage::Ready
                              && pair.second->stage != Impl::Stage::Failed;
                   })
               >= s.options.maxPendingRequests;
    };
    // An ordinary texture at the same URL may legitimately have non-power-of-two dimensions.
    auto identity = kind == Kind::Tile ? "tile:" + url : url;
    auto it       = s.entries.find(identity);
    if (it == s.entries.end())
    {
        if (queueFull())
            return { Status::Pending, {}, {} };
        auto e      = std::make_shared<Impl::Entry>();
        e->url      = url;
        e->host     = hostKey(url);
        e->kind     = kind;
        e->key      = cacheKey(identity);
        e->suffix   = extension(url);
        e->priority = priority;
        it          = s.entries.emplace(std::move(identity), e).first;
        impl.check(e);
    }
    auto &e    = *it->second;
    e.touched  = Clock::now();
    e.priority = std::min(e.priority, priority);
    if (e.stage == Impl::Stage::Ready)
    {
        const bool expired
            = e.error.empty() ? e.meta.expires <= secondsNow() : e.retry <= Clock::now();
        if (e.delivered && e.file.use_count() == 1 && (e.file->temporary || expired))
        {
            if (queueFull())
                return {};
            if (e.file->temporary)
            {
                impl.releaseTemporary(e);
                e.meta = {};
            }
            e.stage = Impl::Stage::Waiting;
        }
        else
        {
            e.delivered = true;
            return { Status::Ready, e.file, {} };
        }
    }
    if (e.stage == Impl::Stage::Failed)
    {
        if (e.retry <= Clock::now())
        {
            if (queueFull())
                return {};
            e.stage = Impl::Stage::Waiting;
        }
        else
            return { Status::Failed, {}, e.error, true };
    }
    return {};
}

bool
RemoteTextureCache::invalidateIfMissing(const std::shared_ptr<const File> &file)
{
    std::error_code ec;
    if (!file || std::filesystem::exists(file->path, ec) || ec)
        return false;

    auto            &s = *m_impl->shared;
    std::scoped_lock lock(s.mutex);
    // Other decoders may already have requested a replacement for this generation.
    std::erase_if(s.entries, [&](const auto &pair) { return pair.second->file == file; });
    return true;
}

void
RemoteTextureCache::tick()
{
    auto &impl = *m_impl;
    if (std::exchange(impl.ticking, true))
        return;
    struct ResetFlag
    {
        bool &flag;
        ~ResetFlag()
        {
            flag = false;
        }
    } reset{ impl.ticking };
    auto                                      s = impl.shared;
    std::vector<std::shared_ptr<Impl::Entry>> entries;
    {
        std::scoped_lock lock(s->mutex);
        if (s->stopped)
            return;
        const auto now = Clock::now();
        for (auto it = s->entries.begin(); it != s->entries.end();)
        {
            const auto &e = it->second;
            // Visible tiles refresh touched every frame. Drop obsolete work before starting HTTP.
            if (e->stage == Impl::Stage::Waiting && now - e->touched > std::chrono::seconds(3))
                it = s->entries.erase(it);
            else if (
                (e->stage == Impl::Stage::Ready || e->stage == Impl::Stage::Failed)
                && (!e->file || e->file.use_count() == 1)
                && (now - e->touched > std::chrono::seconds(30)
                    || (e->file && e->file->temporary && e->delivered)))
            {
                if (e->file && e->file->temporary)
                    impl.releaseTemporary(*e);
                it = s->entries.erase(it);
            }
            else
            {
                entries.push_back(e);
                ++it;
            }
        }
    }
    unsigned int                                  active = 0;
    std::unordered_map<std::string, unsigned int> perHost;
    {
        std::scoped_lock lock(s->mutex);
        for (const auto &e : entries)
        {
            if (e->stage == Impl::Stage::Validating)
            {
                ++active;
                ++perHost[e->host];
            }
        }
    }
    for (const auto &e : entries)
    {
        // Never hold the cache lock while calling an embedder's transport.
        if (!e->request)
            continue;
        auto request  = std::move(e->request);
        auto response = request->takeResponse();
        if (!response && Clock::now() >= e->deadline)
        {
            request->cancel();
            response.emplace();
            response->error = "HTTP texture request timed out";
        }
        if (!response)
        {
            {
                std::scoped_lock lock(s->mutex);
                if (!s->stopped)
                    e->request = std::move(request);
            }
            if (request)
            {
                request->cancel();
                return;
            }
            ++active;
            ++perHost[e->host];
            continue;
        }
        request.reset();
        std::scoped_lock lock(s->mutex);
        if (s->stopped)
            return;
        if (!response->error.empty())
            impl.fail(e, response->error);
        else if (response->status == 304 && e->file)
        {
            auto meta = responseMetadata(*response, e->meta);
            e->stage  = Impl::Stage::Validating;
            ++active;
            ++perHost[e->host];
            impl.io.submit(
                [s, e, meta = std::move(meta)]() mutable
                {
                    auto path = s->options.cacheDirectory / (e->key + ".meta");
                    if (meta.noStore)
                    {
                        std::error_code ec;
                        std::filesystem::remove(path, ec);
                        if (ec)
                            util::GetLogger()->warn(
                                "Cannot remove texture cache metadata: {}\n",
                                ec.message());
                        e->file->temporary = true;
                    }
                    else if (!writeMetadata(path, meta))
                        util::GetLogger()->warn("Cannot update texture cache metadata\n");
                    std::scoped_lock lock(s->mutex);
                    e->meta      = std::move(meta);
                    e->stage     = Impl::Stage::Ready;
                    e->delivered = false;
                    e->error.clear();
                    e->failures = 0;
                });
        }
        else if (
            response->status != 200 || !response->download
            || response->download->destination() != e->destination
            || response->download->size() > s->options.maxDownloadBytes
            || !response->download->ready() || !response->download->commit())
            impl.fail(e, fmt::format("Unusable HTTP texture response ({})", response->status));
        else
        {
            impl.publish(e, std::move(*response));
            ++active;
            ++perHost[e->host];
        }
    }
    {
        std::scoped_lock lock(s->mutex);
        std::stable_sort(
            entries.begin(),
            entries.end(),
            [](const auto &a, const auto &b) { return a->priority < b->priority; });
    }
    for (const auto &e : entries)
    {
        scripts::HttpRequestOptions options;
        {
            std::scoped_lock lock(s->mutex);
            if (e->stage != Impl::Stage::Waiting)
                continue;
            if (s->stopped)
                return;
            if (!s->diskError.empty())
            {
                impl.fail(e, s->diskError);
                continue;
            }
            if (s->options.offline || !impl.handler)
            {
                impl.fail(
                    e,
                    s->options.offline ? "Remote texture cache is offline" :
                                         "No texture HTTP handler installed");
                continue;
            }
            if (active >= s->options.maxConcurrentRequests)
                break;
            if (perHost[e->host] >= s->options.maxRequestsPerHost)
                continue;
            options.url              = e->url;
            options.timeout          = s->options.timeout;
            options.maxResponseBytes = 64 * 1024;
            static std::atomic_uint sequence{};
            options.saveTo = util::PathToString(
                s->options.cacheDirectory
                / fmt::format(
                    "pending-{}-{}{}",
                    e->key,
                    sequence.fetch_add(1),
                    e->suffix.empty() ? ".bin" : e->suffix));
            e->destination = options.saveTo;
            if (!e->meta.etag.empty())
                options.headers.emplace_back("If-None-Match", e->meta.etag);
            if (!e->meta.modified.empty())
                options.headers.emplace_back("If-Modified-Since", e->meta.modified);
            e->stage    = Impl::Stage::Downloading;
            e->deadline = Clock::now() + options.timeout;
        }
        auto handler = impl.handler;
        auto request = handler(options);
        if (s->stopped)
        {
            if (request)
                request->cancel();
            return;
        }
        std::scoped_lock lock(s->mutex);
        if (!request)
            impl.fail(e, "Texture HTTP request could not be started");
        else
        {
            e->request = std::move(request);
            ++active;
            ++perHost[e->host];
        }
    }
    if (Clock::now() >= impl.nextPrune)
    {
        impl.nextPrune = Clock::now() + std::chrono::seconds(30);
        impl.prune();
    }
}

void
RemoteTextureCache::trim()
{
    std::scoped_lock lock(m_impl->shared->mutex);
    if (m_impl->shared->stopped)
        return;
    m_impl->prune();
}

void
RemoteTextureCache::shutdown()
{
    m_impl->stop();
}
} // namespace celestia::engine

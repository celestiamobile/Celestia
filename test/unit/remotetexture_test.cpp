#include <algorithm>
#include <celengine/asyncresourcecache.h>
#include <celengine/body.h>
#include <celengine/remotetexture.h>
#include <celengine/selection.h>
#include <celengine/simulation.h>
#include <celengine/surface.h>
#include <celengine/texmanager.h>
#include <celengine/texturetraits.h>
#include <celengine/virtualtex.h>
#include <celestia/celestiacore.h>
#include <celestia/configfile.h>
#include <celimage/image.h>
#include <celscript/common/httpdownload.h>
#include <celutil/fsutils.h>
#include <celutil/logger.h>
#include <chrono>
#include <doctest.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace
{
using namespace celestia::engine;
using namespace celestia::scripts;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

struct Fixture
{
    fs::path    directory;
    std::string png;

    explicit Fixture(int width = 64, const fs::path &root = fs::temp_directory_path())
    {
        std::random_device random;
        directory
            = root / ("celestia-http-" + std::to_string(random()) + "-" + std::to_string(random()));
        REQUIRE(fs::create_directory(directory));
        Image image(PixelFormat::RGBA, width, 64);
        std::fill_n(image.getPixels(), image.getSize(), std::byte{ 127 });
        auto path = directory / "fixture.png";
        REQUIRE(image.save(path, ContentType::PNG));
        std::ifstream in(path, std::ios::binary);
        png.assign(std::istreambuf_iterator<char>(in), {});
        fs::remove(path);
    }

    ~Fixture()
    {
        std::error_code ec;
        fs::remove_all(directory, ec);
    }

    RemoteTextureOptions options(std::size_t budget = 1024 * 1024) const
    {
        RemoteTextureOptions out;
        out.cacheDirectory  = directory;
        out.diskBudgetBytes = budget;
        return out;
    }
};

struct FakeRequest : HttpRequest
{
    HttpResponse response;
    bool        *release{ nullptr };
    bool         delivered{ false };
    int         *canceled{ nullptr };

    std::optional<HttpResponse> takeResponse() override
    {
        if (delivered || (release && !*release))
            return std::nullopt;
        delivered = true;
        return std::move(response);
    }
    void cancel() override
    {
        if (!delivered && canceled)
            ++*canceled;
        delivered = true;
    }
};

struct Backend
{
    std::vector<HttpRequestOptions> requests;
    std::string                     data;
    HttpHeaders headers{ { "Cache-Control", "max-age=3600" }, { "ETag", "\"v1\"" } };
    int         status{ 200 }, canceled{ 0 };
    bool        release{ true };

    HttpRequestHandler handler()
    {
        return [this](const HttpRequestOptions &options)
        {
            requests.push_back(options);
            auto request              = std::make_unique<FakeRequest>();
            request->release          = &release;
            request->canceled         = &canceled;
            request->response.status  = status;
            request->response.headers = headers;
            if (status == 200)
            {
                request->response.download = HttpDownload::create(options.saveTo);
                REQUIRE(request->response.download);
                REQUIRE(request->response.download->write(data.data(), data.size()));
                REQUIRE(request->response.download->finish());
            }
            return request;
        };
    }
};

template<typename Predicate>
bool
waitFor(Predicate predicate)
{
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!predicate())
    {
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

RemoteTextureCache::Result
await(RemoteTextureCache &cache, const std::string &url)
{
    RemoteTextureCache::Result result;
    REQUIRE(waitFor(
        [&]
        {
            result = cache.request(url);
            cache.tick();
            return result.status != RemoteTextureCache::Status::Pending;
        }));
    return result;
}
} // namespace

TEST_CASE("Remote texture sources retain URL identity and texture parameters")
{
    TexturePaths paths;
    const auto   first = paths.getHandle(
        "https://example.test/a//b.png?version=1#fragment",
        "addon",
        TextureFlags::LinearColorspace,
        2.0f);
    const auto same = paths.getHandle(
        "https://example.test/a//b.png?version=1",
        "other",
        TextureFlags::LinearColorspace,
        2.0f);
    const auto different = paths.getHandle("https://example.test/a/b.png?version=1", "addon");
    const auto query     = paths.getHandle("https://example.test/a//b.png?version=2", "addon");
    CHECK(first == same);
    CHECK(first != different);
    CHECK(first != query);
    CHECK(paths.samePath(first, TextureResolution::lores, TextureResolution::hires));
    TextureInfo info;
    REQUIRE(paths.getInfo(first, TextureResolution::hires, info));
    CHECK(info.path.empty());
    CHECK(info.url == "https://example.test/a//b.png?version=1");
    CHECK(info.flags == TextureFlags::LinearColorspace);
    CHECK(info.bumpHeight == 2.0f);
}

TEST_CASE("Remote star texture configuration preserves literal URLs")
{
    Fixture           f;
    const auto        path = f.directory / "test.cfg";
    const std::string url  = "https://example.test/$HOME/star.png";
    std::ofstream(path) << "Configuration { StarTextures { Default \"" << url << "\" } }";
    CelestiaConfig config;
    TexturePaths   paths;
    REQUIRE(ReadCelestiaConfig(path, config, paths));
    TextureInfo info;
    REQUIRE(paths.getInfo(config.starTextures.defaultTex, TextureResolution::medres, info));
    CHECK(info.url == url);
}

TEST_CASE("Remote texture cache deduplicates downloads and reuses fresh disk files offline")
{
    Fixture f;
    Backend backend;
    backend.data          = f.png;
    const std::string url = "https://example.test/map.png?v=1";
    {
        RemoteTextureCache cache(f.options());
        cache.setHandler(backend.handler());
        CHECK(cache.request(url).status == RemoteTextureCache::Status::Pending);
        CHECK(cache.request(url + "#ignored").status == RemoteTextureCache::Status::Pending);
        auto result = await(cache, url);
        REQUIRE(result.status == RemoteTextureCache::Status::Ready);
        CHECK(fs::exists(result.file->path));
        CHECK(backend.requests.size() == 1);
        CHECK(cache.request(url).file == result.file);
        CHECK(!result.file->temporary);
    }
    auto options    = f.options();
    options.offline = true;
    RemoteTextureCache offline(options);
    auto               result = await(offline, url);
    REQUIRE(result.status == RemoteTextureCache::Status::Ready);
    CHECK(fs::exists(result.file->path));
}

TEST_CASE("Remote tile dimension checks do not reject ordinary textures at the same URL")
{
    Fixture f(63);
    Backend backend;
    backend.data           = f.png;
    const std::string  url = "https://example.test/level0/tx_0_0.png";
    RemoteTextureCache cache(f.options());
    cache.setHandler(backend.handler());
    auto ordinary = await(cache, url);
    REQUIRE(ordinary.status == RemoteTextureCache::Status::Ready);

    RemoteTextureCache::Result tile;
    REQUIRE(waitFor(
        [&]
        {
            tile = cache.request(url, 0, RemoteTextureCache::Kind::Tile);
            cache.tick();
            return tile.status != RemoteTextureCache::Status::Pending;
        }));
    CHECK(tile.status == RemoteTextureCache::Status::Failed);
    CHECK(tile.retryable);
    CHECK(cache.request(url).file == ordinary.file);
}

TEST_CASE("Remote texture refresh retires the obsolete payload after publication")
{
    Fixture f;
    Backend backend;
    backend.data    = f.png;
    backend.headers = { { "Cache-Control", "max-age=0" } };
    RemoteTextureCache cache(f.options());
    cache.setHandler(backend.handler());
    const std::string url   = "https://example.test/map.png";
    auto              first = await(cache, url);
    REQUIRE(first.file);
    const auto oldPath = first.file->path;
    first.file.reset();
    auto refreshed = await(cache, url);
    REQUIRE(refreshed.file);
    CHECK(fs::exists(refreshed.file->path));
    CHECK_FALSE(fs::exists(oldPath));
}

TEST_CASE("Remote texture cache revalidates stale entries with validators")
{
    Fixture f;
    Backend backend;
    backend.data          = f.png;
    backend.headers       = { { "Cache-Control", "max-age=0" },
                              { "ETag", "\"v1\"" },
                              { "Last-Modified", "Tue, 01 Dec 2026 00:00:00 GMT" } };
    const std::string url = "https://example.test/map.png";
    {
        RemoteTextureCache cache(f.options());
        cache.setHandler(backend.handler());
        REQUIRE(await(cache, url).status == RemoteTextureCache::Status::Ready);
    }
    backend.status  = 304;
    backend.headers = { { "Cache-Control", "max-age=3600" } };
    {
        RemoteTextureCache cache(f.options());
        cache.setHandler(backend.handler());
        auto result = await(cache, url);
        REQUIRE(result.status == RemoteTextureCache::Status::Ready);
        REQUIRE(backend.requests.size() == 2);
        CHECK(
            backend.requests.back().headers
            == HttpHeaders{ { "If-None-Match", "\"v1\"" },
                            { "If-Modified-Since", "Tue, 01 Dec 2026 00:00:00 GMT" } });
        CHECK(Image::load(result.file->path) != nullptr);
    }
    RemoteTextureCache cache(f.options());
    REQUIRE(await(cache, url).status == RemoteTextureCache::Status::Ready);
    CHECK(backend.requests.size() == 2);
}

TEST_CASE("Remote texture cache handles no-store and disk-disabled downloads with leases")
{
    Fixture f;
    Backend backend;
    backend.data = f.png;
    SUBCASE("no-store")
    {
        backend.headers = { { "Cache-Control", "no-store" } };
    }
    auto options = f.options();
    SUBCASE("zero disk budget")
    {
        options.diskBudgetBytes = 0;
    }
    std::shared_ptr<const RemoteTextureCache::File> lease;
    fs::path                                        path;
    {
        RemoteTextureCache cache(options);
        cache.setHandler(backend.handler());
        auto result = await(cache, "https://example.test/map.png");
        REQUIRE(result.status == RemoteTextureCache::Status::Ready);
        lease = result.file;
        path  = lease->path;
        CHECK(lease->temporary);
        CHECK(fs::exists(path));
    }
    CHECK(fs::exists(path));
    lease.reset();
    CHECK_FALSE(fs::exists(path));
    CHECK(fs::is_empty(f.directory));
}

TEST_CASE("Remote texture cache does not reuse temporary responses after the last lease")
{
    Fixture f;
    Backend backend;
    backend.data = f.png;
    auto options = f.options();
    SUBCASE("no-store before the next tick")
    {
        backend.headers = { { "Cache-Control", "no-store, max-age=3600" } };
    }
    SUBCASE("zero budget with a validator")
    {
        options.diskBudgetBytes = 0;
        backend.headers         = { { "Cache-Control", "max-age=0" }, { "ETag", "\"v1\"" } };
    }
    RemoteTextureCache cache(options);
    cache.setHandler(backend.handler());
    const std::string url = "https://example.test/map.png";
    REQUIRE(await(cache, url).status == RemoteTextureCache::Status::Ready);
    REQUIRE(await(cache, url).status == RemoteTextureCache::Status::Ready);
    REQUIRE(backend.requests.size() == 2);
    CHECK(backend.requests.back().headers.empty());
}

TEST_CASE("Remote texture 304 respects inherited freshness headers")
{
    Fixture f;
    Backend backend;
    backend.data = f.png;
    HttpHeaders update;
    SUBCASE("Expires cannot override inherited max-age")
    {
        backend.headers = { { "Cache-Control", "max-age=0, must-revalidate" } };
        update          = { { "Expires", "Thu, 01 Jan 2099 00:00:00 GMT" } };
    }
    SUBCASE("an inherited absolute deadline does not restart")
    {
        backend.headers = { { "Cache-Control", "must-revalidate" },
                            { "Date", "Sat, 01 Jan 2000 00:00:00 GMT" },
                            { "Expires", "Sat, 01 Jan 2000 01:00:00 GMT" } };
    }
    backend.headers.emplace_back("ETag", "\"v1\"");
    const std::string url = "https://example.test/map.png";
    {
        RemoteTextureCache cache(f.options());
        cache.setHandler(backend.handler());
        REQUIRE(await(cache, url).status == RemoteTextureCache::Status::Ready);
    }
    backend.status  = 304;
    backend.headers = update;
    {
        RemoteTextureCache cache(f.options());
        cache.setHandler(backend.handler());
        REQUIRE(await(cache, url).status == RemoteTextureCache::Status::Ready);
    }
    REQUIRE(backend.requests.size() == 2);
    auto options    = f.options();
    options.offline = true;
    RemoteTextureCache offline(options);
    CHECK(await(offline, url).status == RemoteTextureCache::Status::Failed);
}

TEST_CASE("Remote texture cache handles changed and inherited caching directives on 304")
{
    Fixture f;
    Backend backend;
    backend.data = f.png;
    backend.headers
        = { { "Cache-Control", "max-age=3600" }, { "Age", "3601" }, { "ETag", "\"v1\"" } };
    bool noStore = false;
    SUBCASE("304 inherits freshness")
    {
    }
    SUBCASE("304 can prohibit storage")
    {
        noStore = true;
    }
    const std::string url = "https://example.test/map.png";
    {
        RemoteTextureCache cache(f.options());
        cache.setHandler(backend.handler());
        REQUIRE(await(cache, url).status == RemoteTextureCache::Status::Ready);
    }
    backend.status  = 304;
    backend.headers = noStore ? HttpHeaders{ { "Cache-Control", "no-store" } } : HttpHeaders{};
    std::shared_ptr<const RemoteTextureCache::File> lease;
    {
        RemoteTextureCache cache(f.options());
        cache.setHandler(backend.handler());
        auto result = await(cache, url);
        REQUIRE(result.status == RemoteTextureCache::Status::Ready);
        lease = result.file;
        CHECK(lease->temporary == noStore);
    }
    CHECK(fs::exists(lease->path));
    lease.reset();
    if (noStore)
        CHECK(fs::is_empty(f.directory));
    else
    {
        RemoteTextureCache cache(f.options());
        CHECK(await(cache, url).status == RemoteTextureCache::Status::Ready);
        CHECK(backend.requests.size() == 2);
    }
}

TEST_CASE("Remote texture cache rejects invalid data and invalid URLs without publishing")
{
    Fixture f;
    Backend backend;
    backend.data = "<html>not an image</html>";
    RemoteTextureCache cache(f.options());
    cache.setHandler(backend.handler());
    CHECK(
        cache.request("https://user:pass@example.test/map.png").status
        == RemoteTextureCache::Status::Failed);
    CHECK(cache.request("file:///map.png").status == RemoteTextureCache::Status::Failed);
    CHECK(backend.requests.empty());
    auto result = await(cache, "https://example.test/map.png");
    CHECK(result.status == RemoteTextureCache::Status::Failed);
    CHECK(result.retryable);
    CHECK(fs::is_empty(f.directory));
}

TEST_CASE("Remote texture cache recognizes extensionless images without trusting content-type")
{
    Fixture f;
    Backend backend;
    backend.data = f.png;
    backend.headers.emplace_back("Content-Type", "text/html");
    const std::string url = "https://example.test/image?format=png";
    {
        RemoteTextureCache cache(f.options());
        cache.setHandler(backend.handler());
        auto result = await(cache, url);
        REQUIRE(result.status == RemoteTextureCache::Status::Ready);
        CHECK(result.file->path.extension() == ".png");
        CHECK(Image::load(result.file->path) != nullptr);
    }
    RemoteTextureCache cache(f.options());
    CHECK(await(cache, url).status == RemoteTextureCache::Status::Ready);
    CHECK(backend.requests.size() == 1);
}

TEST_CASE("Remote texture cache limits concurrency and cancels outstanding requests")
{
    Fixture f;
    Backend backend;
    backend.data                  = f.png;
    backend.release               = false;
    auto options                  = f.options();
    options.maxConcurrentRequests = 1;
    std::size_t expected          = 1;
    SUBCASE("global limit")
    {
    }
    SUBCASE("per-host limit allows other hosts")
    {
        options.maxConcurrentRequests = 3;
        options.maxRequestsPerHost    = 1;
        expected                      = 2;
    }
    {
        RemoteTextureCache cache(options);
        cache.setHandler(backend.handler());
        cache.request("https://example.test/coarse.png", 0);
        cache.request("https://example.test/fine.png", 4);
        if (expected == 2)
            cache.request("https://other.test/map.png", 0);
        REQUIRE(waitFor(
            [&]
            {
                cache.tick();
                return backend.requests.size() == expected;
            }));
        for (int i = 0; i < 10; ++i) cache.tick();
        CHECK(backend.requests.size() == expected);
        CHECK(
            std::any_of(
                backend.requests.begin(),
                backend.requests.end(),
                [](const auto &request)
                { return request.url == "https://example.test/coarse.png"; }));
        CHECK(
            std::none_of(
                backend.requests.begin(),
                backend.requests.end(),
                [](const auto &request)
                { return request.url == "https://example.test/fine.png"; }));
    }
    CHECK(backend.canceled == expected);
    CHECK(fs::is_empty(f.directory));
}

TEST_CASE("Remote texture cache drops abandoned queued downloads before starting HTTP")
{
    Fixture f;
    Backend backend;
    backend.data                  = f.png;
    backend.release               = false;
    auto options                  = f.options();
    options.maxConcurrentRequests = 1;
    options.maxPendingRequests    = 2;
    RemoteTextureCache cache(options);
    cache.setHandler(backend.handler());
    cache.request("https://example.test/active.png");
    REQUIRE(waitFor(
        [&]
        {
            cache.tick();
            return !backend.requests.empty();
        }));
    cache.request("https://example.test/abandoned.png");
    std::this_thread::sleep_for(3100ms);
    backend.release = true;
    cache.tick();
    REQUIRE(
        await(cache, "https://example.test/visible.png").status
        == RemoteTextureCache::Status::Ready);
    CHECK(backend.requests.size() == 2);
    CHECK(backend.requests.back().url == "https://example.test/visible.png");
}

TEST_CASE("Remote texture cache bounds revalidation queues as well as new downloads")
{
    Fixture f;
    Backend backend;
    backend.data               = f.png;
    backend.headers            = { { "Cache-Control", "max-age=0" } };
    auto options               = f.options();
    options.maxPendingRequests = 1;
    RemoteTextureCache cache(options);
    cache.setHandler(backend.handler());
    const std::string first  = "https://example.test/first.png";
    const std::string second = "https://example.test/second.png";
    REQUIRE(await(cache, first).status == RemoteTextureCache::Status::Ready);
    REQUIRE(await(cache, second).status == RemoteTextureCache::Status::Ready);
    backend.release = false;
    CHECK(cache.request(first).status == RemoteTextureCache::Status::Pending);
    CHECK(cache.request(second).status == RemoteTextureCache::Status::Pending);
    cache.tick();
    REQUIRE(backend.requests.size() == 3);
    CHECK(backend.requests.back().url == first);
}

TEST_CASE("Remote texture cache retries transient failures and enforces timeouts")
{
    Fixture f;
    Backend backend;
    backend.data    = f.png;
    backend.status  = 503;
    auto options    = f.options();
    options.timeout = 20ms;
    RemoteTextureCache cache(options);
    cache.setHandler(backend.handler());
    const std::string url = "https://example.test/map.png";
    REQUIRE(await(cache, url).status == RemoteTextureCache::Status::Failed);
    CHECK(backend.requests.size() == 1);
    backend.status = 200;
    std::this_thread::sleep_for(1100ms);
    REQUIRE(await(cache, url).status == RemoteTextureCache::Status::Ready);
    CHECK(backend.requests.size() == 2);
    backend.release = false;
    REQUIRE(
        await(cache, "https://example.test/timeout.png").status
        == RemoteTextureCache::Status::Failed);
    CHECK(backend.canceled == 1);
}

TEST_CASE("Remote texture freshness accounts for Date Age Expires and no-cache")
{
    Fixture f;
    Backend backend;
    backend.data = f.png;
    bool fresh   = false;
    SUBCASE("old Date makes max-age stale")
    {
        backend.headers
            = { { "Cache-Control", "max-age=3600" }, { "Date", "Sat, 01 Jan 2000 00:00:00 GMT" } };
    }
    SUBCASE("Age consumes freshness")
    {
        backend.headers = { { "Cache-Control", "max-age=3600" }, { "Age", "3601" } };
    }
    SUBCASE("Expires provides explicit freshness")
    {
        backend.headers = { { "Expires", "Thu, 01 Jan 2099 00:00:00 GMT" } };
        fresh           = true;
    }
    SUBCASE("must-revalidate permits fresh offline reuse")
    {
        backend.headers = { { "Cache-Control", "max-age=3600, must-revalidate" } };
        fresh           = true;
    }
    SUBCASE("no-cache always needs validation")
    {
        backend.headers = { { "Cache-Control", "max-age=3600, no-cache" } };
    }
    const std::string url = "https://example.test/map.png";
    {
        RemoteTextureCache cache(f.options());
        cache.setHandler(backend.handler());
        REQUIRE(await(cache, url).status == RemoteTextureCache::Status::Ready);
    }
    auto options              = f.options();
    options.offline           = true;
    options.allowStaleOnError = false;
    RemoteTextureCache cache(options);
    CHECK(
        await(cache, url).status
        == (fresh ? RemoteTextureCache::Status::Ready : RemoteTextureCache::Status::Failed));
}

TEST_CASE("Remote texture cache discards stale staging files and ignores missing cache bodies")
{
    Fixture f;
    Backend backend;
    backend.data          = f.png;
    const std::string url = "https://example.test/map.png";
    {
        RemoteTextureCache cache(f.options());
        cache.setHandler(backend.handler());
        auto result = await(cache, url);
        REQUIRE(result.status == RemoteTextureCache::Status::Ready);
        SUBCASE("missing")
        {
            fs::remove(result.file->path);
        }
        SUBCASE("truncated")
        {
            fs::resize_file(result.file->path, 1);
        }
    }
    const auto abandoned = f.directory / "pending-abandoned.bin";
    std::ofstream(abandoned) << "interrupted download";
    RemoteTextureCache cache(f.options());
    cache.setHandler(backend.handler());
    REQUIRE(await(cache, url).status == RemoteTextureCache::Status::Ready);
    CHECK_FALSE(fs::exists(abandoned));
    REQUIRE(backend.requests.size() == 2);
    CHECK(backend.requests.back().headers.empty());
}

TEST_CASE("Remote texture cache preserves valid cached files when refresh fails")
{
    Fixture f;
    Backend backend;
    backend.data        = f.png;
    bool mustRevalidate = false;
    bool invalid        = false;
    SUBCASE("stale fallback allowed")
    {
    }
    SUBCASE("invalid replacement is not published")
    {
        invalid = true;
    }
    SUBCASE("must-revalidate prohibits stale fallback")
    {
        mustRevalidate = true;
    }
    SUBCASE("must-revalidate also rejects invalid replacements")
    {
        mustRevalidate = invalid = true;
    }
    backend.headers
        = { { "Cache-Control", mustRevalidate ? "max-age=0, must-revalidate" : "max-age=0" } };
    const std::string url = "https://example.test/map.png";
    {
        RemoteTextureCache cache(f.options());
        cache.setHandler(backend.handler());
        REQUIRE(await(cache, url).status == RemoteTextureCache::Status::Ready);
    }
    backend.status = invalid ? 200 : 503;
    if (invalid)
        backend.data = "not a PNG";
    RemoteTextureCache cache(f.options());
    cache.setHandler(backend.handler());
    auto result = await(cache, url);
    CHECK(
        result.status
        == (mustRevalidate ? RemoteTextureCache::Status::Failed :
                             RemoteTextureCache::Status::Ready));
    if (result.file)
        CHECK(Image::load(result.file->path) != nullptr);
}

TEST_CASE("Remote texture cache never prunes a rejected directory")
{
    Fixture f(64, fs::current_path());
    Backend backend;
    backend.data = f.png;
    fs::path payload;
    {
        RemoteTextureCache cache(f.options());
        cache.setHandler(backend.handler());
        auto result = await(cache, "https://example.test/map.png");
        REQUIRE(result.file);
        payload = result.file->path;
    }
    auto options           = f.options(1);
    options.cacheDirectory = f.directory.filename();
    RemoteTextureCache cache(options);
    cache.tick();
    cache.trim();
    cache.shutdown();
    CHECK(fs::exists(payload));
}

TEST_CASE("Remote texture cache keeps an offline hit until its first lease")
{
    Fixture f;
    Backend backend;
    backend.data          = f.png;
    const std::string url = "https://example.test/map.png";
    {
        RemoteTextureCache cache(f.options());
        cache.setHandler(backend.handler());
        REQUIRE(await(cache, url).status == RemoteTextureCache::Status::Ready);
    }
    auto options    = f.options(1);
    options.offline = true;
    RemoteTextureCache cache(options);
    REQUIRE(cache.request(url).status == RemoteTextureCache::Status::Pending);
    cache.trim();
    // The single disk worker processes this miss after the trim.
    REQUIRE(
        await(cache, "https://example.test/missing.png").status
        == RemoteTextureCache::Status::Failed);
    REQUIRE(cache.request(url).status == RemoteTextureCache::Status::Ready);
}

TEST_CASE("Remote texture cache evicts unleased files but pins active decodes")
{
    Fixture f;
    Backend backend;
    backend.data               = f.png;
    auto               options = f.options(1);
    RemoteTextureCache cache(options);
    cache.setHandler(backend.handler());
    auto result = await(cache, "https://example.test/map.png");
    REQUIRE(result.status == RemoteTextureCache::Status::Ready);
    const auto path = result.file->path;
    cache.trim();
    std::this_thread::sleep_for(20ms);
    CHECK(fs::exists(path));
    result.file.reset();
    cache.trim();
    REQUIRE(waitFor([&] { return !fs::exists(path); }));
    auto replacement = await(cache, "https://example.test/map.png");
    REQUIRE(replacement.status == RemoteTextureCache::Status::Ready);
    CHECK(fs::exists(replacement.file->path));
    CHECK(backend.requests.size() == 2);
}

TEST_CASE("Remote virtual texture descriptors require explicit dense pyramid metadata")
{
    Fixture    f;
    auto       cache = std::make_shared<RemoteTextureCache>(f.options());
    const auto path  = f.directory / "earth.ctx";
    auto       load  = [&](std::string fields, bool remoteDescriptor = false, int baseSplit = 0)
    {
        std::ofstream(path) << "VirtualTexture { BaseSplit " << baseSplit << " TileSize 64 "
                            << fields << " }";
        return LoadVirtualTexture(path, Texture::DefaultColorspace, cache, remoteDescriptor);
    };
    auto vt = load("ImageDirectory \"https://example.test/v1/earth\" Levels 4 TileType \"png\"");
    REQUIRE(vt);
    CHECK(vt->getLODCount() == 4);
    CHECK(vt->getUTileCount(3) == 16);
    CHECK(vt->getVTileCount(3) == 8);
    CHECK_FALSE(load("ImageDirectory \"https://example.test/earth\""));
    CHECK_FALSE(load("ImageDirectory \"https://example.test/earth\" Levels 0"));
    CHECK_FALSE(load("ImageDirectory \"https://example.test/earth\" Levels 14"));
    CHECK(load("ImageDirectory \"https://example.test/earth\" Levels 12", true, 1));
    CHECK_FALSE(load("ImageDirectory \"https://example.test/earth\" Levels 13", true, 1));
    CHECK_FALSE(load("ImageDirectory \"https://example.test/earth\" Levels 1", true, 13));
    CHECK_FALSE(load("ImageDirectory \"https://example.test/earth\" Levels 1", true, 5));
    CHECK(load("ImageDirectory \"https://example.test/earth\" Levels 9", true, 4));
    CHECK_FALSE(load("ImageDirectory \"https://example.test/earth\" Levels 1 Extra [1]", true));
    CHECK_FALSE(load("ImageDirectory \"https://example.test/earth\" Levels 1 Extra { X 1 }", true));
    CHECK_FALSE(load("ImageDirectory \"https://example.test/earth\" Levels 1.5"));
    CHECK_FALSE(load("ImageDirectory \"https://example.test/earth?q=1\" Levels 3"));
    CHECK_FALSE(load("ImageDirectory \"https:///earth\" Levels 3"));
    CHECK_FALSE(
        load("ImageDirectory \"https://example.test/earth\" Levels 3 TilePrefix \"bad prefix\""));
    CHECK_FALSE(load("ImageDirectory \"https://example.test/earth\" Levels 3 TilePrefix \"tx#_\""));
    CHECK_FALSE(load("ImageDirectory \"local\" Levels 3", true));
    std::ofstream(path) << "VirtualTexture { TileSize <km";
    CHECK_FALSE(ValidateRemoteVirtualTexture(path));
}

TEST_CASE("Remote texture retries let the renderer show the material fallback")
{
    Fixture f;
    Backend backend;
    backend.status = 404;
    auto cache     = std::make_shared<RemoteTextureCache>(f.options());
    cache->setHandler(backend.handler());
    auto paths = std::make_shared<TexturePaths>();
    paths->setRemoteCache(cache);
    ResourceSystem system(1);
    TextureManager textures(paths, TextureResolution::medres, system);
    const auto     handle = paths->getHandle("https://example.test/missing.png", {});
    CHECK(textures.find(handle) == nullptr);
    CHECK(textures.isLoading(handle));
    REQUIRE(waitFor(
        [&]
        {
            cache->tick();
            system.drainCaches();
            textures.find(handle);
            return !textures.isLoading(handle);
        }));
    std::this_thread::sleep_for(1100ms);
    textures.find(handle);
    cache->tick();
    CHECK(backend.requests.size() == 2);
    CHECK_FALSE(textures.isLoading(handle));
    system.shutdown();
}

TEST_CASE("Remote texture preparation waits without occupying decode workers")
{
    Fixture f;
    Backend backend;
    backend.data    = f.png;
    backend.release = false;
    auto cache      = std::make_shared<RemoteTextureCache>(f.options());
    cache->setHandler(backend.handler());
    auto paths = std::make_shared<TexturePaths>();
    paths->setRemoteCache(cache);
    const auto    handle = paths->getHandle("https://example.test/map.png", {});
    TextureTraits traits(paths, nullptr, TextureResolution::medres);
    TextureInfo   info;
    REQUIRE(traits.getInfo(handle, info));
    CHECK(traits.prepare(info) == ResourcePreparation::Pending);
    REQUIRE(waitFor(
        [&]
        {
            cache->tick();
            return !backend.requests.empty();
        }));
    CHECK(traits.prepare(info) == ResourcePreparation::Pending);
    backend.release = true;
    REQUIRE(waitFor(
        [&]
        {
            cache->tick();
            return traits.prepare(info) == ResourcePreparation::Ready;
        }));
    REQUIRE(info.remoteFile);
    auto decoded = traits.decode(info);
    REQUIRE(decoded);
    REQUIRE(decoded->image);
    CHECK(decoded->image->getWidth() == 64);
}

TEST_CASE("Remote catalog textures use the opted-in core HTTP service independently of scripts")
{
    Fixture f;
    Backend backend;
    backend.data             = f.png;
    const std::string url    = "https://example.test/map.png?version=1";
    const auto        stars  = f.directory / "stars.stc";
    const auto        bodies = f.directory / "bodies.ssc";
    const auto        config = f.directory / "test.cfg";
    std::ofstream(stars)
        << "Star \"HTTP Star\" { RA 0 Dec 0 Distance 1 SpectralType \"G2V\" AbsMag 4 }";
    std::ofstream(bodies) << "\"Body\" \"HTTP Star\" { Radius 1 FixedPosition [1 0 0] Texture \""
                          << url << "\" }";
    std::ofstream(config) << "Configuration { StarCatalogs [\"" << stars.generic_string()
                          << "\"] SolarSystemCatalogs [\"" << bodies.generic_string() << "\"] }";
    struct RestoreLogger
    {
        ~RestoreLogger()
        {
            celestia::util::CreateLogger();
        }
    } restore;
    std::shared_ptr<RemoteTextureCache> cache;
    {
        CelestiaCore core;
        core.setRemoteTextureOptions(f.options());
        core.setHttpRequestHandler(backend.handler());
        REQUIRE(core.initSimulation(config, {}, {}));
        auto       *paths = core.getTexturePaths();
        const auto *body  = core.getSimulation()->findObjectFromPath("HTTP Star/Body").body();
        REQUIRE(body);
        TextureInfo info;
        REQUIRE(paths->getInfo(body->getSurface().baseTexture, TextureResolution::medres, info));
        CHECK(info.url == url);
        cache = paths->remoteCache();
        REQUIRE(cache);
        RemoteTextureCache::Result result;
        REQUIRE(waitFor(
            [&]
            {
                result = cache->request(url);
                core.tick(0.001);
                return result.status != RemoteTextureCache::Status::Pending;
            }));
        CHECK(result.status == RemoteTextureCache::Status::Ready);
        CHECK(backend.requests.size() == 1);
        backend.release = false;
        cache->request("https://example.test/pending.png");
        REQUIRE(waitFor(
            [&]
            {
                core.tick(0.001);
                return backend.requests.size() == 2;
            }));
    }
    CHECK(backend.canceled == 1);
    CHECK(cache->request(url).status == RemoteTextureCache::Status::Failed);
}
